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

std::string space_name(const volume::VolumeId& id) { return "ath/volume/" + dagda::domain::to_string(id); }

dagda::heads::SpaceSpec space_spec(std::shared_ptr<const MergedParts> parts, const volume::VolumeId& id, const std::optional<Founding>& founding,
                                   merged::Joining& joining) {
  dagda::heads::SpaceSpec spec;
  spec.name = space_name(id);
  // Each part shares the holder, so Dagda holding any of them holds all.
  spec.codec = std::shared_ptr<const dagda::heads::Codec>(parts, &parts->codec);
  spec.merge = std::shared_ptr<const dagda::heads::Merge>(parts, &parts->merge);
  spec.tree = std::shared_ptr<const dagda::heads::TreeShape>(parts, &parts->tree);
  spec.policy = dagda::heads::Policy::every_node();
  spec.magics = merged::replica_magics();
  // M.1: a commit is acknowledged once this node holds it; the merge converges the rest.
  spec.majority = false;
  // Decision 109: a node that did not make the volume founds nothing, and takes the head from a peer.
  if (founding) {
    spec.founding = [parts, made = *founding](dagda::heads::TreeNodeStore& nodes) {
      return merged::founding(parts->tree, nodes, made.maker, made.root, made.record, made.time_ns);
    };
  }
  // A node adds the prefixes it claimed to the head it stands on: a policy commit (decisions 48, 64).
  spec.reconfigure = [&joining](const dagda::heads::State& head) { return joining.reconfigure(head); };
  return spec;
}

void found(dagda::heads::Space& space) { (void)space.converged(); }

}  // namespace ath::node
