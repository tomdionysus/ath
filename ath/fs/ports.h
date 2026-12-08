//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// libath's file-data ports beyond the data layer's (design 4.9): what holds a piece from its write to
// the commit that names it, and what cuts a run of written bytes into pieces.
//
// StagePins is the shape Dagda's staged hold is built to (decision 24): Dagda runs the only collector,
// and a piece written before the commit that names it is held by Dagda, never by a record of Ath's.
// Until Dagda ships the hold, only the fake exists; an unheld piece is safe meanwhile, since no
// collector removes an object younger than its grace.
//
// Cutter stands for Dagda's extent cutting (G1). Until it lands, only the fake exists: Ath writes no
// cutting rule of its own (decision 2).

#include <cstdint>
#include <span>
#include <vector>

#include "ath/data/ports.h"
#include "ath/meta/ports.h"
#include "dannan/contract/completion.h"

namespace ath::fs {

// Holds pieces per session. Every answer is posted to the executor given, never inline, by the
// deadline. Thread-safe; waits on the store's agreement.
class StagePins {
 public:
  using Deadline = dannan::contract::Deadline;
  using Executor = dannan::contract::Executor;
  using Done = dannan::contract::Done<dannan::contract::Outcome<dannan::contract::Nothing>>;

  virtual ~StagePins() = default;

  // Holds `object` for `session` until unstage() or the session's end. Idempotent per pair. refused:
  // the session's bound is reached; not_found: no such object; unavailable or timed_out: nothing
  // changed, or nothing is known.
  virtual void stage(meta::SessionId session, const data::Bytes& object, Deadline deadline, Executor executor, Done done) = 0;
  // Drops the hold, once the commit naming the object is durable. A pair not held succeeds.
  virtual void unstage(meta::SessionId session, const data::Bytes& object, Deadline deadline, Executor executor, Done done) = 0;
};

// Cuts written bytes into pieces. Thread-safe, waits on nothing.
class Cutter {
 public:
  virtual ~Cutter() = default;
  // The pieces' lengths, in order: each at least 1, together `bytes.size()`. Empty for no bytes.
  virtual std::vector<uint64_t> cut(std::span<const uint8_t> bytes) const = 0;
};

}  // namespace ath::fs
