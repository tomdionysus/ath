//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// The real fence (ath/lock/ports.h) on the volume's space: this node's own head, the one its reads are
// of (Space::local), against the clock asked for, and against what the other nodes hold.
//
// publish confirms this node's own head with the others, and answers its clock once a majority, this
// node counted, holds it. The majority is of the cluster's agreed members at the time of the publish,
// as Dagda counts them (Space::confirm_majority), never of the nodes that happen to be up: a node cut
// off alone is no majority (decision 75), a node that joined counts and a retired one does not
// (decision 78). Confirming waits on the network, so one runs at a time, and the calls made meanwhile
// share the next.
//
// reach is looked at when it is asked and again whenever the space's head moves.
//
// Thread-safe. No call waits: what waits runs on `work`, which wants two threads, so that a publish
// waiting on the network holds up no reach.

#include <chrono>
#include <cstdint>
#include <memory>

#include "ath/lock/ports.h"
#include "dagda/heads/space.h"
#include "dannan/contract/completion.h"

namespace ath::adapters {

class HeadFence final : public lock::Fence {
 public:
  // `space` outlives this. The owner stops and joins `work` before it destroys this. `schedule` keeps
  // the deadlines, and is called only within publish and reach.
  HeadFence(dagda::heads::Space& space, lock::Executor work, dannan::contract::Schedule schedule);
  ~HeadFence() override;
  HeadFence(const HeadFence&) = delete;
  HeadFence& operator=(const HeadFence&) = delete;

  void publish(lock::Deadline deadline, lock::Executor executor, lock::Done<lock::Outcome<dagda::heads::HeadClock>> done) override;
  void reach(const dagda::heads::HeadClock& clock, lock::Deadline deadline, lock::Executor executor, lock::Done<lock::Outcome<>> done) override;

 private:
  struct State;

  dagda::heads::Space& _space;
  const lock::Executor _work;
  const dannan::contract::Schedule _schedule;
  // Shared with the work under way.
  const std::shared_ptr<State> _state;
  const uint64_t _watch;
};

}  // namespace ath::adapters
