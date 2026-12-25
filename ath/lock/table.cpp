//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "ath/lock/table.h"

#include <algorithm>
#include <utility>

#include "dannan/net/codec.h"

namespace ath::lock {
namespace {

using dannan::net::DecodeError;
using dannan::net::Reader;
using dannan::net::Writer;

constexpr uint8_t form_version = 1;

// Adds `range` after every range in `out`, as one with the last where they touch in one mode.
void append(Ranges& out, const Range& range) {
  if (!out.empty() && out.back().mode == range.mode && out.back().last + 1 == range.first) {
    out.back().last = range.last;
  } else {
    out.push_back(range);
  }
}

bool overlap(const Range& a, const Range& b) { return a.first <= b.last && b.first <= a.last; }

Kind read_kind(Reader& in) {
  const uint8_t value = in.u8();
  if (value != static_cast<uint8_t>(Kind::record) && value != static_cast<uint8_t>(Kind::flock)) throw DecodeError("a lock of an unknown kind");
  return static_cast<Kind>(value);
}

Mode read_mode(Reader& in) {
  const uint8_t value = in.u8();
  if (value != static_cast<uint8_t>(Mode::read) && value != static_cast<uint8_t>(Mode::write)) throw DecodeError("a lock of an unknown mode");
  return static_cast<Mode>(value);
}

}  // namespace

Ranges lay(const Ranges& ranges, uint64_t first, uint64_t last, std::optional<Mode> mode) {
  Ranges out;
  bool laid = !mode;
  const auto lay_now = [&] {
    if (!laid) append(out, {first, last, *mode});
    laid = true;
  };
  for (const Range& range : ranges) {
    if (range.first < first) append(out, {range.first, std::min(range.last, first - 1), range.mode});
    if (range.last >= first) lay_now();
    if (range.last > last) append(out, {std::max(range.first, last + 1), range.last, range.mode});
  }
  lay_now();
  return out;
}

bool gives_up_write(const Ranges& before, const Ranges& after) {
  return std::any_of(before.begin(), before.end(), [&](const Range& held) {
    if (held.mode != Mode::write) return false;
    // Ranges of one mode never touch, so a held range still held whole is inside one range.
    return std::none_of(after.begin(), after.end(),
                        [&](const Range& kept) { return kept.mode == Mode::write && kept.first <= held.first && held.last <= kept.last; });
  });
}

std::optional<Table::Conflict> Table::conflict(const Owner& owner, const Range& wanted) const {
  std::optional<Conflict> found;
  for (const auto& [other, held] : _owners) {
    if (other == owner || other.kind != owner.kind) continue;
    const auto range = std::find_if(held.ranges.begin(), held.ranges.end(),
                                    [&](const Range& each) { return overlap(each, wanted) && (each.mode == Mode::write || wanted.mode == Mode::write); });
    if (range != held.ranges.end() && (!found || range->first < found->range.first)) found = Conflict{other, held.pid, *range};
  }
  return found;
}

std::optional<Table::Conflict> Table::conflict(const Owner& owner, const Ranges& wanted) const {
  for (const Range& range : wanted) {
    if (auto found = conflict(owner, range)) return found;
  }
  return std::nullopt;
}

void Table::set(const Owner& owner, uint32_t pid, Ranges ranges) {
  if (ranges.empty()) {
    _owners.erase(owner);
  } else {
    _owners.insert_or_assign(owner, Held{pid, std::move(ranges)});
  }
}

bool Table::drop(const LeaseId& lease) {
  return std::erase_if(_owners, [&](const auto& entry) { return entry.first.lease == lease; }) > 0;
}

Ranges Table::held(const Owner& owner) const {
  const auto found = _owners.find(owner);
  return found == _owners.end() ? Ranges{} : found->second.ranges;
}

void Table::raise(const dagda::heads::HeadClock& clock) {
  for (const auto& [author, sequence] : clock) {
    uint64_t& reached = _fence[author];
    reached = std::max(reached, sequence);
  }
}

data::Bytes Table::encode() const {
  Writer out;
  out.u8(form_version);
  out.u8(_has_floor ? 1 : 0);
  dagda::heads::encode_clock(out, _fence);
  out.u32(static_cast<uint32_t>(_owners.size()));
  for (const auto& [owner, held] : _owners) {
    out.raw(owner.lease);
    out.u8(static_cast<uint8_t>(owner.kind));
    out.u64(owner.id);
    out.u32(held.pid);
    out.u32(static_cast<uint32_t>(held.ranges.size()));
    for (const Range& range : held.ranges) {
      out.u64(range.first);
      out.u64(range.last);
      out.u8(static_cast<uint8_t>(range.mode));
    }
  }
  return out.take();
}

std::optional<Table> Table::decode(std::span<const uint8_t> bytes) {
  try {
    Reader in(bytes);
    if (in.u8() != form_version) return std::nullopt;
    const uint8_t floor = in.u8();
    if (floor > 1) return std::nullopt;
    Table table;
    table._has_floor = floor == 1;
    table._fence = dagda::heads::decode_clock(in);
    // A count is not trusted with memory: each entry it promises is read before the next is made.
    const uint32_t owners = in.u32();
    for (uint32_t i = 0; i < owners; ++i) {
      Owner owner;
      owner.lease = in.fixed<16>();
      owner.kind = read_kind(in);
      owner.id = in.u64();
      if (!table._owners.empty() && !(table._owners.rbegin()->first < owner)) return std::nullopt;
      Held held;
      held.pid = in.u32();
      const uint32_t ranges = in.u32();
      if (ranges == 0) return std::nullopt;
      for (uint32_t j = 0; j < ranges; ++j) {
        Range range;
        range.first = in.u64();
        range.last = in.u64();
        range.mode = read_mode(in);
        if (range.first > range.last || range.last > last_byte) return std::nullopt;
        if (!held.ranges.empty()) {
          const Range& before = held.ranges.back();
          if (range.first <= before.last || (range.mode == before.mode && range.first == before.last + 1)) return std::nullopt;
        }
        held.ranges.push_back(range);
      }
      table._owners.emplace_hint(table._owners.end(), owner, std::move(held));
    }
    in.finish();
    // The clock's reader is Dagda's and may take its entries in any order; only encode's is taken here.
    if (const data::Bytes again = table.encode(); !std::equal(again.begin(), again.end(), bytes.begin(), bytes.end())) return std::nullopt;
    return table;
  } catch (const DecodeError&) {
    return std::nullopt;
  }
}

}  // namespace ath::lock
