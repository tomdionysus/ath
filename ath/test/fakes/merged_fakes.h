//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// A fake of the merged engine's Heads port (ath/merged/engine.h): one node's head in memory, a
// commit run as Dagda runs a mutation attempt (edit, stamp, advance_clock, apply) on that head, with
// a new dot each commit and the wall clock given. A test may fail the next commits or reads, as a
// space whose heads are not ready, and may hand it a head from elsewhere, as Dagda's reconciler.
// Given a reconfigure, each read and commit first stands on the head it gives, as Dagda's policy
// commit. Thread-safe: one lock around the head and its store.
//
// And a fake of the PrefixClaim port (ath/merged/joining.h): every node's claim on one register in
// memory, as the agreement keeps it, each node given the prefix after the highest it was told of or
// given before, and the same one each time it asks. A test may fail the next claims.
//
// And a seeded draw for a made file's counter (Edit::Draw): splitmix64 from the seed, so a run
// replays, after any values a test lines up first. Thread-safe: one lock.
//
// And a head to start several nodes from: a volume founded by one of them, the others' prefixes
// claimed, for a test that is about neither.

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <initializer_list>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <utility>
#include <vector>

#include "ath/merged/engine.h"
#include "ath/merged/joining.h"
#include "dagda/heads/space.h"
#include "dagda/heads/tree.h"
#include "dannan/contract/thread_safety.h"
#include "dannan/contract/time_source.h"

namespace ath::test {

class HeadsFake final : public merged::Heads {
 public:
  // `head` is the head to start from, its tree in `store`; this node is `self`, its dots by
  // `author`. `wall` outlives the fake.
  HeadsFake(dagda::heads::MemoryTreeNodeStore& store, dagda::heads::State head, dagda::heads::NodeId self, dagda::heads::NodeId author,
            const dannan::contract::WallClock& wall)
      : _store(store), _head(std::move(head)), _self(self), _author(author), _wall(wall) {}

  using Reconfigure = std::function<std::optional<dagda::heads::State>(const dagda::heads::State&)>;

  void read(const std::function<void(const dagda::heads::State& head, const dagda::heads::TreeNodeStore& reader)>& use) override {
    dannan::contract::Lock lock(_mutex);
    if (_failures > 0) {
      --_failures;
      throw std::runtime_error("the heads fake was told to fail");
    }
    reconfigure_locked();
    use(_head, _store);
  }

  void commit(const dagda::heads::MutationFactory& factory) override {
    std::function<void()> first;
    {
      dannan::contract::Lock lock(_mutex);
      first = std::exchange(_before_commit, nullptr);
    }
    if (first) first();
    dannan::contract::Lock lock(_mutex);
    if (_failures > 0) {
      --_failures;
      throw std::runtime_error("the heads fake was told to fail");
    }
    reconfigure_locked();
    const dagda::heads::State parent = _head;
    auto mutation = factory(parent);
    dagda::heads::Record record;
    dagda::heads::HeadFields fields;
    std::optional<dagda::heads::ExternalIdentity> identity;
    dagda::heads::TreePause pause;
    const dagda::heads::MutationContext context{record,   parent, fields, dagda::heads::Dot{_author, _sequence + 1},
                                                identity, _store, _store, static_cast<int64_t>(_wall.unix_us()) * 1000,
                                                pause,    _self};
    // What the mutation throws goes through, and nothing is committed.
    mutation->edit(context);
    mutation->stamp(context);
    mutation->advance_clock(context);
    mutation->apply(context);
    _head = mutation->state();
    ++_sequence;
  }

  // Takes `head` as this node's own, as Dagda's reconciler does with a head that covers it or the
  // merge of the two.
  void adopt(dagda::heads::State head) {
    dannan::contract::Lock lock(_mutex);
    _head = std::move(head);
  }
  // The next commit, once begun, runs `what` first: what happens while it is under way.
  void before_commit(std::function<void()> what) {
    dannan::contract::Lock lock(_mutex);
    _before_commit = std::move(what);
  }
  // The next `count` reads and commits throw, changing nothing.
  void fail_next(int count = 1) {
    dannan::contract::Lock lock(_mutex);
    _failures = count;
  }
  dagda::heads::State head() const {
    dannan::contract::Lock lock(_mutex);
    return _head;
  }
  // Commits made, the policy commits not counted.
  uint64_t commits() const {
    dannan::contract::Lock lock(_mutex);
    return _sequence;
  }
  // Each read and commit from now stands on what `reconfigure` gives, as SpaceSpec::reconfigure.
  void reconfigure_with(Reconfigure reconfigure) {
    dannan::contract::Lock lock(_mutex);
    _reconfigure = std::move(reconfigure);
  }
  // Policy commits made.
  uint64_t policy_commits() const {
    dannan::contract::Lock lock(_mutex);
    return _policy_commits;
  }

 private:
  void reconfigure_locked() DANNAN_REQUIRES(_mutex) {
    if (!_reconfigure) return;
    if (auto next = _reconfigure(_head)) {
      _head = std::move(*next);
      ++_policy_commits;
    }
  }

