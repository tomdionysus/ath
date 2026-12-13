//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// athd's systemd unit (debian/athd.service). What it proves:
//
//   Decision 32   athd's mount is the node's, seen by every process: the unit gives the service no
//                 mount namespace of its own, in which the mount would stay hidden.
//   The settings  it runs the installed athd with the default settings file, and a refusal of the
//                 settings (exit 2) is not restarted, since a restart cannot mend it.
//   Decision 56   it starts after the clock is synchronised, and wants that but does not require
//                 it: a node with no time sync still starts.

#include <gtest/gtest.h>

#include <algorithm>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include "ath/node/settings.h"

namespace ath {
namespace {

// The unit's keys and their values, in order, comments and section headers left out.
std::multimap<std::string, std::string> read_unit() {
  std::ifstream in(std::string(ATH_SOURCE_DIR) + "/debian/athd.service");
  EXPECT_TRUE(in.good());
  std::multimap<std::string, std::string> out;
  std::string line;
  while (std::getline(in, line)) {
    if (line.empty() || line.front() == '#' || line.front() == ';' || line.front() == '[') continue;
    const auto equals = line.find('=');
    if (equals == std::string::npos) continue;
    out.emplace(line.substr(0, equals), line.substr(equals + 1));
  }
  return out;
}

TEST(PackagingUnit, ItRunsTheInstalledAthdWithTheDefaultSettings) {
  const auto unit = read_unit();
  ASSERT_EQ(unit.count("ExecStart"), 1u);
  EXPECT_EQ(unit.find("ExecStart")->second, std::string("/usr/bin/athd --config ") + node::default_config);
}

TEST(PackagingUnit, ARefusalOfTheSettingsIsNotRestarted) {
  const auto unit = read_unit();
  ASSERT_EQ(unit.count("RestartPreventExitStatus"), 1u);
  EXPECT_EQ(unit.find("RestartPreventExitStatus")->second, "2");
  ASSERT_EQ(unit.count("Restart"), 1u);
  EXPECT_EQ(unit.find("Restart")->second, "on-failure");
}

// The unit's values for `key`, each split into its space-separated words.
std::vector<std::string> words_of(const std::multimap<std::string, std::string>& unit, const std::string& key) {
  std::vector<std::string> out;
  const auto [begin, end] = unit.equal_range(key);
  for (auto it = begin; it != end; ++it) {
    std::istringstream words(it->second);
    for (std::string word; words >> word;) out.push_back(word);
  }
  return out;
}

TEST(PackagingUnit, ItStartsAfterTheClockIsSynchronisedWithoutRequiringIt) {
  const auto unit = read_unit();
  const auto has = [](const std::vector<std::string>& words) { return std::find(words.begin(), words.end(), "time-sync.target") != words.end(); };
  EXPECT_TRUE(has(words_of(unit, "After")));
  EXPECT_TRUE(has(words_of(unit, "Wants")));
  EXPECT_FALSE(has(words_of(unit, "Requires"))) << "a node with no time sync must still start";
  EXPECT_FALSE(has(words_of(unit, "BindsTo")));
}

TEST(PackagingUnit, TheMountIsSeenByEveryProcess) {
  const auto unit = read_unit();
  for (const char* key : {"ProtectSystem", "ProtectHome", "PrivateTmp", "PrivateDevices", "PrivateMounts", "MountFlags", "ReadOnlyPaths", "ReadWritePaths",
                          "InaccessiblePaths", "TemporaryFileSystem", "BindPaths", "RootDirectory"})
    EXPECT_EQ(unit.count(key), 0u) << key << " gives athd a mount namespace of its own";
}

}  // namespace
}  // namespace ath
