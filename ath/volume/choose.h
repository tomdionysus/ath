//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// Which volume a mount, a client or a command means, given a name or an identity.

#include <optional>
#include <string>
#include <vector>

#include "ath/volume/catalogue.h"

namespace ath::volume {

struct Choice {
  std::optional<Entry> entry;
  // Why there is none, for a person.
  std::string why;
};

// The volume of `volumes` that `id` names or, without one, the only one named `name` that has not
// ended. None where several bear the name: the reason gives their identities, so that one can be asked for.
Choice choose(const std::vector<Entry>& volumes, const std::string& name, const std::optional<VolumeId>& id);

}  // namespace ath::volume
