//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// The act that ends a volume (decision 109). Its files go with it, so it is asked for by identity and by
// name, and refused where the two do not agree. It is agreed by the cluster, and so refused on a node cut
// off from the rest.

#include <string>

#include "ath/node/create.h"
#include "ath/volume/catalogue.h"
#include "dannan/contract/completion.h"

namespace ath::node {

// Thread-safe. What it is given outlives it, and it outlives every answer it owes.
class End {
 public:
  using Done = dannan::contract::Done<dannan::contract::Outcome<volume::Entry>>;

  End(volume::Catalogue& catalogue, Unfinished& unfinished) : _catalogue(catalogue), _unfinished(unfinished) {}
  End(const End&) = delete;
  End& operator=(const End&) = delete;

  // Ends the volume `id`, which is named `name`. One that has ended already is answered as ended, so the
  // act may be run again after `timed_out`, which is the one fault that leaves the end not known. One this
  // node does not know is `unavailable`, never absent: its entry may not have reached this node yet.
  void end(const volume::VolumeId& id, const std::string& name, dannan::contract::Deadline deadline, dannan::contract::Executor executor, Done done);

 private:
  volume::Catalogue& _catalogue;
  Unfinished& _unfinished;
};

}  // namespace ath::node
