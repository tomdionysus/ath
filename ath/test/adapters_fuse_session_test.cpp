//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// The FUSE adapter (ath/adapters/fuse_session.h), mounted for real: run as root on a node with
// /dev/fuse, skipped elsewhere. From design 4.12 and the adapter's lifecycle:
//
// - A started session is the topmost mount at its path, of type fuse.ath, and the filesystem is seen
//   through the path: a directory made, a file written and read back, a listing, an unlink.
// - stop() unmounts, and the path is no longer mounted; stop() twice is stop() once.
// - A filesystem unmounted from outside is told to the root once, through `lost`, on its executor.
// - A path covered by another filesystem is refused, and is left as it was.
// - A stale mount of Ath's at the path is detached before mounting, when recovery is asked.

#include <dirent.h>
#include <fcntl.h>
#include <gtest/gtest.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <boost/asio/executor_work_guard.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/strand.hpp>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <thread>

#include "ath/adapters/fuse_session.h"
#include "ath/fs/filesystem.h"
#include "ath/mount/mount.h"
#include "ath/mount/mount_table.h"
#include "ath/test/fakes/data_fakes.h"
#include "ath/test/fakes/fs_fakes.h"
#include "ath/test/fakes/lock_fakes.h"
#include "ath/test/fakes/meta_fakes.h"
#include "ath/test/fakes/mount_fakes.h"

namespace ath::test {
namespace {

constexpr meta::SessionId session = 7;
constexpr uint64_t capacity_bytes = uint64_t{1} << 30;
constexpr auto deadline = std::chrono::seconds(10);

std::string mount_table() {
  std::ifstream in("/proc/self/mountinfo");
  std::stringstream text;
  text << in.rdbuf();
  return text.str();
}

bool can_mount() { return ::geteuid() == 0 && ::access("/dev/fuse", R_OK | W_OK) == 0; }

class FuseSessionTest : public ::testing::Test {
 protected:
  FuseSessionTest()
      : metadata(wall, meta::Namespace::Root{0, 0, 0777}),
        cutter(1024),
        work(boost::asio::make_work_guard(io)),
        strand(boost::asio::make_strand(io)),
        filesystem(fs::Ports{metadata, pieces, hash, cutter, pins, held.locks}, time, strand, session, fs::Limits{},
                   dannan::status::ScopedLogger(dannan::status::null_sink(), "fs")),
        mount(
            filesystem, strand, reach.port(), [] { return capacity_bytes; }, mount::Options{},
            dannan::status::ScopedLogger(dannan::status::null_sink(), "mount")) {}

  void SetUp() override {
    if (!can_mount()) GTEST_SKIP() << "a real mount needs root and /dev/fuse";
    path = std::filesystem::path(DANNAN_TEST_TEMP_ROOT) / "fuse_session" / ::testing::UnitTest::GetInstance()->current_test_info()->name();
    std::filesystem::create_directories(path);
    runner = std::thread([this] { io.run(); });
  }

  void TearDown() override {
    if (session_) session_->stop();
    session_.reset();
    if (runner.joinable()) {
      std::promise<void> stopped;
      boost::asio::post(strand, [&] {
        mount.stop();
        stopped.set_value();
      });
      stopped.get_future().wait_for(deadline);
      work.reset();
      io.stop();
      runner.join();
    }
  }

  adapters::FuseOptions options() const {
    adapters::FuseOptions out;
    out.path = path.string();
    out.fsname = "ath:test";
    out.fail_closed = false;
    out.max_threads = 4;
    out.idle_threads = 1;
    return out;
  }

  adapters::FuseSession& started(adapters::FuseOptions with) {
    session_ = std::make_unique<adapters::FuseSession>(
        mount, std::move(with), strand, [this] { ++lost; }, dannan::status::ScopedLogger(dannan::status::null_sink(), "fuse"));
    const auto refused = session_->start();
    EXPECT_FALSE(refused.has_value()) << *refused;
    return *session_;
  }

  mount::MountState state() const { return mount::mount_state(mount_table(), path.string(), "fuse.ath"); }

