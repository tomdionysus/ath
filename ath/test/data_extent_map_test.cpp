//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// The extent map (design 4.9, decision 13): a write lays a piece over a range and never rewrites
// one; a range no extent covers below the size is a hole; extents continuing one piece are one;
// pieces of any length at any offset are taken; the map is bounded and refuses past its bound
// changing nothing; lseek's SEEK_DATA and SEEK_HOLE follow POSIX (operations O.13); the stored form
// is versioned from 1 and refuses what write() could not have made. A seeded model check holds the
// map to a byte-by-byte reference file over random writes, punches and truncates.

#include <gtest/gtest.h>

#include <cstdint>
#include <limits>
#include <optional>
#include <random>
#include <utility>
#include <vector>

#include "ath/data/extent_map.h"
#include "dannan/net/codec.h"

namespace ath::data {
namespace {

PieceRef piece(uint8_t tag, uint64_t size) {
  PieceRef out;
  out.name = Bytes(piece_name_size, tag);
  out.object = Bytes{0x01, tag};
  out.size = size;
  return out;
}

TEST(ExtentMap, StartsEmpty) {
  ExtentMap map;
  EXPECT_EQ(map.size(), 0u);
  EXPECT_TRUE(map.read(0, 100).empty());
  EXPECT_FALSE(map.next_data(0));
  EXPECT_FALSE(map.next_hole(0));
}

TEST(ExtentMap, AWriteGrowsTheSizeAndReadsBack) {
  ExtentMap map;
  const auto a = piece(1, 10);
  ASSERT_TRUE(map.write(0, a, 0, 10));
  EXPECT_EQ(map.size(), 10u);
  EXPECT_EQ(map.read(0, 100), (std::vector<Segment>{{0, 10, a, 0}}));
  EXPECT_EQ(map.read(3, 4), (std::vector<Segment>{{3, 4, a, 3}}));
}

TEST(ExtentMap, AnOverwriteCutsWhatLiesBeneath) {
  ExtentMap map;
  const auto a = piece(1, 10);
  const auto b = piece(2, 4);
  ASSERT_TRUE(map.write(0, a, 0, 10));
  ASSERT_TRUE(map.write(3, b, 0, 4));
  EXPECT_EQ(map.size(), 10u);
  EXPECT_EQ(map.extent_count(), 3u);
  EXPECT_EQ(map.segments(), (std::vector<Segment>{{0, 3, a, 0}, {3, 4, b, 0}, {7, 3, a, 7}}));
}

TEST(ExtentMap, ExtentsContinuingOnePieceAreOne) {
  ExtentMap map;
  const auto a = piece(1, 8);
  ASSERT_TRUE(map.write(4, a, 4, 4));
  ASSERT_TRUE(map.write(0, a, 0, 4));
  EXPECT_EQ(map.extent_count(), 1u);
  // Overwriting the middle with the same bytes of the same piece heals back into one.
  ASSERT_TRUE(map.write(2, piece(2, 2), 0, 2));
  ASSERT_TRUE(map.write(2, a, 2, 2));
  EXPECT_EQ(map.extent_count(), 1u);
  EXPECT_EQ(map.segments(), (std::vector<Segment>{{0, 8, a, 0}}));
}

TEST(ExtentMap, NeighboursFromDifferentPiecesStayApart) {
  ExtentMap map;
  ASSERT_TRUE(map.write(0, piece(1, 4), 0, 4));
  ASSERT_TRUE(map.write(4, piece(2, 4), 0, 4));
  EXPECT_EQ(map.extent_count(), 2u);
  // The same piece, not continuing its bytes, is not joined either.
  ASSERT_TRUE(map.write(8, piece(2, 4), 0, 4));
  EXPECT_EQ(map.extent_count(), 3u);
}

TEST(ExtentMap, AWritePastTheEndLeavesAHole) {
  ExtentMap map;
  const auto a = piece(1, 4);
  ASSERT_TRUE(map.write(10, a, 0, 4));
  EXPECT_EQ(map.size(), 14u);
  EXPECT_EQ(map.segments(), (std::vector<Segment>{{0, 10, std::nullopt, 0}, {10, 4, a, 0}}));
}

TEST(ExtentMap, PiecesOfAnyLengthAtAnyOffset) {
  ExtentMap map;
  const auto odd = piece(1, 4 * 1024 * 1024 + 7);
  ASSERT_TRUE(map.write(12345, odd, 3, odd.size - 3));
  EXPECT_EQ(map.size(), 12345 + odd.size - 3);
  EXPECT_EQ(map.read(12345, 1).front().piece_offset, 3u);
}

TEST(ExtentMap, APunchMakesAHoleAndKeepsTheSize) {
  ExtentMap map;
  const auto a = piece(1, 10);
  ASSERT_TRUE(map.write(0, a, 0, 10));
  ASSERT_TRUE(map.punch(2, 3));
  EXPECT_EQ(map.size(), 10u);
  EXPECT_EQ(map.segments(), (std::vector<Segment>{{0, 2, a, 0}, {2, 3, std::nullopt, 0}, {5, 5, a, 5}}));
  // Past the size, nothing to do.
  ASSERT_TRUE(map.punch(20, 5));
  EXPECT_EQ(map.size(), 10u);
  // A length reaching past the end of every offset is held at the size, not wrapped.
  ASSERT_TRUE(map.punch(8, UINT64_MAX));
  EXPECT_EQ(map.segments(), (std::vector<Segment>{{0, 2, a, 0}, {2, 3, std::nullopt, 0}, {5, 3, a, 5}, {8, 2, std::nullopt, 0}}));
}

TEST(ExtentMap, TruncateShrinksAndGrows) {
  ExtentMap map;
  const auto a = piece(1, 10);
  ASSERT_TRUE(map.write(0, a, 0, 10));
  ASSERT_TRUE(map.truncate(4));
  EXPECT_EQ(map.segments(), (std::vector<Segment>{{0, 4, a, 0}}));
  ASSERT_TRUE(map.truncate(8));
  EXPECT_EQ(map.segments(), (std::vector<Segment>{{0, 4, a, 0}, {4, 4, std::nullopt, 0}}));
  ASSERT_TRUE(map.truncate(0));
  EXPECT_EQ(map.extent_count(), 0u);
  EXPECT_FALSE(map.truncate(max_file_size + 1));
}

// operations.md Part 1: the largest file is 2^63 - 1 bytes, off_t's largest value; a byte past it is refused.
TEST(ExtentMap, TheLargestFileIsOffTsLargestValue) {
  EXPECT_EQ(max_file_size, static_cast<uint64_t>(std::numeric_limits<int64_t>::max()));
  ExtentMap map;
  const auto a = piece(1, 10);
  EXPECT_TRUE(map.write(max_file_size - 10, a, 0, 10));
  EXPECT_EQ(map.size(), max_file_size);
  EXPECT_EQ(map.read(max_file_size - 4, 100), (std::vector<Segment>{{max_file_size - 4, 4, a, 6}}));
  EXPECT_EQ(map.next_data(0), max_file_size - 10);
  EXPECT_EQ(map.next_hole(max_file_size - 10), max_file_size);
  const ExtentMap before = map;
  EXPECT_FALSE(map.write(max_file_size - 9, a, 0, 10));
  EXPECT_FALSE(map.write(std::numeric_limits<uint64_t>::max() - 4, a, 0, 10));
  EXPECT_FALSE(map.truncate(max_file_size + 1));
  EXPECT_EQ(map, before);
  EXPECT_TRUE(map.punch(max_file_size - 10, std::numeric_limits<uint64_t>::max()));
  EXPECT_EQ(map.extent_count(), 0u);
  EXPECT_EQ(map.size(), max_file_size);
  const auto stored = map.encode();
  const auto back = ExtentMap::decode(stored);
  ASSERT_TRUE(back.ok()) << back.message;
  EXPECT_EQ(back.value, map);
}

TEST(ExtentMap, RefusedWritesChangeNothing) {
  ExtentMap map;
  ASSERT_TRUE(map.write(0, piece(1, 10), 0, 10));
  const ExtentMap before = map;
  EXPECT_FALSE(map.write(0, piece(2, 10), 0, 0));             // empty
  EXPECT_FALSE(map.write(0, piece(2, 10), 5, 6));             // past the piece's end
  EXPECT_FALSE(map.write(0, piece(2, 10), 10, 1));            // starts past it
  EXPECT_FALSE(map.write(max_file_size, piece(2, 1), 0, 1));  // past the largest file
  auto unnamed = piece(2, 10);
  unnamed.name.pop_back();
  EXPECT_FALSE(map.write(0, unnamed, 0, 1));
  auto no_object = piece(2, 10);
  no_object.object.clear();
  EXPECT_FALSE(map.write(0, no_object, 0, 1));
  auto long_object = piece(2, 10);
  long_object.object.assign(max_object_id_size + 1, 7);
  EXPECT_FALSE(map.write(0, long_object, 0, 1));
  EXPECT_EQ(map, before);
}

TEST(ExtentMap, TheBoundIsKeptAndChangesNothingWhenReached) {
  ExtentMap map;
  // Alternate two pieces so nothing joins: max_extents extents of one byte each.
  for (uint64_t i = 0; i < max_extents; ++i) ASSERT_TRUE(map.write(i * 2, piece(static_cast<uint8_t>(1 + i % 2), 1), 0, 1)) << i;
  ASSERT_EQ(map.extent_count(), max_extents);
  const ExtentMap full = map;
  EXPECT_FALSE(map.write(map.size() + 1, piece(9, 1), 0, 1));
  EXPECT_EQ(map, full);
  // A write over existing extents that leaves fewer is still taken.
  EXPECT_TRUE(map.write(0, piece(9, 4), 0, 4));
}

TEST(ExtentMap, APunchSplittingAnExtentAtTheBoundIsRefused) {
  ExtentMap map;
  for (uint64_t i = 0; i < max_extents - 1; ++i) ASSERT_TRUE(map.write(i * 2, piece(static_cast<uint8_t>(1 + i % 2), 1), 0, 1));
  ASSERT_TRUE(map.write(map.size(), piece(9, 10), 0, 10));
  ASSERT_EQ(map.extent_count(), max_extents);
  const ExtentMap full = map;
  EXPECT_FALSE(map.punch(map.size() - 5, 2));
  EXPECT_EQ(map, full);
}

TEST(ExtentMap, SeekDataAndSeekHole) {
  ExtentMap map;
  ASSERT_TRUE(map.write(4, piece(1, 4), 0, 4));
  ASSERT_TRUE(map.write(8, piece(2, 4), 0, 4));  // meets the first without joining
  ASSERT_TRUE(map.truncate(20));
  EXPECT_EQ(map.next_data(0), 4u);
  EXPECT_EQ(map.next_data(5), 5u);
  EXPECT_EQ(map.next_data(12), std::nullopt);  // only the hole at the end remains
  EXPECT_EQ(map.next_hole(0), 0u);
  EXPECT_EQ(map.next_hole(4), 12u);  // across both extents
  EXPECT_EQ(map.next_hole(13), 13u);
  EXPECT_EQ(map.next_hole(20), std::nullopt);
  ExtentMap full;
  ASSERT_TRUE(full.write(0, piece(1, 4), 0, 4));
  EXPECT_EQ(full.next_hole(0), 4u);  // the size counts as a hole
}

TEST(ExtentMap, PiecesAreReportedOnce) {
  ExtentMap map;
  const auto a = piece(1, 10);
  const auto b = piece(2, 10);
  ASSERT_TRUE(map.write(0, a, 0, 10));
  ASSERT_TRUE(map.write(3, b, 0, 2));
  ASSERT_TRUE(map.write(20, b, 5, 2));
  EXPECT_EQ(map.pieces(), (std::vector<PieceRef>{a, b}));
}

TEST(ExtentMapStored, RoundTrips) {
  ExtentMap map;
  ASSERT_TRUE(map.write(0, piece(1, 10), 0, 10));
  ASSERT_TRUE(map.write(3, piece(2, 4), 1, 3));
  ASSERT_TRUE(map.truncate(100));
  const auto decoded = ExtentMap::decode(map.encode());
  ASSERT_TRUE(decoded.ok()) << decoded.message;
  EXPECT_EQ(decoded.value, map);
  EXPECT_TRUE(ExtentMap::decode(ExtentMap().encode()).ok());
}

// A stored form built by hand, so each refusal is of one fault.
struct Stored {
  uint16_t version = extent_map_version;
  uint64_t size = 100;
  struct Row {
    uint64_t offset, length, piece_offset;
    uint8_t tag;
    size_t object_size;
    uint64_t piece_size;
  };
  std::vector<Row> rows;
  std::optional<uint32_t> count;

