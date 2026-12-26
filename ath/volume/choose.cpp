//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "ath/volume/choose.h"

namespace ath::volume {

Choice choose(const std::vector<Entry>& volumes, const std::string& name, const std::optional<VolumeId>& id) {
  if (id) {
    for (const auto& volume : volumes) {
      if (volume.id != *id) continue;
      if (volume.state == State::ended) return {std::nullopt, "the volume " + to_string(*id) + " has ended"};
      return {volume, {}};
    }
    return {std::nullopt, "no volume " + to_string(*id) + " is known here"};
  }
  std::vector<Entry> bearing;
  bool ended = false;
  for (const auto& volume : volumes) {
    if (volume.name != name) continue;
    if (volume.state == State::ended)
      ended = true;
    else
      bearing.push_back(volume);
  }
  if (bearing.size() == 1) return {bearing.front(), {}};
  if (bearing.empty()) return {std::nullopt, ended ? "the volume named " + name + " has ended" : "no volume named " + name + " is known here"};
  std::string why = "several volumes are named " + name + ", ask for one by its identity:";
  for (const auto& volume : bearing) why += " " + to_string(volume.id);
  return {std::nullopt, why};
}

}  // namespace ath::volume
