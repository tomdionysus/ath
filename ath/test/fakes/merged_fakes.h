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
// space whose heads are not ready, and may hand it a head from elsewhere, as Dagda's reconciler. Thread-safe: one lock around the head and its store.

#include <cstdint>
#include <optional>
#include <stdexcept>
#include <utility>

#include "ath/merged/engine.h"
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

  void read(const std::function<void(const dagda::heads::State& head, const dagda::heads::TreeNodeStore& reader)>& use) override {
    dannan::contract::Lock lock(_mutex);
    if (_failures > 0) {
      --_failures;
      throw std::runtime_error("the heads fake was told to fail");
    }
    use(_head, _store);
  }

  void commit(const dagda::heads::MutationFactory& factory) override {
    dannan::contract::Lock lock(_mutex);
    if (_failures > 0) {
      --_failures;
      throw std::runtime_error("the heads fake was told to fail");
    }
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
  // The next `count` reads and commits throw, changing nothing.
  void fail_next(int count = 1) {
    dannan::contract::Lock lock(_mutex);
    _failures = count;
  }
  dagda::heads::State head() const {
    dannan::contract::Lock lock(_mutex);
    return _head;
  }
  // Commits made.
  uint64_t commits() const {
    dannan::contract::Lock lock(_mutex);
    return _sequence;
  }

 private:
  mutable dannan::contract::Mutex _mutex;
  // Used under _mutex alone.
  dagda::heads::MemoryTreeNodeStore& _store;
  dagda::heads::State _head DANNAN_GUARDED_BY(_mutex);
  const dagda::heads::NodeId _self;
  const dagda::heads::NodeId _author;
  const dannan::contract::WallClock& _wall;
  uint64_t _sequence DANNAN_GUARDED_BY(_mutex) = 0;
  int _failures DANNAN_GUARDED_BY(_mutex) = 0;
};

}  // namespace ath::test
