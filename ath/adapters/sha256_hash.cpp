//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "ath/adapters/sha256_hash.h"

#include "dannan/identity/crypto.h"

namespace ath::adapters {

size_t Sha256Hash::size() const noexcept { return data::piece_name_size; }

data::Bytes Sha256Hash::digest(std::span<const uint8_t> data) const {
  const auto hash = dannan::identity::sha256(data);
  return data::Bytes(hash.bytes.begin(), hash.bytes.end());
}

}  // namespace ath::adapters
