//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "ath/merged/ranges.h"

#include <algorithm>
#include <iterator>
#include <limits>
#include <utility>

namespace ath::merged {

namespace {

// The stamp of bytes nobody wrote: the file's birth (ranges.h).
constexpr Stamp birth{};

// Whether `right` continues `left`: one change laid both, from one piece or as one hole.
bool continues(const Range& left, const Range& right) {
  if (left.end() != right.offset || left.stamp != right.stamp || left.group != right.group || left.laid != right.laid) return false;
  if (left.piece != right.piece) return false;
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

// The order appends stand in.
bool sorts_before(const Range& left, const Range& right) { return left.group != right.group ? left.group < right.group : left.stamp < right.stamp; }

}  // namespace

std::optional<Ranges> Ranges::of(const Bounds& bounds, const std::vector<Range>& ranges) {
  if (bounds.size_set > data::max_file_size) return std::nullopt;
  std::vector<Range> joined;
  uint64_t reached = 0;
  for (const auto& range : ranges) {
    if (range.length == 0 || range.offset < reached || !in_file(range.offset, range.length)) return std::nullopt;
    if (range.piece ? !piece_holds(*range.piece, range.piece_offset, range.length) : range.piece_offset != 0) return std::nullopt;
    if (range.fixed() && (!range.piece || range.appended())) return std::nullopt;
    const bool follows_append = !joined.empty() && joined.back().appended();
    if (range.appended()) {
      if (!range.piece || range.offset < bounds.size_set) return std::nullopt;
      if (follows_append && (range.offset != reached || !sorts_before(joined.back(), range))) return std::nullopt;
    } else if (follows_append) {
      return std::nullopt;
    }
    reached = range.end();
    merged::append(joined, range);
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

bool Ranges::whole() const noexcept {
  auto first = _ranges.end();
  while (first != _ranges.begin() && std::prev(first)->second.appended()) --first;
  if (first == _ranges.end()) return true;
  const uint64_t before = first == _ranges.begin() ? 0 : std::prev(first)->second.end();
  return first->first == std::max(_bounds.size_set, before);
}

uint64_t Ranges::rest_size() const noexcept {
  for (auto it = _ranges.rbegin(); it != _ranges.rend(); ++it) {
    if (it->second.piece && !it->second.appended()) return std::max(_bounds.size_set, it->second.end());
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
  fix(end, stamp);
  if (end > rest_size()) {
    fill_gap(offset);
    _bounds.size_set = end;
    _bounds.size_stamp = stamp;
  }
  cut(offset, end);
  lay(Range{offset, length, piece, piece_offset, stamp});
  return true;
}

Rewrite Ranges::write_again(uint64_t offset, const data::PieceRef& piece, uint64_t piece_offset, uint64_t length, const Stamp& stamp, const WriterSaw& saw) {
  if (!piece_holds(piece, piece_offset, length) || !in_file(offset, length)) return Rewrite::refused;
  const uint64_t end = offset + length;
  // Bytes no range holds are the file's birth's below this, and the last shrink's from it on.
  const uint64_t rest = rest_size();
  const bool tail_seen = _bounds.tail_stamp == Stamp{} || saw(_bounds.tail_stamp);
  struct Part {
    uint64_t from;
    uint64_t to;
  };
  std::vector<Part> parts;
  const auto take = [&](uint64_t from, uint64_t to) {
    if (from >= to) return;
    if (!parts.empty() && parts.back().to == from) {
      parts.back().to = to;
    } else {
      parts.push_back({from, to});
    }
  };
  const auto take_bare = [&](uint64_t from, uint64_t to) { take(from, tail_seen ? to : std::min(to, rest)); };
  uint64_t at = offset;
  auto it = _ranges.lower_bound(offset);
  if (it != _ranges.begin() && std::prev(it)->second.end() > offset) --it;
  for (; it != _ranges.end() && it->first < end; ++it) {
    const Range& range = it->second;
    take_bare(at, range.offset);
    const uint64_t from = std::max(at, range.offset);
    at = std::min(end, range.end());
    if (range.laid_by() == Stamp{} || saw(range.laid_by())) {
      take(from, at);
    } else if (range.appended() || range.fixed()) {
      return Rewrite::unsure;
    }
  }
  take_bare(at, end);
  if (parts.empty()) return Rewrite::left;
  for (const Part& part : parts) write(part.from, piece, piece_offset + (part.from - offset), part.to - part.from, stamp);
  return Rewrite::laid;
}

bool Ranges::append(const data::PieceRef& piece, uint64_t piece_offset, uint64_t length, const Stamp& group, const Stamp& stamp) {
  if (group == Stamp{} || !piece_holds(piece, piece_offset, length)) return false;
  Range range{0, length, piece, piece_offset, stamp, group};
  // Those that sort after it move along; there are none but when a merge came between a group's pieces.
  auto at = _ranges.end();
  while (at != _ranges.begin() && std::prev(at)->second.appended() && sorts_before(range, std::prev(at)->second)) --at;
  if (at != _ranges.begin() && std::prev(at)->second.appended() && !sorts_before(std::prev(at)->second, range)) return false;
  const uint64_t last = _ranges.empty() ? 0 : _ranges.rbegin()->second.end();
  if (!in_file(std::max(_bounds.size_set, last), length)) return false;
  range.offset = at != _ranges.end() ? at->first : std::max(_bounds.size_set, last);
  std::vector<Range> after;
  for (auto it = at; it != _ranges.end(); ++it) after.push_back(it->second);
  _ranges.erase(at, _ranges.end());
  _ranges.emplace(range.offset, std::move(range));
  for (auto& moved : after) {
    moved.offset += length;
    _ranges.emplace(moved.offset, std::move(moved));
  }
  return true;
}

AppendStamps Ranges::append_stamps(const Stamp& group, const Stamp& now) const {
  const auto after = [&](const Stamp& held) {
    Stamp raised = now;
    if (raised <= held && held.time != std::numeric_limits<int64_t>::max()) raised.time = held.time + 1;
    return raised;
  };
  if (group == Stamp{}) {
    const bool held = !_ranges.empty() && _ranges.rbegin()->second.appended();
    const Stamp first = held ? after(_ranges.rbegin()->second.group) : now;
    return AppendStamps{first, first};
  }
  for (auto it = _ranges.rbegin(); it != _ranges.rend() && it->second.appended(); ++it) {
    if (it->second.group == group) return AppendStamps{group, after(it->second.stamp)};
  }
  return AppendStamps{group, now};
}

void Ranges::punch(uint64_t offset, uint64_t length, const Stamp& stamp) {
  const uint64_t now = size();
  if (offset >= now || length == 0) return;
  const uint64_t end = length > now - offset ? now : offset + length;
  fix(end, stamp);
  const uint64_t rest = rest_size();
  cut(offset, end);
  // The piece the size rested on may go, and the size stays what it was: this change now sets it. One
  // size stamp never stands for two sizes, or a merge would turn on which head was the primary.
  if (rest_size() < rest) {
    _bounds.size_set = rest;
    _bounds.size_stamp = stamp;
  }
  lay(Range{offset, end - offset, std::nullopt, 0, stamp});
}

bool Ranges::truncate(uint64_t size, const Stamp& stamp) {
  if (size > data::max_file_size) return false;
  const uint64_t now = this->size();
  if (size == now) return true;
  fix(data::max_file_size, stamp);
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

void Ranges::fix(uint64_t end, const Stamp& stamp) {
  auto first = _ranges.end();
  while (first != _ranges.begin() && std::prev(first)->second.appended()) --first;
  if (first == _ranges.end() || first->first >= end) return;
  // Below the size from now on, so what the tail stamp said of the gap before them is held.
  fill_gap(first->first);
  std::vector<Range> fixed;
  while (first != _ranges.end() && first->first < end) {
    fixed.push_back(std::move(first->second));
    first = _ranges.erase(first);
  }
  _bounds.size_set = fixed.back().end();
  _bounds.size_stamp = stamp;
  for (auto& range : fixed) {
    range.group = Stamp{};
    range.laid = range.stamp;
    range.stamp = stamp;
    lay(std::move(range));
  }
}

void Ranges::fill_gap(uint64_t to) {
  const uint64_t from = rest_size();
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

RangesMerged merge_ranges(const RangeSide& primary_side, const RangeSide& secondary_side, const Stamp& born, const PickStamp& pick, const SawStamp& saw,
                          const AppendRun& left_out) {
  std::vector<Range> primary_appends, secondary_appends;
  // A side without its appends. A range left out of it ends within the size set, so the size is right.
  const auto rest_of = [](const RangeSide& side, std::vector<Range>& appends) {
    RangeSide rest{{}, side.bounds, side.bounds.size_set};
    for (const auto& range : side.ranges) {
      (range.appended() ? appends : rest.ranges).push_back(range);
      if (range.piece && !range.appended()) rest.size = std::max(rest.size, range.end());
    }
    return rest;
  };
  const RangeSide primary = rest_of(primary_side, primary_appends);
  const RangeSide secondary = rest_of(secondary_side, secondary_appends);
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

  std::vector<Range> appends;
  const auto stands = [&](const Range& range, bool other_is_secondary) {
    if (!saw(other_is_secondary, range.stamp)) appends.push_back(range);
  };
  auto mine = primary_appends.begin(), theirs = secondary_appends.begin();
  while (mine != primary_appends.end() || theirs != secondary_appends.end()) {
    if (theirs == secondary_appends.end() || (mine != primary_appends.end() && sorts_before(*mine, *theirs))) {
      stands(*mine++, true);
    } else if (mine == primary_appends.end() || sorts_before(*theirs, *mine)) {
      stands(*theirs++, false);
    } else {
      appends.push_back(*mine++);
      ++theirs;
    }
  }
  uint64_t at = out.size;
  if (!out.ranges.empty()) at = std::max(at, out.ranges.back().end());
  out.appends_at = at;
  at += left_out.to - left_out.from;
  for (auto& range : appends) {
    range.offset = at;
    at = range.end();
    out.ranges.push_back(std::move(range));
  }
  if (!appends.empty() || !left_out.empty()) out.size = at;
  return out;
}

}  // namespace ath::merged
