//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// A volume's Dagda heads space (decision 28): the SpaceSpec athd opens it with, named by the volume's
// identity, its codec, merge, magics and tree the merged engine's, every node of every volume alike.
// Only the node that makes the volume founds it (decision 109); every other takes the head from a
// peer. Plain values: the parts are held together, since the codec and the merge read through the tree
// and the tree through its values, and the spec keeps them alive as long as Dagda holds it.

#include <cstdint>
#include <memory>
#include <optional>
#include <string>

#include "ath/merged/edit.h"
#include "ath/merged/format.h"
#include "ath/merged/joining.h"
#include "ath/merged/merge.h"
#include "ath/volume/catalogue.h"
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

// What the making of a volume writes: this node, the root directory, the volume's record and the time.
struct Founding {
  merged::NodeId maker;
  merged::Edit::Root root;
  merged::Volume record;
  int64_t time_ns = 0;
};

// The space's name for the volume: "ath/volume/" and its identity, 32 hex digits.
std::string space_name(const volume::VolumeId& id);

// The space of the volume `id`, its parts `parts`. Every node of a cluster is given the same spec but
// its founding, given on the volume's maker alone, and its reconfigure, this node's `joining`
// (decision 48), which outlives every space opened with it.
dagda::heads::SpaceSpec space_spec(std::shared_ptr<const MergedParts> parts, const volume::VolumeId& id, const std::optional<Founding>& founding,
                                   merged::Joining& joining);

// Founds the volume in `space`, opened with its founding: returns once this node holds the head, and
// leaves a head that is there as it is. Dagda's maintenance founds only on the lowest node id present,
// so the maker founds by this call. Waits for the peers present, a bounded time, and needs none of them.
// Call it from a thread that may wait. Throws what Space::converged() does.
void found(dagda::heads::Space& space);

}  // namespace ath::node
