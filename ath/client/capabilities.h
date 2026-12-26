//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// The capabilities a volume has given its clients (design 4.3): issued and revoked on any store node
// that serves clients, and asked for at the start of a client's session.
//
// A capability is kept in the volume's metadata, which nodes without the cluster's key also write. So
// each carries a proof: a code over the volume's identity, its id and all its terms, by a key only the nodes that
// serve clients hold. One that such a node made up, altered, or copied from another id or volume
// gives a client nothing.
//
// A client is told only that it may not connect. Why is for this node's log.

#include <array>
#include <cstdint>
#include <optional>

#include "ath/client/capability.h"
#include "ath/client/message.h"
#include "ath/meta/ports.h"
#include "ath/volume/catalogue.h"
#include "dannan/contract/completion.h"
#include "dannan/contract/time_source.h"
#include "dannan/crypto/algorithm.h"
#include "dannan/crypto/ports.h"
#include "dannan/status/log.h"

namespace ath::client {

// The SHA-256 of a client's certificate.
using Thumbprint = std::array<uint8_t, 32>;

// A capability as the volume keeps it.
struct IssuedCapability {
  Capability terms;
  // The one client that may use it.
  Thumbprint certificate{};
  Proof proof{};
  bool revoked = false;
};

// Where a volume keeps its capabilities. Thread-safe; each answer is posted to the executor given, by
// the deadline.
class CapabilityStore {
 public:
  using Deadline = dannan::contract::Deadline;
  using Executor = dannan::contract::Executor;
  using Nothing = dannan::contract::Nothing;

  virtual ~CapabilityStore() = default;

  // Keeps a new one, not revoked: exists for an id there is, invalid for one that cannot be kept, and
  // stale or not_directory for a root that is not that directory.
  virtual void issue(IssuedCapability issued, Deadline deadline, Executor executor, meta::Answer<Nothing> done) = 0;
  // Revokes one for good: no_entry when there is none.
  virtual void revoke(CapabilityId id, Deadline deadline, Executor executor, meta::Answer<Nothing> done) = 0;
  // The one kept under `id`, revoked or ended though it may be: no_entry when there is none.
  virtual void find(CapabilityId id, Deadline deadline, Executor executor, meta::Answer<IssuedCapability> done) = 0;
};

// Thread-safe: nothing changes after construction. It waits on the store alone.
class Capabilities {
 public:
  using Deadline = CapabilityStore::Deadline;
  using Executor = CapabilityStore::Executor;
  using Nothing = CapabilityStore::Nothing;

  struct Services {
    CapabilityStore& store;
    const dannan::crypto::Mac& mac;
    dannan::crypto::Entropy& entropy;
    const dannan::contract::WallClock& wall;
  };

  // `key` is the cluster's for this volume's capabilities and for nothing else. `any_user` says whether
  // this node issues one that is root under its directory. The services, and this, outlive every call.
  // Throws std::invalid_argument for a mac whose tag is not a Proof's size, an empty key or
  // the identity of all zeros.
  Capabilities(Services services, dannan::crypto::Secret key, const volume::VolumeId& volume, bool any_user, dannan::status::ScopedLogger log);

  // Issues a capability of these terms, under an id drawn here whatever `terms` says, to the client with
  // `certificate`, and answers it. invalid for one that never ends or has ended; not_permitted for one
  // that allows any user, or user 0, where this node may not issue it; else as the store answers.
  void issue(Capability terms, const Thumbprint& certificate, Deadline deadline, Executor executor, meta::Answer<Capability> done);
  // As the store's.
  void revoke(const CapabilityId& id, Deadline deadline, Executor executor, meta::Answer<Nothing> done);

  // What the client whose connection has `certificate`, if any, may do under the capability `id`:
  // access, whatever is wrong, when there is none, its proof is not right, it is revoked or has ended,
  // or it is another client's. A store that cannot answer is a fault, and refuses nobody.
  void admit(const CapabilityId& id, const std::optional<Thumbprint>& certificate, Deadline deadline, Executor executor, meta::Answer<Capability> done);

 private:
  // What a capability's proof is a code over.
  data::Bytes proved(const Capability& terms, const Thumbprint& certificate) const;
  // Why `held` gives the client nothing, or null when it stands.
  const char* fault(const IssuedCapability& held, const std::optional<Thumbprint>& certificate) const;

  const Services _services;
  const dannan::crypto::Secret _key;
  const volume::VolumeId _volume;
  const bool _any_user;
  const dannan::status::ScopedLogger _log;
};

}  // namespace ath::client
