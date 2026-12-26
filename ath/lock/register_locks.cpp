//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "ath/lock/register_locks.h"

#include <algorithm>
#include <boost/asio/post.hpp>

namespace ath::lock {
namespace {

using dagda::heads::HeadClock;
using dannan::contract::answer_now;

// Whether every byte from `first` to `last` is in `ranges`, in either mode.
bool holds_all(const Ranges& ranges, uint64_t first, uint64_t last) {
  for (const Range& range : ranges) {
    if (range.last < first) continue;
    if (range.first > first) return false;
    if (range.last >= last) return true;
    first = range.last + 1;
  }
  return false;
}

// What a holder of `before` that took `range` and gives it back has: before's ranges, each byte in the
// weaker of its two modes, so that nothing is held more strongly than the register now has it.
Ranges weaker(const Ranges& before, const Range& range) {
  Ranges out = before;
  if (range.mode == Mode::write) return out;
  for (const Range& had : before) {
    const uint64_t first = std::max(had.first, range.first);
    const uint64_t last = std::min(had.last, range.last);
    if (first <= last) out = lay(out, first, last, Mode::read);
  }
  return out;
}

bool holds_write(const Ranges& ranges) {
  return std::any_of(ranges.begin(), ranges.end(), [](const Range& range) { return range.mode == Mode::write; });
}

// Raises the fence by the head of a holder giving up a write lock, which has the floor if that holder's
// head had come as far. A give asked again, whose first asking was made after all, may find the table
// removed or begun anew since: then the owner is not in it, and the clock may be behind the floor.
void raise_by(Table& table, const Owner& owner, const HeadClock& clock, bool floored) {
  if (floored && !table.held(owner).empty()) table.set_floor();
  table.raise(clock);
}

}  // namespace

struct RegisterLocks::Request {
  enum class Act : uint8_t { take, over, give, forget, record };
  // The caller asks to hold something, rather than to give it up.
  bool takes() const { return act == Act::take || act == Act::over; }

  Act act = Act::take;
  Place place;
  Holder holder;
  uint32_t pid = 0;
  Range range;
  // Waits past a conflict.
  bool waits = false;
  Ticket ticket = 0;
  std::optional<Due> due;
  Executor executor;
  // Empty once answered.
  Answer done;

