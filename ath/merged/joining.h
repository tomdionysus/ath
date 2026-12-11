//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// A node's inode prefix when it joins a volume after its founding (decision 29, done as decision
// 48). A founder's prefix is in the founding head. A node that founded nothing claims one, once,
// before it makes anything: the claim (PrefixClaim, over Dannan's agreement) gives it a prefix above
// every prefix its head holds, the same one each time it asks and never one given to another node.
// Joining holds what was claimed, and is the space's SpaceSpec::reconfigure: Dagda asks it of each
// head a commit or a read is about to stand on, and it gives back that head with this node's prefix
// added, a policy commit (the prefixes are the head's policy bytes). Until the node holds a prefix
// it numbers nothing, and a make is read_only.
//
// Thread-safe: one lock around the prefix claimed.

#include <cstdint>
#include <optional>

#include "ath/merged/format.h"
#include "dagda/heads/codec.h"
#include "dannan/contract/thread_safety.h"

namespace ath::merged {

// The claim of this node's prefix, through Dannan's agreement.
class PrefixClaim {
 public:
  virtual ~PrefixClaim() = default;
  // This node's prefix: above `above` the first time it is asked, the same one each time after, and
  // never one given to another node. Blocking: the agreement's round trips. Throws when no prefix can
  // be had now (no majority of the acceptors answered, every prefix is spent).
  virtual uint16_t claim(uint16_t above) = 0;
};

class Joining {
 public:
  // This node is `self`; `claim` outlives this.
  Joining(NodeId self, PrefixClaim& claim);

  // Whether this node numbers files without asking further: its prefix is in a head it has seen, or
  // is claimed here.
  bool holds() const;
  // Claims this node's prefix when `head` gives it none and none is claimed yet. Blocking: the
  // claim. Throws what the claim throws, or std::logic_error for a prefix the head gives another node.
  void take(const Head& head);
  // SpaceSpec::reconfigure: `head` with this node's claimed prefix added and its merge parents
  // cleared, or nothing when it is genesis, already gives this node a prefix, or none is claimed.
  // Throws std::logic_error when `head` gives the claimed prefix to another node.
  std::optional<dagda::heads::State> reconfigure(const dagda::heads::State& head) const;

 private:
  // Throws std::logic_error when `head` gives `prefix` to a node not this one.
  void check_free(const Head& head, uint16_t prefix) const;

  const NodeId _self;
  PrefixClaim& _claim;
  mutable dannan::contract::Mutex _mutex;
  std::optional<uint16_t> _claimed DANNAN_GUARDED_BY(_mutex);
  bool _seen DANNAN_GUARDED_BY(_mutex) = false;
};

}  // namespace ath::merged
