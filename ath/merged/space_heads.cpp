//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "ath/merged/space_heads.h"

namespace ath::merged {

void SpaceHeads::read(const std::function<void(const dagda::heads::State& head, const dagda::heads::TreeNodeStore& reader)>& use) {
  const dagda::heads::SpaceView view = _space.local();
  const auto reader = _space.reader();
  use(view.state, *reader);
}

void SpaceHeads::commit(const dagda::heads::MutationFactory& mutation) { _space.mutate_delta(mutation); }

}  // namespace ath::merged