  Bytes encode() const {
    dannan::net::Writer w;
    w.u16(version);
    w.u64(size);
    w.u32(count.value_or(static_cast<uint32_t>(rows.size())));
    for (const auto& row : rows) {
      w.u64(row.offset);
      w.u64(row.length);
      w.u64(row.piece_offset);
      w.raw(Bytes(piece_name_size, row.tag));
      w.bytes(Bytes(row.object_size, row.tag));
      w.u64(row.piece_size);
    }
    return w.take();
  }
};

TEST(ExtentMapStored, AHandBuiltFormIsTaken) {
  Stored stored;
  stored.rows = {{0, 10, 0, 1, 2, 10}, {10, 5, 0, 2, 2, 5}};
  EXPECT_TRUE(ExtentMap::decode(stored.encode()).ok());
}

TEST(ExtentMapStored, RefusesWhatWriteCouldNotHaveMade) {
  const auto refused = [](const Stored& stored) {
    const auto out = ExtentMap::decode(stored.encode());
    return !out.ok() && out.fault == dannan::contract::Fault::invalid;
  };
  Stored base;
  base.rows = {{0, 10, 0, 1, 2, 10}};
  auto s = base;
  s.version = 2;
  EXPECT_TRUE(refused(s)) << "unknown version";
  s = base;
  s.version = 0;
  EXPECT_TRUE(refused(s)) << "version 0";
  s = base;
  s.size = max_file_size + 1;
  EXPECT_TRUE(refused(s)) << "size past the largest file";
  s = base;
  s.count = static_cast<uint32_t>(max_extents + 1);
  EXPECT_TRUE(refused(s)) << "count past the bound";
  s = base;
  s.rows = {{0, 0, 0, 1, 2, 10}};
  EXPECT_TRUE(refused(s)) << "an empty extent";
  s = base;
  s.rows = {{0, 10, 1, 1, 2, 10}};
  EXPECT_TRUE(refused(s)) << "outside its piece";
  s = base;
  s.rows = {{0, 10, 0, 1, 0, 10}};
  EXPECT_TRUE(refused(s)) << "no object id";
  s = base;
  s.rows = {{0, 10, 0, 1, max_object_id_size + 1, 10}};
  EXPECT_TRUE(refused(s)) << "an object id past the bound";
  s = base;
  s.rows = {{95, 10, 0, 1, 2, 10}};
  EXPECT_TRUE(refused(s)) << "past the size";
  s = base;
  s.rows = {{0, 10, 0, 1, 2, 10}, {5, 10, 0, 2, 2, 10}};
  EXPECT_TRUE(refused(s)) << "overlapping";
  s = base;
  s.rows = {{20, 10, 0, 1, 2, 10}, {0, 10, 0, 2, 2, 10}};
  EXPECT_TRUE(refused(s)) << "out of order";
  s = base;
  s.rows = {{0, 5, 0, 1, 2, 10}, {5, 5, 5, 1, 2, 10}};
  EXPECT_TRUE(refused(s)) << "two extents that are one";
}

TEST(ExtentMapStored, RefusesTruncatedAndTrailingBytes) {
  Stored stored;
  stored.rows = {{0, 10, 0, 1, 2, 10}};
  const auto whole = stored.encode();
  for (size_t cut = 0; cut < whole.size(); ++cut) {
    EXPECT_FALSE(ExtentMap::decode(std::span<const uint8_t>(whole.data(), cut)).ok()) << cut;
  }
  auto longer = whole;
  longer.push_back(0);
  EXPECT_FALSE(ExtentMap::decode(longer).ok());
}

// The reference: each byte of the file is a hole or (piece tag, byte of the piece).
using Model = std::vector<std::optional<std::pair<uint8_t, uint64_t>>>;

Model render(const ExtentMap& map) {
  Model out(map.size());
  for (const auto& segment : map.segments()) {
    for (uint64_t i = 0; i < segment.length; ++i) {
      if (segment.piece) out[segment.offset + i] = std::make_pair(segment.piece->name.front(), segment.piece_offset + i);
    }
  }
  return out;
}

TEST(ExtentMap, MatchesAByteByByteReference) {
  std::mt19937_64 random(0xa7'2026'1207ull);
  const auto below = [&](uint64_t n) { return std::uniform_int_distribution<uint64_t>(0, n - 1)(random); };
  for (int round = 0; round < 10; ++round) {
    ExtentMap map;
    Model model;
    for (int step = 0; step < 400; ++step) {
      const auto kind = below(10);
      if (kind < 7) {
        const auto tag = static_cast<uint8_t>(1 + below(3));
        const uint64_t size = 1 + below(64);
        const uint64_t from = below(size);
        const uint64_t length = 1 + below(size - from);
        const uint64_t at = below(200);
        ASSERT_TRUE(map.write(at, piece(tag, size), from, length));
        if (model.size() < at + length) model.resize(at + length);
        for (uint64_t i = 0; i < length; ++i) model[at + i] = std::make_pair(tag, from + i);
      } else if (kind < 9) {
        const uint64_t at = below(220);
        const uint64_t length = below(40);
        ASSERT_TRUE(map.punch(at, length));
        for (uint64_t i = at; i < at + length && i < model.size(); ++i) model[i].reset();
      } else {
        const uint64_t size = below(220);
        ASSERT_TRUE(map.truncate(size));
        model.resize(size);
      }
      ASSERT_EQ(render(map), model) << "round " << round << " step " << step;
      // Joined as far as the pieces allow: no two neighbours continue one piece.
      const auto extents = map.extents();
      for (size_t i = 1; i < extents.size(); ++i) {
        const auto& a = extents[i - 1];
        const auto& b = extents[i];
        ASSERT_FALSE(a.offset + a.length == b.offset && a.piece == b.piece && a.piece_offset + a.length == b.piece_offset);
      }
      const auto decoded = ExtentMap::decode(map.encode());
      ASSERT_TRUE(decoded.ok()) << decoded.message;
      ASSERT_EQ(decoded.value, map);
    }
  }
}

}  // namespace
}  // namespace ath::data
