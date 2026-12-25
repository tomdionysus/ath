//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// Removes the lock tables nobody holds a lock in, so that a volume keeps no register for each file ever
// locked (decision 101). A store node runs one, told by the locks of its mount and of its clients which
// places they hold nothing at any more.
//
// A place is looked at once nothing has been given up there for a while, so that a file locked again and
// again keeps its table. The tables found with no owner go by the batch: the floor is raised once by the
// fences of all of them, and then each is removed, only if it still has no owner and the floor covers its
// fence as it is then. Every step is conditional, so any number of nodes may collect one place, and a lock
// taken meanwhile stays.
//
// What a majority did not answer is tried again, after a wait that doubles. The places remembered are
// bounded, and one past the bound is not remembered: its table is left for a Walk (lock/walk.h) to find,
// which hands its places in and waits for the answer. The Collector asks for that walk itself, once for all
// the places left out by the time it has been through those it remembers.
//
// Thread safety: every member may be called from any thread. All state lives on the strand given; no lock
// is held. Answers are posted to the caller's executor. The owner destroys a Collector only after stop()
// has answered and the strand's executor has stopped running.

#include <chrono>
#include <cstddef>
#include <deque>
#include <functional>
#include <memory>
#include <set>
#include <utility>
#include <vector>

#include "ath/lock/ports.h"
#include "dagda/heads/record.h"
#include "dannan/contract/completion.h"
#include "dannan/status/log.h"

namespace ath::lock {

struct Collecting {
  // A place is looked at between one and two of these after the last lock there was given up.
  std::chrono::milliseconds quiet{30000};
  // What the wait doubles up to while no majority answers.
  std::chrono::milliseconds longest{960000};
  // One call to a register.
  std::chrono::milliseconds call{5000};
  // The places remembered. At three quarters of it the oldest are looked at without waiting.
  size_t places = 4096;
  // The tables looked at together, under one raise of the floor.
  size_t batch = 64;
};

class Collector {
 public:
  // `registers` and `schedule` outlive this. `batch` and `places` are not 0. `left_out` begins a walk: it is
  // called on the strand, returns at once, and is not called after a stop.
  Collector(Registers& registers, std::function<void()> left_out, dannan::contract::Schedule schedule, Executor strand, Collecting settings,
            dannan::status::ScopedLogger log);
  Collector(const Collector&) = delete;
  Collector& operator=(const Collector&) = delete;

  // Nothing is held at `place` any more by whoever says so; others may hold locks there.
  void released(Place place);
  // Looks at `places` now, together, and removes their tables as above. Answers once each has been removed
  // or found to stay; a fault when a majority did not answer for one of them, and then they are the
  // caller's to ask for again. Not bounded here: the caller waits for the answer before it asks again.
  void collect(std::vector<Place> places, Executor executor, Done<Outcome<>> done);
  // Answers once no call is under way. The places still remembered keep their tables.
  void stop(Executor executor, Done<Outcome<>> done);

 private:
  // The places looked at together, and the fences of those found with no owner.
  struct Batch {
    std::vector<Place> places;
    std::vector<std::pair<Place, dagda::heads::HeadClock>> unowned;
    // Answers still to come of the step under way.
    size_t open = 0;
    bool unanswered = false;
    // Set for places handed in: what is not settled is told here, and not remembered.
    std::function<void(Outcome<> outcome)> answer;
  };
  using BatchPtr = std::shared_ptr<Batch>;

  void on_strand(std::function<void()> task);
  // `next` as a callback: nothing once this has gone.
  template <typename Value>
  Done<Value> then(std::function<void(Value)> next);

  void remember(const Place& place);
  size_t remembered() const { return _young.size() + _old.size() + _due.size(); }
  void arm();
  // The old places are due, and the young ones are old.
  void turn();
  // Turns without waiting when many places are remembered.
  void hurry();
  void next_batch();
  void look(const BatchPtr& batch);
  void raise(const BatchPtr& batch);
  void remove(const BatchPtr& batch, const dagda::heads::HeadClock& floor);
  // `place` was not settled, for `fault`: it is tried again after the wait.
  void put_back(const BatchPtr& batch, const Place& place, dannan::contract::Fault fault);
  void finish(const BatchPtr& batch);
  void check_stopped();

  Registers& _registers;
  const std::function<void()> _left_out;
  const dannan::contract::Schedule _schedule;
  const Executor _strand;
  const Collecting _settings;
  const dannan::status::ScopedLogger _log;

  // All on the strand.
  std::set<Place> _young;
  std::set<Place> _old;
  std::set<Place> _due;
  // Handed in, and not yet begun.
  std::deque<BatchPtr> _asked;
  std::chrono::milliseconds _wait;
  // A place was past the bound since a walk was last asked for.
  bool _walk_owed = false;
  bool _armed = false;
  bool _busy = false;
  bool _stopped = false;
  std::function<void()> _on_stopped;
  // Held weakly by every task, which does nothing once this has gone.
  std::shared_ptr<int> _alive = std::make_shared<int>(0);
};

}  // namespace ath::lock
