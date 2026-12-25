//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "ath/lock/collector.h"

#include <algorithm>
#include <boost/asio/post.hpp>
#include <optional>

namespace ath::lock {
namespace {

using dagda::heads::HeadClock;
using dannan::contract::answer_now;
using dannan::contract::Fault;

bool covers(const HeadClock& clock, const HeadClock& other) {
  return std::all_of(other.begin(), other.end(), [&clock](const auto& entry) {
    const auto found = clock.find(entry.first);
    return entry.second == 0 || (found != clock.end() && found->second >= entry.second);
  });
}

}  // namespace

Collector::Collector(Registers& registers, std::function<void()> left_out, dannan::contract::Schedule schedule, Executor strand, Collecting settings,
                     dannan::status::ScopedLogger log)
    : _registers(registers),
      _left_out(std::move(left_out)),
      _schedule(std::move(schedule)),
      _strand(std::move(strand)),
      _settings(settings),
      _log(std::move(log)),
      _wait(settings.quiet) {}

void Collector::on_strand(std::function<void()> task) {
  boost::asio::post(_strand, [alive = std::weak_ptr<int>(_alive), task = std::move(task)] {
    if (alive.lock()) task();
  });
}

template <typename Value>
Done<Value> Collector::then(std::function<void(Value)> next) {
  return [alive = std::weak_ptr<int>(_alive), next = std::move(next)](Value value) {
    if (alive.lock()) next(std::move(value));
  };
}

void Collector::released(Place place) {
  on_strand([this, place = std::move(place)] {
    if (_stopped) return;
    remember(place);
    hurry();
    arm();
  });
}

void Collector::collect(std::vector<Place> places, Executor executor, Done<Outcome<>> done) {
  const auto batch = std::make_shared<Batch>();
  batch->places = std::move(places);
  batch->answer = [executor = std::move(executor), done = std::move(done)](Outcome<> outcome) { answer_now<Outcome<>>(executor, done, std::move(outcome)); };
  on_strand([this, batch] {
    if (_stopped) return batch->answer(Outcome<>::failure(Fault::cancelled, "the collector has stopped"));
    if (batch->places.empty()) return batch->answer(Outcome<>::success());
    _asked.push_back(batch);
    if (!_busy) next_batch();
  });
}

void Collector::stop(Executor executor, Done<Outcome<>> done) {
  on_strand([this, executor = std::move(executor), done = std::move(done)]() mutable {
    if (_stopped) return answer_now<Outcome<>>(executor, std::move(done), Outcome<>::failure(Fault::cancelled, "the collector has stopped"));
    _stopped = true;
    _young.clear();
    _old.clear();
    _due.clear();
    for (const BatchPtr& batch : std::exchange(_asked, {})) batch->answer(Outcome<>::failure(Fault::cancelled, "the collector has stopped"));
    _on_stopped = [executor = std::move(executor), done = std::move(done)] { answer_now<Outcome<>>(executor, done, Outcome<>::success()); };
    check_stopped();
  });
}

void Collector::check_stopped() {
  if (_on_stopped && !_busy) std::exchange(_on_stopped, nullptr)();
}

void Collector::remember(const Place& place) {
  _old.erase(place);
  _due.erase(place);
  if (remembered() < _settings.places) {
    _young.insert(place);
  } else {
    _walk_owed = true;
  }
}

void Collector::arm() {
  if (_armed || _busy || _stopped || remembered() == 0) return;
  _armed = true;
  _schedule(_wait, [strand = _strand, alive = std::weak_ptr<int>(_alive), this] {
    boost::asio::post(strand, [alive, this] {
      if (!alive.lock()) return;
      _armed = false;
      turn();
      arm();
    });
  });
}

void Collector::turn() {
  if (_busy || _stopped) return;
  _due = std::exchange(_old, std::exchange(_young, {}));
  if (!_due.empty()) next_batch();
}

void Collector::hurry() {
  // Not while no majority answers: the places wait for one, and those past the bound are let go.
  const auto many = [this] { return !_busy && _wait == _settings.quiet && remembered() >= _settings.places - _settings.places / 4; };
  if (many()) turn();
  // There were no old ones, and the young are now.
  if (many()) turn();
}

void Collector::next_batch() {
  _busy = true;
  if (!_asked.empty()) {
    const BatchPtr asked = _asked.front();
    _asked.pop_front();
    return look(asked);
  }
  const auto batch = std::make_shared<Batch>();
  while (!_due.empty() && batch->places.size() < _settings.batch) batch->places.push_back(std::move(_due.extract(_due.begin()).value()));
  look(batch);
}

void Collector::look(const BatchPtr& batch) {
  batch->open = batch->places.size();
  for (const Place& place : batch->places) {
    _registers.read(place, _settings.call, _strand, then<Outcome<Table>>([this, batch, place](Outcome<Table> read) {
                      if (!read.ok()) {
                        put_back(batch, place, read.fault);
                      } else if (read.value.owners().empty() && read.value != Table()) {
                        batch->unowned.emplace_back(place, read.value.fence());
                      }
                      if (--batch->open == 0) raise(batch);
                    }));
  }
}

void Collector::raise(const BatchPtr& batch) {
  if (_stopped) return finish(batch);
  Table joined;
  for (const auto& [place, fence] : batch->unowned) joined.raise(fence);
  // Nothing to remove, or only tables nobody ever wrote under.
  if (joined.fence().empty()) return remove(batch, {});
  _registers.raise_floor(joined.fence(), _settings.call, _strand, then<Outcome<HeadClock>>([this, batch](Outcome<HeadClock> floor) {
                           if (floor.ok()) return remove(batch, floor.value);
                           // Whatever the fault, no place is at fault for it.
                           for (const auto& [place, fence] : batch->unowned) put_back(batch, place, Fault::unavailable);
                           finish(batch);
                         }));
}

void Collector::remove(const BatchPtr& batch, const HeadClock& floor) {
  if (_stopped || batch->unowned.empty()) return finish(batch);
  batch->open = batch->unowned.size();
  for (const auto& [place, fence] : batch->unowned) {
    _registers.change(
        place,
        [floor](const Table& now) -> std::optional<Table> {
          // Taken since, or given up again since by a holder that will say so.
          if (!now.owners().empty() || !covers(floor, now.fence())) return std::nullopt;
          return Table();
        },
        _settings.call, _strand, then<Outcome<Stands<Table>>>([this, batch, place = place](Outcome<Stands<Table>> outcome) {
          if (!outcome.ok()) put_back(batch, place, outcome.fault);
          if (--batch->open == 0) finish(batch);
        }));
  }
}

void Collector::put_back(const BatchPtr& batch, const Place& place, Fault fault) {
  // What does not read back now will not later: only a newer version can remove it.
  if (fault == Fault::invalid) return;
  batch->unanswered = true;
  if (!_stopped && !batch->answer) remember(place);
}

void Collector::finish(const BatchPtr& batch) {
  if (batch->answer) {
    if (_stopped) {
      batch->answer(Outcome<>::failure(Fault::cancelled, "the collector has stopped"));
    } else {
      batch->answer(batch->unanswered ? Outcome<>::failure(Fault::unavailable, "no majority answered for a lock table") : Outcome<>::success());
    }
  } else if (batch->unanswered) {
    if (_wait == _settings.quiet) _log.warn("lock tables nobody holds a lock in cannot be removed, and will be tried again: no majority answered");
    _wait = std::min(_wait * 2, _settings.longest);
    _young.merge(_due);
    _due.clear();
  } else if (_due.empty()) {
    _wait = _settings.quiet;
  }
  if (!_asked.empty() || !_due.empty()) return next_batch();
  _busy = false;
  check_stopped();
  // With no majority too: the walk has a wait of its own, and one place that never settles must not hold it up.
  if (!_stopped && std::exchange(_walk_owed, false)) _left_out();
  hurry();
  arm();
}

}  // namespace ath::lock
