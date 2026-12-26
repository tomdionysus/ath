//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// The marks of volumes being made (ath/adapters/making_marks.h). What it proves, from decision 111:
//
//   A mark outlives the process that made it, and goes when it is removed.
//   A mark is held only when the disk took it, its directory's entry included.
//   A node put back from a copy holds none.

#include <gtest/gtest.h>

#include <filesystem>
#include <string>

#include "ath/adapters/making_marks.h"
#include "dannan/storage/faulting_file_system.h"

namespace ath::adapters {
namespace {

using dannan::storage::FaultingFileSystem;
using dannan::storage::PosixFileSystem;

volume::VolumeId id(uint8_t tag) {
  volume::VolumeId out;
  out.bytes.fill(tag);
  return out;
}

class AdaptersMakingMarks : public ::testing::Test {
 protected:
  void SetUp() override {
    store = std::filesystem::path(DANNAN_TEST_TEMP_ROOT) / "making_marks" / ::testing::UnitTest::GetInstance()->current_test_info()->name();
    std::filesystem::remove_all(store);
    std::filesystem::create_directories(store);
  }
  void TearDown() override { std::filesystem::remove_all(store); }

  std::filesystem::path store;
  PosixFileSystem disk;
  FaultingFileSystem files{disk};
};

TEST_F(AdaptersMakingMarks, AMarkOutlivesItsMakerAndGoesWhenRemoved) {
  {
    MakingMarks marks(files, store / "making", false);
    EXPECT_FALSE(marks.holds(id(1)));
    ASSERT_TRUE(marks.add(id(1)));
  }
  MakingMarks marks(files, store / "making", false);
  EXPECT_TRUE(marks.holds(id(1)));
  EXPECT_FALSE(marks.holds(id(2)));
  EXPECT_TRUE(marks.remove(id(1)));
  EXPECT_FALSE(marks.holds(id(1)));
}

TEST_F(AdaptersMakingMarks, AMarkTheDiskDidNotTakeIsNotAnsweredAsMade) {
  MakingMarks marks(files, store / "making", false);
  files.arm({.under = store / "making", .operations = dannan::storage::opening_to_write});
  EXPECT_FALSE(marks.add(id(1)));
  files.clear_all();
  files.arm({.under = store / "making", .operations = dannan::storage::syncing_directories});
  EXPECT_FALSE(marks.add(id(2)));
}

TEST_F(AdaptersMakingMarks, ANodePutBackFromACopyHoldsNone) {
  ASSERT_TRUE(MakingMarks(files, store / "making", false).add(id(1)));
  EXPECT_FALSE(MakingMarks(files, store / "making", true).holds(id(1)));
}

}  // namespace
}  // namespace ath::adapters
