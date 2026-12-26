//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "ath/client/capabilities.h"

#include <algorithm>
#include <stdexcept>
#include <tuple>
#include <utility>

#include "dannan/encoding/base.h"
#include "dannan/net/codec.h"

namespace ath::client {
namespace {

using dannan::contract::Outcome;
using meta::Error;
using meta::Reply;
using Answered = Outcome<Reply<Capability>>;

// Whether there are any, how many, and each: no two lists are written alike, nor run into what follows.
void write(dannan::net::Writer& out, const std::optional<std::set<uint32_t>>& ids) {
  out.u8(ids ? 1 : 0);
  out.u64(ids ? ids->size() : 0);
  if (!ids) return;
  for (const uint32_t id : *ids) out.u32(id);
}

}  // namespace

Capabilities::Capabilities(Services services, dannan::crypto::Secret key, const volume::VolumeId& volume, bool any_user, dannan::status::ScopedLogger log)
    : _services(services), _key(std::move(key)), _volume(volume), _any_user(any_user), _log(std::move(log)) {
  if (_services.mac.size() != std::tuple_size_v<Proof>) throw std::invalid_argument("capabilities need a code of 48 bytes");
  if (_key.size() == 0) throw std::invalid_argument("capabilities need a key");
  if (_volume == volume::VolumeId{}) throw std::invalid_argument("capabilities need the identity of their volume");
}

void Capabilities::issue(Capability terms, const Thumbprint& certificate, Deadline deadline, Executor executor, meta::Answer<Capability> done) {
  const auto refused = [&](Error why) { dannan::contract::answer_now<Answered>(executor, std::move(done), Answered::success(meta::refuse(why))); };
  if (terms.expires_ms <= _services.wall.unix_ms()) return refused(Error::invalid);
  // Nothing here checks mode bits (M.34), so either is root under the directory.
  const bool superuser = !terms.uids || terms.uids->contains(0);
  if (superuser && !_any_user) return refused(Error::not_permitted);

  _services.entropy.fill(terms.id);
  IssuedCapability issued;
  issued.terms = terms;
  issued.certificate = certificate;
  std::ranges::copy(_services.mac.compute(_key.reveal(), proved(terms, certificate)), issued.proof.begin());
  _services.store.issue(std::move(issued), deadline, std::move(executor), [terms = std::move(terms), done = std::move(done)](Outcome<Reply<Nothing>> kept) {
    if (!kept.ok()) return done(Answered::from(kept));
    if (!kept.value.ok()) return done(Answered::success(meta::refuse(kept.value.error)));
    done(Answered::success(Reply<Capability>::success(terms)));
  });
}

void Capabilities::revoke(const CapabilityId& id, Deadline deadline, Executor executor, meta::Answer<Nothing> done) {
  _services.store.revoke(id, deadline, std::move(executor), std::move(done));
}

void Capabilities::admit(const CapabilityId& id, const std::optional<Thumbprint>& certificate, Deadline deadline, Executor executor,
                         meta::Answer<Capability> done) {
  _services.store.find(id, deadline, std::move(executor), [this, id, certificate, done = std::move(done)](Outcome<Reply<IssuedCapability>> found) {
    if (!found.ok()) return done(Answered::from(found));
    IssuedCapability& held = found.value.value;
    // The id asked for is what the proof must be of, whatever the record says of itself.
    held.terms.id = id;
    const char* why = found.value.ok() ? fault(held, certificate) : "there is no such capability";
    if (why == nullptr) return done(Answered::success(Reply<Capability>::success(std::move(held.terms))));
    _log.info("a client may not connect under capability " + dannan::encoding::hex(id) + ": " + why);
    done(Answered::success(meta::refuse(Error::access)));
  });
}

data::Bytes Capabilities::proved(const Capability& terms, const Thumbprint& certificate) const {
  dannan::net::Writer out;
  out.string("ath a client's capability");
  out.fixed(_volume.bytes);
  out.fixed(terms.id);
  out.fixed(certificate);
  out.u64(terms.root.ino);
  out.u64(terms.root.generation);
  out.u8(terms.read_only ? 1 : 0);
  write(out, terms.uids);
  write(out, terms.gids);
  out.u64(terms.expires_ms);
  out.u64(terms.quota.bytes);
  out.u64(terms.quota.inodes);
  return out.take();
}

const char* Capabilities::fault(const IssuedCapability& held, const std::optional<Thumbprint>& certificate) const {
  // First, since nothing else the record says is to be believed without it.
  if (!_services.mac.verify(_key.reveal(), proved(held.terms, held.certificate), held.proof)) return "its proof is not right";
  if (held.revoked) return "it is revoked";
  if (_services.wall.unix_ms() >= held.terms.expires_ms) return "it has ended";
  if (!certificate) return "the client gave no certificate";
  if (*certificate != held.certificate) return "it was issued to another certificate";
  return nullptr;
}

}  // namespace ath::client
