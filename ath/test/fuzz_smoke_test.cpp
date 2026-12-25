//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// Every parser of untrusted bytes has a fuzz target (CLAUDE.md, "Style"), and each gate runs every
// target over its seeds, their mutations and random noise: a target that throws is a finding.

#include <gtest/gtest.h>

#include <set>
#include <string>

#include "dannan/fuzz/fuzz.h"

namespace ath {
namespace {

TEST(FuzzSmoke, EveryFormatHasATarget) {
  std::set<std::string> names;
  for (const auto& target : dannan::fuzz::targets()) names.insert(target.name);
  EXPECT_TRUE(names.count("client_frames"));
  EXPECT_TRUE(names.count("client_hello"));
  EXPECT_TRUE(names.count("client_message"));
  EXPECT_TRUE(names.count("extent_map"));
  EXPECT_TRUE(names.count("lock_register"));
  EXPECT_TRUE(names.count("lock_table"));
  EXPECT_TRUE(names.count("merged_format"));
  EXPECT_TRUE(names.count("mount_table"));
  EXPECT_TRUE(names.count("posix_acl"));
  EXPECT_TRUE(names.count("prefix_claim"));
}

TEST(FuzzSmoke, EveryTargetSurvivesItsSmoke) {
  for (const auto& target : dannan::fuzz::targets()) {
    SCOPED_TRACE(target.name);
    EXPECT_NO_THROW(EXPECT_GT(dannan::fuzz::smoke(target), 0u));
  }
}

}  // namespace
}  // namespace ath
