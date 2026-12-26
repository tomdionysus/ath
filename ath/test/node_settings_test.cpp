//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// athd's own settings (ath/node/settings.h), read as the node-program helper reads them. What it
// proves:
//
//   Decision 109  the volume is named by its name, a short lowercase label, by its identity, 32 hex
//                 digits, or by both, and by one at least; nothing that makes a volume is a setting.
//   M.26          the extent size defaults to 1 MiB (decision 39) and is a power of two from 4 KiB
//                 to 64 MiB, and it is the store's extent size.
//   Decision 32   the mount is /srv/ath/<volume> unless set, by its identity where no name is given.
//   The store     its DATA directory and limit are required; its state is under the node's, its key
//                 derived from the cluster key, heads on; a node needs its state and the key.
//                 Its metadata store's directory, limit and reserve are Dagda's unless set.
//   Bounds        the blocking threads are 1 to 64, and the metadata warning's files at most 10^12.

#include <gtest/gtest.h>

#include <algorithm>
#include <filesystem>
#include <optional>
#include <string>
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

const std::string identity = "00112233445566778899aabbccddeeff";

// A volume's required setting, then `more`.
std::vector<std::string> volume(std::vector<std::string> more = {}) {
  std::vector<std::string> out{"--volume-name", "shared"};
  out.insert(out.end(), more.begin(), more.end());
  return out;
}

TEST(NodeSettings, AVolumesNameOrItsIdentityIsRequired) {
  EXPECT_THROW((void)volume_settings(read({})), config::ConfigError);
  const auto named = volume_settings(read(volume()));
  EXPECT_EQ(named.name, "shared");
  EXPECT_FALSE(named.id.has_value());
  const auto identified = volume_settings(read({"--volume-id", identity}));
  EXPECT_EQ(identified.name, "");
  EXPECT_EQ(identified.id, volume::VolumeId::parse(identity));
  const auto both = volume_settings(read(volume({"--volume-id", identity})));
  EXPECT_EQ(both.name, "shared");
  EXPECT_EQ(both.id, volume::VolumeId::parse(identity));
}

TEST(NodeSettings, AVolumesIdentityIs32HexDigits) {
  ASSERT_TRUE(volume::VolumeId::parse(identity).has_value());
  for (const std::string& refused : {std::string(), std::string("shared"), std::string(31, '1'), std::string(33, '1'), std::string(32, 'g')})
    EXPECT_THROW((void)volume_settings(read(volume({"--volume-id", refused}))), config::ConfigError) << refused;
}

// A volume is made by the act alone: what makes one is not a setting, and is refused, not ignored.
TEST(NodeSettings, NothingThatMakesAVolumeIsASetting) {
  for (const char* flag : {"--volume-founders", "--volume-founded", "--volume-name-max", "--volume-symlink-max", "--volume-xattr-value-max",
                           "--volume-link-max", "--volume-root-uid", "--volume-root-gid", "--volume-root-mode", "--volume-extent-size"})
    EXPECT_THROW((void)read(volume({flag, "1"})), config::ConfigError) << flag;
}

TEST(NodeSettings, AVolumesNameIsRefusedUnlessItIsALabel) {
  for (const char* refused : {"", "a/b", "Shared", "-apt", ".."})
    EXPECT_THROW((void)volume_settings(read({"--volume-name", refused})), config::ConfigError) << refused;
}

TEST(NodeSettings, TheExtentSizeDefaultsTo1MiBAndIsAPowerOfTwoInBounds) {
  EXPECT_EQ(volume_settings(read(volume())).extent_size, uint64_t{1} << 20);
  EXPECT_EQ(volume_settings(read(volume({"--storage-extent-size", "4096"}))).extent_size, 4096u);
  EXPECT_EQ(volume_settings(read(volume({"--storage-extent-size", "67108864"}))).extent_size, uint64_t{64} << 20);
  for (const char* refused : {"0", "2048", "3000", "1572864", "134217728"})
    EXPECT_THROW((void)volume_settings(read(volume({"--storage-extent-size", refused}))), config::ConfigError) << refused;
}

TEST(NodeSettings, TheMountIsUnderSrvAthUnlessSet) {
  EXPECT_EQ(volume_settings(read(volume())).mount, std::filesystem::path("/srv/ath/shared"));
  EXPECT_EQ(volume_settings(read(volume({"--volume-id", identity}))).mount, std::filesystem::path("/srv/ath/shared"));
  EXPECT_EQ(volume_settings(read({"--volume-id", identity})).mount, std::filesystem::path("/srv/ath") / identity);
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

TEST(NodeSettings, TheStoresDataDirectoryIsRequiredAndItsExtentSizeIsAsSet) {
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
