//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "ath/adapters/head_fence.h"

#include <algorithm>
#include <boost/asio/post.hpp>
#include <exception>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

#include "dannan/contract/thread_safety.h"

namespace ath::adapters {
namespace {

using dagda::heads::HeadClock;
using dannan::contract::Completion;
using dannan::contract::Fault;
using dannan::contract::Lock;
using lock::Outcome;

bool covers(const HeadClock& clock, const HeadClock& asked) {
  return std::all_of(asked.begin(), asked.end(), [&](const auto& entry) { return dagda::heads::clock_covers(clock, {entry.first, entry.second}); });
}

}  // namespace

struct HeadFence::State : std::enable_shared_from_this<State> {
  using Publishing = std::shared_ptr<Completion<Outcome<HeadClock>>>;
  struct Reaching {
    HeadClock clock;
    std::shared_ptr<Completion<Outcome<>>> completion;
  };

  State(dagda::heads::Space& of, size_t wanted, lock::Executor on) : space(of), majority(wanted), work(std::move(on)) {}

  // Confirms the own head once for every caller waiting by now, and goes on while more have come.
  void confirm() DANNAN_EXCLUDES(mutex) {
    std::vector<Publishing> callers;
    {
      Lock lock(mutex);
      callers.swap(publishing);
    }
    // Nobody is left to tell when every deadline has passed.
    if (std::any_of(callers.begin(), callers.end(), [](const Publishing& caller) { return !caller->answered(); })) {
      const auto answer = confirmed();
      for (const auto& caller : callers) caller->finish(answer);
    }
    Lock lock(mutex);
    confirming = !publishing.empty();
    if (confirming) boost::asio::post(work, [self = shared_from_this()] { self->confirm(); });
  }

  // The own head's clock, once the majority holds that head.
  Outcome<HeadClock> confirmed() const {
    using Answer = Outcome<HeadClock>;
    try {
      // A node that lost its store no longer knows what it had committed.
      if (space.replica().recovery_required()) return Answer::failure(Fault::unavailable, "this node is recovering its head");
      const auto heads = space.usable_heads();
      if (heads.empty()) return Answer::failure(Fault::unavailable, "this node holds no head");
      const auto own = space.own_head(heads);
      auto clock = space.fields(space.view_of({own.generation, own.hash})).clock;
      const size_t held = space.confirm_majority(own);
      if (held < majority)
        return Answer::failure(Fault::unavailable, "the head is held by " + std::to_string(held) + " nodes of the " + std::to_string(majority) + " wanted");
      return Answer::success(std::move(clock));
    } catch (const std::exception& error) {
      return Answer::failure(Fault::unavailable, error.what());
    }
  }

  // Answers every reach the own head now covers, and drops those whose deadline has passed.
  void look() DANNAN_EXCLUDES(mutex) {
    {
      Lock lock(mutex);
      std::erase_if(reaching, [](const Reaching& one) { return one.completion->answered(); });
      if (reaching.empty()) return;
    }
    HeadClock clock;
    try {
      clock = space.fields(space.local()).clock;
    } catch (const std::exception&) {
      return;  // Not readable yet: the head's next move looks again, and the deadline stands.
    }
    std::vector<Reaching> reached;
    {
      Lock lock(mutex);
      const auto split = std::stable_partition(reaching.begin(), reaching.end(), [&](const Reaching& one) { return !covers(clock, one.clock); });
      std::move(split, reaching.end(), std::back_inserter(reached));
      reaching.erase(split, reaching.end());
    }
    for (const auto& one : reached) one.completion->finish(Outcome<>::success());
  }

  dagda::heads::Space& space;
  const size_t majority;
  const lock::Executor work;
  dannan::contract::Mutex mutex;
  std::vector<Publishing> publishing DANNAN_GUARDED_BY(mutex);
  bool confirming DANNAN_GUARDED_BY(mutex) = false;
  std::vector<Reaching> reaching DANNAN_GUARDED_BY(mutex);
};

HeadFence::HeadFence(dagda::heads::Space& space, size_t majority, lock::Executor work, dannan::contract::Schedule schedule)
    : _space(space),
      _work(std::move(work)),
      _schedule(std::move(schedule)),
      _state(std::make_shared<State>(space, majority, _work)),
      _watch(space.watch(_work, [state = _state](const dagda::heads::HeadMoved&) { state->look(); })) {}

HeadFence::~HeadFence() { _space.unwatch(_watch); }

void HeadFence::publish(lock::Deadline deadline, lock::Executor executor, lock::Done<Outcome<HeadClock>> done) {
  auto completion = Completion<Outcome<HeadClock>>::start(
      deadline, std::move(executor), std::move(done),
      [] { return Outcome<HeadClock>::failure(Fault::timed_out, "a majority did not hold this node's head in time"); }, _schedule);
  Lock lock(_state->mutex);
  _state->publishing.push_back(std::move(completion));
  if (std::exchange(_state->confirming, true)) return;
  boost::asio::post(_work, [state = _state] { state->confirm(); });
}

void HeadFence::reach(const HeadClock& clock, lock::Deadline deadline, lock::Executor executor, lock::Done<Outcome<>> done) {
  auto completion = Completion<Outcome<>>::start(
      deadline, std::move(executor), std::move(done),
      [] { return Outcome<>::failure(Fault::timed_out, "this node's head did not come to cover the fence in time"); }, _schedule);
  {
    Lock lock(_state->mutex);
    _state->reaching.push_back({clock, std::move(completion)});
  }
  boost::asio::post(_work, [state = _state] { state->look(); });
}

}  // namespace ath::adapters
