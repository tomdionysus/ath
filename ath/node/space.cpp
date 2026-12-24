//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "ath/node/space.h"

#include <utility>

#include "ath/merged/engine.h"

namespace ath::node {

std::string space_name(const std::string& volume) { return "ath/volume/" + volume; }

dagda::heads::SpaceSpec space_spec(std::shared_ptr<const MergedParts> parts, const VolumeSettings& volume, merged::Joining& joining) {
  dagda::heads::SpaceSpec spec;
  spec.name = space_name(volume.name);
  // Each part shares the holder, so Dagda holding any of them holds all.
  spec.codec = std::shared_ptr<const dagda::heads::Codec>(parts, &parts->codec);
  spec.merge = std::shared_ptr<const dagda::heads::Merge>(parts, &parts->merge);
  spec.tree = std::shared_ptr<const dagda::heads::TreeShape>(parts, &parts->tree);
  spec.policy = dagda::heads::Policy::every_node();
  spec.magics = merged::replica_magics();
  // M.1: a commit is acknowledged once this node holds it; the merge converges the rest.
  spec.majority = false;
  // Decision 81: a node not told the founders founds nothing, and takes the head from a peer.
  if (!volume.founders.empty()) {
    spec.founding = [parts, founders = volume.founders, root = volume.root, volume_record = merged::Volume{volume.extent_size, volume.limits},
                     founded = volume.founded_ns](dagda::heads::TreeNodeStore& nodes) {
      return merged::founding(parts->tree, nodes, founders, root, volume_record, founded);
    };
  }
  // A node adds the prefixes it claimed to the head it stands on: a policy commit (decisions 48, 64).
  spec.reconfigure = [&joining](const dagda::heads::State& head) { return joining.reconfigure(head); };
  return spec;
}

}  // namespace ath::node
