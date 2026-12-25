//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// What a mount's locks reach outside themselves (docs/operations.md M.16; decision 73): the cluster's
// lock and lease registers, the names of those this node keeps, and the fence, this node's head against
// the others'. Each has a real
// adapter over Dannan's agreement or Dagda's heads, and a fake in ath/test/fakes/lock_fakes.h.
//
// Every operation is asynchronous and thread-safe: it takes a deadline and answers `done` once, posted
// to `executor`, never inline and never after the deadline by more than the posting.

#include <compare>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "ath/lock/table.h"
#include "ath/meta/ports.h"
#include "dannan/contract/completion.h"

namespace ath::lock {

using dannan::contract::Deadline;
using dannan::contract::Done;
using dannan::contract::Executor;
using dannan::contract::Outcome;

// What a lock register is for: a file, for the locks programs take on it, or a name in a directory, for
// the exclusive creates of it (M.15). Made from a file's InodeRef.
struct Place {
  // The file, or the directory the name is in, with its generation.
  meta::InodeRef inode;
  // Empty for the file's own locks.
  std::string name;

  Place() = default;
  Place(meta::InodeRef file) : inode(file) {}  // NOLINT(google-explicit-constructor)
  Place(meta::InodeRef directory, std::string entry) : inode(directory), name(std::move(entry)) {}

  bool operator==(const Place&) const = default;
  friend std::strong_ordering operator<=>(const Place& a, const Place& b) {
    return std::tie(a.inode.ino, a.inode.generation, a.name) <=> std::tie(b.inode.ino, b.inode.generation, b.name);
  }
};

// A lease's register: how many times it was begun or renewed. None is a lease that has ended, or that
// never was.
using LeaseCount = std::optional<uint64_t>;

// How a register stands after a change was asked of it.
template <typename Value>
struct Stands {
  // Whether the edit was made. False when it declined, and then `value` is what it declined.
  bool changed = false;
  Value value{};
};

// The registers, kept by a majority of the cluster. A change or a read that no majority answers in time
// is a fault, never a guess: unavailable or timed_out when nothing was written, and `failed` when the
// change may yet have been made. Asking the same change again settles that one.
class Registers {
 public:
  // The new value for the one given, or none to decline. Run once or more, on any thread, each time
  // with the value a majority holds then: it depends on nothing else, and waits on nothing.
  using TableEdit = std::function<std::optional<Table>(const Table&)>;
  // The outer none declines; an inner one ends the lease.
  using LeaseEdit = std::function<std::optional<LeaseCount>(const LeaseCount&)>;

  virtual ~Registers() = default;

  // The lock table of `place`, whose generation is never 0 here. A place whose table was never written
  // has an empty one, and a change to an empty one, Table(), removes the register: whoever makes it has
  // raised the floor by the fence first.
  virtual void change(const Place& place, TableEdit edit, Deadline deadline, Executor executor, Done<Outcome<Stands<Table>>> done) = 0;
  virtual void read(const Place& place, Deadline deadline, Executor executor, Done<Outcome<Table>> done) = 0;

  // The floor: a clock covering the fence of every table that was removed. Empty when none ever was.
  virtual void read_floor(Deadline deadline, Executor executor, Done<Outcome<dagda::heads::HeadClock>> done) = 0;
  // Joins `by` into the floor, which is never lowered, and answers the floor as it then stands.
  virtual void raise_floor(dagda::heads::HeadClock by, Deadline deadline, Executor executor, Done<Outcome<dagda::heads::HeadClock>> done) = 0;

  virtual void change_lease(const LeaseId& lease, LeaseEdit edit, Deadline deadline, Executor executor, Done<Outcome<Stands<LeaseCount>>> done) = 0;
  virtual void read_lease(const LeaseId& lease, Deadline deadline, Executor executor, Done<Outcome<LeaseCount>> done) = 0;

  // `changed` is posted to `executor` when the table of a place is heard to have changed, here or on
  // another node. A hint: one may be lost, so whoever waits on it also reads. The token is what
  // unwatch takes; after unwatch nothing more is posted, though one already posted still runs.
  virtual uint64_t watch(Executor executor, std::function<void(const Place& place)> changed) = 0;
  virtual void unwatch(uint64_t token) = 0;
};

// The names of the lock registers this node's own store keeps, among those of the whole cluster. What the
// store holds may be behind a majority: a name is somewhere to look, and says nothing of what it holds.
class KeptNames {
 public:
  struct Page {
    std::vector<Place> places;
    std::vector<LeaseId> leases;
    // What to ask for the next page with; none after the last.
    std::optional<data::Bytes> next;
  };
  virtual ~KeptNames() = default;

  // At most `most` names of registers that hold something, those after `after`, or the first ones when it
  // is empty. A page may be empty and not the last. A fault when the store could not be read.
  virtual void page(data::Bytes after, size_t most, Deadline deadline, Executor executor, Done<Outcome<Page>> done) = 0;
};

// This node's head, against the cluster's.
class Fence {
 public:
  virtual ~Fence() = default;

  // Answers a clock covering everything committed on this node before the call, once a majority of the
  // nodes hold a head that covers it. A fault when they do not in time.
  virtual void publish(Deadline deadline, Executor executor, Done<Outcome<dagda::heads::HeadClock>> done) = 0;
  // Answers once this node's own head covers `clock`; timed_out when it does not in time.
  virtual void reach(const dagda::heads::HeadClock& clock, Deadline deadline, Executor executor, Done<Outcome<>> done) = 0;
};

}  // namespace ath::lock
