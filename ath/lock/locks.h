//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// One mount's locks as its filesystem asks for them (docs/operations.md P.1 to P.6, M.15, M.16): what
// its processes hold of each file, and of each name being made exclusively. On a store node they are
// RegisterLocks, in the cluster's registers; on a client, the ones a store node runs for its session.
//
// The caller has committed what the file has buffered before it asks (fs::Filesystem): nothing here
// writes a file. One holder's requests on one file go one at a time, in the order asked. Giving up a
// lock is a promise: a caller whose deadline passes is told so, and the lock is still given up as soon
// as a majority can be reached, before that holder's next request.
//
// Thread safety: every member may be called from any thread. Every call waits until its deadline at
// most, but lock(), which waits until it is interrupted. Answers are posted to the caller's executor.

#include <cstdint>
#include <optional>

#include "ath/lock/ports.h"
#include "ath/lock/table.h"
#include "dannan/contract/completion.h"

namespace ath::lock {

// A holder on this mount: a process for a record lock, or an open file description.
struct Holder {
  Kind kind = Kind::record;
  uint64_t id = 0;
  auto operator<=>(const Holder&) const = default;
};

// What a lock is asked for.
struct Want {
  Place place;
  Holder holder;
  uint32_t pid = 0;
  Range range;
};

class Locks {
 public:
  using Ticket = uint64_t;
  using Answer = Done<Outcome<>>;

  virtual ~Locks() = default;

  // Takes a lock, or answers conflict when another holder has one in its way (P.4). With no majority
  // it tries until the deadline, then answers conflict too (M.16).
  virtual void try_lock(Want want, Deadline deadline, Executor executor, Answer done) = 0;
  // Takes a lock, waiting until the deadline for another holder or for a majority, then answers
  // timed_out, and then the lock is not held (M.15).
  virtual void lock_by(Want want, Deadline deadline, Executor executor, Answer done) = 0;
  // Takes a lock, waiting for as long as it takes. Answers cancelled once interrupted, and then the
  // lock is not held.
  virtual Ticket lock(Want want, Executor executor, Answer done) = 0;
  // Ends a wait. Nothing for one already answered.
  virtual void interrupt(Ticket ticket) = 0;

  // Gives up bytes `first` to `last` of what `holder` has. Success for bytes it does not hold.
  virtual void unlock(Place place, Holder holder, uint64_t first, uint64_t last, Deadline deadline, Executor executor, Answer done) = 0;
  // The descriptor or process is gone: gives up everything it holds, and a lost holder is forgotten.
  virtual void forget(Place place, Holder holder, Deadline deadline, Executor executor, Answer done) = 0;

  // F_GETLK: a lock in the way of `want`, its pid 0 when another mount holds it; none when it would
  // be granted.
  virtual void test(Want want, Deadline deadline, Executor executor, Done<Outcome<std::optional<Table::Conflict>>> done) = 0;

  // After an fsync: when this mount holds a write lock on `file`, publishes this node's head and raises
  // the file's fence to it (M.16).
  virtual void record(meta::InodeRef file, Deadline deadline, Executor executor, Answer done) = 0;

  // After a change made under a write lock (M.15): publishes this node's head and raises the fence to
  // it, provided the cluster's table still has all that `holder` was granted at `place`. Success means
  // whoever takes the lock next sees the change. Failed when the lock was lost, and timed_out when no
  // majority answered in time: then another may have the lock and not see it. The holder keeps the
  // lock, and asks nothing else at `place` meanwhile.
  virtual void confirm(Place place, Holder holder, Deadline deadline, Executor executor, Answer done) = 0;

  // Whether an operation on a descriptor of `holder` may go on (P.5): success at once when it holds no
  // lock or the lease is good; waits while the lease is in doubt, then timed_out; failed when the
  // holder's locks were lost.
  virtual void stands(meta::InodeRef file, Holder holder, Deadline deadline, Executor executor, Answer done) = 0;
};

}  // namespace ath::lock
