//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// The real piece hash: the plain SHA-256 of a piece's bytes (invariant 8), through Dannan's
// identity::sha256. Replaced by Dannan's crypto::Hash adapter when Ath moves to Dannan 0.15.0.

#include "ath/data/ports.h"

namespace ath::adapters {

class Sha256Hash final : public data::Hash {
 public:
  size_t size() const noexcept override;
  data::Bytes digest(std::span<const uint8_t> data) const override;
};

}  // namespace ath::adapters
