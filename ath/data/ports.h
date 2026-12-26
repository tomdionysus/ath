//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// The data layer's ports (design 4.9): what names a piece, and what stores one. A piece is an
// immutable run of a file's bytes, kept in Dagda as one object. It is named by the plain SHA-256 of
// its bytes (decision 13, invariant 8), computed through a Hash port, and read by the opaque object
// id the store gave it; Ath never assumes that id's length or form.
//
// Hash has the shape of Dannan's crypto::Hash (Dannan 0.15.0's crypto ports), which replaces it when
// Ath moves to that release; until then its adapter is Dannan's identity::sha256.

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "dannan/contract/completion.h"
#include "dannan/sched/work.h"

namespace ath::data {

using Bytes = std::vector<uint8_t>;

// The size of a piece's name: SHA-256's digest.
inline constexpr size_t piece_name_size = 32;
// The longest object id a store may give, and a stored form may carry.
inline constexpr size_t max_object_id_size = 64;

// Orders byte strings: shorter first, then by the first byte that differs. Written by hand: g++ 14
// misreads std::vector<uint8_t>'s lexicographic compare, inlined into a sort, as reading past it.
struct BytesLess {
  bool operator()(const Bytes& a, const Bytes& b) const noexcept {
    if (a.size() != b.size()) return a.size() < b.size();
    for (size_t i = 0; i < a.size(); ++i) {
      if (a[i] != b[i]) return a[i] < b[i];
    }
    return false;
  }
};

// A piece, as an extent map points at it.
struct PieceRef {
  // The plain SHA-256 of the piece's bytes: piece_name_size bytes.
  Bytes name;
  // The store's id for it, opaque: 1 to max_object_id_size bytes.
  Bytes object;
  // The piece's length in bytes, at least 1.
  uint64_t size = 0;

  bool operator==(const PieceRef&) const = default;
};

// A byte of a file: the file by its number and generation, never a bare number, and the offset in it.
struct FilePlace {
  uint64_t ino = 0;
  uint64_t generation = 0;
  uint64_t offset = 0;

  bool operator==(const FilePlace&) const = default;
};

// A piece as a file has it: `size` bytes laid at `place`, from the object `object`.
struct LaidPiece {
  FilePlace place;
  uint64_t size = 0;
  Bytes object;

  bool operator==(const LaidPiece&) const = default;
};
// The most pieces one spread() asks after.
inline constexpr size_t spread_pieces_max = 1024;

// Names a piece. Thread-safe, waits on nothing, holds no state but its configuration.
class Hash {
 public:
  virtual ~Hash() = default;
  virtual size_t size() const noexcept = 0;
  virtual Bytes digest(std::span<const uint8_t> data) const = 0;
};

// Stores and reads pieces. Every answer is posted to the executor given, never made inline, and
// arrives by the deadline: timed_out when the store did not answer, after which a put may yet land.
class PieceStore {
 public:
  virtual ~PieceStore() = default;

  // Stores `bytes` (at least one) as one object, and answers with its object id once one node has it on
  // disk; its other copies follow, and spread() waits for them. Storing bytes already held answers with
  // the same id. Thread-safe; waits on the store's devices and network, as `work`.
  virtual void put(Bytes bytes, dannan::sched::WorkClass work, dannan::contract::Deadline deadline, dannan::contract::Executor executor,
                   dannan::contract::Done<dannan::contract::Outcome<Bytes>> done) = 0;

  // Bytes [offset, offset + length) of the object `object`, which the file at `place` had there when
  // its extents were read. not_found when the store does not hold it; invalid when the range passes
  // its end. A store that serves a client looks at the file again, since the client may read only what
  // its files have: conflict when the file has those bytes there no longer, and its extents are to be
  // read again. Thread-safe; waits on the store's devices and network, as `work`.
  virtual void get(const FilePlace& place, const Bytes& object, uint64_t offset, uint64_t length, dannan::sched::WorkClass work,
                   dannan::contract::Deadline deadline, dannan::contract::Executor executor, dannan::contract::Done<dannan::contract::Outcome<Bytes>> done) = 0;

  // Waits until each of `pieces`, all of one file and at most spread_pieces_max, is on a majority of its
  // copies. timed_out or unavailable when one falls short, all of them kept as they are; not_found when
  // the store has nothing of one. A store that serves a client looks at the file: conflict when one is no
  // longer where it is said to be, and the file's extents are to be read again. Thread-safe; waits on the
  // store's network, as `work`.
  virtual void spread(std::vector<LaidPiece> pieces, dannan::sched::WorkClass work, dannan::contract::Deadline deadline, dannan::contract::Executor executor,
                      dannan::contract::Done<dannan::contract::Outcome<>> done) = 0;
};

}  // namespace ath::data
