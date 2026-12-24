//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// The warning that a node's room for metadata runs low (ath/node/metadata_room.h). What it proves:
//
//   The room      the less of what the store's limit and its device leave, never below nothing.
//   The estimate  files of one piece at the measured cost, with the margin for what the measurement
//                 leaves out.
//   The warning   given once as the room falls below the threshold, and again only after it has risen
//                 clear of it; it names the settings that make room, and says it is an estimate.
//   No answer     a store that cannot be read changes nothing, and a threshold of 0 never warns.

#include <gtest/gtest.h>

#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "ath/node/metadata_room.h"

namespace ath::node {
namespace {

using dannan::status::LogLevel;

class Lines : public dannan::status::LogSink {
 public:
  bool enabled(LogLevel) const noexcept override { return true; }
  void write(LogLevel level, std::string_view, std::string_view message) override {
    if (level == LogLevel::warn) warnings.emplace_back(message);
  }
  std::vector<std::string> warnings;
};

class MetadataRoomTest : public ::testing::Test {
 protected:
  static constexpr uint64_t file = metadata_file_bytes * metadata_margin;
  static constexpr uint64_t limit = 10000 * file;

  // A store on a device with room to spare, with room left for `files` more.
  void leave(uint64_t files) { use = MetadataUse{limit - files * file, limit, 2 * limit, 0}; }

  std::optional<MetadataUse> use;
  std::shared_ptr<Lines> lines = std::make_shared<Lines>();
  MetadataRoom room{[this] { return use; }, 1000, dannan::status::ScopedLogger(lines, "test")};
};

TEST_F(MetadataRoomTest, TheRoomIsTheLessOfWhatTheLimitAndTheDeviceLeave) {
  EXPECT_EQ(metadata_room({300, 1000, 5000, 100}), 700u);
  EXPECT_EQ(metadata_room({300, 1000, 500, 100}), 400u);
  EXPECT_EQ(metadata_room({1200, 1000, 5000, 100}), 0u);
  EXPECT_EQ(metadata_room({300, 1000, 50, 100}), 0u);
}

TEST_F(MetadataRoomTest, TheFilesThatFitAreCountedWithTheMargin) {
  EXPECT_EQ(metadata_files(0), 0u);
  EXPECT_EQ(metadata_files(file - 1), 0u);
  EXPECT_EQ(metadata_files(1000 * file), 1000u);
}

TEST_F(MetadataRoomTest, ItWarnsOnceAsTheRoomFallsBelowTheThreshold) {
  leave(1000);
  room.look();
  EXPECT_TRUE(lines->warnings.empty());
  leave(999);
  room.look();
  leave(500);
  room.look();
  ASSERT_EQ(lines->warnings.size(), 1u);
  EXPECT_TRUE(room.low());
  for (const char* said : {"about 999 ", "estimate", "storage.metadata.limit", "storage.metadata.reserve_free"})
    EXPECT_NE(lines->warnings[0].find(said), std::string::npos) << said << " in: " << lines->warnings[0];
}

TEST_F(MetadataRoomTest, ItWarnsAgainOnlyOnceTheRoomHasRisenClear) {
  leave(999);
  room.look();
  leave(1100);
  room.look();
  EXPECT_TRUE(room.low());
  leave(999);
  room.look();
  EXPECT_EQ(lines->warnings.size(), 1u);
  leave(1125);
  room.look();
  EXPECT_FALSE(room.low());
  leave(999);
  room.look();
  EXPECT_EQ(lines->warnings.size(), 2u);
}

TEST_F(MetadataRoomTest, AFullDeviceWarnsHoweverHighTheLimit) {
  use = MetadataUse{0, limit, 10 * file, 5 * file};
  room.look();
  ASSERT_EQ(lines->warnings.size(), 1u);
  EXPECT_NE(lines->warnings[0].find("about 5 "), std::string::npos) << lines->warnings[0];
}

TEST_F(MetadataRoomTest, AStoreThatCannotBeReadChangesNothing) {
  room.look();
  EXPECT_FALSE(room.low());
  leave(999);
  room.look();
  use.reset();
  room.look();
  EXPECT_TRUE(room.low());
  EXPECT_EQ(lines->warnings.size(), 1u);
}

TEST_F(MetadataRoomTest, AThresholdOfNoFilesNeverWarns) {
  MetadataRoom silent([this] { return use; }, 0, dannan::status::ScopedLogger(lines, "test"));
  leave(0);
  silent.look();
  EXPECT_TRUE(lines->warnings.empty());
  room.look();
  EXPECT_EQ(lines->warnings.size(), 1u);
}

}  // namespace
}  // namespace ath::node