  boost::asio::io_context io;
  WallFake wall;
  TimeFake time;
  MetadataFake metadata;
  PieceStoreFake pieces;
  HashFake hash;
  CutterFake cutter;
  StagePinsFake pins;
  ReachFake reach;
  boost::asio::executor_work_guard<boost::asio::io_context::executor_type> work;
  dannan::contract::Executor strand;
  LockCluster cluster;
  TasksFake tasks{io, time};
  MountLocks held{cluster, tasks, time, strand, 1};
  fs::Filesystem filesystem;
  mount::Mount mount;
  std::filesystem::path path;
  std::thread runner;
  std::unique_ptr<adapters::FuseSession> session_;
  std::atomic<int> lost{0};
};

TEST_F(FuseSessionTest, TheFilesystemIsSeenThroughThePath) {
  started(options());
  EXPECT_EQ(state(), mount::MountState::ours);

  struct stat root{};
  ASSERT_EQ(::stat(path.c_str(), &root), 0) << errno;
  EXPECT_TRUE(S_ISDIR(root.st_mode));

  const auto dir = path / "a";
  ASSERT_EQ(::mkdir(dir.c_str(), 0755), 0) << errno;
  const auto file = dir / "f";
  {
    std::ofstream out(file, std::ios::binary);
    out << "hello, cluster";
  }
  std::ifstream in(file, std::ios::binary);
  std::stringstream back;
  back << in.rdbuf();
  EXPECT_EQ(back.str(), "hello, cluster");

  std::set<std::string> names;
  for (const auto& entry : std::filesystem::directory_iterator(dir)) names.insert(entry.path().filename().string());
  EXPECT_EQ(names, (std::set<std::string>{"f"}));

  EXPECT_EQ(::unlink(file.c_str()), 0) << errno;
  EXPECT_EQ(::rmdir(dir.c_str()), 0) << errno;
  EXPECT_EQ(lost.load(), 0);
}

TEST_F(FuseSessionTest, StopUnmountsAndIsIdempotent) {
  auto& fuse = started(options());
  ASSERT_EQ(state(), mount::MountState::ours);
  fuse.stop();
  EXPECT_EQ(state(), mount::MountState::missing);
  fuse.stop();
  EXPECT_EQ(state(), mount::MountState::missing);
  EXPECT_EQ(lost.load(), 0);
}

TEST_F(FuseSessionTest, AnUnmountFromOutsideIsToldOnce) {
  std::promise<void> told;
  session_ = std::make_unique<adapters::FuseSession>(
      mount, options(), strand,
      [&] {
        if (++lost == 1) told.set_value();
      },
      dannan::status::ScopedLogger(dannan::status::null_sink(), "fuse"));
  ASSERT_FALSE(session_->start().has_value());
  ASSERT_EQ(::umount2(path.c_str(), MNT_DETACH), 0) << errno;
  EXPECT_EQ(told.get_future().wait_for(deadline), std::future_status::ready);
  session_->stop();
  EXPECT_EQ(lost.load(), 1);
}

TEST_F(FuseSessionTest, APathCoveredByAnotherFilesystemIsRefused) {
  ASSERT_EQ(::mount("tmpfs", path.c_str(), "tmpfs", 0, "size=1m"), 0) << errno;
  adapters::FuseSession fuse(mount, options(), strand, [this] { ++lost; }, dannan::status::ScopedLogger(dannan::status::null_sink(), "fuse"));
  EXPECT_TRUE(fuse.start().has_value());
  EXPECT_EQ(state(), mount::MountState::other);
  fuse.stop();
  EXPECT_EQ(state(), mount::MountState::other);
  EXPECT_EQ(::umount2(path.c_str(), 0), 0) << errno;
}

TEST_F(FuseSessionTest, AStaleMountOfAthsIsDetachedBeforeMounting) {
  // A first session's mount left behind: its loop ended, its mount not taken down.
  {
    auto first = std::make_unique<adapters::FuseSession>(mount, options(), strand, [] {}, dannan::status::ScopedLogger(dannan::status::null_sink(), "fuse"));
    ASSERT_FALSE(first->start().has_value());
    ASSERT_EQ(state(), mount::MountState::ours);
    // The second session finds Ath's mount at the top and detaches it.
    adapters::FuseSession second(mount, options(), strand, [] {}, dannan::status::ScopedLogger(dannan::status::null_sink(), "fuse"));
    EXPECT_FALSE(second.start().has_value());
    EXPECT_EQ(state(), mount::MountState::ours);
    second.stop();
    first->stop();
  }
  EXPECT_EQ(state(), mount::MountState::missing);
}

}  // namespace
}  // namespace ath::test
