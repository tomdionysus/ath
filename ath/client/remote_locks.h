//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//
#pragma once

// A mount's locks as a client has them: each asked of the locks that a store node runs for the client's
// session (docs/operations.md M.16, M.37; decisions 91 and 94).
//
// It keeps what each holder was told it has at each place, and sends one holder's requests at one place
// one at a time, each when the one before is over. So it can make true what a caller was told: a lock
// granted after its caller was answered that it was not is given back, and an unlock whose deadline
// passed is asked until it is made, both before that holder's next request there. The proof of a
// place's inode is kept for as long as there is anything of a holder at it.
//
// In another founding of the volume's cluster (decision 109) no holder has anything: what a line held is
// forgotten, what it was still to give up is given up, and its next request asks under a new proof.
//
// Thread-safe: its state is the strand's. Every call waits until its deadline at most, but lock().
// Answers are posted to the executor given. The owner destroys this only after the session has stopped
// and those executors have run what was posted; a task booked with the schedule may outlive it.

#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <utility>

#include "ath/client/remote_volume.h"
#include "ath/lock/locks.h"
#include "dannan/contract/completion.h"
#include "dannan/contract/time_source.h"

namespace ath::client {

class RemoteLocks final : public lock::Locks {
 public:
  using Deadline = dannan::contract::Deadline;
  using Executor = dannan::contract::Executor;
  template <typename T>
  using Done = dannan::contract::Done<T>;
  template <typename T = dannan::contract::Nothing>
  using Outcome = dannan::contract::Outcome<T>;

  // How long an unlock or a give-back is given each time it is asked, and the wait before it is asked
  // again, doubled each time up to the longest.
  static constexpr std::chrono::milliseconds give_within{30'000};
  static constexpr std::chrono::milliseconds first_wait{100};
  static constexpr std::chrono::milliseconds longest_wait{10'000};

  // `volume` and `time` outlive this. `strand` runs one task at a time.
  RemoteLocks(RemoteVolume& volume, const dannan::contract::TimeSource& time, dannan::contract::Schedule schedule, Executor strand);
  RemoteLocks(const RemoteLocks&) = delete;
  RemoteLocks& operator=(const RemoteLocks&) = delete;

  // The session has begun in another founding, and `volume` was told.
  void founded();

  void try_lock(lock::Want want, Deadline deadline, Executor executor, Answer done) override;
  void lock_by(lock::Want want, Deadline deadline, Executor executor, Answer done) override;
  Ticket lock(lock::Want want, Executor executor, Answer done) override;
  void interrupt(Ticket ticket) override;
  void unlock(lock::Place place, lock::Holder holder, uint64_t first, uint64_t last, Deadline deadline, Executor executor, Answer done) override;
  void forget(lock::Place place, lock::Holder holder, Deadline deadline, Executor executor, Answer done) override;
  void test(lock::Want want, Deadline deadline, Executor executor, Done<Outcome<std::optional<lock::Table::Conflict>>> done) override;
  void record(meta::InodeRef file, Deadline deadline, Executor executor, Answer done) override;
  void confirm(lock::Place place, lock::Holder holder, Deadline deadline, Executor executor, Answer done) override;
  void stands(meta::InodeRef file, lock::Holder holder, Deadline deadline, Executor executor, Answer done) override;

 private:
  using TimePoint = dannan::contract::TimePoint;
  using Key = std::pair<lock::Place, lock::Holder>;

  // A lock asked for, or locks given up: a caller's unlock or forget, or a give-back, which has none.
  struct Request {
    Key key;
    // Of a take alone.
    std::optional<TakeLock> take;
    // What is still to be made, in order, of locks given up.
    std::deque<Operation> gives;
    std::optional<TimePoint> due;
    Executor executor;
    // None once the caller was answered.
    Answer done;
    // This one's name for a wait for ever, and the session's for it once it is asked.
    Ticket ticket = 0;
    RemoteVolume::Ticket sent = 0;
    std::chrono::milliseconds wait = first_wait;
  };
  using RequestPtr = std::shared_ptr<Request>;
  // One holder at one place. The first in the queue is under way.
  struct Line {
    std::deque<RequestPtr> queue;
    // What the holder was told it has.
    lock::Ranges held;
    // The volume's founding() when its inode was pinned.
    uint64_t founding = 0;
  };

  void on_strand(std::function<void()> task);
  void later(std::chrono::milliseconds after, std::function<void()> task);
  Deadline left(TimePoint due) const;

  void take(lock::Want want, Waits waits, std::optional<Deadline> deadline, Ticket ticket, Executor executor, Answer done);
  void submit(const RequestPtr& request, std::optional<Deadline> deadline);
  // Whether `line` is of an earlier founding; if so its holder has nothing.
  bool behind(Line& line) const;
  void run(const RequestPtr& request);
  void run_take(const RequestPtr& request);
  void run_give(const RequestPtr& request);
  // The caller's deadline: one not asked yet is taken out, and locks are given up all the same.
  void expire(const RequestPtr& request);
  void answer(const RequestPtr& request, Outcome<> outcome);
  // The first of its line is over: the next is run.
  void leave(const RequestPtr& request);

  // What became of a take, none when no answer to it can come; `answered` when its caller was told that.
  void took(const RequestPtr& request, const std::optional<Response>& response, bool answered);
  // The same of the first of a request's gives.
  void gave(const RequestPtr& request, const std::optional<Response>& response);

  // One of those that wait for no other.
  void ask(Operation operation, Deadline deadline, Executor executor, Answer done);

  RemoteVolume& _volume;
  const dannan::contract::TimeSource& _time;
  const dannan::contract::Schedule _schedule;
  const Executor _strand;
  std::atomic<Ticket> _tickets{0};

  // The strand's.
  std::map<Key, Line> _lines;
  std::map<Ticket, RequestPtr> _waits;

  // Goes with this, so that a task booked for later finds nothing to run on.
  const std::shared_ptr<bool> _alive = std::make_shared<bool>(true);
};

}  // namespace ath::client
