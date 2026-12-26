//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// A mount's locks (ath/lock/locks.h; decisions 73, 76) taken and given up in the cluster's lock
// registers, and the lease that keeps them. A store node runs one for its own mount, and one for each
// client's session.
//
// Taking a lock changes the file's table, then waits until this node's head covers the table's fence;
// a wait that fails gives the lock back. Giving up a write lock publishes this node's head, then
// raises the fence and drops the lock in one change.
//
// The lease lives while the mount holds a lock or is taking one. It is good for a period from before
// its last renewal was asked for. Past that the mount does not know whether its locks stand, and
// stands() waits: a renewal that is taken makes them good again, and one that finds the lease ended
// makes every holder of that time lost. A lost holder stays lost until it is forgotten.
//
// A client's lease is renewed only because the client asked (decision 84), by keep() or by asking for a
// lock, and is good for a period from when it did: a request of its own still waiting here does not
// keep the locks of a client that has gone.
//
// Another mount's lease is timed here, on this node's clock, from when its count was first read, and
// ended when the count has not moved for a period and the margin.
//
// Once the cluster is founded again, founded() lets go of all of it: a place may be another file's there,
// and the clock of the last founding's head might never be covered by the next one's.
//
// Thread safety: every member may be called from any thread. All state lives on the strand given; no
// lock is held. Answers are posted to the caller's executor. The owner destroys a RegisterLocks only
// after stop() has answered and the strand's executor has stopped running.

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

#include "ath/lock/locks.h"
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

// What renews a lease: this node's timer for its own mount, which lives and dies with it, or only the
// asking of a client that may be gone while this node runs.
enum class Renewal : uint8_t { by_timer, when_asked };

class RegisterLocks final : public Locks {
 public:
  using Draw = std::function<LeaseId()>;

  using Released = std::function<void(const Place& place)>;

  // The ports, `time`, `schedule`, `draw` and `released` outlive this; `draw` never gives one id twice.
  // `released` is called on the strand with each place nothing is held or asked for at any more, and
  // waits on nothing.
  RegisterLocks(Registers& registers, Fence& fence, const dannan::contract::TimeSource& time, dannan::contract::Schedule schedule, Draw draw, Released released,
                Executor strand, Timing timing, Renewal renewal, dannan::status::ScopedLogger log);
  RegisterLocks(const RegisterLocks&) = delete;
  RegisterLocks& operator=(const RegisterLocks&) = delete;

  void try_lock(Want want, Deadline deadline, Executor executor, Answer done) override;
  void lock_by(Want want, Deadline deadline, Executor executor, Answer done) override;
  Ticket lock(Want want, Executor executor, Answer done) override;
  void interrupt(Ticket ticket) override;
  void unlock(Place place, Holder holder, uint64_t first, uint64_t last, Deadline deadline, Executor executor, Answer done) override;
  void forget(Place place, Holder holder, Deadline deadline, Executor executor, Answer done) override;
  void test(Want want, Deadline deadline, Executor executor, Done<Outcome<std::optional<Table::Conflict>>> done) override;
  void record(meta::InodeRef file, Deadline deadline, Executor executor, Answer done) override;
  void confirm(Place place, Holder holder, Deadline deadline, Executor executor, Answer done) override;
  void stands(meta::InodeRef file, Holder holder, Deadline deadline, Executor executor, Answer done) override;

  // The client asks for its lease to be kept. Success means every holder's locks stand, for a period
  // from when this was called; at once when there is no lease to keep. Failed when a holder's were lost
  // and it has not been forgotten, and stands() says whose. Timed_out when no majority took the renewal
  // by the deadline, which is tried until the period from the last asking is over.
  void keep(Deadline deadline, Executor executor, Answer done);
  // The lease all that is held here is under. Failed when there is none, and so nothing held. Waits on
  // nothing.
  void lease(Executor executor, Done<Outcome<LeaseId>> done);

