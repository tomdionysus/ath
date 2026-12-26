//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "ath/adapters/served_volumes.h"

#include <algorithm>
#include <utility>

namespace ath::adapters {

using dannan::contract::Lock;

void ServedVolumes::serve(const volume::VolumeId& id, std::shared_ptr<const ClientDoor::Volume> volume) {
  {
    const Lock lock(_mutex);
    _volumes[id].swap(volume);
  }
  // What was listed before is let go of here, outside the lock.
}

void ServedVolumes::withdraw(const volume::VolumeId& id) {
  std::shared_ptr<const ClientDoor::Volume> gone;
  const Lock lock(_mutex);
  const auto listed = _volumes.find(id);
  if (listed == _volumes.end()) return;
  gone = std::move(listed->second);
  _volumes.erase(listed);
}

ClientDoor::Found ServedVolumes::find(const volume::VolumeId& id) const {
  const auto entries = _catalogue.list();
  const auto entry = std::ranges::find(entries, id, &volume::Entry::id);
  if (entry != entries.end() && entry->state == volume::State::ended) return {.volume = nullptr, .ended = true};
  const Lock lock(_mutex);
  const auto listed = _volumes.find(id);
  return {.volume = listed == _volumes.end() ? nullptr : listed->second, .ended = false};
}

}  // namespace ath::adapters
