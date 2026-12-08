//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// One file's written bytes not yet committed (design 4.9): ranges of the file, never overlapping and
// never touching, each holding the newest bytes written there. A read lays them over what the file
// holds (read-your-writes); a flush takes them, and puts back beneath newer writes what it could not
// commit.
//
// Plain code: no I/O, no clock. Not thread-safe; its owner (fs::Filesystem, on its strand) guards it.

#include <cstdint>
#include <map>
#include <span>

#include "ath/data/ports.h"

namespace ath::fs {

class WriteBuffer {
 public:
  using Ranges = std::map<uint64_t, data::Bytes>;

  // Lays `bytes` at `offset`, over anything buffered there; joins ranges that meet.
  void add(uint64_t offset, std::span<const uint8_t> bytes);
  // Copies what is buffered in [offset, offset + out.size()) over `out`.
  void overlay(uint64_t offset, std::span<uint8_t> out) const;
  // Drops what lies at or past `size`.
  void truncate(uint64_t size);
  // Drops what lies in [offset, offset + length).
  void drop(uint64_t offset, uint64_t length);
  // What lies in [offset, offset + length), as a buffer of its own.
  WriteBuffer slice(uint64_t offset, uint64_t length) const;
  // Every range, leaving the buffer empty.
  Ranges take();
  // Puts `ranges` back beneath what is buffered now: a newer write wins where they overlap.
  void restore(const Ranges& ranges);

  bool empty() const noexcept { return _ranges.empty(); }
  // Bytes buffered.
  uint64_t bytes() const noexcept { return _bytes; }
  // The end of the last range; 0 when empty.
  uint64_t end() const noexcept;
  const Ranges& ranges() const noexcept { return _ranges; }

 private:
  Ranges _ranges;
  uint64_t _bytes = 0;
};

}  // namespace ath::fs
