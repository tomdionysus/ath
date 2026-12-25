//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "ath/merged/usage_counts.h"

#include <algorithm>
#include <boost/asio/post.hpp>
#include <exception>
#include <stdexcept>
#include <string>

namespace ath::merged {

using dannan::contract::Fault;
using dannan::contract::Lock;
using dannan::contract::Outcome;

namespace {

// Thrown between the entries of a run whose root has closed.
struct Dropped {};

// Whether `growth` more goes past `quota`.
bool past(uint64_t quota, uint64_t used, uint64_t growth) {
  if (quota == 0 || growth == 0) return false;
  return used >= quota || growth > quota - used;
}

}  // namespace

UsageCounts::UsageCounts(const Tree& tree, Heads& heads, Executor work, const dannan::contract::Schedule& schedule, Timing timing,
                         dannan::status::ScopedLogger log)
    : _tree(tree), _heads(heads), _work(std::move(work)), _schedule(schedule), _timing(timing), _log(std::move(log)) {}

void UsageCounts::open(meta::InodeRef root) {
  State& state = *_state;
  Lock lock(state.mutex);
  if (state.stopped) return;
  CountPtr& count = state.counts[Key{root.ino, root.generation}];
  if (!count) {
    count = std::make_shared<Count>(SubtreeUsage(_tree, root, _log));
    count->wait = _timing.first_wait;
    ask(state, count);
  }
  ++count->users;
}

void UsageCounts::close(meta::InodeRef root) {
  State& state = *_state;
  Lock lock(state.mutex);
  const CountPtr count = find(state, root);
  if (!count || --count->users > 0) return;
  drop(*count);
  state.counts.erase(Key{root.ino, root.generation});
}

std::optional<meta::Usage::Hold> UsageCounts::take(meta::InodeRef root, const meta::Quota& quota, const Used& growth) {
  State& state = *_state;
  Lock lock(state.mutex);
  const CountPtr count = find(state, root);
  if (!count) return std::nullopt;
  if (count->used) {
    if (past(quota.bytes, count->used->bytes + count->held.bytes, growth.bytes)) return std::nullopt;
    if (past(quota.inodes, count->used->inodes + count->held.inodes, growth.inodes)) return std::nullopt;
  }
  const Hold hold = ++state.last_hold;
  count->holds.emplace(hold, Held{growth});
  count->held.bytes += growth.bytes;
  count->held.inodes += growth.inodes;
  return hold;
}

void UsageCounts::settle(meta::InodeRef root, Hold hold, bool failed) {
  State& state = *_state;
  Lock lock(state.mutex);
  const CountPtr count = find(state, root);
  if (!count) return;
  const auto held = count->holds.find(hold);
  if (held == count->holds.end() || held->second.settled) return;
  if (failed) {
    let_go(*count, hold);
    return;
  }
  held->second.settled = true;
  // The change may be counted already, and then the head does not move again for it.
  ask(state, count);
}

void UsageCounts::used(meta::InodeRef root, Deadline deadline, Executor executor, dannan::contract::Done<Outcome<Used>> done) {
  State& state = *_state;
  Lock lock(state.mutex);
  const CountPtr count = find(state, root);
  if (!count) {
    dannan::contract::answer_now(executor, std::move(done), Outcome<Used>::failure(Fault::unavailable, "the usage of this directory is not being counted"));
    return;
  }
  if (count->used) {
    dannan::contract::answer_now(executor, std::move(done), Outcome<Used>::success(*count->used));
    return;
  }
  std::erase_if(count->waiting, [](const Waiter& waiter) { return waiter->answered(); });
  count->waiting.push_back(dannan::contract::Completion<Outcome<Used>>::start(
      deadline, std::move(executor), std::move(done), [] { return Outcome<Used>::failure(Fault::timed_out, "the directory is still being counted"); },
      _schedule));
}

void UsageCounts::head_moved() {
  State& state = *_state;
  Lock lock(state.mutex);
  for (const auto& [key, count] : state.counts) ask(state, count);
}

void UsageCounts::stop(Executor executor, Done done) {
  // Kept past the unlock, as in run().
  const std::shared_ptr<State> kept = _state;
  State& state = *kept;
  Lock lock(state.mutex);
  state.stopped = true;
  for (const auto& [key, count] : state.counts) drop(*count);
  state.counts.clear();
  state.on_stopped = [executor = std::move(executor), done = std::move(done)] { dannan::contract::answer_now(executor, done, Outcome<>::success()); };
  if (state.runs == 0) state.on_stopped();
}

UsageCounts::CountPtr UsageCounts::find(const State& state, meta::InodeRef root) {
  const auto found = state.counts.find(Key{root.ino, root.generation});
  return found == state.counts.end() ? nullptr : found->second;
}

void UsageCounts::ask(State& state, const CountPtr& count) {
  if (count->running) count->again = true;
  if (count->running || count->retrying) return;
  count->running = true;
  ++state.runs;
  boost::asio::post(_work, [this, count] { run(count); });
}

void UsageCounts::run(const CountPtr& count) {
  // Kept past the last unlock: once a stop is answered, this may be gone.
  const std::shared_ptr<State> kept = _state;
  State& state = *kept;
  std::vector<Hold> counted;
  {
    Lock lock(state.mutex);
    count->again = false;
    for (const auto& [hold, held] : count->holds) {
      if (held.settled) counted.push_back(hold);
    }
  }

  std::optional<std::string> fault;
  try {
    const auto pause = [&count] {
      if (count->dropped) throw Dropped{};
    };
    pause();
    _heads.read([&](const dagda::heads::State& head, const dagda::heads::TreeNodeStore& reader) {
      const auto& tree = Codec::head_of(head).root;
      if (!tree) throw std::runtime_error("the volume is not founded here yet");
      count->usage.bring_to(*tree, reader, pause);
    });
  } catch (const Dropped&) {
  } catch (const std::exception& error) {
    fault = error.what();
  }

  Lock lock(state.mutex);
  count->running = false;
  if (!count->dropped) {
    if (fault) {
      if (count->wait == _timing.first_wait) _log.warn("the usage of a directory with a quota cannot be counted, and will be tried again: " + *fault);
      retry(state, count);
    } else {
      count->wait = _timing.first_wait;
      count->used = count->usage.used();
      for (const Hold hold : counted) let_go(*count, hold);
      for (const Waiter& waiter : count->waiting) waiter->finish(Outcome<Used>::success(*count->used));
      count->waiting.clear();
      if (count->again) ask(state, count);
    }
  }
  if (--state.runs == 0 && state.stopped) state.on_stopped();
}

void UsageCounts::retry(State&, const CountPtr& count) {
  count->retrying = true;
  const auto wait = count->wait;
  count->wait = std::min(wait * 2, _timing.longest_wait);
  _schedule(wait, [this, shared = _state, count] {
    State& booked = *shared;
    Lock lock(booked.mutex);
    // Once stopped, this may be gone.
    if (booked.stopped || count->dropped) return;
    count->retrying = false;
    ask(booked, count);
  });
}

void UsageCounts::let_go(Count& count, Hold hold) {
  const auto held = count.holds.find(hold);
  count.held.bytes -= held->second.growth.bytes;
  count.held.inodes -= held->second.growth.inodes;
  count.holds.erase(held);
}

void UsageCounts::drop(Count& count) {
  count.dropped = true;
  for (const Waiter& waiter : count.waiting) waiter->finish(Outcome<Used>::failure(Fault::unavailable, "the directory is no longer being counted"));
  count.waiting.clear();
}

}  // namespace ath::merged
