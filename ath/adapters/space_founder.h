//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// Writes a volume's first head (node::Founder) by opening its heads space with its founding. Opening one
// waits for the nodes present, so it is done on an executor that may wait and never on the caller's.

#include <cstdint>
#include <functional>

#include "ath/node/create.h"
#include "ath/node/space.h"
#include "dannan/contract/completion.h"
#include "dannan/contract/time_source.h"

namespace ath::adapters {

// Thread-safe.
class SpaceFounder : public node::Founder {
 public:
  // Opens the volume's space on this node with the founding and returns once a head is durable here, one that
  // was there already included (node::found). It may wait, a bounded time, and throws when it cannot. It is
  // called again for a volume whose making is being finished, which may be while an earlier call still waits.
  using Open = std::function<void(const volume::VolumeId& id, const node::Founding& founding)>;

  // `self` makes the volumes, with pieces no larger than `extent_size`. `waits` runs what may wait. It, `open`
  // and `wall` outlive every answer owed.
  SpaceFounder(Open open, merged::NodeId self, uint64_t extent_size, const dannan::contract::WallClock& wall, dannan::contract::Executor waits,
               dannan::contract::Schedule schedule);

  // `timed_out` leaves it unknown whether there is a head, unless the deadline passed before the opening began:
  // then nothing is opened.
  void found(const volume::VolumeId& id, const node::Making& making, dannan::contract::Deadline deadline, dannan::contract::Executor executor,
             Done done) override;

 private:
  const Open _open;
  const merged::NodeId _self;
  const uint64_t _extent_size;
  const dannan::contract::WallClock& _wall;
  const dannan::contract::Executor _waits;
  const dannan::contract::Schedule _schedule;
};

}  // namespace ath::adapters
