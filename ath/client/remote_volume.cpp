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
  const Lock lock(_mutex);
  root_at(begun);
}

void RemoteVolume::root_at(const Response& begun) {
  const auto* root = std::get_if<meta::Attr>(&begun.result);
  if (!succeeded(begun) || root == nullptr || begun.proofs.size() != 1) throw std::invalid_argument("the session was not begun with a root and its proof");
  _root = {root->ino, root->generation};
  _seen = begun.seen;
  // Pinned for ever.
  _proofs.try_emplace(key_of(_root), Kept{begun.proofs.front(), 1, 0, _recent.end()});
}

void RemoteVolume::founded(const Response& begun, uint64_t founding) {
  const Lock lock(_mutex);
  for (const auto& [key, kept] : _proofs) {
    if (kept.holds > 0) _owed[key == key_of(_root) ? name_of(meta::root_ino) : key] += kept.holds;
  }
  _proofs.clear();
  _recent.clear();
  _founding = founding;
  root_at(begun);
}

uint64_t RemoteVolume::founding() const {
  const Lock lock(_mutex);
  return _founding;
}

RemoteVolume::Ticket RemoteVolume::ask(Operation operation, std::optional<Deadline> deadline, Executor executor, Done<Answer> done, Over over) {
  const bool holds = std::holds_alternative<Hold>(operation);
  const bool releases = std::holds_alternative<Release>(operation);
  // Of the one inode a hold or a release names.
  const Key name = holds || releases ? name_of(inodes_of(operation).front()) : Key{};
  RemoteSession::Proven proven;
  Under under;
  bool owed = false;
  bool stale = false;
  {
    const Lock lock(_mutex);
    under = {_founding, _root};
    proven.founding = _founding;
    owed = releases && pay(name);
    if (!owed) {
      for (InodeRef* named : inodes_in(operation)) *named = outward(*named);
      const std::vector<InodeRef> named = inodes_of(operation);
      proven.proofs.reserve(named.size());
      for (const InodeRef& ino : named) {
        const std::optional<Proof> proof = use(ino);
        if (!proof) break;
        proven.proofs.push_back(*proof);
      }
      stale = proven.proofs.size() != named.size();
      if (holds && !stale) {
        add_pin(named.front());
        ++_proofs.at(key_of(named.front())).holds;
      }
    }
  }
  if (owed || stale) {
    dannan::contract::answer_now<Answer>(executor, std::move(done), Answer{Response{0, Fault::none, owed ? Error::none : Error::stale, {}, {}, {}}, {}, false});
    return 0;
  }

  // What the pin of a hold is to do once `response` is known to be all that comes of the request.
  const auto settle = [this, holds, releases, name, under](const Response* response) {
    const bool made = response != nullptr && succeeded(*response);
    const bool gone = response != nullptr && response->fault == Fault::none && response->error == Error::stale;
    if ((holds && !made) || (releases && (made || gone))) let_go(name, under);
  };
  return _session.ask(
      std::move(operation), std::move(proven), deadline, std::move(executor),
      [this, settle, under, done = std::move(done)](Answer answer) {
        take(answer.response, under);
        if (!answer.in_doubt) settle(&answer.response);
        done(std::move(answer));
      },
      [this, settle, under, over = std::move(over)](std::optional<Response> late) {
        if (late) take(*late, under);
        settle(late ? &*late : nullptr);
        if (over) over(std::move(late));
      });
}

meta::Seen RemoteVolume::seen() const {
  const Lock lock(_mutex);
  return _seen;
}

std::optional<uint64_t> RemoteVolume::pin(InodeRef ino) {
  const Lock lock(_mutex);
  if (!add_pin(outward(ino))) return std::nullopt;
  return _founding;
}

void RemoteVolume::unpin(InodeRef ino, uint64_t founding) {
  const Lock lock(_mutex);
  if (founding == _founding) drop_pin(outward(ino));
}

void RemoteVolume::let_go(const Key& name, const Under& under) {
  const Lock lock(_mutex);
  if (under.founding != _founding) {
    pay(name);
    return;
  }
  const InodeRef ino = outward({name.first, name.second});
  const auto at = _proofs.find(key_of(ino));
  if (at == _proofs.end() || at->second.holds == 0) return;
  --at->second.holds;
  drop_pin(ino);
}

bool RemoteVolume::pay(const Key& name) {
  const auto at = _owed.find(name);
  if (at == _owed.end()) return false;
  if (--at->second == 0) _owed.erase(at);
  return true;
}

void RemoteVolume::take(Response& response, const Under& under) {
  const std::vector<meta::Attr*> given = attributes_in(response.result);
  {
    const Lock lock(_mutex);
    if (under.founding == _founding) {
      for (const auto& [node, sequence] : response.seen) {
        uint64_t& seen = _seen[node];
        seen = std::max(seen, sequence);
      }
      const size_t proven = std::min(given.size(), response.proofs.size());
      for (size_t i = 0; i < proven; ++i) keep({given[i]->ino, given[i]->generation}, response.proofs[i]);
    }
  }
  for (meta::Attr* attr : given) {
    if (attr->ino == under.root.ino && attr->generation == under.root.generation) attr->ino = meta::root_ino;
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
