//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// Fakes of the lock ports (ath/lock/ports.h). LockCluster is the registers as the cluster's majority
// holds them, tables in their stored form so that every change crosses it; RegistersFake is one node's
// way to them, which a test may cut off, or make lose an answer after the change was made. FenceFake
// is one node's head clock, moved by the test. MountLocks is a mount's real RegisterLocks over them,
// its timers run by TasksFake.
//
// Single-threaded: a test drives them and its io_context from one thread. Every answer and every
// notice is posted to the executor given, as the real ones are.

#include <algorithm>
#include <boost/asio/io_context.hpp>
#include <boost/asio/post.hpp>
#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <utility>
#include <vector>

#include "ath/lock/ports.h"
#include "ath/lock/register_form.h"
#include "ath/lock/register_locks.h"
#include "ath/test/fakes/fs_fakes.h"
#include "dannan/contract/time_source.h"
#include "dannan/status/log.h"

namespace ath::test {

class LockCluster {
 public:
  lock::Table table(const lock::Place& place) const {
    const auto found = _tables.find(place);
    if (found == _tables.end()) return {};
    auto table = lock::Table::decode(found->second);
    if (!table) throw std::logic_error("the fake holds a table that does not read back");
    return *table;
  }
  void put(const lock::Place& place, const lock::Table& table) {
    if (place.inode.generation == 0) throw std::logic_error("a lock register named without its generation");
    if (table == lock::Table()) {
      _tables.erase(place);
    } else {
      _tables[place] = table.encode();
    }
    for (const auto& [token, watcher] : _watchers) {
      boost::asio::post(watcher.executor, [changed = watcher.changed, place] { changed(place); });
    }
  }
  // Removes a table as its collector does: the floor covers its fence first.
  void remove(const lock::Place& place) {
    raise_floor(table(place).fence());
    _tables.erase(place);
  }
  void raise_floor(const dagda::heads::HeadClock& by) {
    for (const auto& [author, sequence] : by) _floor[author] = std::max(_floor[author], sequence);
  }
  // How many places have a register; one whose table is empty has none.
  size_t tables() const { return _tables.size(); }
  const dagda::heads::HeadClock& floor() const { return _floor; }
  lock::LeaseCount lease(const lock::LeaseId& id) const {
    const auto found = _leases.find(id);
    return found == _leases.end() ? lock::LeaseCount{} : lock::LeaseCount{found->second};
  }
  void put_lease(const lock::LeaseId& id, lock::LeaseCount count) {
    if (count) {
      _leases[id] = *count;
    } else {
      _leases.erase(id);
    }
  }
  size_t leases() const { return _leases.size(); }
  // Every register that holds something, by name.
  std::set<data::Bytes> names() const {
    std::set<data::Bytes> names;
    for (const auto& [place, table] : _tables) names.insert(lock::table_name(place));
    for (const auto& [lease, count] : _leases) names.insert(lock::lease_name(lease));
    if (!_floor.empty()) names.insert(lock::floor_name());
    return names;
  }

  uint64_t watch(lock::Executor executor, std::function<void(const lock::Place&)> changed) {
    _watchers.emplace(++_token, Watcher{std::move(executor), std::move(changed)});
    return _token;
  }
  void unwatch(uint64_t token) { _watchers.erase(token); }
  size_t watchers() const { return _watchers.size(); }

 private:
  struct Watcher {
    lock::Executor executor;
    std::function<void(const lock::Place&)> changed;
  };
  dagda::heads::HeadClock _floor;
  std::map<lock::Place, data::Bytes> _tables;
  std::map<lock::LeaseId, uint64_t> _leases;
  std::map<uint64_t, Watcher> _watchers;
  uint64_t _token = 0;
};

class RegistersFake final : public lock::Registers {
 public:
  // `cluster` outlives this.
  explicit RegistersFake(LockCluster& cluster) : _cluster(cluster) {}

