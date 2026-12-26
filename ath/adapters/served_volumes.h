//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// The volumes this node serves its clients, as the door asks for them (ath/adapters/client_door.h). Whoever
// starts serving a volume lists it, and withdraws it before stopping. One whose end the catalogue holds is
// answered as ended whatever is listed, so a client is refused from the moment the end is agreed.

#include <map>
#include <memory>

#include "ath/adapters/client_door.h"
#include "ath/volume/catalogue.h"
#include "dannan/contract/thread_safety.h"

namespace ath::adapters {

// Thread-safe. No call waits.
class ServedVolumes {
 public:
  // `catalogue` outlives this.
  explicit ServedVolumes(const volume::Catalogue& catalogue) : _catalogue(catalogue) {}
  ServedVolumes(const ServedVolumes&) = delete;
  ServedVolumes& operator=(const ServedVolumes&) = delete;

  // Lists the volume, in place of what was listed for it.
  void serve(const volume::VolumeId& id, std::shared_ptr<const ClientDoor::Volume> volume) DANNAN_EXCLUDES(_mutex);
  // Nothing, where it is not listed. The door may still hold the volume for a client on its way in.
  void withdraw(const volume::VolumeId& id) DANNAN_EXCLUDES(_mutex);
  // The door's Find.
  ClientDoor::Found find(const volume::VolumeId& id) const DANNAN_EXCLUDES(_mutex);

 private:
  const volume::Catalogue& _catalogue;
  mutable dannan::contract::Mutex _mutex;
  std::map<volume::VolumeId, std::shared_ptr<const ClientDoor::Volume>> _volumes DANNAN_GUARDED_BY(_mutex);
};

}  // namespace ath::adapters
