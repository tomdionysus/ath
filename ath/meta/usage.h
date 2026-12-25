//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// What lies under the directories that have quotas on them (decision 100), as a session asks it: how
// much there is, and whether there is room for more.
//
// What a session lets through is held beside the count until the count has it, for every session of
// that directory together, so that two do not each take the last of a quota.

#include <cstdint>
#include <optional>

#include "ath/meta/ports.h"
#include "dannan/contract/completion.h"

namespace ath::meta {

struct Used {
  uint64_t bytes = 0;
  uint64_t inodes = 0;

  bool operator==(const Used&) const = default;
};

// Every member may be called from any thread, and none waits.
class Usage {
 public:
  using Deadline = dannan::contract::Deadline;
  using Executor = dannan::contract::Executor;
  // Names growth that was let through; no two are alike.
  using Hold = uint64_t;

  virtual ~Usage() = default;

  // One more user of the count of `root`, and one fewer. It is kept while it has any.
  virtual void open(InodeRef root) = 0;
  virtual void close(InodeRef root) = 0;

  // Holds `growth` under `root`, unless it would take the usage past `quota`: only what grows is asked
  // of the quota. All is held while `root` is first being counted (decision 100). None for a root that
  // is not open.
  virtual std::optional<Hold> take(InodeRef root, const Quota& quota, const Used& growth) = 0;
  // The change that `hold` was for has been answered: `failed` when it did not happen and will not. One
  // that timed out may yet, so it has not failed. Once for each hold; none is kept after the last close.
  virtual void settle(InodeRef root, Hold hold, bool failed) = 0;

  // What lies under `root` as last counted, without what is held, once it has first been counted.
  // unavailable when the count ends before that, or `root` is not open.
  virtual void used(InodeRef root, Deadline deadline, Executor executor, dannan::contract::Done<dannan::contract::Outcome<Used>> done) = 0;
};

}  // namespace ath::meta