  void change(const lock::Place& place, TableEdit edit, lock::Deadline, lock::Executor executor,
              lock::Done<lock::Outcome<lock::Stands<lock::Table>>> done) override {
    ++changes;
    alter<lock::Table>(_cluster.table(place), edit, [&](const lock::Table& next) { _cluster.put(place, next); }, executor, std::move(done));
  }
  void read(const lock::Place& place, lock::Deadline, lock::Executor executor, lock::Done<lock::Outcome<lock::Table>> done) override {
    ++reads;
    answer(executor, std::move(done), cut_off ? unreached<lock::Table>() : lock::Outcome<lock::Table>::success(_cluster.table(place)));
  }
  void read_floor(lock::Deadline, lock::Executor executor, lock::Done<lock::Outcome<dagda::heads::HeadClock>> done) override {
    ++floor_reads;
    answer(executor, std::move(done),
           cut_off || no_floor ? unreached<dagda::heads::HeadClock>() : lock::Outcome<dagda::heads::HeadClock>::success(_cluster.floor()));
  }
  void raise_floor(dagda::heads::HeadClock by, lock::Deadline, lock::Executor executor, lock::Done<lock::Outcome<dagda::heads::HeadClock>> done) override {
    ++floor_raises;
    if (cut_off || no_floor) return answer(executor, std::move(done), unreached<dagda::heads::HeadClock>());
    _cluster.raise_floor(by);
    answer(executor, std::move(done), lock::Outcome<dagda::heads::HeadClock>::success(_cluster.floor()));
  }
  void change_lease(const lock::LeaseId& lease, LeaseEdit edit, lock::Deadline, lock::Executor executor,
                    lock::Done<lock::Outcome<lock::Stands<lock::LeaseCount>>> done) override {
    ++lease_changes;
    alter<lock::LeaseCount>(_cluster.lease(lease), edit, [&](const lock::LeaseCount& next) { _cluster.put_lease(lease, next); }, executor, std::move(done));
  }
  void read_lease(const lock::LeaseId& lease, lock::Deadline, lock::Executor executor, lock::Done<lock::Outcome<lock::LeaseCount>> done) override {
    ++lease_reads;
    answer(executor, std::move(done), cut_off ? unreached<lock::LeaseCount>() : lock::Outcome<lock::LeaseCount>::success(_cluster.lease(lease)));
  }
  uint64_t watch(lock::Executor executor, std::function<void(const lock::Place&)> changed) override {
    return _cluster.watch(std::move(executor), std::move(changed));
  }
  void unwatch(uint64_t token) override { _cluster.unwatch(token); }

  // While set, this node reaches no majority: nothing is written or read.
  bool cut_off = false;
  // While set, the floor alone is not answered by a majority.
  bool no_floor = false;
  int floor_reads = 0;
  int floor_raises = 0;
  // The next so many changes are made, and answered as in doubt.
  int lose_answers = 0;

  // Changes asked for, and those of tables and leases that were made.
  int changes = 0;
  int made = 0;
  int reads = 0;
  int lease_changes = 0;
  int lease_reads = 0;

 private:
  template <typename Value>
  static lock::Outcome<Value> unreached() {
    return lock::Outcome<Value>::failure(dannan::contract::Fault::unavailable, "no majority");
  }
  template <typename Value>
  static void answer(const lock::Executor& executor, lock::Done<lock::Outcome<Value>> done, lock::Outcome<Value> value) {
    dannan::contract::answer_now<lock::Outcome<Value>>(executor, std::move(done), std::move(value));
  }
  template <typename Value, typename Edit, typename Put>
  void alter(const Value& current, const Edit& edit, const Put& put, const lock::Executor& executor, lock::Done<lock::Outcome<lock::Stands<Value>>> done) {
    using Answer = lock::Outcome<lock::Stands<Value>>;
    if (cut_off) return answer(executor, std::move(done), unreached<lock::Stands<Value>>());
    // Run twice, as the agreement may: an edit that keeps count of its runs shows here.
    edit(current);
    const std::optional<Value> next = edit(current);
    if (!next) return answer(executor, std::move(done), Answer::success({false, current}));
    put(*next);
    ++made;
    if (lose_answers > 0) {
      --lose_answers;
      return answer(executor, std::move(done), Answer::failure(dannan::contract::Fault::failed, "the change may have been made"));
    }
    answer(executor, std::move(done), Answer::success({true, *next}));
  }

  LockCluster& _cluster;
};

// The store of a node that keeps every register of the cluster.
class KeptNamesFake final : public lock::KeptNames {
 public:
  // `cluster` outlives this.
  explicit KeptNamesFake(const LockCluster& cluster) : _cluster(cluster) {}

  void page(data::Bytes after, size_t most, lock::Deadline, lock::Executor executor, lock::Done<lock::Outcome<Page>> done) override {
    ++pages;
    using Answer = lock::Outcome<Page>;
    if (failed) {
      return dannan::contract::answer_now<Answer>(executor, std::move(done), Answer::failure(dannan::contract::Fault::failed, "the store could not be read"));
    }
    Page page;
    size_t given = 0;
    data::Bytes last;
    for (const data::Bytes& name : _cluster.names()) {
      if (!after.empty() && name <= after) continue;
      if (given == most) {
        page.next = last;
        break;
      }
      if (const auto place = lock::place_named(name)) page.places.push_back(*place);
      if (const auto lease = lock::lease_named(name)) page.leases.push_back(*lease);
      last = name;
      ++given;
    }
    dannan::contract::answer_now<Answer>(executor, std::move(done), Answer::success(std::move(page)));
  }

  // While set, the store answers nothing.
  bool failed = false;
  int pages = 0;

 private:
  const LockCluster& _cluster;
};

class FenceFake final : public lock::Fence {
 public:
  void publish(lock::Deadline, lock::Executor executor, lock::Done<lock::Outcome<dagda::heads::HeadClock>> done) override {
    ++publishes;
    using Answer = lock::Outcome<dagda::heads::HeadClock>;
    dannan::contract::answer_now<Answer>(
        executor, std::move(done), cut_off ? Answer::failure(dannan::contract::Fault::unavailable, "no majority holds the head") : Answer::success(_head));
  }
  void reach(const dagda::heads::HeadClock& clock, lock::Deadline, lock::Executor executor, lock::Done<lock::Outcome<>> done) override {
    ++reaches;
    _waits.push_back({clock, std::move(executor), std::move(done)});
    settle();
  }

