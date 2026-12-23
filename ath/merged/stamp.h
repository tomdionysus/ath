//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// Who made a change in the merged engine, and when: what a record, a name and each range of a file's
// contents carry, and what a merge decides by. A value: no I/O, no clock.

#include <compare>
#include <cstdint>

#include "dagda/heads/record.h"

namespace ath::merged {

using dagda::heads::Dot;
using dagda::heads::NodeId;

// The commit time on the committing node's bounded clock, the node, and the change's dot. Ordered as
// decision 21 orders changes: by time, the node's id breaking ties, the dot last (two changes of one
// node at one time). A file's own times play no part.
struct Stamp {
  int64_t time = 0;
  NodeId node{};
  Dot dot{};

  auto operator<=>(const Stamp&) const = default;
};

}  // namespace ath::merged
