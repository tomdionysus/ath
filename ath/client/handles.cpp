//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "ath/client/handles.h"

#include <algorithm>
#include <stdexcept>
#include <tuple>
#include <utility>
#include <vector>

#include "dannan/net/codec.h"

namespace ath::client {
namespace {

// What a proof is a code over: every field of one width, so no two inodes are written alike.
data::Bytes proved(const CapabilityId& capability, const meta::InodeRef& ino) {
  dannan::net::Writer out;
  out.fixed(capability);
  out.u64(ino.ino);
  out.u64(ino.generation);
  return out.take();
}

// The same for a lease. Longer than an inode's by its label alone, so never the same bytes.
data::Bytes proved(const CapabilityId& capability, const SessionToken& session, const lock::Holder& holder, const lock::LeaseId& lease) {
  dannan::net::Writer out;
  out.string("ath a session's lease on its locks");
  out.fixed(capability);
  out.fixed(session);
  out.u8(static_cast<uint8_t>(holder.kind));
  out.u64(holder.id);
  out.fixed(lease);
  return out.take();
}

}  // namespace

Handles::Handles(const dannan::crypto::Mac& mac, dannan::crypto::Secret key) : _mac(mac), _key(std::move(key)) {
  if (_mac.size() != std::tuple_size_v<Proof>) throw std::invalid_argument("a client's proofs need a code of 48 bytes");
  if (_key.size() == 0) throw std::invalid_argument("a client's proofs need a key");
}

void Handles::prove(const CapabilityId& capability, Response& answer) const {
  answer.proofs.clear();
  for (const meta::InodeRef& ino : inodes_of(answer.result)) {
    const auto tag = _mac.compute(_key.reveal(), proved(capability, ino));
    std::ranges::copy(tag, answer.proofs.emplace_back().begin());
  }
}

bool Handles::proven(const CapabilityId& capability, const Request& request) const {
  const std::vector<meta::InodeRef> inodes = inodes_of(request.operation);
  return std::ranges::equal(inodes, request.proofs, [&](const meta::InodeRef& ino, const Proof& proof) {
    return ino.generation != 0 && _mac.verify(_key.reveal(), proved(capability, ino), proof);
  });
}

ProvenLease Handles::prove(const CapabilityId& capability, const SessionToken& session, const lock::Holder& holder, const lock::LeaseId& lease) const {
  ProvenLease out;
  out.lease = lease;
  std::ranges::copy(_mac.compute(_key.reveal(), proved(capability, session, holder, lease)), out.proof.begin());
  return out;
}

bool Handles::proven(const CapabilityId& capability, const SessionToken& session, const lock::Holder& holder, const ProvenLease& under) const {
  return _mac.verify(_key.reveal(), proved(capability, session, holder, under.lease), under.proof);
}

}  // namespace ath::client
