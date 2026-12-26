//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// A client's connection as bytes (decision 99):
// - what is pushed at one end comes out at the other, whole, whatever pieces the bytes arrive in;
// - a short message goes before the rest of a long one, and a long one goes on however many short ones
//   there are; each lane keeps its order;
// - the reader refuses a message past its limit as soon as its header says so, and every frame the writer
//   does not make, and reads nothing after one;
// - the hello and its answer are read back as written, and nothing else is read as one; a hello has one
//   size, and names its volume by an identity that is not all zeros (decision 109).

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <optional>
#include <span>
#include <stdexcept>
#include <vector>

#include "ath/client/frames.h"
#include "ath/client/hello.h"

namespace ath::client {
namespace {

using data::Bytes;

constexpr uint32_t part_bit = 1u << 31;
constexpr uint32_t last_bit = 1u << 30;

Bytes message(size_t size, uint8_t tag) {
  Bytes out(size, tag);
  for (size_t i = 0; i < size; i += 251) out.at(i) = static_cast<uint8_t>(i / 251);
  return out;
}

Bytes frame(uint32_t header, size_t size) {
  Bytes out;
  for (int shift = 24; shift >= 0; shift -= 8) out.push_back(static_cast<uint8_t>(header >> shift));
  out.insert(out.end(), size, 7);
  return out;
}

Bytes drain(FrameWriter& writer) {
  Bytes out;
  for (Bytes some = writer.next(); !some.empty(); some = writer.next()) out.insert(out.end(), some.begin(), some.end());
  return out;
}

std::vector<Bytes> read_all(FrameReader& reader) {
  std::vector<Bytes> out;
  while (auto got = reader.next()) out.push_back(std::move(*got));
  return out;
}

TEST(ClientFramesTest, WhatIsPushedComesOutWholeHoweverTheBytesArrive) {
  const std::vector<Bytes> pushed = {message(1, 1), message(frame_max, 2), message(frame_max + 1, 3), message(3 * frame_max, 4)};
  FrameWriter writer;
  size_t size = 0;
  for (const auto& each : pushed) {
    writer.push(each);
    size += each.size();
  }
  EXPECT_EQ(writer.queued(), size);
  const Bytes bytes = drain(writer);
  EXPECT_EQ(writer.queued(), 0U);
  for (const size_t step : {size_t{1}, size_t{4099}, bytes.size()}) {
    ASSERT_GT(step, 0U);
    FrameReader reader(3 * frame_max);
    std::vector<Bytes> got;
    for (size_t at = 0; at < bytes.size(); at += step) {
      reader.feed(std::span(bytes).subspan(at, std::min(step, bytes.size() - at)));
      for (auto& each : read_all(reader)) got.push_back(std::move(each));
    }
    EXPECT_FALSE(reader.broken());
    EXPECT_TRUE(got == pushed) << "in steps of " << step << ", " << got.size() << " came";
  }
}

TEST(ClientFramesTest, AShortMessageGoesBeforeTheRestOfALongOne) {
  FrameWriter writer;
  FrameReader reader(piece_max);
  const Bytes piece = message(10 * frame_max, 1), first = message(40, 2), second = message(50, 3);
  writer.push(piece);
  reader.feed(writer.next());
  EXPECT_TRUE(read_all(reader).empty());
  writer.push(first);
  writer.push(second);
  reader.feed(writer.next());
  EXPECT_TRUE(read_all(reader) == (std::vector<Bytes>{first, second}));
  reader.feed(drain(writer));
  EXPECT_TRUE(read_all(reader) == std::vector<Bytes>{piece});
}

TEST(ClientFramesTest, ALongMessageGoesOnHoweverManyShortOnesWait) {
  FrameWriter writer;
  FrameReader reader(piece_max);
  const Bytes piece = message(3 * frame_max, 1), note = message(frame_max, 2);
  writer.push(piece);
  for (int i = 0; i < 40; ++i) writer.push(note);
  for (int i = 0; i < 3; ++i) {
    const Bytes some = writer.next();
    EXPECT_LE(some.size(), shorts_max + 2 * (frame_max + frame_header_size));
    reader.feed(some);
  }
  const auto got = read_all(reader);
  EXPECT_EQ(std::count(got.begin(), got.end(), piece), 1);
  EXPECT_GT(std::count(got.begin(), got.end(), note), 0);
  EXPECT_GT(writer.queued(), 0U);
}

TEST(ClientFramesTest, AnEmptyMessageIsRefused) {
  FrameWriter writer;
  EXPECT_THROW(writer.push({}), std::invalid_argument);
}

TEST(ClientFramesTest, AMessagePastTheLimitIsRefusedBeforeItsBytesCome) {
  FrameReader whole(100);
  whole.feed(frame(last_bit | 100, 100));
  EXPECT_EQ(read_all(whole).size(), 1U);
  whole.feed(frame(last_bit | 101, 0));
  EXPECT_FALSE(whole.next());
  EXPECT_TRUE(whole.broken());

  // In parts, at the part that goes past it.
  FrameReader parts(2 * frame_max);
  for (int i = 0; i < 2; ++i) {
    parts.feed(frame(part_bit | static_cast<uint32_t>(frame_max), frame_max));
    EXPECT_FALSE(parts.next());
    EXPECT_FALSE(parts.broken());
  }
  parts.feed(frame(part_bit | last_bit | 1, 0));
  EXPECT_FALSE(parts.next());
  EXPECT_TRUE(parts.broken());

  // The limit is lifted once a client is admitted.
  FrameReader lifted(10);
  lifted.allow(20);
  lifted.feed(frame(last_bit | 20, 20));
  EXPECT_EQ(read_all(lifted).size(), 1U);
}

TEST(ClientFramesTest, AFrameNoWriterMakesEndsTheReading) {
  const auto part = static_cast<uint32_t>(frame_max);
  const std::vector<std::pair<const char*, Bytes>> wrong = {
      {"an empty message", frame(last_bit, 0)},
      {"a short message that is not its own last", frame(5, 5)},
      {"a frame too long", frame(last_bit | (part + 1), frame_max + 1)},
      {"a part that is neither full nor the last", frame(part_bit | 5, 5)},
      {"a long message in one frame", frame(part_bit | last_bit | 5, 5)},
      {"a length past any frame", frame(last_bit | (last_bit - 1), 0)},
  };
  for (const auto& [what, bytes] : wrong) {
    SCOPED_TRACE(what);
    FrameReader reader(piece_max);
    reader.feed(bytes);
    EXPECT_FALSE(reader.next());
    EXPECT_TRUE(reader.broken());
    reader.feed(frame(last_bit | 5, 5));
    EXPECT_FALSE(reader.next());
  }
}

TEST(ClientHelloTest, AHelloAndItsAnswerAreReadBackAndNothingElseIs) {
  const Hello hello{volume::VolumeId{{5, 6}}, CapabilityId{1, 2}, SessionToken{3, 4}};
  const Bytes bytes = encode(hello);
  EXPECT_EQ(bytes.size(), hello_size);
  EXPECT_EQ(decode_hello(bytes), hello);
  for (size_t size = 0; size < bytes.size(); ++size) EXPECT_FALSE(decode_hello(std::span(bytes).first(size))) << size;
  Bytes longer = bytes;
  longer.push_back(0);
  EXPECT_FALSE(decode_hello(longer));
  Bytes other = bytes;
  other.at(0) = protocol_version + 1;
  EXPECT_FALSE(decode_hello(other));
  // The identity of all zeros is no volume's: it is neither written nor read.
  EXPECT_THROW(encode(Hello{{}, {1}, {2}}), std::invalid_argument);
  Bytes nameless = bytes;
  std::fill_n(nameless.begin() + 1, sizeof(volume::VolumeId), uint8_t{0});
  EXPECT_FALSE(decode_hello(nameless));

  for (const Welcomed& each : {Welcomed{Welcome::welcome, "0a9f"}, Welcomed{Welcome::refused, {}}, Welcomed{Welcome::unavailable, {}}}) {
    EXPECT_EQ(decode_welcome(encode(each)), each);
  }
  EXPECT_FALSE(decode_welcome(Bytes{}));
  EXPECT_FALSE(decode_welcome(Bytes{protocol_version}));
  EXPECT_FALSE(decode_welcome(Bytes{protocol_version, 3}));
  EXPECT_FALSE(decode_welcome(Bytes{protocol_version + 1, 0, 'a'}));
}

// A client that does not learn the founding cannot tell a new one, so a welcome without it is no welcome.
TEST(ClientHelloTest, AWelcomeNamesItsFoundingAndNoOtherAnswerDoes) {  // decision 109, 2c
  const std::string longest(founding_max, 'f');
  EXPECT_EQ(encode(Welcomed{Welcome::welcome, longest}).size(), welcome_max);
  EXPECT_EQ(decode_welcome(encode(Welcomed{Welcome::welcome, longest})), (Welcomed{Welcome::welcome, longest}));
  const std::vector<Welcomed> wrong = {
      {Welcome::welcome, {}},   {Welcome::welcome, longest + "f"}, {Welcome::welcome, "0A"},
      {Welcome::welcome, "0g"}, {Welcome::refused, "0a"},          {Welcome::unavailable, "0a"},
  };
  for (const Welcomed& each : wrong) {
    SCOPED_TRACE(std::to_string(static_cast<int>(each.answer)) + " " + each.founding);
    EXPECT_THROW(encode(each), std::invalid_argument);
    Bytes bytes{protocol_version, static_cast<uint8_t>(each.answer)};
    bytes.insert(bytes.end(), each.founding.begin(), each.founding.end());
    EXPECT_FALSE(decode_welcome(bytes));
  }
}

}  // namespace
}  // namespace ath::client
