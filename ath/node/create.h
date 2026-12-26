//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// The act that makes a volume (decision 109): its entry in the catalogue, then its first head, on this
// node alone, so that it works on a node cut off from the rest. Cut short between the two it leaves an
// entry with no head, which the same act finishes when given the identity, on the node that made the
// entry and no other: elsewhere a head out of reach looks like one never written, and founding twice
// would give two nodes the prefix 1.

#include <set>
#include <string>

#include "ath/node/making.h"
#include "ath/volume/catalogue.h"
#include "dannan/contract/completion.h"
#include "dannan/contract/thread_safety.h"

namespace ath::node {

// The volumes whose entry this node made and whose head it has not. Durable, and kept with the store, to
// be lost with it; it holds none on a node put back from a copy, whose marks may be older than its heads.
// Blocks on this node's disk alone. Thread-safe.
class Unfinished {
 public:
  virtual ~Unfinished() = default;
  virtual bool holds(const volume::VolumeId& id) const = 0;
  // False when it could not be made durable.
  virtual bool add(const volume::VolumeId& id) = 0;
  virtual bool remove(const volume::VolumeId& id) = 0;
};

// Writes a volume's first head. Thread-safe.
class Founder {
 public:
  using Done = dannan::contract::Done<dannan::contract::Outcome<>>;
  virtual ~Founder() = default;
  // Opens the volume's space on this node with its founding. Answers once a head is durable here, one that
  // was there already included: it is then left as it is. Waits a bounded time for the nodes present, and
  // needs none of them.
  virtual void found(const volume::VolumeId& id, const Making& making, dannan::contract::Deadline deadline, dannan::contract::Executor executor, Done done) = 0;
};

// Thread-safe. What it is given outlives it, and it outlives every answer it owes.
class Create {
 public:
  // On a failure the value carries the volume's identity wherever its entry was made.
  using Done = dannan::contract::Done<dannan::contract::Outcome<volume::Entry>>;

  Create(volume::Catalogue& catalogue, Unfinished& unfinished, Founder& founder) : _catalogue(catalogue), _unfinished(unfinished), _founder(founder) {}
  Create(const Create&) = delete;
  Create& operator=(const Create&) = delete;

  // Makes the volume or, where `making` has an identity, finishes the making of that one. The deadline is each step's: the
  // entry's, then the head's. Refused as `duplicate` when this node knows a volume of that name that
  // has not ended, or is making one; `unavailable` when `making` has an identity this node does not know,
  // whose entry may not have reached it yet.
  void create(const Making& making, dannan::contract::Deadline deadline, dannan::contract::Executor executor, Done done);

 private:
  void found(const Making& making, volume::Entry entry, dannan::contract::Deadline deadline, const dannan::contract::Executor& executor, Done done);
  // Whether `name` was free to be made now, and is taken.
  bool take(const std::string& name) DANNAN_EXCLUDES(_mutex);
  void release(const std::string& name) DANNAN_EXCLUDES(_mutex);

  volume::Catalogue& _catalogue;
  Unfinished& _unfinished;
  Founder& _founder;
  dannan::contract::Mutex _mutex;
  // The names being made now: two acts at once would each find the name free.
  std::set<std::string> _making DANNAN_GUARDED_BY(_mutex);
};

}  // namespace ath::node
