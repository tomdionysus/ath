//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//
#include "ath/client/remote_volume.h"

#include <algorithm>
#include <stdexcept>
#include <utility>
#include <variant>

#include "dannan/contract/completion.h"

namespace ath::client {

using dannan::contract::Lock;
using meta::Error;
using meta::InodeRef;

RemoteVolume::RemoteVolume(RemoteSession& session, const Response& begun, size_t kept) : _session(session), _bound(kept) {
  const auto* root = std::get_if<meta::Attr>(&begun.result);
  if (!succeeded(begun) || root == nullptr || begun.proofs.size() != 1) throw std::invalid_argument("the session was not begun with a root and its proof");
  _root = {root->ino, root->generation};
  const Lock lock(_mutex);
  _seen = begun.seen;
  // Pinned for ever.
  _proofs.try_emplace(key_of(_root), Kept{begun.proofs.front(), 1, _recent.end()});
}

RemoteVolume::Ticket RemoteVolume::ask(Operation operation, std::optional<Deadline> deadline, Executor executor, Done<Answer> done, Over over) {
  for (InodeRef* named : inodes_in(operation)) *named = outward(*named);
  const std::vector<InodeRef> named = inodes_of(operation);
  const bool holds = std::holds_alternative<Hold>(operation);
  const bool releases = std::holds_alternative<Release>(operation);
  std::vector<Proof> proofs;
  proofs.reserve(named.size());
  {
    const Lock lock(_mutex);
    for (const InodeRef& ino : named) {
      const std::optional<Proof> proof = use(ino);
      if (!proof) break;
      proofs.push_back(*proof);
    }
    if (holds && proofs.size() == named.size()) add_pin(named.front());
  }
  if (proofs.size() != named.size()) {
    dannan::contract::answer_now<Answer>(executor, std::move(done), Answer{Response{0, Fault::none, Error::stale, {}, {}, {}}, {}, false});
    return 0;
  }

  // What the pin of a hold is to do once `response` is known to be all that comes of the request.
  const auto settle = [this, holds, releases, ino = named.empty() ? InodeRef{} : named.front()](const Response* response) {
    const bool made = response != nullptr && succeeded(*response);
    const bool gone = response != nullptr && response->fault == Fault::none && response->error == Error::stale;
    if ((holds && !made) || (releases && (made || gone))) {
      const Lock lock(_mutex);
      drop_pin(ino);
    }
  };
  return _session.ask(
      std::move(operation), std::move(proofs), deadline, std::move(executor),
      [this, settle, done = std::move(done)](Answer answer) {
        take(answer.response);
        if (!answer.in_doubt) settle(&answer.response);
        done(std::move(answer));
      },
      [this, settle, over = std::move(over)](std::optional<Response> late) {
        if (late) take(*late);
        settle(late ? &*late : nullptr);
        if (over) over(std::move(late));
      });
}

meta::Seen RemoteVolume::seen() const {
  const Lock lock(_mutex);
  return _seen;
}

bool RemoteVolume::pin(InodeRef ino) {
  const Lock lock(_mutex);
  return add_pin(outward(ino));
}

void RemoteVolume::unpin(InodeRef ino) {
  const Lock lock(_mutex);
  drop_pin(outward(ino));
}

void RemoteVolume::take(Response& response) {
  const std::vector<meta::Attr*> given = attributes_in(response.result);
  {
    const Lock lock(_mutex);
    for (const auto& [node, sequence] : response.seen) {
      uint64_t& seen = _seen[node];
      seen = std::max(seen, sequence);
    }
    const size_t proven = std::min(given.size(), response.proofs.size());
    for (size_t i = 0; i < proven; ++i) keep({given[i]->ino, given[i]->generation}, response.proofs[i]);
  }
  for (meta::Attr* attr : given) {
    if (attr->ino == _root.ino && attr->generation == _root.generation) attr->ino = meta::root_ino;
  }
}

std::optional<Proof> RemoteVolume::use(const InodeRef& ino) {
  const auto at = _proofs.find(key_of(ino));
  if (at == _proofs.end()) return std::nullopt;
  if (at->second.pins == 0) _recent.splice(_recent.begin(), _recent, at->second.recent);
  return at->second.proof;
}

void RemoteVolume::keep(const InodeRef& ino, const Proof& proof) {
  const auto [at, added] = _proofs.try_emplace(key_of(ino));
  at->second.proof = proof;
  if (added) {
    at->second.recent = _recent.insert(_recent.begin(), at->first);
    shed();
  } else if (at->second.pins == 0) {
    _recent.splice(_recent.begin(), _recent, at->second.recent);
  }
}

bool RemoteVolume::add_pin(const InodeRef& ino) {
  const auto at = _proofs.find(key_of(ino));
  if (at == _proofs.end()) return false;
  if (at->second.pins++ == 0) _recent.erase(at->second.recent);
  return true;
}

void RemoteVolume::drop_pin(const InodeRef& ino) {
  const auto at = _proofs.find(key_of(ino));
  if (at == _proofs.end() || at->second.pins == 0 || --at->second.pins > 0) return;
  at->second.recent = _recent.insert(_recent.begin(), at->first);
  shed();
}

void RemoteVolume::shed() {
  while (_recent.size() > _bound) {
    _proofs.erase(_recent.back());
    _recent.pop_back();
  }
}

}  // namespace ath::client