  // Rises with each step, so a late callback of an earlier one is known.
  uint64_t step = 0;
  // A change of the register is with the agreement: only its answer moves the request on.
  bool changing = false;
  // The register has, or may have, this request's ranges, which the holder was not granted.
  bool written = false;
  // The caller has gone; what was written goes back.
  bool over = false;
  // The lease the change was made under.
  LeaseId under{};
  // The file's notices when the change was asked for.
  uint64_t notices = 0;
  // What a write lock given up raises the fence to.
  std::optional<HeadClock> raise;
  // The founding a record or a confirm was asked in.
  uint64_t founding = 0;
  // Leases seen ended, whose locks go with the next change.
  std::set<LeaseId> ended;
  // What the table must still hold for the fence to be raised, for a confirm.
  std::optional<std::pair<Owner, Ranges>> confirms;
  // The other node's lease a takeover moves the holder's locks from, and what it answers.
  LeaseId from{};
  std::shared_ptr<Moved> moved;
};

struct RegisterLocks::Standing {
  Place place;
  Holder holder;
  Executor executor;
  Answer done;
};

struct RegisterLocks::Keeping {
  Due asked;
  Executor executor;
  // Empty once answered.
  Answer done;
};

RegisterLocks::RegisterLocks(Registers& registers, Fence& fence, const dannan::contract::TimeSource& time, dannan::contract::Schedule schedule, Draw draw,
                             Released released, Executor strand, Timing timing, Renewal renewal, dannan::status::ScopedLogger log)
    : _registers(registers),
      _fence(fence),
      _time(time),
      _schedule(std::move(schedule)),
      _draw(std::move(draw)),
      _released(std::move(released)),
      _strand(std::move(strand)),
      _timing(timing),
      _renewal(renewal),
      _log(std::move(log)) {
  _watch = _registers.watch(_strand, [this, alive = std::weak_ptr<int>(_alive)](const Place& place) {
    if (alive.lock()) changed(place);
  });
}

void RegisterLocks::on_strand(std::function<void()> task) {
  boost::asio::post(_strand, [alive = std::weak_ptr<int>(_alive), task = std::move(task)] {
    if (alive.lock()) task();
  });
}

void RegisterLocks::later(std::chrono::milliseconds after, std::function<void()> task) {
  _schedule(after, [strand = _strand, alive = std::weak_ptr<int>(_alive), task = std::move(task)] {
    boost::asio::post(strand, [alive, task] {
      if (alive.lock()) task();
    });
  });
}

template <typename Value>
Done<Value> RegisterLocks::step(const RequestPtr& request, std::function<void(Value)> next) {
  const uint64_t at = ++request->step;
  return [alive = std::weak_ptr<int>(_alive), request, at, next = std::move(next)](Value value) {
    if (alive.lock() && request->step == at) next(std::move(value));
  };
}

// The calls.

RegisterLocks::RequestPtr RegisterLocks::take_of(Want want, bool waits, Executor executor, Answer done) {
  auto request = std::make_shared<Request>();
  request->place = std::move(want.place);
  request->holder = want.holder;
  request->pid = want.pid;
  request->range = want.range;
  request->waits = waits;
  request->executor = std::move(executor);
  request->done = std::move(done);
  return request;
}

void RegisterLocks::try_lock(Want want, Deadline deadline, Executor executor, Answer done) {
  auto request = take_of(std::move(want), false, std::move(executor), std::move(done));
  on_strand([this, request, deadline] { submit(request, deadline); });
}

void RegisterLocks::lock_by(Want want, Deadline deadline, Executor executor, Answer done) {
  auto request = take_of(std::move(want), true, std::move(executor), std::move(done));
  on_strand([this, request, deadline] { submit(request, deadline); });
}

RegisterLocks::Ticket RegisterLocks::lock(Want want, Executor executor, Answer done) {
  auto request = take_of(std::move(want), true, std::move(executor), std::move(done));
  const Ticket ticket = _next_ticket.fetch_add(1);
  request->ticket = ticket;
  on_strand([this, request] {
    _tickets.emplace(request->ticket, request);
    submit(request, std::nullopt);
  });
  return ticket;
}

void RegisterLocks::interrupt(Ticket ticket) {
  on_strand([this, ticket] {
    const auto found = _tickets.find(ticket);
    if (found == _tickets.end()) return;
    const RequestPtr request = found->second;
    give_up(request, Fault::cancelled, "interrupted");
  });
}

void RegisterLocks::unlock(Place place, Holder holder, uint64_t first, uint64_t last, Deadline deadline, Executor executor, Answer done) {
  auto request = std::make_shared<Request>();
  request->act = Request::Act::give;
  request->place = std::move(place);
  request->holder = holder;
  request->range = {first, last, Mode::read};
  request->executor = std::move(executor);
  request->done = std::move(done);
  on_strand([this, request, deadline] { submit(request, deadline); });
}

void RegisterLocks::forget(Place place, Holder holder, Deadline deadline, Executor executor, Answer done) {
  auto request = std::make_shared<Request>();
  request->act = Request::Act::forget;
  request->place = std::move(place);
  request->holder = holder;
  request->executor = std::move(executor);
  request->done = std::move(done);
  on_strand([this, request, deadline] { submit(request, deadline); });
}

void RegisterLocks::record(meta::InodeRef file, Deadline deadline, Executor executor, Answer done) {
  auto request = std::make_shared<Request>();
  request->act = Request::Act::record;
  request->place = file;
  request->executor = std::move(executor);
  request->done = std::move(done);
  on_strand([this, request, deadline] {
    if (_stopped) return answer(request, Fault::cancelled, "the mount's locks have stopped");
    const auto found = _files.find(request->place);
    const bool writes = found != _files.end() && std::any_of(found->second.holders.begin(), found->second.holders.end(),
                                                             [](const auto& entry) { return holds_write(entry.second.held); });
    if (!writes) return answer(request, Fault::none, "");
    request->due = _time.now() + deadline;
    request->founding = _founding;
    later(deadline, [this, request] { give_up(request, Fault::timed_out, "the fence was not raised in time"); });
    run_record(request);
  });
}

void RegisterLocks::confirm(Place place, Holder holder, Deadline deadline, Executor executor, Answer done) {
  auto request = std::make_shared<Request>();
  request->act = Request::Act::record;
  request->place = std::move(place);
  request->holder = holder;
  request->executor = std::move(executor);
  request->done = std::move(done);
  on_strand([this, request, deadline] {
    if (_stopped) return answer(request, Fault::cancelled, "the mount's locks have stopped");
    const auto found = _files.find(request->place);
    if (found != _files.end()) {
      const auto mine = found->second.holders.find(request->holder);
      if (mine != found->second.holders.end() && !mine->second.held.empty()) request->confirms.emplace(owner_of(request->holder), mine->second.held);
    }
    if (!request->confirms) return answer(request, Fault::failed, "the lock was lost");
    request->due = _time.now() + deadline;
    request->founding = _founding;
    later(deadline, [this, request] { give_up(request, Fault::timed_out, "the fence was not raised in time"); });
    run_record(request);
  });
}

void RegisterLocks::stands(meta::InodeRef file, Holder holder, Deadline deadline, Executor executor, Answer done) {
  auto standing = std::make_shared<Standing>(Standing{file, holder, std::move(executor), std::move(done)});
  on_strand([this, standing, deadline] {
    const auto found = _files.find(standing->place);
    const Mine* mine = nullptr;
    if (found != _files.end()) {
      const auto held = found->second.holders.find(standing->holder);
      if (held != found->second.holders.end()) mine = &held->second;
    }
    if (mine != nullptr && mine->lost) return stood(standing, Fault::failed, "the lock was lost");
    if (mine == nullptr || mine->held.empty() || good()) return stood(standing, Fault::none, "");
    _standing.push_back(standing);
    later(deadline, [this, standing] {
      std::erase(_standing, standing);
      stood(standing, Fault::timed_out, "the lease is in doubt");
    });
    renew();
  });
}

void RegisterLocks::keep(Deadline deadline, Executor executor, Answer done) {
  auto keeping = std::make_shared<Keeping>(Keeping{_time.now(), std::move(executor), std::move(done)});
  on_strand([this, keeping, deadline] {
    if (_stopped) return kept(keeping, Fault::cancelled, "the mount's locks have stopped");
    _asked = std::max(_asked, keeping->asked);
    // A request may be waiting for a lease that only this asking lets it take.
    const bool wanted = _lease || !_awaiting_lease.empty();
    if (wanted) renew();
    if (any_lost()) return kept(keeping, Fault::failed, "a holder's locks were lost");
    if (!wanted) return kept(keeping, Fault::none, "");
    _keeping.push_back(keeping);
    later(deadline, [this, keeping] {
      std::erase(_keeping, keeping);
      kept(keeping, Fault::timed_out, "the lease is in doubt");
    });
  });
}

void RegisterLocks::lease(Executor executor, Done<Outcome<LeaseId>> done) {
  on_strand([this, executor = std::move(executor), done = std::move(done)]() mutable {
    const bool taken = _lease && _lease->good_until;
    answer_now<Outcome<LeaseId>>(executor, std::move(done),
                                 taken ? Outcome<LeaseId>::success(_lease->id) : Outcome<LeaseId>::failure(Fault::failed, "no lock is held"));
  });
}

void RegisterLocks::take_over(Place place, Holder holder, uint32_t pid, LeaseId from, Deadline deadline, Executor executor, Done<Outcome<Moved>> done) {
  auto request = std::make_shared<Request>();
  request->act = Request::Act::over;
  request->place = std::move(place);
  request->holder = holder;
  request->pid = pid;
  request->range = {0, last_byte, Mode::write};
  request->from = from;
  request->moved = std::make_shared<Moved>();
  request->executor = std::move(executor);
  request->done = [moved = request->moved, done = std::move(done)](Outcome<> outcome) {
    done(outcome.ok() ? Outcome<Moved>::success(*moved) : Outcome<Moved>::from(outcome));
  };
  on_strand([this, request, deadline] { submit(request, deadline); });
}

void RegisterLocks::kept(const std::shared_ptr<Keeping>& keeping, Fault fault, const char* why) {
  if (!keeping->done) return;
  answer_now<Outcome<>>(keeping->executor, std::exchange(keeping->done, nullptr), fault == Fault::none ? Outcome<>::success() : Outcome<>::failure(fault, why));
}

void RegisterLocks::kept_from(Due asked) {
  const bool gone = any_lost();
  std::erase_if(_keeping, [&](const auto& keeping) {
    if (keeping->asked > asked) return false;
    kept(keeping, gone ? Fault::failed : Fault::none, "a holder's locks were lost");
    return true;
  });
}

bool RegisterLocks::any_lost() const {
  return std::any_of(_files.begin(), _files.end(), [](const auto& file) {
    return std::any_of(file.second.holders.begin(), file.second.holders.end(), [](const auto& entry) { return entry.second.lost; });
  });
}

void RegisterLocks::stood(const std::shared_ptr<Standing>& standing, Fault fault, const char* why) {
  if (!standing->done) return;
  answer_now<Outcome<>>(standing->executor, std::exchange(standing->done, nullptr),
                        fault == Fault::none ? Outcome<>::success() : Outcome<>::failure(fault, why));
}

void RegisterLocks::test(Want want, Deadline deadline, Executor executor, Done<Outcome<std::optional<Table::Conflict>>> done) {
  on_strand([this, want, due = _time.now() + deadline, executor = std::move(executor), done = std::move(done)]() mutable {
    test_once(want, {}, due, std::move(executor), std::move(done));
  });
}

void RegisterLocks::test_once(Want want, std::set<LeaseId> ended, Due due, Executor executor, Done<Outcome<std::optional<Table::Conflict>>> done) {
  using Found = Outcome<std::optional<Table::Conflict>>;
  const auto left = std::chrono::duration_cast<Deadline>(due - _time.now());
  if (left <= Deadline::zero()) return answer_now<Found>(executor, std::move(done), Found::failure(Fault::timed_out, "the lock table was not read in time"));
  _registers.read(
      want.place, std::min<Deadline>(left, _timing.call), _strand,
      [this, alive = std::weak_ptr<int>(_alive), want, ended = std::move(ended), due, executor, done = std::move(done)](Outcome<Table> read) mutable {
        if (!alive.lock()) return;
        if (!read.ok()) return answer_now<Found>(executor, std::move(done), Found::from(read));
        for (const LeaseId& lease : ended) read.value.drop(lease);
        auto conflict = read.value.conflict(owner_of(want.holder), want.range);
        if (!conflict || (_lease && conflict->owner.lease == _lease->id)) {
          return answer_now<Found>(executor, std::move(done), Found::success(std::move(conflict)));
        }
        conflict->pid = 0;
        const LeaseId lease = conflict->owner.lease;
        look_at(lease, [this, want, ended = std::move(ended), due, executor, done = std::move(done), conflict, lease](bool gone) mutable {
          if (!gone) return answer_now<Found>(executor, std::move(done), Found::success(conflict));
          ended.insert(lease);
          test_once(want, std::move(ended), due, std::move(executor), std::move(done));
        });
      });
}

void RegisterLocks::founded() {
  on_strand([this] {
    const char* const why = "the cluster was founded again";
    ++_founding;
    _awaiting_lease.clear();
    _seen.clear();
    const auto files = std::exchange(_files, {});
    for (const auto& [place, file] : files) {
      std::set<RequestPtr> requests = file.waiting;
      for (const auto& entry : file.holders) requests.insert(entry.second.queue.begin(), entry.second.queue.end());
      for (const RequestPtr& request : requests) {
        // What it still waits for finds it moved on.
        ++request->step;
        answer(request, request->takes() ? Fault::failed : Fault::none, why);
      }
      _released(place);
    }
    for (const auto& standing : std::exchange(_standing, {})) stood(standing, Fault::failed, why);
    for (const auto& keeping : std::exchange(_keeping, {})) kept(keeping, Fault::failed, why);
    if (_lease) {
      const LeaseId lease = _lease->id;
      _lease.reset();
      end_lease(lease, [](bool) {});
    }
    check_stopped();
  });
}

void RegisterLocks::stop(Deadline deadline, Executor executor, Answer done) {
  on_strand([this, deadline, executor = std::move(executor), done = std::move(done)]() mutable {
    if (_stopped) return answer_now<Outcome<>>(executor, std::move(done), Outcome<>::failure(Fault::cancelled, "the mount's locks have stopped"));
    _stopped = true;
    _registers.unwatch(_watch);
    _on_stopped = [executor = std::move(executor), done = std::move(done)](Outcome<> outcome) { answer_now<Outcome<>>(executor, done, std::move(outcome)); };
    std::vector<RequestPtr> takes;
    std::vector<std::pair<Place, Holder>> holders;
    for (const auto& [place, file] : _files) {
      takes.insert(takes.end(), file.waiting.begin(), file.waiting.end());
      for (const auto& [holder, mine] : file.holders) {
        holders.emplace_back(place, holder);
        for (const RequestPtr& request : mine.queue) {
          if (request->takes()) takes.push_back(request);
        }
      }
    }
    for (const auto& keeping : std::exchange(_keeping, {})) kept(keeping, Fault::cancelled, "the mount's locks have stopped");
    for (const RequestPtr& request : takes) give_up(request, Fault::cancelled, "the mount's locks have stopped");
    for (const auto& [place, holder] : holders) {
      auto request = std::make_shared<Request>();
      request->act = Request::Act::forget;
      request->place = place;
      request->holder = holder;
      Mine& mine = _files[place].holders[holder];
      mine.queue.push_back(request);
      if (mine.queue.size() == 1) run(request);
    }
    later(deadline, [this] {
      if (_on_stopped) std::exchange(_on_stopped, nullptr)(Outcome<>::failure(Fault::timed_out, "locks were left to run out with the lease"));
    });
    check_stopped();
  });
}

void RegisterLocks::check_stopped() {
  if (!_stopped || _ending || !_on_stopped || !idle()) return;
  _ending = true;
  const auto finish = [this](bool ended) {
    if (!_on_stopped) return;
    std::exchange(_on_stopped, nullptr)(ended ? Outcome<>::success() : Outcome<>::failure(Fault::unavailable, "the lease was left to run out"));
  };
  if (!_lease) return finish(true);
  const LeaseId lease = _lease->id;
  _lease.reset();
  end_lease(lease, finish);
}

// A request's life.

void RegisterLocks::submit(const RequestPtr& request, std::optional<Deadline> deadline) {
  if (_stopped) return answer(request, Fault::cancelled, "the mount's locks have stopped");
  if (request->takes()) _asked = _time.now();
  if (deadline) {
    request->due = _time.now() + *deadline;
    later(*deadline, [this, request] {
      const bool conflicts = request->act == Request::Act::take && !request->waits;
      give_up(request, conflicts ? Fault::conflict : Fault::timed_out, request->takes() ? "not granted in time" : "not given up yet");
    });
  }
  Mine& mine = _files[request->place].holders[request->holder];
  mine.queue.push_back(request);
  if (mine.queue.size() == 1) run(request);
}

void RegisterLocks::answer(const RequestPtr& request, Fault fault, const char* why) {
  if (request->ticket != 0) _tickets.erase(request->ticket);
  if (!request->done) return;
  answer_now<Outcome<>>(request->executor, std::exchange(request->done, nullptr), fault == Fault::none ? Outcome<>::success() : Outcome<>::failure(fault, why));
}

void RegisterLocks::give_up(const RequestPtr& request, Fault fault, const char* why) {
  if (!request->done) return;
  answer(request, fault, why);
  // A lock being given up still is.
  if (request->act == Request::Act::give || request->act == Request::Act::forget) return;
  request->over = true;
  if (request->act == Request::Act::record) return;
  const auto file = _files.find(request->place);
  if (file == _files.end()) return;
  if (file->second.waiting.erase(request) != 0) {
    ++request->step;
    tidy(request->place);
    check_stopped();
    return;
  }
  const auto mine = file->second.holders.find(request->holder);
  if (mine == file->second.holders.end() || mine->second.queue.empty()) return;
  if (mine->second.queue.front() != request) {
    std::erase(mine->second.queue, request);
    return;
  }
  if (!request->changing) run(request);
}

void RegisterLocks::run(const RequestPtr& request) {
  ++request->step;
  Mine& mine = _files[request->place].holders[request->holder];
  if (request->act == Request::Act::take) {
    run_take(request, mine);
  } else if (request->act == Request::Act::over) {
    run_over(request, mine);
  } else {
    run_give(request, mine);
  }
}

void RegisterLocks::run_take(const RequestPtr& request, Mine& mine) {
  // What was written under a lease that has ended went with it.
  if (request->written && (!_lease || _lease->id != request->under)) request->written = false;
  if (mine.lost) {
    answer(request, Fault::failed, "the holder's locks were lost");
    return leave(request);
  }
  if (request->over) return request->written ? give_back(request, false) : leave(request);
  if (!good()) return await_lease(request);
  const Ranges target = lay(mine.held, request->range.first, request->range.last, request->range.mode);
  if (gives_up_write(mine.held, target) && !request->raise) return publish(request);

  const Owner owner = owner_of(request->holder);
  request->under = owner.lease;
  request->notices = _files[request->place].notices;
  request->changing = true;
  // After an answer in doubt, a conflict is written too: that change, once made, puts the doubtful one
  // behind it.
  const bool settle = request->written;
  _registers.change(
      request->place,
      [owner, pid = request->pid, range = request->range, target, raise = request->raise, floored = mine.floored, ended = request->ended,
       settle](const Table& now) -> std::optional<Table> {
        Table next = now;
        for (const LeaseId& lease : ended) next.drop(lease);
        if (next.conflict(owner, range)) return settle ? std::optional<Table>(std::move(next)) : std::nullopt;
        if (raise) raise_by(next, owner, *raise, floored);
        next.set(owner, pid, target);
        return next;
      },
      _timing.call, _strand, step<Outcome<Stands<Table>>>(request, [this, request, owner, target](Outcome<Stands<Table>> outcome) {
        request->changing = false;
        if (!outcome.ok()) {
          if (outcome.fault == Fault::failed) request->written = true;
          return request->over ? run(request) : again(request);
        }
        if (!outcome.value.changed || outcome.value.value.held(owner) != target) {
          request->written = false;
          return conflicted(request, outcome.value.value);
        }
        request->written = true;
        if (request->over) return run(request);
        const Mine& holding = _files[request->place].holders[request->holder];
        // Bytes this holder already had were nobody else's to write.
        if (holds_all(holding.held, request->range.first, request->range.last)) return taken(request);
        reach(request, outcome.value.value, [this, request](bool reached) {
          if (reached) return taken(request);
          if (request->waits) return give_back(request, true);
          give_up(request, Fault::conflict, "what the last holder wrote has not come");
        });
      }));
}

void RegisterLocks::reach(const RequestPtr& request, const Table& table, std::function<void(bool reached)> next) {
  const auto wait = [this, request, next](const HeadClock& clock) {
    _fence.reach(clock, _timing.call, _strand, step<Outcome<>>(request, [this, request, next](Outcome<> reached) {
                   if (reached.ok()) _files[request->place].holders[request->holder].floored = true;
                   next(reached.ok());
                 }));
  };
  if (table.has_floor()) return wait(table.fence());
  _registers.read_floor(_timing.call, _strand, step<Outcome<HeadClock>>(request, [table, wait, next](Outcome<HeadClock> floor) {
                          if (!floor.ok()) return next(false);
                          Table both = table;
                          both.raise(floor.value);
                          wait(both.fence());
                        }));
}

void RegisterLocks::taken(const RequestPtr& request) {
  // The change may have been made after the lease ran out: the lock stands only if the lease does.
  if (!good()) return await_lease(request);
  // Another request may have begun a new lease since, under which the register has nothing of this one.
  if (_lease->id != request->under) return run(request);
  grant(request);
}

void RegisterLocks::grant(const RequestPtr& request) {
  Mine& mine = _files[request->place].holders[request->holder];
  mine.held = lay(mine.held, request->range.first, request->range.last, request->range.mode);
  mine.pid = request->pid;
  answer(request, Fault::none, "");
  leave(request);
}

void RegisterLocks::conflicted(const RequestPtr& request, const Table& table) {
  if (request->over) return leave(request);
  const auto conflict = table.conflict(owner_of(request->holder), request->range);
  // The change's own answer named none only if an ended lease's locks were all there was.
  if (!conflict) return run(request);
  const LeaseId lease = conflict->owner.lease;
  const auto refused = [this, request] {
    if (request->waits) {
      if (_files[request->place].notices == request->notices) return park(request);
      // The table has changed since it refused this one, and that notice will not come again.
      request->raise.reset();
      return run(request);
    }
    answer(request, Fault::conflict, "another holder has the lock");
    leave(request);
  };
  if (_lease && lease == _lease->id) return refused();
  look_at(lease, step<bool>(request, [this, request, lease, refused](bool ended) {
            if (!ended) return refused();
            request->ended.insert(lease);
            run(request);
          }));
}

void RegisterLocks::give_back(const RequestPtr& request, bool wait_again) {
  const Mine& mine = _files[request->place].holders[request->holder];
  const Owner owner = owner_of(request->holder);
  const Ranges back = weaker(mine.held, request->range);
  request->changing = true;
  _registers.change(
      request->place,
      [owner, pid = mine.pid, back](const Table& now) -> std::optional<Table> {
        Table next = now;
        next.set(owner, pid, back);
        return next;
      },
      _timing.call, _strand, step<Outcome<Stands<Table>>>(request, [this, request, back, wait_again](Outcome<Stands<Table>> outcome) {
        request->changing = false;
        if (!outcome.ok()) {
          _log.warn("a lock not granted could not be given back yet: " + outcome.message);
          ++request->step;
          later(_timing.look, [this, request, at = request->step, wait_again] {
            if (request->step == at) give_back(request, wait_again);
          });
          return;
        }
        _files[request->place].holders[request->holder].held = back;
        request->written = false;
        if (request->over || !wait_again) return leave(request);
        park(request);
      }));
}

void RegisterLocks::run_over(const RequestPtr& request, Mine& mine) {
  if (request->written && (!_lease || _lease->id != request->under)) request->written = false;
  if (mine.lost) {
    answer(request, Fault::failed, "the holder's locks were lost");
    return leave(request);
  }
  // Once the caller has gone, what was written is still followed to its end: a forget then gives it up,
  // and a second asking finds it.
  if (request->over && !request->written) return leave(request);
  if (request->written && _stopped) return give_back(request, false);
  if (!good()) return await_lease(request);
  if (request->from == _lease->id) return move_over(request, true);
  look_at(request->from, step<bool>(request, [this, request](bool ended) { move_over(request, ended); }));
}

void RegisterLocks::move_over(const RequestPtr& request, bool ended) {
  if (!good()) return await_lease(request);
  const Mine& mine = _files[request->place].holders[request->holder];
  const Owner owner = owner_of(request->holder);
  const Owner old{request->from, request->holder.kind, request->holder.id};
  // One in doubt under an earlier lease of this node's went with that lease.
  const bool settle = request->written && request->under == owner.lease;
  request->under = owner.lease;
  request->changing = true;
  _registers.change(
      request->place,
      [owner, old, ended, settle, pid = request->pid, had = mine.held, had_pid = mine.pid](const Table& now) -> std::optional<Table> {
        Table next = now;
        if (ended) {
          // What a change in doubt moved goes back.
          if (!settle) return std::nullopt;
          next.set(owner, had_pid, had);
          return next;
        }
        const Ranges moving = now.held(old);
        if (moving.empty() && !settle) return std::nullopt;
        next.set(old, 0, {});
        Ranges held = now.held(owner);
        for (const Range& range : moving) {
          // A late write under the old lease may name what another has been granted since.
          if (!next.conflict(owner, range)) held = lay(held, range.first, range.last, range.mode);
        }
        next.set(owner, pid, held);
        return next;
      },
      _timing.call, _strand, step<Outcome<Stands<Table>>>(request, [this, request, owner, ended](Outcome<Stands<Table>> outcome) {
        request->changing = false;
        if (!outcome.ok()) {
          if (outcome.fault == Fault::failed) request->written = true;
          return request->over && !request->written ? leave(request) : again(request);
        }
        if (ended || !outcome.value.changed) {
          request->written = false;
          return hold_over(request, outcome.value.value);
        }
        request->written = true;
        confirm_over(request, outcome.value.value);
      }));
}

void RegisterLocks::confirm_over(const RequestPtr& request, const Table& table) {
  _registers.read_lease(request->from, _timing.call, _strand, step<Outcome<LeaseCount>>(request, [this, request, table](Outcome<LeaseCount> read) {
                          if (!read.ok()) return again(request);
                          // It may have ended before the change was made, and an end is never undone.
                          if (!read.value) return move_over(request, true);
                          // Lost with this node's own lease, meanwhile.
                          if (!_lease || _lease->id != request->under) return run(request);
                          Mine& mine = _files[request->place].holders[request->holder];
                          // Held from here on, though the head may never come as far.
                          if (mine.held.empty()) mine.floored = false;
                          mine.held = table.held(owner_of(request->holder));
                          mine.pid = request->pid;
                          request->written = false;
                          hold_over(request, table);
                        }));
}

void RegisterLocks::hold_over(const RequestPtr& request, const Table& table) {
  if (request->over) return leave(request);
  if (_files[request->place].holders[request->holder].held.empty()) {
    answer(request, Fault::failed, "the lock was lost with the lease it was under");
    return leave(request);
  }
  reach(request, table, [this, request](bool reached) {
    if (!reached) return again(request);
    const Mine& mine = _files[request->place].holders[request->holder];
    if (mine.lost || !good()) return run(request);
    *request->moved = {_lease->id, mine.held};
    answer(request, Fault::none, "");
    leave(request);
  });
}

void RegisterLocks::run_give(const RequestPtr& request, Mine& mine) {
  const bool all = request->act == Request::Act::forget;
  if (all && mine.lost) mine.lost = false;
  const Ranges target = all ? Ranges{} : lay(mine.held, request->range.first, request->range.last, std::nullopt);
  if (mine.lost || target == mine.held) {
    answer(request, Fault::none, "");
    return leave(request);
  }
  // Ranges kept are kept under the lease; giving up the last needs none.
  if (!target.empty() && !good()) return await_lease(request);
  if (gives_up_write(mine.held, target) && !request->raise) return publish(request);
  request->changing = true;
  _registers.change(
      request->place,
      [owner = owner_of(request->holder), pid = mine.pid, target, raise = request->raise, floored = mine.floored](const Table& now) -> std::optional<Table> {
        Table next = now;
        if (raise) raise_by(next, owner, *raise, floored);
        next.set(owner, pid, target);
        return next;
      },
      _timing.call, _strand, step<Outcome<Stands<Table>>>(request, [this, request, target](Outcome<Stands<Table>> outcome) {
        request->changing = false;
        if (!outcome.ok()) return again(request);
        Mine& holding = _files[request->place].holders[request->holder];
        if (!holding.lost) holding.held = target;
        answer(request, Fault::none, "");
        leave(request);
      }));
}

void RegisterLocks::run_record(const RequestPtr& request) {
  if (request->over) return;
  if (request->founding != _founding) return answer(request, Fault::failed, "the cluster was founded again");
  const auto retry = [this, request] { later(_timing.look, [this, request] { run_record(request); }); };
  if (!request->raise) {
    _fence.publish(_timing.call, _strand, step<Outcome<HeadClock>>(request, [this, request, retry](Outcome<HeadClock> outcome) {
                     if (!outcome.ok()) return retry();
                     request->raise = std::move(outcome.value);
                     run_record(request);
                   }));
    return;
  }
  _registers.change(
      request->place,
      [raise = *request->raise, confirms = request->confirms](const Table& now) -> std::optional<Table> {
        if (confirms && now.held(confirms->first) != confirms->second) return std::nullopt;
        Table next = now;
        // Says nothing of the floor: the table may have been removed since this clock was taken.
        next.raise(raise);
        return next;
      },
      _timing.call, _strand, step<Outcome<Stands<Table>>>(request, [this, request, retry](Outcome<Stands<Table>> outcome) {
        // Made or not, it says nothing of the founding there is now, and run_record answers so.
        if (request->founding != _founding) return run_record(request);
        if (!outcome.ok()) return retry();
        if (!outcome.value.changed) return answer(request, Fault::failed, "the lock was lost");
        answer(request, Fault::none, "");
      }));
}

void RegisterLocks::publish(const RequestPtr& request) {
  _fence.publish(_timing.call, _strand, step<Outcome<HeadClock>>(request, [this, request](Outcome<HeadClock> outcome) {
                   if (!outcome.ok()) return again(request);
                   request->raise = std::move(outcome.value);
                   run(request);
                 }));
}

void RegisterLocks::again(const RequestPtr& request) {
  const uint64_t at = ++request->step;
  later(_timing.look, [this, request, at] {
    if (request->step == at) run(request);
  });
}

void RegisterLocks::park(const RequestPtr& request) {
  _files[request->place].waiting.insert(request);
  leave(request);
  // A holder that died changes nothing, so the wait is looked at again without a notice too.
  later(_timing.look, [this, request, at = request->step] {
    if (request->step == at) unpark(request);
  });
}

void RegisterLocks::unpark(const RequestPtr& request) {
  File& file = _files[request->place];
  if (file.waiting.erase(request) == 0) return;
  ++request->step;
  request->raise.reset();
  Mine& mine = file.holders[request->holder];
  mine.queue.push_back(request);
  if (mine.queue.size() == 1) run(request);
}

void RegisterLocks::changed(const Place& place) {
  const auto found = _files.find(place);
  if (found == _files.end()) return;
  ++found->second.notices;
  const std::set<RequestPtr> waiting = found->second.waiting;
  for (const RequestPtr& request : waiting) unpark(request);
}

void RegisterLocks::leave(const RequestPtr& request) {
  ++request->step;
  Mine& mine = _files[request->place].holders[request->holder];
  std::erase(mine.queue, request);
  if (!mine.queue.empty()) {
    // On its own turn of the strand: a long queue must not run as one call within another.
    on_strand([this, next = mine.queue.front(), at = mine.queue.front()->step] {
      if (next->step == at) run(next);
    });
    return;
  }
  tidy(request->place);
  check_stopped();
}

void RegisterLocks::tidy(const Place& place) {
  const auto file = _files.find(place);
  if (file == _files.end()) return;
  std::erase_if(file->second.holders, [](const auto& entry) { return entry.second.held.empty() && entry.second.queue.empty() && !entry.second.lost; });
  if (!file->second.holders.empty() || !file->second.waiting.empty()) return;
  _files.erase(file);
  _released(place);
}

// The lease.

bool RegisterLocks::good() const { return _lease && _lease->good_until && _time.now() < *_lease->good_until; }

bool RegisterLocks::idle() const {
  return std::all_of(_files.begin(), _files.end(), [](const auto& file) {
    return file.second.waiting.empty() && std::all_of(file.second.holders.begin(), file.second.holders.end(),
                                                      [](const auto& entry) { return entry.second.held.empty() && entry.second.queue.empty(); });
  });
}

Owner RegisterLocks::owner_of(const Holder& holder) const { return {_lease ? _lease->id : LeaseId{}, holder.kind, holder.id}; }

void RegisterLocks::await_lease(const RequestPtr& request) {
  ++request->step;
  _awaiting_lease.push_back(request);
  renew();
}

void RegisterLocks::renew() {
  const Due asked = _renewal == Renewal::by_timer ? _time.now() : _asked;
  if (_time.now() >= asked + _timing.period) return;
  if (!_lease) {
    _lease = Lease{};
    _lease->id = _draw();
  }
  if (_lease->renewing) return;
  _lease->renewing = true;
  const bool begins = !_lease->good_until;
  const uint64_t next = _lease->count + 1;
  _registers.change_lease(
      _lease->id,
      [begins, next](const LeaseCount& now) -> std::optional<LeaseCount> {
        if (!now && !begins) return std::nullopt;
        return std::optional<LeaseCount>(std::in_place, std::max(now.value_or(0), next));
      },
      _timing.call, _strand,
      [this, alive = std::weak_ptr<int>(_alive), lease = _lease->id, next, asked](Outcome<Stands<LeaseCount>> outcome) {
        if (!alive.lock() || !_lease || _lease->id != lease) return;
        if (!outcome.ok()) {
          later(_timing.look, [this, lease] {
            if (!_lease || _lease->id != lease) return;
            _lease->renewing = false;
            renew();
          });
          return;
        }
        _lease->renewing = false;
        if (!outcome.value.changed) return lost();
        _lease->count = next;
        _lease->good_until = asked + _timing.period;
        renew_later();
        // One that took longer than the asking had left leaves every waiter waiting.
        if (!good()) return renew();
        kept_from(asked);
        settled();
        if (_lease && !_keeping.empty()) renew();
      });
}

void RegisterLocks::renew_later() {
  later(_timing.renew, [this, lease = _lease->id, count = _lease->count] {
    if (!_lease || _lease->id != lease || _lease->count != count || _lease->renewing) return;
    // A client that has not asked since the last renewal has nothing to renew it with.
    const bool asked = _renewal == Renewal::by_timer || *_lease->good_until < _asked + _timing.period;
    if (!idle()) return asked ? renew() : renew_later();
    _lease.reset();
    end_lease(lease, [](bool) {});
  });
}

void RegisterLocks::settled() {
  for (const auto& standing : std::exchange(_standing, {})) {
    const auto file = _files.find(standing->place);
    const bool gone = file != _files.end() && file->second.holders.count(standing->holder) != 0 && file->second.holders.at(standing->holder).lost;
    stood(standing, gone ? Fault::failed : Fault::none, "the lock was lost");
  }
  for (const RequestPtr& request : std::exchange(_awaiting_lease, {})) {
    // One given up while it waited has moved on, and may have left its queue.
    const auto file = _files.find(request->place);
    if (file == _files.end()) continue;
    const auto mine = file->second.holders.find(request->holder);
    if (mine != file->second.holders.end() && !mine->second.queue.empty() && mine->second.queue.front() == request && !request->changing) run(request);
  }
}

void RegisterLocks::lost() {
  _log.warn("this mount's lock lease was ended by another node; the locks it held are lost");
  _lease.reset();
  for (auto& [place, file] : _files) {
    for (auto& [holder, mine] : file.holders) {
      if (mine.held.empty()) continue;
      mine.held.clear();
      mine.lost = true;
    }
  }
  kept_from(_time.now());
  settled();
}

void RegisterLocks::end_lease(LeaseId lease, std::function<void(bool ended)> done) {
  _registers.change_lease(
      lease,
      [](const LeaseCount& now) -> std::optional<LeaseCount> {
        if (!now) return std::nullopt;
        return std::optional<LeaseCount>(std::in_place, std::nullopt);
      },
      _timing.call, _strand,
      [this, alive = std::weak_ptr<int>(_alive), lease, done = std::move(done)](Outcome<Stands<LeaseCount>> outcome) {
        if (!alive.lock()) return;
        if (outcome.ok()) return done(true);
        // Tried again until it is made, or the mount has gone.
        later(_timing.look, [this, lease, done] { end_lease(lease, done); });
      });
}

void RegisterLocks::look_at(const LeaseId& lease, std::function<void(bool ended)> done) {
  _registers.read_lease(lease, _timing.call, _strand, [this, alive = std::weak_ptr<int>(_alive), lease, done = std::move(done)](Outcome<LeaseCount> read) {
    if (!alive.lock()) return;
    if (!read.ok()) return done(false);
    if (!read.value) {
      _seen.erase(lease);
      return done(true);
    }
    const Due now = _time.now();
    const auto lasts = _timing.period + _timing.margin;
    // One nobody has looked at for so long is no longer in anyone's way.
    std::erase_if(_seen, [&](const auto& entry) { return entry.first != lease && now - entry.second.looked > 2 * lasts; });
    const uint64_t count = *read.value;
    const auto [seen, first] = _seen.try_emplace(lease, Seen{count, now, now});
    seen->second.looked = now;
    if (first || seen->second.count != count) {
      seen->second.count = count;
      seen->second.since = now;
      return done(false);
    }
    if (now - seen->second.since < lasts) return done(false);
    _registers.change_lease(
        lease,
        [count](const LeaseCount& stands) -> std::optional<LeaseCount> {
          if (stands != count) return std::nullopt;
          return std::optional<LeaseCount>(std::in_place, std::nullopt);
        },
        _timing.call, _strand,
        [this, alive, lease, done](Outcome<Stands<LeaseCount>> outcome) {
          if (!alive.lock()) return;
          const bool ended = outcome.ok() && !outcome.value.value;
          if (ended) {
            _seen.erase(lease);
            _log.info("ended the lock lease of a mount that stopped renewing it");
          }
          done(ended);
        });
  });
}

}  // namespace ath::lock
