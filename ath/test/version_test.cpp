//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// The version rule: the tag, project(ath VERSION) and what the library reports are one number,
// x.y.z.

#include "ath/version.h"

#include <gtest/gtest.h>

#include <string>

TEST(Version, LibraryMatchesHeaders) { EXPECT_EQ(std::string(ath::library_version()), std::string(ath::kVersion)); }

TEST(Version, IsSemver) {
  EXPECT_EQ(std::string(ath::kVersion),
            std::to_string(ath::kVersionMajor) + "." + std::to_string(ath::kVersionMinor) + "." + std::to_string(ath::kVersionPatch));
}
