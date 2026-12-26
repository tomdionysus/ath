//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// The real piece store: Dagda's content-addressed objects (dagda::Context::Objects). A put is one
// object, answered once one node has it on disk (M.4), its id the SHA-256 Dagda names it by, given back
// as the opaque object id Ath keeps; a get reads the whole object and answers the range asked for, since
// Dagda reads whole objects. The work class is the frame the object travels in; control moves no
// DATA (law 1), so a control put or get is refused. Dagda posts its answer to the caller's executor
// by the deadline, and this answers there; a refusal known at once is posted too, never made inline.
//
// A put larger than one of Dagda's extents is refused as invalid: cutting a file into pieces that
// fit is Dagda's G1 (decision 33), not this adapter's.
//
// Dagda has no call that waits for the copies of an object already written, so spread is short
// (unavailable) for any piece: an fsync at the spread level fails rather than claim copies nobody saw.

#include "ath/data/ports.h"
#include "dagda/context.h"

namespace ath::adapters {

class ObjectPieceStore final : public data::PieceStore {
 public:
  // `objects` outlives this.
  explicit ObjectPieceStore(dagda::Context::Objects& objects) : _objects(objects) {}

  void put(data::Bytes bytes, dannan::sched::WorkClass work, dannan::contract::Deadline deadline, dannan::contract::Executor executor,
           dannan::contract::Done<dannan::contract::Outcome<data::Bytes>> done) override;
  void spread(std::vector<data::LaidPiece> pieces, dannan::sched::WorkClass work, dannan::contract::Deadline deadline, dannan::contract::Executor executor,
              dannan::contract::Done<dannan::contract::Outcome<dannan::contract::Nothing>> done) override;
  // This node may read any object it holds, so the place is not looked at.
  void get(const data::FilePlace& place, const data::Bytes& object, uint64_t offset, uint64_t length, dannan::sched::WorkClass work,
           dannan::contract::Deadline deadline, dannan::contract::Executor executor,
           dannan::contract::Done<dannan::contract::Outcome<data::Bytes>> done) override;

 private:
  dagda::Context::Objects& _objects;
};

}  // namespace ath::adapters
