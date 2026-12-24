//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// How the lock registers are named in the cluster's agreement, and the stored form of a lease
// (docs/operations.md M.16; decision 73). A name is a tag byte, then what it names: a file's number and
// generation, or a lease's id. A lease is its version, 1, then its count; one that has ended holds
// nothing at all. A table's own form is Table's.
//
// Plain values. The readers are parsers of untrusted bytes: each takes only what its writer makes.

#include <cstdint>
#include <optional>
#include <span>

#include "ath/data/ports.h"
#include "ath/lock/table.h"
#include "ath/meta/ports.h"

namespace ath::lock {

// `file` is named with its generation, which is never 0.
data::Bytes table_name(const meta::InodeRef& file);
data::Bytes lease_name(const LeaseId& lease);
// The file whose table `name` names; none for a lease's name, or for anything table_name did not make.
std::optional<meta::InodeRef> file_named(std::span<const uint8_t> name);

data::Bytes encode_lease(uint64_t count);
std::optional<uint64_t> decode_lease(std::span<const uint8_t> bytes);

}  // namespace ath::lock
