//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// athd's own settings (ath/node/settings.h), read as the node-program helper reads them. What it
// proves:
//
//   The volume    its name is required, a short lowercase label; the founders are node ids, each
//                 named once and at most prefix_max (decision 29); the founding time is Unix seconds.
//   Decision 81   a joiner is given neither founders nor founding time, and one without the other is
//                 refused, as is a setting only a founding reads where there are no founders.
//   M.26          the extent size defaults to 1 MiB (decision 39) and is a power of two from 4 KiB
//                 to 64 MiB, and it is the store's extent size; the filesystem's limits default to
//                 Part 1's and are set within their least and most.
//   Decision 32   the root is root-owned 0755 unless set, its mode octal permission bits, and the
//                 mount is /srv/ath/<volume> unless set.
//   The store     its DATA directory and limit are required; its state is under the node's, its key
//                 derived from the cluster key, heads on; a node needs its state and the key.
//                 Its metadata store's directory, limit and reserve are Dagda's unless set.
//   Bounds        the blocking threads are 1 to 64, and the metadata warning's files at most 10^12.

#include <gtest/gtest.h>

#include <algorithm>
#include <filesystem>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "ath/node/settings.h"
#include "dannan/test/fixtures/cluster_key.h"

namespace ath::node {
namespace {

namespace config = dannan::config;

// No variables: the test process's environment never leaks into a read.
class NoEnvironment : public config::Environment {
 public:
  std::optional<std::string> get(const std::string&) const override { return std::nullopt; }
};

const NoEnvironment no_environment;

config::Settings read(const std::vector<std::string>& arguments) {
  auto reader = program_reader(no_environment);
  reader.default_path.clear();
  return reader.read(arguments);
}

dannan::NodeConfig a_node() {
  dannan::NodeConfig node;
  node.state_path = "/var/lib/ath";
  return node;
}

const std::string first(32, '1');
const std::string second(32, 'b');

// A volume's required settings, then `more`.
std::vector<std::string> volume(std::vector<std::string> more = {}) {
  std::vector<std::string> out{"--volume-name", "shared", "--volume-founders", second, "--volume-founders", first, "--volume-founded", "1765000000"};
  out.insert(out.end(), more.begin(), more.end());
  return out;
}

merged::NodeId id_of(char digit) {
  merged::NodeId out;
  const uint8_t nibble = static_cast<uint8_t>(digit >= 'a' ? digit - 'a' + 10 : digit - '0');
  out.bytes.fill(static_cast<uint8_t>(nibble << 4 | nibble));
  return out;
}

TEST(NodeSettings, AVolumesNameIsRequiredAndItsFoundersAndFoundingTimeGoTogether) {
  EXPECT_THROW((void)volume_settings(read({})), config::ConfigError);
  EXPECT_THROW((void)volume_settings(read({"--volume-founders", first, "--volume-founded", "1"})), config::ConfigError);
  EXPECT_THROW((void)volume_settings(read({"--volume-name", "shared", "--volume-founded", "1"})), config::ConfigError);
  EXPECT_THROW((void)volume_settings(read({"--volume-name", "shared", "--volume-founders", first})), config::ConfigError);
  const auto got = volume_settings(read(volume()));
  EXPECT_EQ(got.name, "shared");
  EXPECT_EQ(got.founders, (std::vector<merged::NodeId>{id_of('b'), id_of('1')}));
  EXPECT_EQ(got.founded_ns, int64_t{1765000000} * 1'000'000'000);
}

TEST(NodeSettings, AJoinerNeedsTheVolumesNameAlone) {
  VolumeSettings got;
  ASSERT_NO_THROW(got = volume_settings(read({"--volume-name", "shared"})));
  EXPECT_EQ(got.name, "shared");
  EXPECT_TRUE(got.founders.empty());
  EXPECT_EQ(got.extent_size, default_extent_size);
  EXPECT_EQ(got.mount, "/srv/ath/shared");
  // The extent size is the store's too, so a joiner of a volume founded with another sets it.
  ASSERT_NO_THROW(got = volume_settings(read({"--volume-name", "shared", "--volume-extent-size", "4096"})));
  EXPECT_EQ(got.extent_size, 4096u);
}

// What only a founding reads would do nothing on a joiner: refused, naming the setting.
TEST(NodeSettings, ASettingOnlyAFoundingReadsIsRefusedWithoutFounders) {
  const std::vector<std::pair<std::string, std::string>> founding{
      {"volume.name_max", "200"}, {"volume.symlink_max", "1000"}, {"volume.xattr_value_max", "4096"}, {"volume.link_max", "100"},
      {"volume.root.uid", "990"}, {"volume.root.gid", "991"},     {"volume.root.mode", "0750"}};
  for (const auto& [key, value] : founding) {
    SCOPED_TRACE(key);
    std::string flag = "--" + key;
    for (auto& c : flag)
      if (c == '.' || c == '_') c = '-';
    EXPECT_NO_THROW((void)volume_settings(read(volume({flag, value}))));
    try {
      (void)volume_settings(read({"--volume-name", "shared", flag, value}));
      ADD_FAILURE() << "accepted";
    } catch (const config::ConfigError& refused) {
      EXPECT_NE(std::string(refused.what()).find(key), std::string::npos) << refused.what();
    }
  }
}

TEST(NodeSettings, AVolumeNameIsAShortLowercaseLabel) {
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
  EXPECT_THROW((void)volume_settings(read({"--volume-name", "a/b", "--volume-founders", first, "--volume-founded", "1"})), config::ConfigError);
}

TEST(NodeSettings, TheFoundersAreNodeIdsEachNamedOnce) {
  EXPECT_THROW((void)volume_settings(read({"--volume-name", "v", "--volume-founders", "node-one", "--volume-founded", "1"})), config::ConfigError);
  EXPECT_THROW((void)volume_settings(read({"--volume-name", "v", "--volume-founders", std::string(31, '1'), "--volume-founded", "1"})), config::ConfigError);
  EXPECT_THROW((void)volume_settings(read({"--volume-name", "v", "--volume-founders", first, "--volume-founders", first, "--volume-founded", "1"})),
               config::ConfigError);
  // Either case, as Dannan prints and parses them.
  const auto upper = volume_settings(read({"--volume-name", "v", "--volume-founders", std::string(32, 'B'), "--volume-founded", "1"}));
  EXPECT_EQ(upper.founders, std::vector<merged::NodeId>{id_of('b')});
}

TEST(NodeSettings, TheExtentSizeDefaultsTo1MiBAndIsAPowerOfTwoInBounds) {
  EXPECT_EQ(volume_settings(read(volume())).extent_size, uint64_t{1} << 20);
  EXPECT_EQ(volume_settings(read(volume({"--volume-extent-size", "4096"}))).extent_size, 4096u);
  EXPECT_EQ(volume_settings(read(volume({"--volume-extent-size", "67108864"}))).extent_size, uint64_t{64} << 20);
  for (const char* refused : {"0", "2048", "3000", "1572864", "134217728"})
    EXPECT_THROW((void)volume_settings(read(volume({"--volume-extent-size", refused}))), config::ConfigError) << refused;
}

TEST(NodeSettings, TheLimitsDefaultToPart1sAndAreSetWithinTheirBounds) {  // M.26
  EXPECT_EQ(volume_settings(read(volume())).limits, meta::Limits{});
  const auto least =
      volume_settings(read(volume({"--volume-name-max", "14", "--volume-symlink-max", "255", "--volume-xattr-value-max", "1", "--volume-link-max", "8"})));
  EXPECT_EQ(least.limits, (meta::Limits{14, 255, 1, 8}));
  const auto most = volume_settings(
      read(volume({"--volume-name-max", "255", "--volume-symlink-max", "4095", "--volume-xattr-value-max", "65536", "--volume-link-max", "4294967295"})));
  EXPECT_EQ(most.limits, (meta::Limits{255, 4095, 65536, 0xffffffff}));
  const std::vector<std::vector<std::string>> refused{
      {"--volume-name-max", "13"},       {"--volume-name-max", "256"},          {"--volume-symlink-max", "254"}, {"--volume-symlink-max", "4096"},
      {"--volume-xattr-value-max", "0"}, {"--volume-xattr-value-max", "65537"}, {"--volume-link-max", "7"},      {"--volume-link-max", "4294967296"}};
  for (const auto& setting : refused) EXPECT_THROW((void)volume_settings(read(volume(setting))), config::ConfigError) << setting[0] << " " << setting[1];
}

TEST(NodeSettings, TheRootIsRootOwned0755UnlessSetAndItsModeIsOctal) {
  const auto defaults = volume_settings(read(volume()));
  EXPECT_EQ(defaults.root.uid, 0u);
  EXPECT_EQ(defaults.root.gid, 0u);
  EXPECT_EQ(defaults.root.mode, 0755u);
  const auto set = volume_settings(read(volume({"--volume-root-uid", "990", "--volume-root-gid", "991", "--volume-root-mode", "0750"})));
  EXPECT_EQ(set.root.uid, 990u);
  EXPECT_EQ(set.root.gid, 991u);
  EXPECT_EQ(set.root.mode, 0750u);
  EXPECT_EQ(volume_settings(read(volume({"--volume-root-mode", "1777"}))).root.mode, 01777u);
  for (const char* refused : {"", "8", "0789", "17777", "rwx", "-1"})
    EXPECT_THROW((void)volume_settings(read(volume({"--volume-root-mode", refused}))), config::ConfigError) << refused;
}

TEST(NodeSettings, TheMountIsUnderSrvAthUnlessSet) {
  EXPECT_EQ(volume_settings(read(volume())).mount, std::filesystem::path("/srv/ath/shared"));
  EXPECT_EQ(volume_settings(read(volume({"--mount-path", "/mnt/shared"}))).mount, std::filesystem::path("/mnt/shared"));
}

TEST(NodeSettings, TheBlockingThreadsAreBounded) {
  EXPECT_EQ(volume_settings(read(volume())).blocking_threads, 4u);
  EXPECT_EQ(volume_settings(read(volume({"--storage-blocking-threads", "1"}))).blocking_threads, 1u);
  EXPECT_EQ(volume_settings(read(volume({"--storage-blocking-threads", "64"}))).blocking_threads, 64u);
  EXPECT_THROW((void)volume_settings(read(volume({"--storage-blocking-threads", "0"}))), config::ConfigError);
  EXPECT_THROW((void)volume_settings(read(volume({"--storage-blocking-threads", "65"}))), config::ConfigError);
}

const std::vector<std::string> keyed{"--cluster-key", std::string(64, 'a')};

std::vector<std::string> with(std::vector<std::string> more) {
  auto out = keyed;
  out.insert(out.end(), more.begin(), more.end());
  return out;
}

TEST(NodeSettings, ANodeNeedsItsStateAndTheClusterKey) {
  EXPECT_THROW(require_node(read({}), a_node()), config::ConfigError);
  EXPECT_THROW(require_node(read(keyed), dannan::NodeConfig{}), config::ConfigError);
  EXPECT_NO_THROW(require_node(read(keyed), a_node()));
}

TEST(NodeSettings, TheStoresKeyIsTheClusterKeysUnderDagdasLabelAndNoneIsRefused) {
  const auto directory = std::filesystem::path(DANNAN_TEST_TEMP_ROOT) / "node_settings";
  std::filesystem::create_directories(directory);
  auto node = a_node();
  EXPECT_THROW((void)storage_key(node), config::ConfigError);
  node.key = dannan::test::write_cluster_key(directory / "cluster.key", "a cluster's secret");
  const auto key = storage_key(node);
  ASSERT_TRUE(key);
  const auto expected = node.key->derive(dagda::domain::storage_key_label_v2, 32);
  EXPECT_TRUE(std::ranges::equal(key->bytes(), expected.reveal()));
}

TEST(NodeSettings, TheStoresDataDirectoryIsRequiredAndItsExtentSizeIsTheVolumes) {
  VolumeSettings volume;
  volume.extent_size = uint64_t{4} << 20;
  EXPECT_THROW((void)store_options(read(with({})), a_node(), volume), config::ConfigError);
  EXPECT_THROW((void)store_options(read(with({"--storage-data-path", "/srv/data"})), a_node(), volume), config::ConfigError);
  EXPECT_THROW((void)store_options(read({"--storage-data-path", "/srv/data", "--storage-data-limit", "1000000"}), a_node(), volume), config::ConfigError);
  const auto options = store_options(read(with({"--storage-data-path", "/srv/data", "--storage-data-limit", "1000000"})), a_node(), volume);
  ASSERT_EQ(options.pool.backends.size(), 1u);
  EXPECT_EQ(options.state, std::filesystem::path("/var/lib/ath/dagda"));
  EXPECT_TRUE(options.heads);
  EXPECT_EQ(options.store.extent_size, size_t{4} << 20);
  EXPECT_EQ(options.server.extent_size, size_t{4} << 20);
  EXPECT_EQ(options.repair.extent_size, size_t{4} << 20);
}

TEST(NodeSettings, TheMetadataStoresRoomIsDagdasUnlessSet) {
  const auto options = [](std::vector<std::string> more) {
    std::vector<std::string> all{"--storage-data-path", "/srv/data", "--storage-data-limit", "1000000"};
    all.insert(all.end(), more.begin(), more.end());
    return store_options(read(with(all)), a_node(), VolumeSettings{});
  };
  const dagda::store::ControlStoreOptions defaults;
  EXPECT_EQ(options({}).control.path, defaults.path);
  EXPECT_EQ(options({}).control.limit, defaults.limit);
  EXPECT_EQ(options({}).control.reserve_free, defaults.reserve_free);
  const auto set = options({"--storage-metadata-path", "/srv/metadata", "--storage-metadata-limit", "9000000000", "--storage-metadata-reserve-free", "0"});
  EXPECT_EQ(set.control.path, std::filesystem::path("/srv/metadata"));
  EXPECT_EQ(set.control.limit, 9000000000u);
  EXPECT_EQ(set.control.reserve_free, 0u);
  EXPECT_THROW((void)options({"--storage-metadata-limit", "0"}), config::ConfigError);
}

TEST(NodeSettings, TheMetadataWarningIsForAMillionFilesUnlessSet) {
  EXPECT_EQ(volume_settings(read(volume())).metadata_warn_files, 1'000'000u);
  EXPECT_EQ(volume_settings(read(volume({"--storage-metadata-warn-files", "0"}))).metadata_warn_files, 0u);
  EXPECT_EQ(volume_settings(read(volume({"--storage-metadata-warn-files", "1000000000000"}))).metadata_warn_files, metadata_warn_files_max);
  EXPECT_THROW((void)volume_settings(read(volume({"--storage-metadata-warn-files", "1000000000001"}))), config::ConfigError);
}

}  // namespace
}  // namespace ath::node
