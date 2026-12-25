//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// What a client may do (design 4.3), and the part of it that a request alone shows it to break: a
// change under a read-only capability, a user or group it may not act as, and a capability that has
// expired. The store node asks this of every request before anything else sees it. Whether an inode
// lies in the subtree is the service's to find out, since that takes the engine.
//
// Mode bits are not checked here: the client's kernel checks them (C.4). So a client that may act as
// any user is root within its subtree, whatever its kernel says.
//
// Plain values: no I/O, and the time is given.

#include <array>
#include <cstdint>
#include <optional>
#include <set>

#include "ath/client/message.h"
#include "ath/meta/ports.h"

namespace ath::client {

// A capability's name, drawn at random when it is issued. What a client is given under one is no use
// under another (ath/client/handles.h).
using CapabilityId = std::array<uint8_t, 16>;

struct Capability {
  CapabilityId id{};
  // The directory the client sees as its root.
  meta::InodeRef root = meta::root_ino;
  bool read_only = false;
  // The users and the groups it may act as; none for any.
  std::optional<std::set<uint32_t>> uids;
  std::optional<std::set<uint32_t>> gids;
  // When it ends, in milliseconds since the Unix epoch.
  uint64_t expires_ms = 0;
  // The most that may lie under the root, whoever put it there, before this client's writes are refused.
  meta::Quota quota;
};

// Why `capability` does not allow `operation` at `now_ms`, or none when nothing in the request itself
// is against it: read_only for a change under a read-only one, and access for all else.
meta::Error refusal(const Capability& capability, const Operation& operation, uint64_t now_ms);

}  // namespace ath::client
