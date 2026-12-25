//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "ath/lock/register_form.h"

#include <algorithm>

#include "ath/meta/rules.h"
#include "dannan/net/codec.h"

namespace ath::lock {
namespace {

using dannan::net::DecodeError;
using dannan::net::Reader;
using dannan::net::Writer;

constexpr uint8_t table_tag = 1;
constexpr uint8_t lease_tag = 2;
constexpr uint8_t entry_tag = 3;
constexpr uint8_t floor_tag = 4;
constexpr uint8_t lease_version = 1;
constexpr uint8_t floor_version = 1;

}  // namespace

data::Bytes table_name(const Place& place) {
  Writer out;
  out.u8(place.name.empty() ? table_tag : entry_tag);
  out.u64(place.inode.ino);
  out.u64(place.inode.generation);
  if (!place.name.empty()) out.string(place.name);
  return out.take();
}

data::Bytes lease_name(const LeaseId& lease) {
  Writer out;
  out.u8(lease_tag);
  out.raw(lease);
  return out.take();
}

std::optional<Place> place_named(std::span<const uint8_t> name) {
  try {
    Reader in(name);
    const uint8_t tag = in.u8();
    if (tag != table_tag && tag != entry_tag) return std::nullopt;
    Place place;
    place.inode.ino = in.u64();
    place.inode.generation = in.u64();
    if (tag == entry_tag) {
      place.name = in.string(meta::name_max);
      if (meta::check_name(place.name, meta::Limits{}) != meta::Error::none) return std::nullopt;
    }
    in.finish();
    if (place.inode.generation == 0) return std::nullopt;
    return place;
  } catch (const DecodeError&) {
    return std::nullopt;
  }
}

std::optional<LeaseId> lease_named(std::span<const uint8_t> name) {
  LeaseId lease{};
  if (name.size() != 1 + lease.size() || name[0] != lease_tag) return std::nullopt;
  std::copy(name.begin() + 1, name.end(), lease.begin());
  return lease;
}

data::Bytes encode_lease(uint64_t count) {
  Writer out;
  out.u8(lease_version);
  out.u64(count);
  return out.take();
}

std::optional<uint64_t> decode_lease(std::span<const uint8_t> bytes) {
  try {
    Reader in(bytes);
    if (in.u8() != lease_version) return std::nullopt;
    const uint64_t count = in.u64();
    in.finish();
    return count;
  } catch (const DecodeError&) {
    return std::nullopt;
  }
}

data::Bytes floor_name() { return {floor_tag}; }

data::Bytes encode_floor(const dagda::heads::HeadClock& floor) {
  Writer out;
  out.u8(floor_version);
  dagda::heads::encode_clock(out, floor);
  return out.take();
}

std::optional<dagda::heads::HeadClock> decode_floor(std::span<const uint8_t> bytes) {
  try {
    Reader in(bytes);
    if (in.u8() != floor_version) return std::nullopt;
    dagda::heads::HeadClock floor = dagda::heads::decode_clock(in);
    in.finish();
    // As a table's fence is: only what encode_floor makes is taken.
    if (const data::Bytes again = encode_floor(floor); !std::equal(again.begin(), again.end(), bytes.begin(), bytes.end())) return std::nullopt;
    return floor;
  } catch (const DecodeError&) {
    return std::nullopt;
  }
}

}  // namespace ath::lock
