//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// A file's contents as an extent map (design 4.9): its size, and ranges of the file each pointing
// into an immutable piece at an offset. A range no extent covers, below the size, is a hole and
// reads as zeros. A write never rewrites a piece: it lays a new piece over the range it covers,
// cutting the extents beneath. Neighbouring extents that continue one piece are joined, so the map
// stays as small as its pieces allow. Pieces of any length at any offset are taken, so Macha's carry
// over unrewritten (decision 13).
//
// Plain code: no I/O, no clock. Not thread-safe; its owner (the inode it belongs to) guards it.
// The stored form is versioned from 1 and is a parser of untrusted bytes, bounded and refusing
// what it does not understand (ath/fuzz/extent_map_fuzz.cpp).

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "ath/data/ports.h"
#include "dannan/contract/completion.h"

namespace ath::data {

// The stored form's version.
inline constexpr uint16_t extent_map_version = 1;
// The most extents one map holds, in memory and in its stored form. A write or punch that would
// pass it is refused and changes nothing; the file is compacted first.
inline constexpr size_t max_extents = 4096;
// The largest file size, off_t's largest value (decision 38). Every offset plus length is checked
// against it before it is added, so no sum wraps.
inline constexpr uint64_t max_file_size = (uint64_t{1} << 63) - 1;

struct Extent {
  uint64_t offset = 0;
  uint64_t length = 0;
  PieceRef piece;
  // Where in the piece the extent's first byte is.
  uint64_t piece_offset = 0;

  bool operator==(const Extent&) const = default;
};

// One run of a range being read or listed: from a piece, or a hole (no piece).
struct Segment {
  uint64_t offset = 0;
  uint64_t length = 0;
  std::optional<PieceRef> piece;
  uint64_t piece_offset = 0;

  bool hole() const noexcept { return !piece.has_value(); }
  bool operator==(const Segment&) const = default;
};

// A file's extents over a range, as an engine answers a read: the file's size and every extent
// overlapping the range, whole and in order. Not bounded by max_extents: the range bounds it, each
// extent holding at least a byte.
struct ExtentRange {
  uint64_t size = 0;
  std::vector<Extent> extents;

  // The runs covering [offset, offset + length), cut at the size, in order: a read's plan. Exact
  // for a range within the one the extents were taken over.
  std::vector<Segment> read(uint64_t offset, uint64_t length) const;

  bool operator==(const ExtentRange&) const = default;
};

class ExtentMap {
 public:
  ExtentMap() = default;

  uint64_t size() const noexcept { return _size; }
  size_t extent_count() const noexcept { return _extents.size(); }

  // Lays bytes [piece_offset, piece_offset + length) of `piece` over the file at `offset`, growing
  // the size to cover them. False, and nothing changed, when the range is empty or does not lie in
  // the piece, the end would pass max_file_size, or the map would pass max_extents.
  bool write(uint64_t offset, const PieceRef& piece, uint64_t piece_offset, uint64_t length);

  // Makes [offset, offset + length) a hole, keeping the size (fallocate's punch). False, and nothing
  // changed, when the map would pass max_extents.
  bool punch(uint64_t offset, uint64_t length);

  // Sets the size: shrinking drops what lies past it, growing leaves a hole. False past max_file_size.
  bool truncate(uint64_t size);

  // The runs covering [offset, offset + length), cut at the size, in order: a read's plan.
  std::vector<Segment> read(uint64_t offset, uint64_t length) const;

  // The size and the extents overlapping [offset, offset + length), cut at the size.
  ExtentRange range(uint64_t offset, uint64_t length) const;

  // The whole file as runs, holes included: libath's extents(FileId).
  std::vector<Segment> segments() const { return read(0, _size); }

  // lseek's SEEK_DATA: the first offset at or after `offset` that is in an extent; none past the
  // last. SEEK_HOLE: the first offset at or after `offset` in a hole, the size counting as one; none
  // at or past the size.
  std::optional<uint64_t> next_data(uint64_t offset) const;
  std::optional<uint64_t> next_hole(uint64_t offset) const;

  // Every piece the map points at, each once, ordered by name: what a census reports.
  std::vector<PieceRef> pieces() const;

  std::vector<Extent> extents() const;

  // The stored form: version, size, then each extent in order.
  Bytes encode() const;
  // Parses a stored form: invalid for one that is truncated, carries anything after its end, names a
  // version not 1, passes a bound, or describes a map write() could not have made (extents out of
  // order, overlapping, empty, past the size, outside their piece, or joinable).
  static dannan::contract::Outcome<ExtentMap> decode(std::span<const uint8_t> stored);

  bool operator==(const ExtentMap&) const = default;

 private:
  // The extents overlapping [offset, end) cut out, keeping what lies outside it. Returns how many
  // extents the map would hold after that, without changing it, when `dry` is set.
  size_t cut(uint64_t offset, uint64_t end, bool dry);
  // Joins the extent at `at` with its neighbours where they continue one piece.
  void join_around(uint64_t at);

  uint64_t _size = 0;
  // By offset; never overlapping, never empty, never past _size.
  std::map<uint64_t, Extent> _extents;
};

}  // namespace ath::data