  // What `holder` has at `place` once a client has moved its locks here.
  struct Moved {
    LeaseId lease{};
    Ranges ranges;
  };
  // The client was served by another node, whose lease `from` its locks are under: puts what `holder`
  // has at `place` under this one's lease, by one change of the register, and never renews `from`
  // (decision 89). Answers all the holder has here now, once this node's head covers the table's fence;
  // asked again after it was done, the same. Failed when that is nothing: `from` had ended, or ended
  // while the change was made, though nobody has taken the range, or the register has nothing of it.
  // Timed_out leaves it open, and it may be asked again. Asking keeps the lease as a lock's does.
  void take_over(Place place, Holder holder, uint32_t pid, LeaseId from, Deadline deadline, Executor executor, Done<Outcome<Moved>> done);

  // The cluster was founded again: nothing is held any more. What was asked to be taken, recorded, kept or
  // confirmed fails, what was asked to be given up is answered as done, and the lease is ended. Later calls
  // are the new founding's: whoever holds files of the last one is told before this, since stands() knows
  // nothing of its locks any more. Waits on nothing.
  void founded();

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
    // This node's head has come as far as the fence and the floor since the holder began to hold what it
    // has. Means nothing while it holds nothing.
    bool floored = false;
    // Held locks when the lease was found ended.
    bool lost = false;
  };
  struct File {
    std::map<Holder, Mine> holders;
    // Requests waiting on another holder, out of their queues; tried again when the table changes.
    std::set<RequestPtr> waiting;
    // How many notices of a change to the table have come: a request waits only if none has since it asked.
    uint64_t notices = 0;
  };
  // A call of stands() waiting for the lease.
  struct Standing;
  // A call of keep() waiting for a renewal asked for no earlier than it.
  struct Keeping;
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
  // A takeover: looks at the old lease, moves what is under it, and looks again before any of it counts
  // as held; then answers once the fence is reached.
  void run_over(const RequestPtr& request, Mine& mine);
  void move_over(const RequestPtr& request, bool ended);
  void confirm_over(const RequestPtr& request, const Table& table);
  void hold_over(const RequestPtr& request, const Table& table);
  // Waits until this node's head has come as far as the fence of `table`, and as the floor where the
  // table's fence may not have it. `table` is as the holder's own change left it, or a later one: the
  // floor is read only once the holder is in the table, since a lock taken, given up and removed before
  // that raises it.
  void reach(const RequestPtr& request, const Table& table, std::function<void(bool reached)> next);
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
  // Asks for the lease from the last asking, and does nothing once a period has passed since it.
  void renew();
  void renew_later();
  void settled();
  void lost();
  void end_lease(LeaseId lease, std::function<void(bool ended)> done);
  // Whether another mount's lease has ended, ending it when it has not moved for long enough.
  void look_at(const LeaseId& lease, std::function<void(bool ended)> done);
  void test_once(Want want, std::set<LeaseId> ended, Due due, Executor executor, Done<Outcome<std::optional<Table::Conflict>>> done);
  void stood(const std::shared_ptr<Standing>& standing, Fault fault, const char* why);
  void kept(const std::shared_ptr<Keeping>& keeping, Fault fault, const char* why);
  // Answers the calls of keep() made no later than `asked`.
  void kept_from(Due asked);
  bool any_lost() const;
  void check_stopped();

  Registers& _registers;
  Fence& _fence;
  const dannan::contract::TimeSource& _time;
  const dannan::contract::Schedule _schedule;
  const Draw _draw;
  const Released _released;
  const Executor _strand;
  const Timing _timing;
  const Renewal _renewal;
  const dannan::status::ScopedLogger _log;

  // All on the strand.
  std::map<Place, File> _files;
  std::map<LeaseId, Seen> _seen;
  std::optional<Lease> _lease;
  std::vector<RequestPtr> _awaiting_lease;
  std::vector<std::shared_ptr<Standing>> _standing;
  std::vector<std::shared_ptr<Keeping>> _keeping;
  // When the client last asked for its lease to be kept, or for a lock.
  Due _asked{};
  std::map<Ticket, RequestPtr> _tickets;
  uint64_t _watch = 0;
  // Counts the foundings, for the calls that are in no holder's queue.
  uint64_t _founding = 0;
  bool _stopped = false;
  bool _ending = false;
  std::function<void(Outcome<>)> _on_stopped;
  // Given out by lock() on any thread.
  std::atomic<Ticket> _next_ticket{1};
  // Held weakly by every task, which does nothing once this has gone.
  std::shared_ptr<int> _alive = std::make_shared<int>(0);
};

}  // namespace ath::lock
