//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "ath/merged/ranges.h"

#include <algorithm>
#include <iterator>
#include <utility>

namespace ath::merged {

namespace {

// The stamp of bytes nobody wrote: the file's birth (ranges.h).
constexpr Stamp birth{};

// Whether `right` continues `left`: one change laid both, from one piece or as one hole.
bool continues(const Range& left, const Range& right) {
  if (left.end() != right.offset || left.stamp != right.stamp || left.piece != right.piece) return false;
  return !left.piece || left.piece_offset + left.length == right.piece_offset;
}

// The part of `range` over [from, to), which it covers.
Range part(const Range& range, uint64_t from, uint64_t to) {
  Range out = range;
  out.offset = from;
  out.length = to - from;
  if (out.piece) out.piece_offset += from - range.offset;
  return out;
}

bool piece_holds(const data::PieceRef& piece, uint64_t piece_offset, uint64_t length) {
  return length > 0 && piece_offset < piece.size && length <= piece.size - piece_offset;
}

bool in_file(uint64_t offset, uint64_t length) { return offset <= data::max_file_size && length <= data::max_file_size - offset; }

void append(std::vector<Range>& out, Range range) {
  if (!out.empty() && continues(out.back(), range)) {
    out.back().length += range.length;
  } else {
    out.push_back(std::move(range));
  }
}

}  // namespace

std::optional<Ranges> Ranges::of(const Bounds& bounds, const std::vector<Range>& ranges) {
  if (bounds.size_set > data::max_file_size) return std::nullopt;
  std::vector<Range> joined;
  uint64_t reached = 0;
  for (const auto& range : ranges) {
    if (range.length == 0 || range.offset < reached || !in_file(range.offset, range.length)) return std::nullopt;
    if (range.piece ? !piece_holds(*range.piece, range.piece_offset, range.length) : range.piece_offset != 0) return std::nullopt;
    reached = range.end();
    append(joined, range);
  }
  Ranges out;
  out._bounds = bounds;
  for (auto& range : joined) out._ranges.emplace_hint(out._ranges.end(), range.offset, std::move(range));
  return out;
}

uint64_t Ranges::size() const noexcept {
  // The last piece is near the end: only punched ranges can follow it.
  for (auto it = _ranges.rbegin(); it != _ranges.rend(); ++it) {
    if (it->second.piece) return std::max(_bounds.size_set, it->second.end());
  }
  return _bounds.size_set;
}

std::vector<Range> Ranges::ranges() const {
  std::vector<Range> out;
  out.reserve(_ranges.size());
  for (const auto& [offset, range] : _ranges) out.push_back(range);
  return out;
}

bool Ranges::write(uint64_t offset, const data::PieceRef& piece, uint64_t piece_offset, uint64_t length, const Stamp& stamp) {
  if (!piece_holds(piece, piece_offset, length) || !in_file(offset, length)) return false;
  const uint64_t end = offset + length;
  if (end > size()) {
    fill_gap(offset);
    _bounds.size_set = end;
    _bounds.size_stamp = stamp;
  }
  cut(offset, end);
  lay(Range{offset, length, piece, piece_offset, stamp});
  return true;
}

void Ranges::punch(uint64_t offset, uint64_t length, const Stamp& stamp) {
  const uint64_t now = size();
  if (offset >= now || length == 0) return;
  const uint64_t end = length > now - offset ? now : offset + length;
  cut(offset, end);
  // The piece the size rested on may go, and the size stays what it was: this change now sets it. One
  // size stamp never stands for two sizes, or a merge would turn on which head was the primary.
  if (size() < now) {
    _bounds.size_set = now;
    _bounds.size_stamp = stamp;
  }
  lay(Range{offset, end - offset, std::nullopt, 0, stamp});
}

bool Ranges::truncate(uint64_t size, const Stamp& stamp) {
  if (size > data::max_file_size) return false;
  const uint64_t now = this->size();
  if (size == now) return true;
  if (size < now) {
    cut(size, data::max_file_size);
    _bounds.tail_stamp = stamp;
  } else {
    fill_gap(size);
  }
  _bounds.size_set = size;
  _bounds.size_stamp = stamp;
  return true;
}

void Ranges::cut(uint64_t offset, uint64_t end) {
  if (offset >= end) return;
  auto it = _ranges.lower_bound(offset);
  if (it != _ranges.begin() && std::prev(it)->second.end() > offset) --it;
  std::vector<Range> kept;
  while (it != _ranges.end() && it->first < end) {
    const Range& range = it->second;
    if (range.offset < offset) kept.push_back(part(range, range.offset, offset));
    if (range.end() > end) kept.push_back(part(range, end, range.end()));
    it = _ranges.erase(it);
  }
  for (auto& range : kept) _ranges.emplace(range.offset, std::move(range));
}

void Ranges::lay(Range range) {
  auto it = _ranges.emplace(range.offset, std::move(range)).first;
  if (it != _ranges.begin()) {
    const auto before = std::prev(it);
    if (continues(before->second, it->second)) {
      before->second.length += it->second.length;
      _ranges.erase(it);
      it = before;
    }
  }
  const auto after = std::next(it);
  if (after != _ranges.end() && continues(it->second, after->second)) {
    it->second.length += after->second.length;
    _ranges.erase(after);
  }
}

void Ranges::fill_gap(uint64_t to) {
  const uint64_t from = size();
  if (from >= to || _bounds.tail_stamp == Stamp{}) return;
  // A merge may have left punched ranges past the size; what they do not cover is the tail's.
  std::vector<Range> gaps;
  uint64_t at = from;
  for (const auto& [offset, range] : _ranges) {
    if (range.end() <= at) continue;
    if (offset >= to) break;
    if (offset > at) gaps.push_back(Range{at, offset - at, std::nullopt, 0, _bounds.tail_stamp});
    at = range.end();
  }
  if (at < to) gaps.push_back(Range{at, to - at, std::nullopt, 0, _bounds.tail_stamp});
  for (auto& gap : gaps) lay(std::move(gap));
}

RangesMerged merge_ranges(const RangeSide& primary, const RangeSide& secondary, const Stamp& born, const PickStamp& pick) {
  const auto resolved = [&](const Stamp& stamp) -> const Stamp& { return stamp == Stamp{} ? born : stamp; };
  RangesMerged out;
  const auto note = [&](const Picked& picked, const Stamp& mine, const Stamp& theirs) {
    if (!picked.concurrent) return;
    auto& yielded = picked.secondary ? out.primary_yielded : out.secondary_yielded;
    const Stamp& lost = resolved(picked.secondary ? mine : theirs);
    if (!yielded || *yielded < lost) yielded = lost;
  };
  const Picked tail = pick(resolved(primary.bounds.tail_stamp), resolved(secondary.bounds.tail_stamp));
  const Picked size = pick(resolved(primary.bounds.size_stamp), resolved(secondary.bounds.size_stamp));
  const Bounds& sized = size.secondary ? secondary.bounds : primary.bounds;
  out.bounds.size_set = sized.size_set;
  out.bounds.size_stamp = sized.size_stamp;
  out.bounds.tail_stamp = tail.secondary ? secondary.bounds.tail_stamp : primary.bounds.tail_stamp;
  // Two shrinks neither side had seen both changed everything past the larger of their sizes.
  note(tail, primary.bounds.tail_stamp, secondary.bounds.tail_stamp);

  // One side, walked by offset: the range at a point, or what stands where it holds none.
  struct Walk {
    const RangeSide& side;
    size_t next = 0;

    const Range* at(uint64_t offset) {
      while (next < side.ranges.size() && side.ranges[next].end() <= offset) ++next;
      return next < side.ranges.size() && side.ranges[next].offset <= offset ? &side.ranges[next] : nullptr;
    }
    // Where what `at(offset)` answered stops.
    uint64_t until(uint64_t offset) const {
      uint64_t end = data::max_file_size;
      if (next < side.ranges.size()) end = side.ranges[next].offset <= offset ? side.ranges[next].end() : side.ranges[next].offset;
      if (offset < side.size) end = std::min(end, side.size);
      return end;
    }
    const Stamp& stamp(const Range* range, uint64_t offset) const {
      if (range != nullptr) return range->stamp;
      return offset < side.size ? birth : side.bounds.tail_stamp;
    }
  };
  Walk p{primary}, s{secondary};
  uint64_t end = std::max(primary.size, secondary.size);
  if (!primary.ranges.empty()) end = std::max(end, primary.ranges.back().end());
  if (!secondary.ranges.empty()) end = std::max(end, secondary.ranges.back().end());
  for (uint64_t offset = 0; offset < end;) {
    const Range* here = p.at(offset);
    const Range* there = s.at(offset);
    const uint64_t to = std::min({p.until(offset), s.until(offset), end});
    const Stamp& mine = p.stamp(here, offset);
    const Stamp& theirs = s.stamp(there, offset);
    const Picked picked = pick(resolved(mine), resolved(theirs));
    note(picked, mine, theirs);
    const Range* standing = picked.secondary ? there : here;
    if (standing != nullptr) {
      append(out.ranges, part(*standing, offset, to));
    } else if (const Stamp& stamp = picked.secondary ? theirs : mine; stamp != Stamp{}) {
      append(out.ranges, Range{offset, to - offset, std::nullopt, 0, stamp});
    }
    offset = to;
  }

  out.size = out.bounds.size_set;
  for (const auto& range : out.ranges) {
    if (range.piece) out.size = std::max(out.size, range.end());
  }
  // From the size on, a hole under the tail stamp says no more than the bounds do: left out, so one
  // file has one form.
  std::vector<Range> kept;
  for (auto& range : out.ranges) {
    if (!range.piece && range.stamp == out.bounds.tail_stamp && range.end() > out.size) {
      if (range.offset >= out.size) continue;
      range.length = out.size - range.offset;
    }
    kept.push_back(std::move(range));
  }
  out.ranges = std::move(kept);
  return out;
}

}  // namespace ath::merged