  // This node's head takes in `clock`.
  void advance(const dagda::heads::HeadClock& clock) {
    for (const auto& [author, sequence] : clock) _head[author] = std::max(_head[author], sequence);
    settle();
  }
  // Every wait for a clock not reached ends, as at its deadline.
  void time_out() {
    for (Wait& wait : std::exchange(_waits, {})) {
      dannan::contract::answer_now<lock::Outcome<>>(wait.executor, std::move(wait.done),
                                                    lock::Outcome<>::failure(dannan::contract::Fault::timed_out, "the head has not come that far"));
    }
  }
  const dagda::heads::HeadClock& head() const { return _head; }
  size_t waiting() const { return _waits.size(); }

  // While set, no majority takes this node's head.
  bool cut_off = false;
  int publishes = 0;
  int reaches = 0;

 private:
  struct Wait {
    dagda::heads::HeadClock clock;
    lock::Executor executor;
    lock::Done<lock::Outcome<>> done;
  };
  bool covers(const dagda::heads::HeadClock& clock) const {
    return std::all_of(clock.begin(), clock.end(), [&](const auto& entry) {
      const auto found = _head.find(entry.first);
      return entry.second == 0 || (found != _head.end() && found->second >= entry.second);
    });
  }
  void settle() {
    std::vector<Wait> still;
    for (Wait& wait : std::exchange(_waits, {})) {
      if (covers(wait.clock)) {
        dannan::contract::answer_now<lock::Outcome<>>(wait.executor, std::move(wait.done), lock::Outcome<>::success());
      } else {
        still.push_back(std::move(wait));
      }
    }
    _waits = std::move(still);
  }

  dagda::heads::HeadClock _head;
  std::vector<Wait> _waits;
};

// The tasks waiting on a TimeFake, run as a test moves it on.
class TasksFake {
 public:
  TasksFake(boost::asio::io_context& io, TimeFake& time) : _io(io), _time(time) {}

  dannan::contract::Schedule schedule() {
    return [this](std::chrono::milliseconds after, std::function<void()> task) { _tasks.emplace(_time.now() + after, std::move(task)); };
  }
  void drain() {
    _io.restart();
    _io.poll();
  }
  // Moves time on, running each task when it is due.
  void pass(std::chrono::milliseconds by) {
    pass_until(by, [] { return false; });
  }
  // The same, stopping between two handlers as soon as `stop` says so. Whether it did.
  bool pass_until(std::chrono::milliseconds by, const std::function<bool()>& stop) {
    const auto end = _time.now() + by;
    const auto stopped = [&] {
      _io.restart();
      while (!stop()) {
        if (_io.poll_one() == 0) return false;
      }
      return true;
    };
    if (stopped()) return true;
    while (!_tasks.empty() && _tasks.begin()->first <= end) {
      const auto due = _tasks.begin()->first;
      auto task = std::move(_tasks.begin()->second);
      _tasks.erase(_tasks.begin());
      if (due > _time.now()) _time.advance(std::chrono::duration_cast<std::chrono::milliseconds>(due - _time.now()));
      task();
      if (stopped()) return true;
    }
    if (end > _time.now()) _time.advance(std::chrono::duration_cast<std::chrono::milliseconds>(end - _time.now()));
    return false;
  }

 private:
  boost::asio::io_context& _io;
  TimeFake& _time;
  std::multimap<dannan::contract::TimePoint, std::function<void()>> _tasks;
};

// One mount's real locks over the fakes above. `tag` tells its leases from another mount's.
struct MountLocks {
  MountLocks(LockCluster& in, TasksFake& tasks, const TimeFake& time, lock::Executor strand, uint8_t tag, lock::Renewal renewal = lock::Renewal::by_timer)
      : cluster(in),
        mount(tag),
        registers(in),
        locks(
            registers, fence, time, tasks.schedule(), [this] { return lease_id(++drawn); },
            [this](const lock::Place& place) {
              if (released) released(place);
            },
            std::move(strand), lock::Timing{}, renewal, dannan::status::ScopedLogger(std::make_shared<dannan::status::NullSink>(), "lock")) {}

  lock::LeaseId lease_id(uint8_t number) const {
    lock::LeaseId id{};
    id[0] = mount;
    id[1] = number;
    return id;
  }
  // Another mount ends this one's lease, as a waiter does. This one learns of it when it next renews.
  void end_lease() { cluster.put_lease(lease_id(drawn), std::nullopt); }

  LockCluster& cluster;
  const uint8_t mount;
  RegistersFake registers;
  FenceFake fence;
  uint8_t drawn = 0;
  // Told of the places nothing is held at any more, when set.
  std::function<void(const lock::Place&)> released;
  lock::RegisterLocks locks;
};

}  // namespace ath::test
