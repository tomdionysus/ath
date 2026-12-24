//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// One mount's locks (docs/operations.md P.1 to P.6, M.15, M.16; decisions 73, 76): what its processes
// hold of each file, and of each name being made exclusively, taken and given up in the cluster's lock
// registers, and the lease that keeps them.
//
// Taking a lock changes the file's table, then waits until this node's head covers the table's fence;
// a wait that fails gives the lock back. Giving up a write lock publishes this node's head, then
// raises the fence and drops the lock in one change. The caller has committed what the file has
// buffered before it asks (fs::Filesystem): nothing here writes a file.
//
// One holder's requests on one file go one at a time, in the order asked. Giving up a lock is a
// promise: a caller whose deadline passes is told so, and the lock is still given up as soon as a
// majority can be reached, before that holder's next request.
//
// The lease lives while the mount holds a lock or is taking one. It is good for a period from before
// its last renewal was asked for. Past that the mount does not know whether its locks stand, and
// stands() waits: a renewal that is taken makes them good again, and one that finds the lease ended
// makes every holder of that time lost. A lost holder stays lost until it is forgotten.
//
// Another mount's lease is timed here, on this node's clock, from when its count was first read, and
// ended when the count has not moved for a period and the margin.
//
// Thread safety: every member may be called from any thread. All state lives on the strand given; no
// lock is held. Answers are posted to the caller's executor. The owner destroys a Locks only after
// stop() has answered and the strand's executor has stopped running.

#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <utility>
#include <vector>

#include "ath/lock/ports.h"
#include "ath/lock/table.h"
#include "dannan/contract/completion.h"
#include "dannan/contract/time_source.h"
#include "dannan/status/log.h"

namespace ath::lock {

using dannan::contract::Fault;

struct Timing {
  // How long a lease is good for after it is renewed, and how often it is.
  std::chrono::milliseconds period{30000};
  std::chrono::milliseconds renew{10000};
  // What a waiter adds to the period before it ends another mount's lease.
  std::chrono::milliseconds margin{3000};
  // One call to a register or the fence, and the time between two looks at a register or two tries.
  std::chrono::milliseconds call{5000};
  std::chrono::milliseconds look{2000};
};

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
  using Draw = std::function<LeaseId()>;

  // The ports, `time`, `schedule` and `draw` outlive this; `draw` never gives one id twice.
  Locks(Registers& registers, Fence& fence, const dannan::contract::TimeSource& time, dannan::contract::Schedule schedule, Draw draw, Executor strand,
        Timing timing, dannan::status::ScopedLogger log);
  Locks(const Locks&) = delete;
  Locks& operator=(const Locks&) = delete;

  // Takes a lock, or answers conflict when another holder has one in its way (P.4). With no majority
  // it tries until the deadline, then answers conflict too (M.16).
  void try_lock(Want want, Deadline deadline, Executor executor, Answer done);
  // Takes a lock, waiting until the deadline for another holder or for a majority, then answers
  // timed_out, and then the lock is not held (M.15).
  void lock_by(Want want, Deadline deadline, Executor executor, Answer done);
  // Takes a lock, waiting for as long as it takes. Answers cancelled once interrupted, and then the
  // lock is not held.
  Ticket lock(Want want, Executor executor, Answer done);
  // Ends a wait. Nothing for one already answered.
  void interrupt(Ticket ticket);

  // Gives up bytes `first` to `last` of what `holder` has. Success for bytes it does not hold.
  void unlock(Place place, Holder holder, uint64_t first, uint64_t last, Deadline deadline, Executor executor, Answer done);
  // The descriptor or process is gone: gives up everything it holds, and a lost holder is forgotten.
  void forget(Place place, Holder holder, Deadline deadline, Executor executor, Answer done);

  // F_GETLK: a lock in the way of `want`, its pid 0 when another mount holds it; none when it would
  // be granted.
  void test(Want want, Deadline deadline, Executor executor, Done<Outcome<std::optional<Table::Conflict>>> done);

  // After an fsync: when this mount holds a write lock on `file`, publishes this node's head and raises
  // the file's fence to it (M.16).
  void record(meta::InodeRef file, Deadline deadline, Executor executor, Answer done);

  // After a change made under a write lock (M.15): publishes this node's head and raises the fence to
  // it, provided the cluster's table still has all that `holder` was granted at `place`. Success means
  // whoever takes the lock next sees the change. Failed when the lock was lost, and timed_out when no
  // majority answered in time: then another may have the lock and not see it. The holder keeps the
  // lock, and asks nothing else at `place` meanwhile.
  void confirm(Place place, Holder holder, Deadline deadline, Executor executor, Answer done);

