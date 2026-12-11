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
  return _seen || _claimed.has_value();
}

void Joining::take(const Head& head) {
  uint16_t above = 0;
  {
    Lock lock(_mutex);
    if (head.prefixes.contains(_self)) {
      _seen = true;
      return;
    }
    if (_claimed) return;
    for (const auto& [node, prefix] : head.prefixes) above = std::max(above, prefix);
  }
  // Not under the lock: Dagda's reconfigure may ask while the claim waits on the network. Two takes
  // at once ask twice and are given one answer.
  const uint16_t prefix = _claim.claim(above);
  if (prefix == 0) throw std::logic_error("merged joining: the claim gave prefix 0, which is no node's");
  check_free(head, prefix);
  Lock lock(_mutex);
  if (!_claimed) _claimed = prefix;
}

std::optional<dagda::heads::State> Joining::reconfigure(const dagda::heads::State& state) const {
  const Head& head = Codec::head_of(state);
  // Founding writes the first head; genesis is never changed here.
  if (head.floor == 0) return std::nullopt;
  if (head.prefixes.contains(_self)) return std::nullopt;
  std::optional<uint16_t> claimed;
  {
    Lock lock(_mutex);
    claimed = _claimed;
  }
  if (!claimed) return std::nullopt;
  check_free(head, *claimed);
  Head next = head;
  next.prefixes[_self] = *claimed;
  next.merge_parents.clear();
  return std::make_shared<const Head>(std::move(next));
}

void Joining::check_free(const Head& head, uint16_t prefix) const {
  for (const auto& [node, held] : head.prefixes)
    if (held == prefix && node != _self) throw std::logic_error("merged joining: prefix " + std::to_string(prefix) + " is another node's");
}

}  // namespace ath::merged
