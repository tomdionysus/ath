//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// A volume's Dagda heads space (decision 28): the SpaceSpec athd opens it with, its codec, merge,
// magics and tree the merged engine's, every node of every volume alike, and its founding the
// volume's settings, so founders configured alike build one head (decision 29); a node not told the founders has no
// founding and takes the head from a peer (decision 81). Plain values: the
// parts are held together, since the codec and the merge read through the tree and the tree through
// its values, and the spec keeps them alive as long as Dagda holds it.

#include <memory>
#include <string>

#include "ath/merged/format.h"
#include "ath/merged/joining.h"
#include "ath/merged/merge.h"
#include "ath/node/settings.h"
#include "dagda/heads/space.h"

namespace ath::node {

// The merged engine's parts, built once and shared by the spec and the engine.
struct MergedParts {
  MergedParts() : tree(values, merged::tree_form()), codec(tree), merge(tree) {}
  MergedParts(const MergedParts&) = delete;
  MergedParts& operator=(const MergedParts&) = delete;

  const merged::Values values;
  const merged::Tree tree;
  const merged::Codec codec;
  const merged::Merge merge;
};

// The space's name for the volume: "ath/volume/<name>".
std::string space_name(const std::string& volume);

// The space of `volume`, its parts `parts`. Every node of a cluster is given the same spec but its
// founding, which only a node told the founders has, and its reconfigure, this node's `joining`
// (decision 48), which outlives every space opened with it.
dagda::heads::SpaceSpec space_spec(std::shared_ptr<const MergedParts> parts, const VolumeSettings& volume, merged::Joining& joining);

}  // namespace ath::node
