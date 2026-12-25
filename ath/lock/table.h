//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// One file's locks, as its lock register holds them (docs/operations.md P.1 to P.4, M.16; decision
// 73): every owner's ranges, and the fence, the head clock the next holder's node must have reached.
// Plain values: nothing here waits, and nothing is thread-safe.
//
// A change to the register sets one owner's whole list of ranges, so the same change made twice is
// the same as made once. The list itself is POSIX's (P.3): laying a range over it splits and replaces
// what it overlaps, and ranges of one mode that touch are one.
//
// The stored form is version 1: the fence, then each owner in order with its ranges in order. decode
// is a parser of untrusted bytes: it takes only what encode makes.

#include <array>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <span>
#include <vector>

#include "ath/data/ports.h"
#include "dagda/heads/record.h"

namespace ath::lock {

// The last byte a lock may cover: the largest file offset. A lock to the end of the file, however far
// it grows, ends here.
inline constexpr uint64_t last_byte = static_cast<uint64_t>(std::numeric_limits<int64_t>::max());

// A mount's lease on its locks: drawn at random for each lease, and never used again once it ended.
using LeaseId = std::array<uint8_t, 16>;

// flock's locks and record locks do not exclude each other (M.16).
enum class Kind : uint8_t { record = 1, flock = 2 };
enum class Mode : uint8_t { read = 1, write = 2 };

// Who holds a lock: the kernel's lock owner (a process's, or an open file description's) on one mount.
struct Owner {
  LeaseId lease{};
  Kind kind = Kind::record;
  uint64_t id = 0;
  auto operator<=>(const Owner&) const = default;
};

// Bytes `first` to `last`, both included.
struct Range {
  uint64_t first = 0;
  uint64_t last = last_byte;
  Mode mode = Mode::read;
  bool operator==(const Range&) const = default;
};
// In order, apart, and no two of one mode touching.
using Ranges = std::vector<Range>;

// `ranges` with bytes `first` to `last` held in `mode`, or not held with none (P.3).
Ranges lay(const Ranges& ranges, uint64_t first, uint64_t last, std::optional<Mode> mode);

// Whether `after` gives up any byte `before` holds for writing, by dropping it or by turning it into a
// read lock: what must be published first (M.16).
bool gives_up_write(const Ranges& before, const Ranges& after);

class Table {
 public:
  struct Held {
    // The holder's process, as its own kernel numbers it; F_GETLK's answer on its own mount.
    uint32_t pid = 0;
    Ranges ranges;
    bool operator==(const Held&) const = default;
  };
  struct Conflict {
    Owner owner;
    uint32_t pid = 0;
    Range range;
    bool operator==(const Conflict&) const = default;
  };

  // The lock of another owner that keeps `owner` from holding `wanted`: the one that begins first, and
  // of those the lowest owner's. None when nothing does (P.1, P.3).
  std::optional<Conflict> conflict(const Owner& owner, const Range& wanted) const;
  // The same for a whole list: the conflict of its first range that has one.
  std::optional<Conflict> conflict(const Owner& owner, const Ranges& wanted) const;

  // Sets everything `owner` holds; an empty list removes it.
  void set(const Owner& owner, uint32_t pid, Ranges ranges);
  // Removes every lock held under `lease` (P.5). Whether there was one.
  bool drop(const LeaseId& lease);
  // What `owner` holds; empty for nothing.
  Ranges held(const Owner& owner) const;
  const std::map<Owner, Held>& owners() const noexcept { return _owners; }

  // The fence: joined, never lowered.
  const dagda::heads::HeadClock& fence() const noexcept { return _fence; }
  void raise(const dagda::heads::HeadClock& clock);
  // Whether the fence covers the floor, the fences of every table removed before this one was begun. A
  // table never written does not say so, and whoever relies on its fence reads the floor too.
  bool has_floor() const noexcept { return _has_floor; }
  void set_floor() noexcept { _has_floor = true; }

  data::Bytes encode() const;
  // The table `bytes` hold, or none for anything encode did not make.
  static std::optional<Table> decode(std::span<const uint8_t> bytes);

  bool operator==(const Table&) const = default;

 private:
  std::map<Owner, Held> _owners;
  dagda::heads::HeadClock _fence;
  bool _has_floor = false;
};

}  // namespace ath::lock
