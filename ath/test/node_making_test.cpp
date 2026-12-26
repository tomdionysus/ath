//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// The arguments of `ath volume create` (ath/node/making.h). What it proves:
//
//   Decision 109  a volume is made with one name, a short lowercase label, and its arguments come from
//                 the command line alone: a variable is not read and a file is refused.
//   Decision 111  the identity of a making cut short is given to finish it, and is 32 hex digits.
//   M.26          the filesystem's limits default to Part 1's and are set within their least and most.
//   Decision 32   the root is root-owned 0755 unless set, its mode octal permission bits.

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <vector>

#include "ath/node/making.h"

namespace ath::node {
namespace {

namespace config = dannan::config;

// Answers every variable with a value no argument takes, so one that is read is refused.
class HostileEnvironment : public config::Environment {
 public:
  std::optional<std::string> get(const std::string&) const override { return "not-a-value"; }
};

const HostileEnvironment hostile_environment;

Making made(const std::vector<std::string>& arguments) { return making(making_reader(hostile_environment).read(arguments)); }

// The volume "shared", then `more`.
std::vector<std::string> shared(std::vector<std::string> more = {}) {
  std::vector<std::string> out{"shared"};
  out.insert(out.end(), more.begin(), more.end());
  return out;
}

TEST(NodeMaking, OneNameIsRequired) {
  EXPECT_EQ(made(shared()).name, "shared");
  EXPECT_THROW((void)made({}), config::ConfigError);
  EXPECT_THROW((void)made({"shared", "apt"}), config::ConfigError);
}

TEST(NodeMaking, AVolumeNameIsAShortLowercaseLabel) {
  EXPECT_TRUE(valid_volume_name("shared"));
  EXPECT_TRUE(valid_volume_name("a"));
  EXPECT_TRUE(valid_volume_name("apt-2"));
  EXPECT_TRUE(valid_volume_name(std::string(63, 'v')));
  EXPECT_FALSE(valid_volume_name(""));
  EXPECT_FALSE(valid_volume_name(std::string(64, 'v')));
  EXPECT_FALSE(valid_volume_name("Shared"));
  EXPECT_FALSE(valid_volume_name("-apt"));
  EXPECT_FALSE(valid_volume_name("apt-"));
  EXPECT_FALSE(valid_volume_name("a/b"));
  EXPECT_FALSE(valid_volume_name("a.b"));
  EXPECT_FALSE(valid_volume_name(".."));
  EXPECT_THROW((void)made({"a/b"}), config::ConfigError);
}

TEST(NodeMaking, AnIdentityIsGivenToFinishAMakingAndIs32HexDigits) {  // Decision 111
  EXPECT_FALSE(made(shared()).id);
  const std::string text = "00112233445566778899aabbccddeeff";
  const auto id = made(shared({"--id", text})).id;
  ASSERT_TRUE(id);
  EXPECT_EQ(to_string(*id), text);
  for (const auto& refused : {std::string(), text.substr(1), text + "0", "g" + text.substr(1)})
    EXPECT_THROW((void)made(shared({"--id", refused})), config::ConfigError) << refused;
}

TEST(NodeMaking, AFileIsRefused) {
  const auto directory = std::filesystem::path(DANNAN_TEST_TEMP_ROOT) / "node_making";
  std::filesystem::create_directories(directory);
  const auto file = directory / "config.yaml";
  std::ofstream(file) << "name_max: 200\n";
  EXPECT_THROW((void)made(shared({"--config", file.string()})), config::ConfigError);
}

TEST(NodeMaking, TheLimitsDefaultToPart1sAndAreSetWithinTheirBounds) {  // M.26
  EXPECT_EQ(made(shared()).limits, meta::Limits{});
  const auto least = made(shared({"--name-max", "14", "--symlink-max", "255", "--xattr-value-max", "1", "--link-max", "8"}));
  EXPECT_EQ(least.limits, (meta::Limits{14, 255, 1, 8}));
  const auto most = made(shared({"--name-max", "255", "--symlink-max", "4095", "--xattr-value-max", "65536", "--link-max", "4294967295"}));
  EXPECT_EQ(most.limits, (meta::Limits{255, 4095, 65536, 0xffffffff}));
  const std::vector<std::vector<std::string>> refused{{"--name-max", "13"},      {"--name-max", "256"},       {"--symlink-max", "254"},
                                                      {"--symlink-max", "4096"}, {"--xattr-value-max", "0"},  {"--xattr-value-max", "65537"},
                                                      {"--link-max", "7"},       {"--link-max", "4294967296"}};
  for (const auto& argument : refused) EXPECT_THROW((void)made(shared(argument)), config::ConfigError) << argument[0] << " " << argument[1];
}

TEST(NodeMaking, TheRootIsRootOwned0755UnlessSetAndItsModeIsOctal) {
  const auto defaults = made(shared());
  EXPECT_EQ(defaults.root.uid, 0u);
  EXPECT_EQ(defaults.root.gid, 0u);
  EXPECT_EQ(defaults.root.mode, 0755u);
  const auto set = made(shared({"--root-uid", "990", "--root-gid", "991", "--root-mode", "0750"}));
  EXPECT_EQ(set.root.uid, 990u);
  EXPECT_EQ(set.root.gid, 991u);
  EXPECT_EQ(set.root.mode, 0750u);
  EXPECT_EQ(made(shared({"--root-mode", "1777"})).root.mode, 01777u);
  for (const char* refused : {"", "8", "0789", "17777", "rwx", "-1"})
    EXPECT_THROW((void)made(shared({"--root-mode", refused})), config::ConfigError) << refused;
}

}  // namespace
}  // namespace ath::node
