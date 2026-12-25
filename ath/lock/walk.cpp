//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "ath/lock/walk.h"

#include <algorithm>
#include <boost/asio/post.hpp>
#include <iterator>
#include <optional>
#include <utility>

namespace ath::lock {

using dannan::contract::answer_now;
using dannan::contract::Fault;

Walk::Walk(KeptNames& kept, Registers& registers, Collect collect, dannan::contract::Schedule schedule, Executor strand, Walking settings,
           dannan::status::ScopedLogger log)
    : _kept(kept),
      _registers(registers),
      _collect(std::move(collect)),
      _schedule(std::move(schedule)),
      _strand(std::move(strand)),
      _settings(settings),
      _log(std::move(log)),
      _wait(settings.again) {}

void Walk::on_strand(std::function<void()> task) {
  boost::asio::post(_strand, [alive = std::weak_ptr<int>(_alive), task = std::move(task)] {
    if (alive.lock()) task();
  });
}

void Walk::later(std::chrono::milliseconds after, std::function<void()> task) {
  _schedule(after, [strand = _strand, alive = std::weak_ptr<int>(_alive), this, task = std::move(task)] {
    boost::asio::post(strand, [alive, this, task] {
      if (alive.lock() && !_stopped) task();
    });
  });
}

template <typename Value>
Done<Value> Walk::then(std::function<void(Value)> next) {
  return [alive = std::weak_ptr<int>(_alive), next = std::move(next)](Value value) {
    if (alive.lock()) next(std::move(value));
  };
}

void Walk::begin() {
  on_strand([this] {
    if (_stopped) return;
    if (_walking) {
      _once_more = true;
      return;
    }
    _walking = true;
    next_page();
  });
}

void Walk::stop(Executor executor, Done<Outcome<>> done) {
  on_strand([this, executor = std::move(executor), done = std::move(done)]() mutable {
    if (_stopped) return answer_now<Outcome<>>(executor, std::move(done), Outcome<>::failure(Fault::cancelled, "the walk has stopped"));
    _stopped = true;
    _on_stopped = [executor = std::move(executor), done = std::move(done)] { answer_now<Outcome<>>(executor, done, Outcome<>::success()); };
    check_stopped();
  });
}

void Walk::check_stopped() {
  if (_on_stopped && !_calling) std::exchange(_on_stopped, nullptr)();
}

void Walk::step(std::function<void()> next) {
  _calling = true;
  _failed = false;
  _open = 1;
  _next = [this, next = std::move(next)] {
    _calling = false;
    if (_stopped) return check_stopped();
    if (_failed) return again();
    next();
  };
}

void Walk::answered(Fault fault) {
  // What does not read back is another version's, and is left alone.
  if (fault != Fault::none && fault != Fault::invalid) _failed = true;
  if (--_open == 0) std::exchange(_next, nullptr)();
}

void Walk::next_page() {
  _owners.clear();
  _timed.clear();
  step([this] { read_tables(); });
  asking();
  _kept.page(_after, _settings.page, _settings.call, _strand, then<Outcome<KeptNames::Page>>([this](Outcome<KeptNames::Page> page) {
               if (page.ok()) _page = std::move(page.value);
               // Whatever the store says of itself, the page is not had.
               answered(page.ok() ? Fault::none : Fault::failed);
             }));
  answered(Fault::none);
}

void Walk::read_tables() {
  step([this] { read_leases(); });
  for (const Place& place : _page.places) {
    asking();
    _registers.read(place, _settings.call, _strand, then<Outcome<Table>>([this, place](Outcome<Table> read) {
                      if (read.ok() && read.value != Table()) {
                        std::set<LeaseId>& leases = _owners[place];
                        for (const auto& [owner, held] : read.value.owners()) leases.insert(owner.lease);
                      }
                      answered(read.fault);
                    }));
  }
  answered(Fault::none);
}

void Walk::read_leases() {
  std::set<LeaseId> unknown(_page.leases.begin(), _page.leases.end());
  for (const auto& [place, leases] : _owners) unknown.insert(leases.begin(), leases.end());
  std::erase_if(unknown, [this](const LeaseId& lease) { return _live.count(lease) != 0 || _ended.count(lease) != 0; });
  step([this] {
    if (_timed.empty()) return drop_owners();
    later(_settings.lasts, [this] { end_leases(); });
  });
  for (const LeaseId& lease : unknown) {
    asking();
    _registers.read_lease(lease, _settings.call, _strand, then<Outcome<LeaseCount>>([this, lease](Outcome<LeaseCount> read) {
                            if (read.ok() && read.value) _timed[lease] = *read.value;
                            if (read.ok() && !read.value) _ended.insert(lease);
                            answered(read.fault);
                          }));
  }
  answered(Fault::none);
}

void Walk::end_leases() {
  step([this] { drop_owners(); });
  for (const auto& [lease, count] : _timed) {
    asking();
    _registers.change_lease(
        lease,
        [count = count](const LeaseCount& stands) -> std::optional<LeaseCount> {
          if (stands != count) return std::nullopt;
          return std::optional<LeaseCount>(std::in_place, std::nullopt);
        },
        _settings.call, _strand, then<Outcome<Stands<LeaseCount>>>([this, lease = lease](Outcome<Stands<LeaseCount>> outcome) {
          if (outcome.ok()) (outcome.value.value ? _live : _ended).insert(lease);
          if (outcome.ok() && outcome.value.changed) _log.info("ended the lock lease of a mount that stopped renewing it");
          answered(outcome.fault);
        }));
  }
  answered(Fault::none);
}

void Walk::drop_owners() {
  step([this] { collect(); });
  for (auto& [place, leases] : _owners) {
    std::set<LeaseId> gone;
    std::set_intersection(leases.begin(), leases.end(), _ended.begin(), _ended.end(), std::inserter(gone, gone.end()));
    if (gone.empty()) continue;
    asking();
    _registers.change(
        place,
        [gone](const Table& now) -> std::optional<Table> {
          Table next = now;
          bool dropped = false;
          for (const LeaseId& lease : gone) dropped = next.drop(lease) || dropped;
          if (!dropped) return std::nullopt;
          return next;
        },
        _settings.call, _strand, then<Outcome<Stands<Table>>>([this](Outcome<Stands<Table>> outcome) { answered(outcome.fault); }));
    std::erase_if(leases, [&gone](const LeaseId& lease) { return gone.count(lease) != 0; });
  }
  answered(Fault::none);
}

void Walk::collect() {
  std::vector<Place> places;
  for (const auto& [place, leases] : _owners) {
    if (leases.empty()) places.push_back(place);
  }
  step([this] { page_done(); });
  if (!places.empty()) {
    asking();
    _collect(std::move(places), _strand, then<Outcome<>>([this](Outcome<> outcome) { answered(outcome.fault); }));
  }
  answered(Fault::none);
}

void Walk::page_done() {
  _wait = _settings.again;
  if (_page.next) {
    _after = std::move(*_page.next);
    return next_page();
  }
  _after.clear();
  _live.clear();
  _ended.clear();
  _walking = std::exchange(_once_more, false);
  if (_walking) next_page();
}

void Walk::again() {
  if (_wait == _settings.again)
    _log.warn("the lock registers this node keeps cannot be walked, and will be tried again: the store or a majority did not answer");
  later(_wait, [this] { next_page(); });
  _wait = std::min(_wait * 2, _settings.longest);
}

}  // namespace ath::lock
