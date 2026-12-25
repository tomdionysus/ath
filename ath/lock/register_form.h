//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// How the lock registers are named in the cluster's agreement, and the stored form of a lease
// (docs/operations.md M.15, M.16; decisions 73, 76). A name is a tag byte, then what it names: a file's
// number and generation; a directory's, then the name of an entry in it; a lease's id; or, for the
// floor, nothing more. A lease is
// its version, 1, then its count; one that has ended holds nothing at all. A table's own form is
// Table's.
//
// Plain values. The readers are parsers of untrusted bytes: each takes only what its writer makes.

#include <cstdint>
#include <optional>
#include <span>

#include "ath/data/ports.h"
#include "ath/lock/ports.h"
#include "ath/lock/table.h"

namespace ath::lock {

// `place` is named with its generation, which is never 0, and its name, if any, is one a directory
// entry may have (meta::check_name).
data::Bytes table_name(const Place& place);
data::Bytes lease_name(const LeaseId& lease);
// The place whose table `name` names; none for a lease's name, or for anything table_name did not make.
std::optional<Place> place_named(std::span<const uint8_t> name);
// The same of lease_name.
std::optional<LeaseId> lease_named(std::span<const uint8_t> name);

data::Bytes encode_lease(uint64_t count);
std::optional<uint64_t> decode_lease(std::span<const uint8_t> bytes);

// The floor's one register, and its form: the version, 1, then the clock.
data::Bytes floor_name();
data::Bytes encode_floor(const dagda::heads::HeadClock& floor);
std::optional<dagda::heads::HeadClock> decode_floor(std::span<const uint8_t> bytes);

}  // namespace ath::lock
