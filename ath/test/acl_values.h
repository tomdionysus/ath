//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// The kernel's extended attribute form of a POSIX ACL, written out by hand for the tests, so that
// the code under test is not what makes its own input.

#include <cstdint>
#include <vector>

#include "ath/meta/acl.h"

namespace ath::test {

inline meta::Bytes acl_value(const std::vector<meta::Acl::Entry>& entries) {
  meta::Bytes out{2, 0, 0, 0};
  const auto put = [&out](uint32_t value, int bytes) {
    for (int i = 0; i < bytes; ++i) out.push_back(static_cast<uint8_t>(value >> (8 * i)));
  };
  for (const auto& entry : entries) {
    put(static_cast<uint16_t>(entry.tag), 2);
    put(entry.perm, 2);
    put(entry.id, 4);
  }
  return out;
}

}  // namespace ath::test
