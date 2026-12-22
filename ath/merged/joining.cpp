//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "ath/merged/joining.h"

#include <algorithm>
#include <memory>
#include <stdexcept>
#include <string>

namespace ath::merged {

using dannan::contract::Lock;

Joining::Joining(NodeId self, PrefixClaim& claim) : _self(self), _claim(claim) {}

bool Joining::holds() const {
  Lock lock(_mutex);
  return _seen || !_claimed.empty();
}

void Joining::take(const Head& head) {
  {
    Lock lock(_mutex);
    if (newest_prefix(head, _self) != 0) {
      _seen = true;
      return;
    }
    if (!_claimed.empty()) return;
  }
  (void)claim_next(head, 0);
}

bool Joining::extend(const Head& head) {
  {
    Lock lock(_mutex);
    if (pending(head)) return true;
  }
  return claim_next(head, prefixes_held(head, _self));
}

bool Joining::claim_next(const Head& head, uint32_t index) {
  const Prefix above = head.prefixes.empty() ? 0 : head.prefixes.rbegin()->first;
  // Not under the lock: Dagda's reconfigure may ask while the claim waits on the network. Two claims
  // at once for one index are given one answer.
  const auto prefix = _claim.claim(index, above);
  if (!prefix) return false;
  if (*prefix == 0 || *prefix > prefix_max) throw std::logic_error("merged joining: the claim gave prefix " + std::to_string(*prefix) + ", which is no node's");
  check_free(head, *prefix);
  Lock lock(_mutex);
  if (std::find(_claimed.begin(), _claimed.end(), *prefix) == _claimed.end()) _claimed.push_back(*prefix);
  return true;
}

std::optional<dagda::heads::State> Joining::reconfigure(const dagda::heads::State& state) const {
  const Head& head = Codec::head_of(state);
  // Founding writes the first head; genesis is never changed here.
  if (head.floor == 0) return std::nullopt;
  std::vector<Prefix> claimed;
  {
    Lock lock(_mutex);
    claimed = _claimed;
  }
  Head next = head;
  bool added = false;
  for (const Prefix prefix : claimed) {
    check_free(head, prefix);
    added = next.prefixes.emplace(prefix, _self).second || added;
  }
  if (!added) return std::nullopt;
  next.merge_parents.clear();
  return std::make_shared<const Head>(std::move(next));
}

bool Joining::pending(const Head& head) const {
  for (const Prefix prefix : _claimed)
    if (!head.prefixes.contains(prefix)) return true;
  return false;
}

void Joining::check_free(const Head& head, Prefix prefix) const {
  const auto held = head.prefixes.find(prefix);
  if (held != head.prefixes.end() && held->second != _self) throw std::logic_error("merged joining: prefix " + std::to_string(prefix) + " is another node's");
}

}  // namespace ath::merged
