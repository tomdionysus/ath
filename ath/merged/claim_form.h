//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// How a volume's prefix claims are named in the cluster's agreement, and their stored form (M.18). One
// register holds the highest prefix ever given; every claim, a node's prefix at one index, has a
// register of its own, written once. Both hold a prefix: the form's version, 1, then the prefix.
//
// Plain values. The reader is a parser of untrusted bytes: it takes only what the writer makes.

#include <cstdint>
#include <optional>
#include <span>

#include "ath/merged/format.h"

namespace ath::merged {

Bytes highest_prefix_name();
Bytes prefix_claim_name(const NodeId& node, uint32_t index);

// `prefix` is a node's: from 1 to prefix_max.
Bytes encode_claimed_prefix(Prefix prefix);
std::optional<Prefix> decode_claimed_prefix(std::span<const uint8_t> bytes);

}  // namespace ath::merged
