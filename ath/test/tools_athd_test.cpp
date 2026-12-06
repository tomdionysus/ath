//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// The daemon as a process: `athd --version` prints "<name> <version> (dannan x.y.z)" and exits 0
// (Dannan's node-program helper), the version being the one number of the version rule.

#include <gtest/gtest.h>
#include <sys/wait.h>

#include <array>
#include <cstdio>
#include <string>

#include "ath/version.h"
#include "dannan/version.h"

#ifndef ATHD_BINARY
#error "ATHD_BINARY must name the daemon"
#endif

namespace {

struct Ran {
  int status = -1;
  std::string out;
};

Ran run(const std::string& command) {
  Ran ran;
  FILE* pipe = ::popen(command.c_str(), "r");
  if (pipe == nullptr) return ran;
  std::array<char, 512> buffer{};
  for (std::size_t got; (got = std::fread(buffer.data(), 1, buffer.size(), pipe)) > 0;) ran.out.append(buffer.data(), got);
  ran.status = ::pclose(pipe);
  return ran;
}

}  // namespace

TEST(AthdProcess, VersionIsTheOneNumber) {
  const auto ran = run(std::string("'") + ATHD_BINARY + "' --version 2>&1");
  ASSERT_TRUE(WIFEXITED(ran.status)) << ran.out;
  EXPECT_EQ(WEXITSTATUS(ran.status), 0) << ran.out;
  EXPECT_EQ(ran.out, std::string("athd ") + ath::kVersion + " (dannan " + dannan::kVersion + ")\n");
}