  mutable dannan::contract::Mutex _mutex;
  // Used under _mutex alone.
  dagda::heads::MemoryTreeNodeStore& _store;
  dagda::heads::State _head DANNAN_GUARDED_BY(_mutex);
  const dagda::heads::NodeId _self;
  const dagda::heads::NodeId _author;
  const dannan::contract::WallClock& _wall;
  uint64_t _sequence DANNAN_GUARDED_BY(_mutex) = 0;
  int _failures DANNAN_GUARDED_BY(_mutex) = 0;
  std::function<void()> _before_commit DANNAN_GUARDED_BY(_mutex);
  Reconfigure _reconfigure DANNAN_GUARDED_BY(_mutex);
  uint64_t _policy_commits DANNAN_GUARDED_BY(_mutex) = 0;
};

// The agreement's register of prefixes, every node's claim on it.
class PrefixRegister {
 public:
  // `node`'s prefix at `index`: the one it was given, or the one after the highest given or
  // `above`; nothing when every prefix is spent.
  std::optional<merged::Prefix> give(const dagda::heads::NodeId& node, uint32_t index, merged::Prefix above) {
    dannan::contract::Lock lock(_mutex);
    if (const auto given = _given.find({node, index}); given != _given.end()) return given->second;
    if (_failures > 0) {
      --_failures;
      throw std::runtime_error("the prefix register was told to fail");
    }
    merged::Prefix highest = std::max(above, _spent_below);
    for (const auto& [claim, prefix] : _given) highest = std::max(highest, prefix);
    if (highest >= merged::prefix_max) return std::nullopt;
    ++_asked;
    return _given[{node, index}] = highest + 1;
  }
  // The next `count` claims not yet given throw, giving nothing.
  void fail_next(int count = 1) {
    dannan::contract::Lock lock(_mutex);
    _failures = count;
  }
  // Every prefix up to `prefix` counts as given: prefix_max spends them all.
  void spend_to(merged::Prefix prefix) {
    dannan::contract::Lock lock(_mutex);
    _spent_below = prefix;
  }
  // Prefixes given.
  uint64_t given() const {
    dannan::contract::Lock lock(_mutex);
    return _asked;
  }

 private:
  mutable dannan::contract::Mutex _mutex;
  std::map<std::pair<dagda::heads::NodeId, uint32_t>, merged::Prefix> _given DANNAN_GUARDED_BY(_mutex);
  int _failures DANNAN_GUARDED_BY(_mutex) = 0;
  merged::Prefix _spent_below DANNAN_GUARDED_BY(_mutex) = 0;
  uint64_t _asked DANNAN_GUARDED_BY(_mutex) = 0;
};

// One node's claim on the register. Counts the claims it made.
class PrefixClaimFake final : public merged::PrefixClaim {
 public:
  // `prefixes` outlives this.
  PrefixClaimFake(PrefixRegister& prefixes, dagda::heads::NodeId self) : _prefixes(prefixes), _self(self) {}

  std::optional<merged::Prefix> claim(uint32_t index, merged::Prefix above) override {
    _claims.fetch_add(1);
    return _prefixes.give(_self, index, above);
  }
  uint64_t claims() const { return _claims.load(); }

 private:
  PrefixRegister& _prefixes;
  const dagda::heads::NodeId _self;
  std::atomic<uint64_t> _claims{0};
};

class DrawFake {
 public:
  explicit DrawFake(uint64_t seed) : _state(seed) {}

  // The next draws give these, in order, before the seeded ones.
  void line_up(std::initializer_list<uint64_t> values) {
    dannan::contract::Lock lock(_mutex);
    _lined.insert(_lined.end(), values.begin(), values.end());
  }
  uint64_t next() {
    dannan::contract::Lock lock(_mutex);
    ++_draws;
    if (!_lined.empty()) {
      const uint64_t value = _lined.front();
      _lined.pop_front();
      return value;
    }
    uint64_t z = (_state += 0x9e3779b97f4a7c15);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9;
    z = (z ^ (z >> 27)) * 0x94d049bb133111eb;
    return z ^ (z >> 31);
  }
  uint64_t draws() const {
    dannan::contract::Lock lock(_mutex);
    return _draws;
  }
  // A draw for an Edit or an engine; this outlives it.
  merged::Edit::Draw draw() {
    return [this] { return next(); };
  }

 private:
  mutable dannan::contract::Mutex _mutex;
  uint64_t _state DANNAN_GUARDED_BY(_mutex);
  std::deque<uint64_t> _lined DANNAN_GUARDED_BY(_mutex);
  uint64_t _draws DANNAN_GUARDED_BY(_mutex) = 0;
};

// The head of a volume the lowest of `nodes` made, once the rest have joined it: prefixes 1..N to
// them in NodeId order. The same nodes, in any order, give the same head.
inline dagda::heads::State joined_head(const merged::Tree& tree, dagda::heads::TreeNodeStore& store, std::vector<merged::NodeId> nodes,
                                       const merged::Edit::Root& root, const merged::Volume& volume, int64_t time_ns) {
  std::sort(nodes.begin(), nodes.end());
  merged::Head head = merged::Codec::head_of(merged::founding(tree, store, nodes.at(0), root, volume, time_ns));
  for (size_t n = 1; n < nodes.size(); ++n) head.prefixes[static_cast<merged::Prefix>(n + 1)] = nodes[n];
  return std::make_shared<const merged::Head>(std::move(head));
}

}  // namespace ath::test
