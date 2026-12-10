//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "ath/data/extent_map.h"

#include <algorithm>
#include <limits>

#include "dannan/net/codec.h"

namespace ath::data {
namespace {

using dannan::contract::Fault;
using dannan::contract::Outcome;

uint64_t end_of(const Extent& extent) { return extent.offset + extent.length; }

// The end of [offset, offset + length), held at `limit` rather than wrapping.
uint64_t bounded_end(uint64_t offset, uint64_t length, uint64_t limit) {
  if (offset >= limit) return limit;
  return length > limit - offset ? limit : offset + length;
}

bool well_formed(const PieceRef& piece) {
  return piece.name.size() == piece_name_size && !piece.object.empty() && piece.object.size() <= max_object_id_size && piece.size > 0;
}

// Whether `piece_offset` and `length` lie inside the piece.
bool inside(const PieceRef& piece, uint64_t piece_offset, uint64_t length) {
  return length > 0 && piece_offset < piece.size && length <= piece.size - piece_offset;
}

// Whether `right` continues `left` in the file and in one piece, so the two are one extent.
bool continues(const Extent& left, const Extent& right) {
  return end_of(left) == right.offset && left.piece == right.piece && left.piece_offset + left.length == right.piece_offset;
}

}  // namespace

size_t ExtentMap::cut(uint64_t offset, uint64_t end, bool dry) {
  size_t count = _extents.size();
  if (offset >= end) return count;
  auto it = _extents.upper_bound(offset);
  if (it != _extents.begin() && end_of(std::prev(it)->second) > offset) --it;
  std::vector<Extent> kept;
  while (it != _extents.end() && it->first < end) {
    const Extent extent = it->second;
    --count;
    if (extent.offset < offset) {
      Extent left = extent;
      left.length = offset - extent.offset;
      kept.push_back(left);
      ++count;
    }
    if (end_of(extent) > end) {
      Extent right = extent;
      right.offset = end;
      right.length = end_of(extent) - end;
      right.piece_offset = extent.piece_offset + (end - extent.offset);
      kept.push_back(right);
      ++count;
    }
    if (!dry) {
      it = _extents.erase(it);
    } else {
      ++it;
    }
  }
  if (!dry) {
    for (auto& extent : kept) _extents.emplace(extent.offset, std::move(extent));
  }
  return count;
}

void ExtentMap::join_around(uint64_t at) {
  auto it = _extents.find(at);
  if (it == _extents.end()) return;
  if (it != _extents.begin()) {
    const auto before = std::prev(it);
    if (continues(before->second, it->second)) {
      before->second.length += it->second.length;
      _extents.erase(it);
      it = before;
    }
  }
  const auto after = std::next(it);
  if (after != _extents.end() && continues(it->second, after->second)) {
    it->second.length += after->second.length;
    _extents.erase(after);
  }
}

bool ExtentMap::write(uint64_t offset, const PieceRef& piece, uint64_t piece_offset, uint64_t length) {
  if (!well_formed(piece) || !inside(piece, piece_offset, length)) return false;
  if (offset > max_file_size || length > max_file_size - offset) return false;
  const uint64_t end = offset + length;
  if (cut(offset, end, true) + 1 > max_extents) return false;
  cut(offset, end, false);
  _extents.emplace(offset, Extent{offset, length, piece, piece_offset});
  _size = std::max(_size, end);
  join_around(offset);
  return true;
}

bool ExtentMap::punch(uint64_t offset, uint64_t length) {
  const uint64_t end = bounded_end(offset, length, _size);
  if (offset >= end) return true;
  if (cut(offset, end, true) > max_extents) return false;
  cut(offset, end, false);
  return true;
}

bool ExtentMap::truncate(uint64_t size) {
  if (size > max_file_size) return false;
  // Cutting everything past the new size only ever shortens or removes extents.
  if (size < _size) cut(size, _size, false);
  _size = size;
  return true;
}

ExtentRange ExtentMap::range(uint64_t offset, uint64_t length) const {
  ExtentRange out;
  out.size = _size;
  const uint64_t end = bounded_end(offset, length, _size);
  if (offset >= end) return out;
  auto it = _extents.upper_bound(offset);
  if (it != _extents.begin() && end_of(std::prev(it)->second) > offset) --it;
  for (; it != _extents.end() && it->first < end; ++it) out.extents.push_back(it->second);
  return out;
}

std::vector<Segment> ExtentMap::read(uint64_t offset, uint64_t length) const { return range(offset, length).read(offset, length); }

std::vector<Segment> ExtentRange::read(uint64_t offset, uint64_t length) const {
  std::vector<Segment> out;
  const uint64_t end = bounded_end(offset, length, size);
  if (offset >= end) return out;
  // The first extent ending past `offset`: extents are in order and never overlap.
  auto it = std::upper_bound(extents.begin(), extents.end(), offset, [](uint64_t at, const Extent& extent) { return at < end_of(extent); });
  uint64_t at = offset;
  while (at < end) {
    if (it == extents.end() || it->offset >= end) {
      out.push_back(Segment{at, end - at, std::nullopt, 0});
      break;
    }
    const Extent& extent = *it;
    if (extent.offset > at) {
      out.push_back(Segment{at, extent.offset - at, std::nullopt, 0});
      at = extent.offset;
    }
    const uint64_t stop = std::min(end, end_of(extent));
    out.push_back(Segment{at, stop - at, extent.piece, extent.piece_offset + (at - extent.offset)});
    at = stop;
    ++it;
  }
  return out;
}

std::optional<uint64_t> ExtentMap::next_data(uint64_t offset) const {
  if (offset >= _size) return std::nullopt;
  auto it = _extents.upper_bound(offset);
  if (it != _extents.begin() && end_of(std::prev(it)->second) > offset) return offset;
  if (it == _extents.end()) return std::nullopt;
  return it->first;
}

std::optional<uint64_t> ExtentMap::next_hole(uint64_t offset) const {
  if (offset >= _size) return std::nullopt;
  uint64_t at = offset;
  auto it = _extents.upper_bound(at);
  if (it != _extents.begin()) --it;
  // Extents that meet without joining (two pieces side by side) are walked across.
  for (; it != _extents.end(); ++it) {
    if (it->first > at) break;
    at = std::max(at, end_of(it->second));
  }
  return std::min(at, _size);
}

std::vector<PieceRef> ExtentMap::pieces() const {
  std::vector<PieceRef> out;
  out.reserve(_extents.size());
  for (const auto& [offset, extent] : _extents) out.push_back(extent.piece);
  const auto order = [](const PieceRef& a, const PieceRef& b) {
    const BytesLess less;
    if (less(a.name, b.name) || less(b.name, a.name)) return less(a.name, b.name);
    if (less(a.object, b.object) || less(b.object, a.object)) return less(a.object, b.object);
    return a.size < b.size;
  };
  std::sort(out.begin(), out.end(), order);
  out.erase(std::unique(out.begin(), out.end()), out.end());
  return out;
}

std::vector<Extent> ExtentMap::extents() const {
  std::vector<Extent> out;
  out.reserve(_extents.size());
  for (const auto& [offset, extent] : _extents) out.push_back(extent);
  return out;
}

Bytes ExtentMap::encode() const {
  dannan::net::Writer writer;
  writer.u16(extent_map_version);
  writer.u64(_size);
  writer.u32(static_cast<uint32_t>(_extents.size()));
  for (const auto& [offset, extent] : _extents) {
    writer.u64(extent.offset);
    writer.u64(extent.length);
    writer.u64(extent.piece_offset);
    writer.raw(extent.piece.name);
    writer.bytes(extent.piece.object);
    writer.u64(extent.piece.size);
  }
  return writer.take();
}

Outcome<ExtentMap> ExtentMap::decode(std::span<const uint8_t> stored) {
  const auto refuse = [](const std::string& why) { return Outcome<ExtentMap>::failure(Fault::invalid, "extent map: " + why); };
  ExtentMap map;
  try {
    dannan::net::Reader reader(stored);
    const uint16_t version = reader.u16();
    if (version != extent_map_version) return refuse("version " + std::to_string(version) + " is not known");
    map._size = reader.u64();
    if (map._size > max_file_size) return refuse("size past the largest file");
    const uint32_t count = reader.u32();
    if (count > max_extents) return refuse("more extents than a map holds");
    const Extent* previous = nullptr;
    for (uint32_t i = 0; i < count; ++i) {
      Extent extent;
      extent.offset = reader.u64();
      extent.length = reader.u64();
      extent.piece_offset = reader.u64();
      extent.piece.name = reader.raw(piece_name_size);
      extent.piece.object = reader.bytes(max_object_id_size);
      extent.piece.size = reader.u64();
      if (!well_formed(extent.piece)) return refuse("a malformed piece");
      if (!inside(extent.piece, extent.piece_offset, extent.length)) return refuse("an extent outside its piece");
      if (extent.offset > map._size || extent.length > map._size - extent.offset) return refuse("an extent past the size");
      if (previous != nullptr && end_of(*previous) > extent.offset) return refuse("extents out of order or overlapping");
      if (previous != nullptr && continues(*previous, extent)) return refuse("extents that are one");
      previous = &map._extents.emplace(extent.offset, std::move(extent)).first->second;
    }
    reader.finish();
  } catch (const dannan::net::DecodeError& error) {
    return refuse(error.what());
  }
  return Outcome<ExtentMap>::success(std::move(map));
}

}  // namespace ath::data
