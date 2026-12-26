//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "ath/client/hello.h"

#include <algorithm>
#include <stdexcept>
#include <string_view>

#include "dannan/net/codec.h"

namespace ath::client {
namespace {

using dannan::net::DecodeError;
using dannan::net::Reader;
using dannan::net::Writer;

bool whole(const Welcomed& welcomed) {
  if (welcomed.answer != Welcome::welcome) return welcomed.founding.empty();
  constexpr std::string_view digits = "0123456789abcdef";
  return !welcomed.founding.empty() && welcomed.founding.size() <= founding_max &&
         std::ranges::all_of(welcomed.founding, [&](char c) { return digits.find(c) != std::string_view::npos; });
}

}  // namespace

data::Bytes encode(const Hello& hello) {
  if (hello.volume == volume::VolumeId{}) throw std::invalid_argument("a hello needs the identity of its volume");
  Writer out;
  out.u8(protocol_version);
  out.fixed(hello.volume.bytes);
  out.raw(hello.capability);
  out.raw(hello.session);
  return out.take();
}

data::Bytes encode(const Welcomed& welcomed) {
  if (!whole(welcomed)) throw std::invalid_argument("a welcome names its founding, and no other answer does");
  Writer out;
  out.u8(protocol_version);
  out.u8(static_cast<uint8_t>(welcomed.answer));
  out.raw({reinterpret_cast<const uint8_t*>(welcomed.founding.data()), welcomed.founding.size()});
  return out.take();
}

std::optional<Hello> decode_hello(std::span<const uint8_t> bytes) {
  try {
    Reader in(bytes);
    if (in.u8() != protocol_version) return std::nullopt;
    Hello hello;
    hello.volume.bytes = in.fixed<sizeof(volume::VolumeId)>();
    hello.capability = in.fixed<sizeof(CapabilityId)>();
    hello.session = in.fixed<sizeof(SessionToken)>();
    in.finish();
    if (hello.volume == volume::VolumeId{}) return std::nullopt;
    return hello;
  } catch (const DecodeError&) {
    return std::nullopt;
  }
}

std::optional<Welcomed> decode_welcome(std::span<const uint8_t> bytes) {
  try {
    Reader in(bytes);
    if (in.u8() != protocol_version) return std::nullopt;
    const uint8_t answer = in.u8();
    if (answer > static_cast<uint8_t>(Welcome::unavailable) || in.remaining() > founding_max) return std::nullopt;
    const auto founding = in.view(in.remaining());
    Welcomed welcomed{static_cast<Welcome>(answer), std::string(founding.begin(), founding.end())};
    if (!whole(welcomed)) return std::nullopt;
    return welcomed;
  } catch (const DecodeError&) {
    return std::nullopt;
  }
}

}  // namespace ath::client
