//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "ath/adapters/engine_capabilities.h"

#include <utility>

namespace ath::adapters {

using dannan::contract::Outcome;
using meta::Reply;

void EngineCapabilities::issue(client::IssuedCapability issued, Deadline deadline, Executor executor, meta::Answer<Nothing> done) {
  merged::CapabilityEntry entry;
  entry.certificate = issued.certificate;
  entry.root = issued.terms.root;
  entry.read_only = issued.terms.read_only;
  entry.uids = std::move(issued.terms.uids);
  entry.gids = std::move(issued.terms.gids);
  entry.expires_ms = issued.terms.expires_ms;
  entry.quota = issued.terms.quota;
  entry.proof = issued.proof;
  _engine.issue_capability(issued.terms.id, std::move(entry), deadline, std::move(executor), std::move(done));
}

void EngineCapabilities::revoke(client::CapabilityId id, Deadline deadline, Executor executor, meta::Answer<Nothing> done) {
  _engine.revoke_capability(id, deadline, std::move(executor), std::move(done));
}

void EngineCapabilities::find(client::CapabilityId id, Deadline deadline, Executor executor, meta::Answer<client::IssuedCapability> done) {
  using Found = Outcome<Reply<client::IssuedCapability>>;
  _engine.capability(id, deadline, std::move(executor), [id, done = std::move(done)](Outcome<Reply<merged::CapabilityEntry>> held) {
    if (!held.ok()) return done(Found::from(held));
    if (!held.value.ok()) return done(Found::success(meta::refuse(held.value.error)));
    merged::CapabilityEntry& entry = held.value.value;
    client::IssuedCapability out;
    out.terms.id = id;
    out.terms.root = entry.root;
    out.terms.read_only = entry.read_only;
    out.terms.uids = std::move(entry.uids);
    out.terms.gids = std::move(entry.gids);
    out.terms.expires_ms = entry.expires_ms;
    out.terms.quota = entry.quota;
    out.certificate = entry.certificate;
    out.proof = entry.proof;
    out.revoked = entry.revoked;
    done(Found::success(Reply<client::IssuedCapability>::success(std::move(out))));
  });
}

}  // namespace ath::adapters
