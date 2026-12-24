//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "ath/lock/register_form.h"

#include "dannan/net/codec.h"

namespace ath::lock {
namespace {

using dannan::net::DecodeError;
using dannan::net::Reader;
using dannan::net::Writer;

constexpr uint8_t table_tag = 1;
constexpr uint8_t lease_tag = 2;
constexpr uint8_t lease_version = 1;

}  // namespace

data::Bytes table_name(const meta::InodeRef& file) {
  Writer out;
  out.u8(table_tag);
  out.u64(file.ino);
  out.u64(file.generation);
  return out.take();
}

data::Bytes lease_name(const LeaseId& lease) {
  Writer out;
  out.u8(lease_tag);
  out.raw(lease);
  return out.take();
}

std::optional<meta::InodeRef> file_named(std::span<const uint8_t> name) {
  try {
    Reader in(name);
    if (in.u8() != table_tag) return std::nullopt;
    meta::InodeRef file;
    file.ino = in.u64();
    file.generation = in.u64();
    in.finish();
    if (file.generation == 0) return std::nullopt;
    return file;
  } catch (const DecodeError&) {
    return std::nullopt;
  }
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

}  // namespace ath::lock
