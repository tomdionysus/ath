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
// Appends (M.7b, decision 71) are the file's last ranges, each a piece with a group, one after another
// in the order of group and then stamp, from the larger of the size last set and the end of the last
// other range. An append leaves the size last set alone, so a merge can lay both sides' appends one
// after another. A change at an offset inside them first fixes those up to the last it touches: they
// lose their group and take its stamp, and the size is set to their end. Each keeps beside it the stamp
// it was appended under, so a write sent again can tell who laid the bytes from who fixed them.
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
  // An append's: the stamp of the first piece its flush committed. Empty for any other range.
  Stamp group{};
  // A fixed append's: the stamp it was appended under, `stamp` being that of the change that fixed it.
  // Empty for any other range. A merge goes by `stamp`; this only says whose the bytes are.
  Stamp laid{};

  uint64_t end() const noexcept { return offset + length; }
  bool appended() const noexcept { return group != Stamp{}; }
  bool fixed() const noexcept { return laid != Stamp{}; }
  // The stamp of the change that laid the bytes, or made the hole.
  const Stamp& laid_by() const noexcept { return fixed() ? laid : stamp; }
  bool operator==(const Range&) const = default;
};

// What a file's ranges say of the bytes no range covers, and its size as last set.
struct Bounds {
  uint64_t size_set = 0;
  Stamp size_stamp;
  Stamp tail_stamp;

  bool operator==(const Bounds&) const = default;
};

// What an append is laid under.
struct AppendStamps {
  Stamp group;
  Stamp stamp;
};

// What a write sent again came to (Ranges::write_again). All but `laid` change nothing.
enum class Rewrite {
  // Outside the piece or the largest file, as write refuses it.
  refused,
  // Whether the write was ever there cannot be told.
  unsure,
  // Newer changes stand over all of it.
  left,
  laid,
};
// Whether a writer had seen the change of a stamp when it first sent its write.
using WriterSaw = std::function<bool(const Stamp& stamp)>;

class Ranges {
 public:
  Ranges() = default;
  // Ranges in order that do not overlap, as a merge or a stored form gives them; those that continue
  // one another are joined. None when they are out of order, empty, or outside their piece or the
  // largest file, or when appends are out of order, apart, before the size last set or another range,
  // or without a piece.
  static std::optional<Ranges> of(const Bounds& bounds, const std::vector<Range>& ranges);

  uint64_t size() const noexcept;
  // Whether the appends start where a whole file's do. A part of a file, which `of` takes too, may
  // leave out what comes before them.
  bool whole() const noexcept;
  const Bounds& bounds() const noexcept { return _bounds; }
  size_t count() const noexcept { return _ranges.size(); }
  std::vector<Range> ranges() const;

  // Lays the piece's bytes over the range. A write past the size leaves the gap under the tail stamp.
  // False, and nothing changed, when data::ExtentMap::write would refuse it for its range.
  bool write(uint64_t offset, const data::PieceRef& piece, uint64_t piece_offset, uint64_t length, const Stamp& stamp);
  // The same for a write whose answer was lost, so that it may have been laid before: only over what the
  // writer had seen. Over any part of an append it had not, unsure: an append goes after a write (M.7b)
  // and never covers one, so the write was lost or cut away, and laid here it would take the append's bytes.
  Rewrite write_again(uint64_t offset, const data::PieceRef& piece, uint64_t piece_offset, uint64_t length, const Stamp& stamp, const WriterSaw& saw);
  // Lays the piece's bytes among the appends, by its group and stamp: at the end, unless an append of a
  // later group is held. `group` is `stamp` for a flush's first piece. False, and nothing changed, when
  // the bytes are outside the piece, the file would be too large, or that append is held already.
  bool append(const data::PieceRef& piece, uint64_t piece_offset, uint64_t length, const Stamp& group, const Stamp& stamp);
  // The group and stamp a change stamped `now` appends under: a new group (`group` empty) after the last
  // append held, a later piece after its group's last. `now` alone may not be: the clock it is read from
  // may be behind another node's, or have stepped back.
  AppendStamps append_stamps(const Stamp& group, const Stamp& now) const;
  // Makes the range, cut at the size, a hole the stamp made.
  void punch(uint64_t offset, uint64_t length, const Stamp& stamp);
  // Sets the size. A shrink changes everything from the new size on; growing changes the size alone.
  bool truncate(uint64_t size, const Stamp& stamp);

  bool operator==(const Ranges&) const = default;

 private:
  void cut(uint64_t offset, uint64_t end);
  void lay(Range range);
  // The size without the appends.
  uint64_t rest_size() const noexcept;
  // Fixes the appends that start before `end`.
  void fix(uint64_t end, const Stamp& stamp);
  // Holds [rest_size, to) under the tail stamp before the size passes it; nothing when that is the birth.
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

// A file's first appends, where both sides hold them alike and at one place: they may be left out of
// both too, told by the bytes they cover (decision 72). Empty when none are.
struct AppendRun {
  uint64_t from = 0;
  uint64_t to = 0;

  bool empty() const noexcept { return from == to; }
};

// Which of two stamps for one thing stands (Merging::pick): whether the secondary's does, and whether
// neither side had seen the other's change.
struct Picked {
  bool secondary = false;
  bool concurrent = false;
};
using PickStamp = std::function<Picked(const Stamp& primary, const Stamp& secondary)>;
// Whether a side, the secondary or else the primary, has seen the change of a stamp.
using SawStamp = std::function<bool(bool secondary, const Stamp& stamp)>;

struct RangesMerged {
  // What stands where the sides' given ranges differ.
  std::vector<Range> ranges;
  Bounds bounds;
  uint64_t size = 0;
  // Where the appends start, or would. A run left out from elsewhere has moved, and must be given.
  uint64_t appends_at = 0;
  // Where both changed one range unseen (M.7a), the latest change of each side that lost one: a
  // content conflict for each side that has one, both when each won a range (decision 69).
  std::optional<Stamp> primary_yielded;
  std::optional<Stamp> secondary_yielded;
};

// Merges two sides of one file born under `born`. Appends are merged as a set, laid after the rest: one
// that a single side holds stands unless the other has seen it, and so removed or fixed it. Those given
// are laid after `left_out`.
RangesMerged merge_ranges(const RangeSide& primary, const RangeSide& secondary, const Stamp& born, const PickStamp& pick, const SawStamp& saw,
                          const AppendRun& left_out = {});

}  // namespace ath::merged
