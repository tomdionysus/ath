//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "ath/merged/claim_form.h"

#include "dannan/net/codec.h"

namespace ath::merged {
namespace {

using dannan::net::DecodeError;
using dannan::net::Reader;
using dannan::net::Writer;

constexpr uint8_t form_version = 1;
constexpr uint8_t highest_tag = 1;
constexpr uint8_t claim_tag = 2;

}  // namespace

Bytes highest_prefix_name() {
  Writer out;
  out.u8(highest_tag);
  return out.take();
}

Bytes prefix_claim_name(const NodeId& node, uint32_t index) {
  Writer out;
  out.u8(claim_tag);
  out.raw(node.bytes);
  out.u32(index);
  return out.take();
}

Bytes encode_claimed_prefix(Prefix prefix) {
  Writer out;
  out.u8(form_version);
  out.u32(prefix);
  return out.take();
}

std::optional<Prefix> decode_claimed_prefix(std::span<const uint8_t> bytes) {
  try {
    Reader in(bytes);
    if (in.u8() != form_version) return std::nullopt;
    const Prefix prefix = in.u32();
    in.finish();
    if (prefix == 0 || prefix > prefix_max) return std::nullopt;
    return prefix;
  } catch (const DecodeError&) {
    return std::nullopt;
  }
}

}  // namespace ath::merged
