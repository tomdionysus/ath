//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// Which inodes a client may name (design 4.3): those a store node has given it. An answer that gives
// a client an inode carries a proof of it, and a request that names one is refused as stale without
// that proof, before the engine is asked. So a client reaches nothing by guessing a number.
//
// A proof is a code over the inode, its generation and the capability it was given under, by a key
// every store node of the cluster has and no client does. So one store node takes what another gave,
// none of them remembers anything, and one client's proofs are no use to another. A proof does not
// say that the inode is still in the subtree, or that it exists: those are the service's to find out.
//
// Thread-safe: nothing changes after construction, and nothing here waits.

#include "ath/client/capability.h"
#include "ath/client/message.h"
#include "ath/meta/ports.h"
#include "dannan/crypto/algorithm.h"
#include "dannan/crypto/ports.h"

namespace ath::client {

class Handles {
 public:
  // `key` is the cluster's for this volume and for nothing else. `mac` outlives this.
  // Throws std::invalid_argument for a mac whose tag is not a Proof's size, or an empty key.
  Handles(const dannan::crypto::Mac& mac, dannan::crypto::Secret key);

  // Gives `answer` the proof of each inode it names, to a client under `capability`.
  void prove(const CapabilityId& capability, Response& answer) const;
  // Whether `request` carries the proof of every inode it names, given under `capability`. Never for
  // an inode with no generation, which would name whatever file has the number.
  bool proven(const CapabilityId& capability, const Request& request) const;

  // The same for the lease `holder`'s locks are under, given to one session: a client that could name
  // any lease could take another's locks. A proof of a lease is never one of an inode.
  ProvenLease prove(const CapabilityId& capability, const SessionToken& session, const lock::Holder& holder, const lock::LeaseId& lease) const;
  bool proven(const CapabilityId& capability, const SessionToken& session, const lock::Holder& holder, const ProvenLease& under) const;

 private:
  const dannan::crypto::Mac& _mac;
  const dannan::crypto::Secret _key;
};

}  // namespace ath::client
