//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "ath/adapters/space_founder.h"

#include <boost/asio/post.hpp>
#include <exception>
#include <string>
#include <utility>

namespace ath::adapters {

using dannan::contract::Completion;
using dannan::contract::Fault;
using dannan::contract::Outcome;

SpaceFounder::SpaceFounder(Open open, merged::NodeId self, uint64_t extent_size, const dannan::contract::WallClock& wall, dannan::contract::Executor waits,
                           dannan::contract::Schedule schedule)
    : _open(std::move(open)), _self(self), _extent_size(extent_size), _wall(wall), _waits(std::move(waits)), _schedule(std::move(schedule)) {}

void SpaceFounder::found(const volume::VolumeId& id, const node::Making& making, dannan::contract::Deadline deadline, dannan::contract::Executor executor,
                         Done done) {
  auto completion = Completion<Outcome<>>::start(
      deadline, std::move(executor), std::move(done),
      [id] { return Outcome<>::failure(Fault::timed_out, "volume " + to_string(id) + " had no head on this node in time"); }, _schedule);
  node::Founding founding;
  founding.maker = _self;
  founding.root = making.root;
  founding.record = merged::Volume(_extent_size, making.limits);
  boost::asio::post(_waits, [this, id, founding, completion]() mutable {
    // Nobody is told of a head written now, and its volume may have been ended since.
    if (completion->answered()) return;
    founding.time_ns = static_cast<int64_t>(_wall.unix_us()) * 1000;
    try {
      _open(id, founding);
    } catch (const std::exception& error) {
      return completion->finish(Outcome<>::failure(Fault::failed, "volume " + to_string(id) + " could not be founded: " + error.what()));
    }
    completion->finish(Outcome<>::success());
  });
}

}  // namespace ath::adapters
