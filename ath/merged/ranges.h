//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// A regular file's contents in the merged engine: data::ExtentMap's ranges, each with the stamp of
// the change that laid it, so a merge can say range by range whose bytes stand (M.7a, decision 68).
// A range a change punched is held too, with no piece: a hole somebody made is a change, and one
// nobody wrote is not. A range not held, below the size, was never written and carries the file's
// birth; everything from the size on carries the tail stamp, the last shrink's. The empty stamp
// stands for the birth in both, so the ranges need not be told it.
//
// The size is the larger of the one the last change to it set and the end of the last piece. The two
// are apart because a merge may keep one side's size and the other's data past it.
//
// Plain code: no I/O, no clock. Not thread-safe; the record it belongs to is one thread's.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <vector>

#include "ath/data/extent_map.h"
#include "ath/merged/stamp.h"

namespace ath::merged {

struct Range {
  uint64_t offset = 0;
  uint64_t length = 0;
  // None for a punched range.
  std::optional<data::PieceRef> piece;
  uint64_t piece_offset = 0;
  Stamp stamp;

  uint64_t end() const noexcept { return offset + length; }
  bool operator==(const Range&) const = default;
};

// What a file's ranges say of the bytes no range covers, and its size as last set.
struct Bounds {
  uint64_t size_set = 0;
  Stamp size_stamp;
  Stamp tail_stamp;

  bool operator==(const Bounds&) const = default;
};

class Ranges {
 public:
  Ranges() = default;
  // Ranges in order that do not overlap, as a merge or a stored form gives them; those that continue
  // one another are joined. False when they are out of order, empty, or outside their piece or the
  // largest file.
  static std::optional<Ranges> of(const Bounds& bounds, const std::vector<Range>& ranges);

  uint64_t size() const noexcept;
  const Bounds& bounds() const noexcept { return _bounds; }
  size_t count() const noexcept { return _ranges.size(); }
  std::vector<Range> ranges() const;

  // Lays the piece's bytes over the range. A write past the size leaves the gap under the tail stamp.
  // False, and nothing changed, when data::ExtentMap::write would refuse it for its range.
  bool write(uint64_t offset, const data::PieceRef& piece, uint64_t piece_offset, uint64_t length, const Stamp& stamp);
  // Makes the range, cut at the size, a hole the stamp made.
  void punch(uint64_t offset, uint64_t length, const Stamp& stamp);
  // Sets the size. A shrink changes everything from the new size on; growing changes the size alone.
  bool truncate(uint64_t size, const Stamp& stamp);

  bool operator==(const Ranges&) const = default;

 private:
  void cut(uint64_t offset, uint64_t end);
  void lay(Range range);
  // Holds [size, to) under the tail stamp before the size passes it; nothing when that is the birth.
  void fill_gap(uint64_t to);

  Bounds _bounds;
  // By offset; never overlapping, never empty.
  std::map<uint64_t, Range> _ranges;
};

// One side of a range merge: its ranges in order, its bounds and its size. A range both sides hold
// alike may be left out of both when it ends within the size each last set (Bounds::size_set): it
// covers the same bytes on both, so nothing else overlaps it, and the merged size is no smaller.
struct RangeSide {
  std::vector<Range> ranges;
  Bounds bounds;
  uint64_t size = 0;
};

// Which of two stamps for one thing stands (Merging::pick): whether the secondary's does, and whether
// neither side had seen the other's change.
struct Picked {
  bool secondary = false;
  bool concurrent = false;
};
using PickStamp = std::function<Picked(const Stamp& primary, const Stamp& secondary)>;

struct RangesMerged {
  // What stands where the sides' given ranges differ.
  std::vector<Range> ranges;
  Bounds bounds;
  uint64_t size = 0;
  // Where both changed one range unseen (M.7a), the latest change of each side that lost one: a
  // content conflict for each side that has one, both when each won a range (decision 69).
  std::optional<Stamp> primary_yielded;
  std::optional<Stamp> secondary_yielded;
};

// Merges two sides of one file born under `born`.
RangesMerged merge_ranges(const RangeSide& primary, const RangeSide& secondary, const Stamp& born, const PickStamp& pick);

}  // namespace ath::merged