  // Whether an operation on a descriptor of `holder` may go on (P.5): success at once when it holds no
  // lock or the lease is good; waits while the lease is in doubt, then timed_out; failed when the
  // holder's locks were lost.
  void stands(meta::InodeRef file, Holder holder, Deadline deadline, Executor executor, Answer done);

  // Gives up every lock, ends the lease and refuses later calls (cancelled). What cannot be given up by
  // the deadline goes when the lease runs out.
  void stop(Deadline deadline, Executor executor, Answer done);

 private:
  using Due = dannan::contract::TimePoint;

  struct Request;
  using RequestPtr = std::shared_ptr<Request>;
  struct Mine {
    // What the holder was granted and has not given up.
    Ranges held;
    uint32_t pid = 0;
    // The first is under way.
    std::deque<RequestPtr> queue;
    // Held locks when the lease was found ended.
    bool lost = false;
  };
  struct File {
    std::map<Holder, Mine> holders;
    // Requests waiting on another holder, out of their queues; tried again when the table changes.
    std::set<RequestPtr> waiting;
  };
  // A call of stands() waiting for the lease.
  struct Standing;
  // Another mount's lease as this node has seen it.
  struct Seen {
    uint64_t count = 0;
    Due since;
    Due looked;
  };
  struct Lease {
    LeaseId id{};
    uint64_t count = 0;
    // Good until then; none until it is first taken.
    std::optional<Due> good_until;
    // A begin or a renewal is being asked for, or is to be asked again shortly.
    bool renewing = false;
  };

  // Runs `task` on the strand, now or after a time, unless this has gone by then.
  void on_strand(std::function<void()> task);
  void later(std::chrono::milliseconds after, std::function<void()> task);
  // `next` as a callback for the request's step under way: nothing once the request has moved on.
  template <typename Value>
  Done<Value> step(const RequestPtr& request, std::function<void(Value)> next);

  static RequestPtr take_of(Want want, bool waits, Executor executor, Answer done);
  void submit(const RequestPtr& request, std::optional<Deadline> deadline);
  void answer(const RequestPtr& request, Fault fault, const char* why);
  // The caller waits no longer: its deadline passed, or it was interrupted.
  void give_up(const RequestPtr& request, Fault fault, const char* why);
  // Takes the next step of the request at the head of its queue.
  void run(const RequestPtr& request);
  void run_take(const RequestPtr& request, Mine& mine);
  void run_give(const RequestPtr& request, Mine& mine);
  void run_record(const RequestPtr& request);
  void publish(const RequestPtr& request);
  void taken(const RequestPtr& request);
  void grant(const RequestPtr& request);
  void conflicted(const RequestPtr& request, const Table& table);
  // Writes back what the holder had, once the caller has gone or before waiting again.
  void give_back(const RequestPtr& request, bool wait_again);
  void again(const RequestPtr& request);
  void park(const RequestPtr& request);
  void unpark(const RequestPtr& request);
  // Takes the request off its queue and starts the next.
  void leave(const RequestPtr& request);
  void tidy(const Place& place);
  void changed(const Place& place);

  bool good() const;
  bool idle() const;
  Owner owner_of(const Holder& holder) const;
  // Runs the request again once the lease is good or lost, asking for one when there is none.
  void await_lease(const RequestPtr& request);
  void renew();
  void renew_later();
  void settled();
  void lost();
  void end_lease(LeaseId lease, std::function<void(bool ended)> done);
  // Whether another mount's lease has ended, ending it when it has not moved for long enough.
  void look_at(const LeaseId& lease, std::function<void(bool ended)> done);
  void test_once(Want want, std::set<LeaseId> ended, Due due, Executor executor, Done<Outcome<std::optional<Table::Conflict>>> done);
  void stood(const std::shared_ptr<Standing>& standing, Fault fault, const char* why);
  void check_stopped();

  Registers& _registers;
  Fence& _fence;
  const dannan::contract::TimeSource& _time;
  const dannan::contract::Schedule _schedule;
  const Draw _draw;
  const Executor _strand;
  const Timing _timing;
  const dannan::status::ScopedLogger _log;

  // All on the strand.
  std::map<Place, File> _files;
  std::map<LeaseId, Seen> _seen;
  std::optional<Lease> _lease;
  std::vector<RequestPtr> _awaiting_lease;
  std::vector<std::shared_ptr<Standing>> _standing;
  std::map<Ticket, RequestPtr> _tickets;
  uint64_t _watch = 0;
  bool _stopped = false;
  bool _ending = false;
  std::function<void(Outcome<>)> _on_stopped;
  // Given out by lock() on any thread.
  std::atomic<Ticket> _next_ticket{1};
  // Held weakly by every task, which does nothing once this has gone.
  std::shared_ptr<int> _alive = std::make_shared<int>(0);
};

}  // namespace ath::lock
