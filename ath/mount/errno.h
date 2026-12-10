//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// The errno the kernel is given for an engine's refusal (ath/meta/ports.h). The map is total: every
// meta::Error has its number, and none is ever answered as success. ENODATA is ENOATTR where the
// platform has no ENODATA for extended attributes (macOS).

#include "ath/meta/ports.h"

namespace ath::mount {

int errno_of(meta::Error error) noexcept;

}  // namespace ath::mount
