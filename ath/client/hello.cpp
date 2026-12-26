//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "ath/client/hello.h"

#include <stdexcept>

#include "dannan/net/codec.h"

namespace ath::client {
namespace {

using dannan::net::DecodeError;
using dannan::net::Reader;
using dannan::net::Writer;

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

data::Bytes encode(Welcome welcome) {
  Writer out;
  out.u8(protocol_version);
  out.u8(static_cast<uint8_t>(welcome));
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

std::optional<Welcome> decode_welcome(std::span<const uint8_t> bytes) {
  try {
    Reader in(bytes);
    if (in.u8() != protocol_version) return std::nullopt;
    const uint8_t welcome = in.u8();
    in.finish();
    if (welcome > static_cast<uint8_t>(Welcome::unavailable)) return std::nullopt;
    return static_cast<Welcome>(welcome);
  } catch (const DecodeError&) {
    return std::nullopt;
  }
}

}  // namespace ath::client
