//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// A node's inode prefixes beyond those its founding gave it (decisions 29, 48 and 64). A founder's
// first prefix is in the founding head. A node that founded nothing claims one before it makes
// anything, and any node whose newest prefix is full claims one more: the claim (PrefixClaim, over
// Dannan's agreement) gives it a prefix above every prefix its head holds, the same one each time
// it asks for the same place in its list, and never one given to another node. Joining holds what
// was claimed and its head lacks, and is the space's SpaceSpec::reconfigure: Dagda asks it of each
// head a commit or a read is about to stand on, and it gives back that head with those prefixes
// added, a policy commit (the prefixes are the head's policy bytes). Until the node holds a prefix
// it numbers nothing, and a make is read_only.
//
// Thread-safe: one lock around the prefixes claimed.

#include <cstdint>
#include <optional>
#include <vector>

#include "ath/merged/format.h"
#include "dagda/heads/codec.h"
#include "dannan/contract/thread_safety.h"

namespace ath::merged {

// The claim of this node's prefixes, through Dannan's agreement.
class PrefixClaim {
 public:
  virtual ~PrefixClaim() = default;
  // This node's prefix at `index` in its claims (0 the first): above `above` the first time it is
  // asked, the same one each time after for that index, and never one given to another node or
  // index. Nothing when every prefix is spent. Blocking: the agreement's round trips. Throws when
  // no answer can be had now (no majority of the acceptors answered).
  virtual std::optional<Prefix> claim(uint32_t index, Prefix above) = 0;
};

class Joining {
 public:
  // This node is `self`; `claim` outlives this.
  Joining(NodeId self, PrefixClaim& claim);

  // Whether this node numbers files without asking further: a prefix of its own is in a head it has
  // seen, or is claimed here.
  bool holds() const;
  // Claims this node's first prefix when `head` gives it none and none is claimed yet. Blocking: the
  // claim. Throws what the claim throws, or std::logic_error for a prefix the head gives another node.
  void take(const Head& head);
  // Claims one more prefix, the node's newest in `head` being full (decision 64), unless one claimed
  // is not yet in `head`. False when every prefix is spent. Blocking: the claim. Throws as take does.
  bool extend(const Head& head);
  // SpaceSpec::reconfigure: `head` with every claimed prefix it lacks added and its merge parents
  // cleared, or nothing when it is genesis or lacks none. Throws std::logic_error when `head` gives
  // a claimed prefix to another node.
  std::optional<dagda::heads::State> reconfigure(const dagda::heads::State& head) const;

 private:
  // Claims the prefix at `index` above every one `head` holds, keeping it. False when spent.
  bool claim_next(const Head& head, uint32_t index);
  // Throws std::logic_error when `head` gives `prefix` to a node not this one.
  void check_free(const Head& head, Prefix prefix) const;
  // Whether a claimed prefix is not in `head`.
  bool pending(const Head& head) const DANNAN_REQUIRES(_mutex);

  const NodeId _self;
  PrefixClaim& _claim;
  mutable dannan::contract::Mutex _mutex;
  std::vector<Prefix> _claimed DANNAN_GUARDED_BY(_mutex);
  bool _seen DANNAN_GUARDED_BY(_mutex) = false;
};

}  // namespace ath::merged
