//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// The counts of a store node (decision 100): for each directory with a quota that has a session open,
// what lies under it at this node's head (SubtreeUsage), brought on each time the head moves.
//
// Each directory is counted by one run at a time, on the executor given. What asks for a run during
// one gets one more after it, however much asks. The first run is a walk of all that is there, and
// keeps a thread of that executor until it is done; so they are not the threads the engine works on.
//
// Growth let through is let go again once its change is counted. This node's head has a change before
// the engine answers it, so the first run to read the head after the answer counts it. Until that run
// ends it may be counted twice, which refuses early by a moment and never late.
//
// A run that fails leaves the count as it was, and only the next try, after a wait that doubles, is
// made: what asks meanwhile waits for that.

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "ath/merged/engine.h"
#include "ath/merged/usage.h"
#include "ath/meta/usage.h"
#include "dannan/contract/completion.h"
#include "dannan/contract/thread_safety.h"
#include "dannan/status/log.h"

namespace ath::merged {

class UsageCounts final : public meta::Usage {
 public:
  using Done = dannan::contract::Done<dannan::contract::Outcome<>>;

  struct Timing {
    // Between a run that failed and the next.
    std::chrono::milliseconds first_wait{100};
    std::chrono::milliseconds longest_wait{10'000};
  };

  // `work` runs what blocks on the heads, on as many threads as it has. The tree, the heads and the
  // schedule outlive this.
  UsageCounts(const Tree& tree, Heads& heads, Executor work, const dannan::contract::Schedule& schedule, Timing timing, dannan::status::ScopedLogger log);
  UsageCounts(const UsageCounts&) = delete;
  UsageCounts& operator=(const UsageCounts&) = delete;

  void open(meta::InodeRef root) override;
  void close(meta::InodeRef root) override;
  std::optional<Hold> take(meta::InodeRef root, const meta::Quota& quota, const Used& growth) override;
  void settle(meta::InodeRef root, Hold hold, bool failed) override;
  void used(meta::InodeRef root, Deadline deadline, Executor executor, dannan::contract::Done<dannan::contract::Outcome<Used>> done) override;

  // This node's head of the volume has moved.
  void head_moved();

  // Closes every root and stops the runs under way, each at the next entry it reads. Answers once none
  // is, after which the heads are not read. The owner calls it once, and destroys this only after it has
  // answered.
  void stop(Executor executor, Done done);

 private:
  using Waiter = std::shared_ptr<dannan::contract::Completion<dannan::contract::Outcome<Used>>>;
  struct Held {
    Used growth;
    bool settled = false;
  };
  // One root that is open. All but the first two is State's, under its mutex.
  struct Count {
    explicit Count(SubtreeUsage subtree) : usage(std::move(subtree)) {}
    // The run's alone.
    SubtreeUsage usage;
    // Closed: its run is to stop.
    std::atomic<bool> dropped{false};

    size_t users = 0;
    std::optional<Used> used;
    std::map<Hold, Held> holds;
    // The sum of the holds.
    Used held;
    std::vector<Waiter> waiting;
    bool running = false;
    // Another run was asked for since this one read the head.
    bool again = false;
    // A run failed, and the next is booked.
    bool retrying = false;
    std::chrono::milliseconds wait{0};
  };
  using CountPtr = std::shared_ptr<Count>;
  using Key = std::pair<meta::Ino, meta::Generation>;
  // Shared with what is booked, which may come due after this is gone.
  struct State {
    dannan::contract::Mutex mutex;
    std::map<Key, CountPtr> counts DANNAN_GUARDED_BY(mutex);
    Hold last_hold DANNAN_GUARDED_BY(mutex) = 0;
    // The runs under way, of closed roots too.
    size_t runs DANNAN_GUARDED_BY(mutex) = 0;
    bool stopped DANNAN_GUARDED_BY(mutex) = false;
    std::function<void()> on_stopped DANNAN_GUARDED_BY(mutex);
  };

  static CountPtr find(const State& state, meta::InodeRef root) DANNAN_REQUIRES(state.mutex);
  // Runs `count` now, or after the run or the wait it is in.
  void ask(State& state, const CountPtr& count) DANNAN_REQUIRES(state.mutex);
  void run(const CountPtr& count);
  void retry(State& state, const CountPtr& count) DANNAN_REQUIRES(state.mutex);
  static void let_go(Count& count, Hold hold);
  static void drop(Count& count);

  const Tree& _tree;
  Heads& _heads;
  const Executor _work;
  const dannan::contract::Schedule& _schedule;
  const Timing _timing;
  const dannan::status::ScopedLogger _log;
  const std::shared_ptr<State> _state = std::make_shared<State>();
};

}  // namespace ath::merged
