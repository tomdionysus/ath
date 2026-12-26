//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//
#include "ath/client/remote_locks.h"

#include <algorithm>
#include <boost/asio/post.hpp>
#include <utility>
#include <variant>

namespace ath::client {

using lock::Holder;
using lock::Place;
using lock::Range;
using lock::Ranges;
using lock::Want;

namespace {

// Why a request was not done. No error is given as `failed`, which from stands() means a lost lock.
Fault fault_in(const Response& response) {
  if (response.fault != Fault::none) return response.fault;
  if (response.error == meta::Error::none) return Fault::none;
  return response.error == meta::Error::again ? Fault::unavailable : Fault::refused;
}

dannan::contract::Outcome<> told(Fault fault) {
  using Told = dannan::contract::Outcome<>;
  return fault == Fault::none ? Told::success() : Told::failure(fault, "the store node or the client's session");
}

// What a take's caller is told: one that only tries has a conflict when it runs out of time (M.16).
Fault of_take(const TakeLock& take, Fault fault) {
  const bool in_time = fault != Fault::timed_out && fault != Fault::unavailable;
  return take.waits == Waits::no && !in_time ? Fault::conflict : fault;
}

// What gives back the lock of `take` to a holder that was told it has `held`: bytes not had are given
// up, and bytes had in the other mode are read locks. A holder of nothing is forgotten, since a session
// or a store node that lost its locks would refuse it every lock until it is.
std::deque<Operation> give_back(const TakeLock& take, const Ranges& held) {
  const Want& want = take.want;
  std::deque<Operation> out;
  if (held.empty()) {
    out.emplace_back(ForgetHolder{want.place, want.holder});
    return out;
  }
  uint64_t next = want.range.first;
  for (const Range& had : held) {
    const uint64_t first = std::max(had.first, want.range.first);
    const uint64_t last = std::min(had.last, want.range.last);
    if (first > last) continue;
    if (first > next) out.emplace_back(Unlock{want.place, want.holder, next, first - 1});
    if (had.mode != want.range.mode) out.emplace_back(TakeLock{{want.place, want.holder, want.pid, {first, last, lock::Mode::read}}, Waits::no});
    next = last + 1;
  }
  if (next <= want.range.last) out.emplace_back(Unlock{want.place, want.holder, next, want.range.last});
  return out;
}

// What the holder of `held` has once `give` is made.
Ranges after(const Ranges& held, const Operation& give) {
  if (const auto* some = std::get_if<Unlock>(&give)) return lock::lay(held, some->first, some->last, std::nullopt);
  if (const auto* weaker = std::get_if<TakeLock>(&give)) return lock::lay(held, weaker->want.range.first, weaker->want.range.last, weaker->want.range.mode);
  return {};
}

}  // namespace

RemoteLocks::RemoteLocks(RemoteVolume& volume, const dannan::contract::TimeSource& time, dannan::contract::Schedule schedule, Executor strand)
    : _volume(volume), _time(time), _schedule(std::move(schedule)), _strand(std::move(strand)) {}

void RemoteLocks::on_strand(std::function<void()> task) {
  boost::asio::post(_strand, [alive = std::weak_ptr<bool>(_alive), task = std::move(task)] {
    if (alive.lock()) task();
  });
}

void RemoteLocks::later(std::chrono::milliseconds after, std::function<void()> task) {
  _schedule(after, [this, alive = std::weak_ptr<bool>(_alive), task = std::move(task)] {
    if (alive.lock()) on_strand(task);
  });
}

RemoteLocks::Deadline RemoteLocks::left(TimePoint due) const { return std::max(Deadline::zero(), std::chrono::duration_cast<Deadline>(due - _time.now())); }

void RemoteLocks::founded() {
  on_strand([this] {
    // One with a request under way goes when that is over.
    std::erase_if(_lines, [this](auto& each) { return behind(each.second) && each.second.queue.empty(); });
  });
}

// Those that go in their holder's line.

void RemoteLocks::try_lock(Want want, Deadline deadline, Executor executor, Answer done) {
  take(std::move(want), Waits::no, deadline, 0, std::move(executor), std::move(done));
}

void RemoteLocks::lock_by(Want want, Deadline deadline, Executor executor, Answer done) {
  take(std::move(want), Waits::until_deadline, deadline, 0, std::move(executor), std::move(done));
}

RemoteLocks::Ticket RemoteLocks::lock(Want want, Executor executor, Answer done) {
  const Ticket ticket = ++_tickets;
  take(std::move(want), Waits::for_ever, std::nullopt, ticket, std::move(executor), std::move(done));
  return ticket;
}

void RemoteLocks::take(Want want, Waits waits, std::optional<Deadline> deadline, Ticket ticket, Executor executor, Answer done) {
  auto request = std::make_shared<Request>();
  request->key = {want.place, want.holder};
  request->take = TakeLock{std::move(want), waits};
  request->executor = std::move(executor);
  request->done = std::move(done);
  request->ticket = ticket;
  on_strand([this, request, deadline] { submit(request, deadline); });
}

void RemoteLocks::interrupt(Ticket ticket) {
  on_strand([this, ticket] {
    const auto found = _waits.find(ticket);
    if (found == _waits.end()) return;
    const RequestPtr request = found->second;
    auto& queue = _lines.at(request->key).queue;
    if (queue.front() == request) return _volume.interrupt(request->sent);
    std::erase(queue, request);
    answer(request, told(Fault::cancelled));
  });
}

void RemoteLocks::unlock(Place place, Holder holder, uint64_t first, uint64_t last, Deadline deadline, Executor executor, Answer done) {
  auto request = std::make_shared<Request>();
  request->key = {place, holder};
  request->gives.emplace_back(Unlock{std::move(place), holder, first, last});
  request->executor = std::move(executor);
  request->done = std::move(done);
  on_strand([this, request, deadline] { submit(request, deadline); });
}

void RemoteLocks::forget(Place place, Holder holder, Deadline deadline, Executor executor, Answer done) {
  auto request = std::make_shared<Request>();
  request->key = {place, holder};
  request->gives.emplace_back(ForgetHolder{std::move(place), holder});
  request->executor = std::move(executor);
  request->done = std::move(done);
  on_strand([this, request, deadline] { submit(request, deadline); });
}

void RemoteLocks::submit(const RequestPtr& request, std::optional<Deadline> deadline) {
  const auto [line, made] = _lines.try_emplace(request->key);
  if (made) {
    const auto pinned = _volume.pin(request->key.first.inode);
    if (!pinned) {
      // The client was given no such inode, or let it go: it holds nothing there.
      _lines.erase(line);
      return answer(request, told(request->take ? Fault::refused : Fault::none));
    }
    line->second.founding = *pinned;
  }
  if (request->ticket != 0) _waits.emplace(request->ticket, request);
  if (deadline) {
    request->due = _time.now() + *deadline;
    later(*deadline, [this, request] { expire(request); });
  }
  auto& queue = line->second.queue;
  queue.push_back(request);
  if (queue.size() == 1) run(request);
}

void RemoteLocks::expire(const RequestPtr& request) {
  if (!request->done) return;
  if (request->take) {
    auto& queue = _lines.at(request->key).queue;
    // One that was asked is answered by the session, which knows whether it is in doubt.
    if (queue.front() == request) return;
    std::erase(queue, request);
    return answer(request, told(of_take(*request->take, Fault::timed_out)));
  }
  answer(request, told(Fault::timed_out));
}

void RemoteLocks::answer(const RequestPtr& request, Outcome<> outcome) {
  if (request->ticket != 0) _waits.erase(request->ticket);
  if (!request->done) return;
  dannan::contract::answer_now<Outcome<>>(request->executor, std::exchange(request->done, nullptr), std::move(outcome));
}

bool RemoteLocks::behind(Line& line) const {
  if (line.founding == _volume.founding()) return false;
  line.held.clear();
  return true;
}

void RemoteLocks::run(const RequestPtr& request) {
  Line& line = _lines.at(request->key);
  if (behind(line)) {
    const auto pinned = _volume.pin(request->key.first.inode);
    if (!pinned || !request->take) {
      // As for an inode never given; and there is nothing left to give up.
      if (pinned) line.founding = *pinned;
      answer(request, told(request->take ? Fault::refused : Fault::none));
      return leave(request);
    }
    line.founding = *pinned;
  }
  if (request->take) {
    run_take(request);
  } else {
    run_give(request);
  }
}

void RemoteLocks::leave(const RequestPtr& request) {
  const auto at = _lines.find(request->key);
  Line& line = at->second;
  line.queue.pop_front();
  if (!line.queue.empty()) return run(line.queue.front());
  if (!line.held.empty()) return;
  _volume.unpin(request->key.first.inode, line.founding);
  _lines.erase(at);
}

void RemoteLocks::run_take(const RequestPtr& request) {
  std::optional<Deadline> rest;
  if (request->due) rest = left(*request->due);
  request->sent = _volume.ask(
      *request->take, rest, _strand,
      [this, request](const RemoteVolume::Answer& got) {
        answer(request, told(of_take(*request->take, fault_in(got.response))));
        if (!got.in_doubt) took(request, got.response, true);
      },
      [this, request](const std::optional<Response>& late) { took(request, late, false); });
}

void RemoteLocks::took(const RequestPtr& request, const std::optional<Response>& response, bool answered) {
  Line& line = _lines.at(request->key);
  if (behind(line)) return leave(request);
  const Range& range = request->take->want.range;
  const bool granted = !response || succeeded(*response);
  const bool lost = response && response->fault == Fault::failed && line.held.empty();
  if (granted && answered) {
    line.held = lock::lay(line.held, range.first, range.last, range.mode);
  } else if (granted || lost) {
    auto back = std::make_shared<Request>();
    back->key = request->key;
    back->gives = give_back(*request->take, line.held);
    if (!back->gives.empty()) line.queue.insert(line.queue.begin() + 1, std::move(back));
  }
  leave(request);
}

void RemoteLocks::run_give(const RequestPtr& request) {
  _volume.ask(
      request->gives.front(), give_within, _strand,
      [this, request](const RemoteVolume::Answer& got) {
        if (!got.in_doubt) gave(request, got.response);
      },
      [this, request](const std::optional<Response>& late) { gave(request, late); });
}

void RemoteLocks::gave(const RequestPtr& request, const std::optional<Response>& response) {
  Line& line = _lines.at(request->key);
  if (behind(line)) {
    answer(request, told(Fault::none));
    return leave(request);
  }
  Ranges& held = line.held;
  // A read lock taken over bytes the holder has cannot conflict: that is how it runs out of time.
  const Fault fault = response ? fault_in(*response) : Fault::timed_out;
  if (fault == Fault::timed_out || fault == Fault::unavailable || fault == Fault::conflict) {
    const auto wait = request->wait;
    request->wait = std::min(wait * 2, longest_wait);
    return later(wait, [this, request] {
      if (!behind(_lines.at(request->key))) return run_give(request);
      answer(request, told(Fault::none));
      leave(request);
    });
  }
  if (fault == Fault::none) {
    held = after(held, request->gives.front());
    request->gives.pop_front();
    request->wait = first_wait;
    if (!request->gives.empty()) return run_give(request);
  }
  // Refused for good: what was to be given up goes with the lease, and the holder no longer counts on it.
  for (const Operation& give : request->gives) held = after(held, give);
  answer(request, told(fault));
  leave(request);
}

// Those that wait for no other.

void RemoteLocks::ask(Operation operation, Deadline deadline, Executor executor, Answer done) {
  _volume.ask(std::move(operation), deadline, std::move(executor),
              [done = std::move(done)](const RemoteVolume::Answer& got) { done(told(fault_in(got.response))); });
}

void RemoteLocks::test(Want want, Deadline deadline, Executor executor, Done<Outcome<std::optional<lock::Table::Conflict>>> done) {
  using Found = std::optional<lock::Table::Conflict>;
  _volume.ask(TestLock{std::move(want)}, deadline, std::move(executor), [done = std::move(done)](const RemoteVolume::Answer& got) {
    if (const Fault fault = fault_in(got.response); fault != Fault::none) return done(Outcome<Found>::from(told(fault)));
    const auto* tested = std::get_if<Tested>(&got.response.result);
    if (tested == nullptr) return done(Outcome<Found>::failure(Fault::invalid, "an answer of another kind"));
    Found found;
    if (tested->blocking) found = lock::Table::Conflict{{}, tested->blocking->pid, tested->blocking->range};
    done(Outcome<Found>::success(found));
  });
}

void RemoteLocks::record(meta::InodeRef file, Deadline deadline, Executor executor, Answer done) {
  ask(RecordFlush{file}, deadline, std::move(executor), std::move(done));
}

void RemoteLocks::confirm(Place place, Holder holder, Deadline deadline, Executor executor, Answer done) {
  ask(ConfirmChange{std::move(place), holder}, deadline, std::move(executor), std::move(done));
}

void RemoteLocks::stands(meta::InodeRef file, Holder holder, Deadline deadline, Executor executor, Answer done) {
  ask(LockStands{file, holder}, deadline, std::move(executor), std::move(done));
}

}  // namespace ath::client
