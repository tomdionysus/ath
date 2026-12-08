//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// The engine's Heads port on the real space: a dagda::heads::Space of the merged SpaceSpec. A read is
// this node's own head (Space::local(), no peer asked) through a node store of its own, made for the
// read, since a store is not shared between threads; a commit is Space::mutate_delta. Thread-safe as
// the space is.

#include "ath/merged/engine.h"
#include "dagda/heads/space.h"

namespace ath::merged {

class SpaceHeads final : public Heads {
 public:
  // `space` outlives this.
  explicit SpaceHeads(dagda::heads::Space& space) : _space(space) {}

  void read(const std::function<void(const dagda::heads::State& head, const dagda::heads::TreeNodeStore& reader)>& use) override;
  void commit(const dagda::heads::MutationFactory& mutation) override;

 private:
  dagda::heads::Space& _space;
};

}  // namespace ath::merged
