//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "ath/client/requests.h"

#include <algorithm>
#include <type_traits>
#include <utility>

namespace ath::client {
namespace {

template <typename T, typename... Kinds>
inline constexpr bool one_of = (std::is_same_v<T, Kinds> || ...);

// Whether `operation` changes nothing. One not listed is taken to change something, a new one too.
bool only_reads(const Operation& operation) {
  return std::visit(
      []<typename T>(const T&) {
        return one_of<T, Getattr, Lookup, Readdir, Readlink, Getxattr, Listxattr, Statfs, Extents, Get, TestLock, LockStands, Spread>;
      },
      operation);
}

}  // namespace

Requests::Admitted Requests::admit(const Request& request, Send send) {
  const auto [at, first] = _slots.try_emplace(request.slot);
  Slot& slot = at->second;
  if (!first) {
    if (request.number < slot.number) return {Turn::past, std::nullopt};
    if (request.number > slot.number) {
      if (slot.running) return {Turn::busy, std::nullopt};
    } else if (slot.running) {
      slot.send = std::move(send);
      return {Turn::running, std::nullopt};
    } else if (slot.answer) {
      return {Turn::answered, slot.answer};
    }
  }
  slot = Slot{request.number, true, !only_reads(request.operation), std::move(send), std::nullopt};
  return {Turn::run, std::nullopt};
}

Requests::Send Requests::finish(uint32_t slot, const Response& answer) {
  const auto at = _slots.find(slot);
  if (at == _slots.end() || !at->second.running || at->second.number != answer.number) return nullptr;
  at->second.running = false;
  if (at->second.keep) at->second.answer = answer;
  return std::exchange(at->second.send, nullptr);
}

size_t Requests::running() const {
  return static_cast<size_t>(std::ranges::count_if(_slots, [](const auto& slot) { return slot.second.running; }));
}

}  // namespace ath::client
