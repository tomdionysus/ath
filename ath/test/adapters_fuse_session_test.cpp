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
// - C.4, K.3, X.6: an ACL lets a named user in and keeps the others out, chmod cuts it, and a default
//   ACL is inherited in place of the umask.
// - K.10, R.10: a directory something is mounted on is neither removed nor renamed, nor renamed over.
// - P.1 to P.4: fcntl's record locks, open file description locks and flock keep out another node's
//   and are kept out by them; F_GETLK reports the lock in the way; each goes at the close that ends it;
//   a wait ends when the lock goes, or with EINTR at a signal.

#include <dirent.h>
#include <fcntl.h>
#include <grp.h>
#include <gtest/gtest.h>
#include <pthread.h>
#include <signal.h>
#include <sys/file.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <sys/xattr.h>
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
#include "ath/meta/acl.h"
#include "ath/mount/mount.h"
#include "ath/mount/mount_table.h"
#include "ath/test/acl_values.h"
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
        filesystem(fs::Ports{metadata, pieces, hash, cutter, pins, held.locks}, time, tasks.schedule(), strand, session, fs::Limits{},
                   dannan::status::ScopedLogger(std::make_shared<dannan::status::NullSink>(), "fs")),
        mount(
            filesystem, tasks.schedule(), strand, reach.port(), [] { return capacity_bytes; }, mount::Options{},
            dannan::status::ScopedLogger(std::make_shared<dannan::status::NullSink>(), "mount")) {}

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
        mount, std::move(with), strand, [this] { ++lost; }, dannan::status::ScopedLogger(std::make_shared<dannan::status::NullSink>(), "fuse"));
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

TEST_F(FuseSessionTest, DataAndHolesAreSoughtByLseek) {  // D.10
  started(options());
  const std::string file = path / "f";
  const int fd = ::open(file.c_str(), O_CREAT | O_RDWR, 0600);
  ASSERT_GE(fd, 0) << errno;
  ASSERT_EQ(::pwrite(fd, "abc", 3, 1 << 20), 3) << errno;
  ASSERT_EQ(::ftruncate(fd, 2 << 20), 0) << errno;
  EXPECT_EQ(::lseek(fd, 0, SEEK_DATA), 1 << 20) << errno;
  EXPECT_EQ(::lseek(fd, 0, SEEK_CUR), 1 << 20) << errno;
  EXPECT_EQ(::lseek(fd, 1 << 20, SEEK_HOLE), (1 << 20) + 3) << errno;
  errno = 0;
  EXPECT_EQ(::lseek(fd, (1 << 20) + 3, SEEK_DATA), -1);
  EXPECT_EQ(errno, ENXIO);
  errno = 0;
  EXPECT_EQ(::lseek(fd, 2 << 20, SEEK_HOLE), -1);
  EXPECT_EQ(errno, ENXIO);
  EXPECT_EQ(::close(fd), 0);
}

// The errno of `act` done by a process of `uid` with no privilege, 0 for none. The child makes system
// calls only.
template <typename Act>
int as_user(uid_t uid, Act act) {
  const pid_t child = ::fork();
  if (child == 0) {
    if (::setgroups(0, nullptr) != 0 || ::setgid(uid) != 0 || ::setuid(uid) != 0) ::_exit(255);
    ::_exit(act() ? 0 : errno);
  }
  int status = 0;
  if (child < 0 || ::waitpid(child, &status, 0) != child || !WIFEXITED(status)) return -1;
  return WEXITSTATUS(status);
}

TEST_F(FuseSessionTest, AnAclLetsInAndKeepsOutByName) {  // C.4, K.3, X.6
  using Tag = meta::Acl::Tag;
  // Else the kernel keeps every other user out before it asks for an ACL.
  auto shared = options();
  shared.allow_other = true;
  started(shared);
  constexpr uid_t in = 61001;
  constexpr uid_t out = 61002;
  const auto set = [](const std::string& at, const char* name, const data::Bytes& value) {
    return ::setxattr(at.c_str(), name, value.data(), value.size(), 0) == 0 ? 0 : errno;
  };
  const auto mode = [](const std::string& at) {
    struct stat st{};
    return ::stat(at.c_str(), &st) == 0 ? st.st_mode & 07777 : 0;
  };
  // Opened from the mount's root, since the directories above it may be closed to the user.
  const int top = ::open(path.c_str(), O_RDONLY | O_DIRECTORY);
  ASSERT_GE(top, 0) << errno;
  const auto opens = [top, skip = path.string().size() + 1](const std::string& at) {
    return [top, name = at.c_str() + skip] { return ::openat(top, name, O_RDWR) >= 0; };
  };
  const std::string file = path / "f";
  const int made = ::open(file.c_str(), O_CREAT | O_RDWR, 0600);
  ASSERT_GE(made, 0) << errno;
  EXPECT_EQ(::close(made), 0);
  EXPECT_EQ(as_user(in, opens(file)), EACCES);
  ASSERT_EQ(set(file, meta::acl_access_name, acl_value({{Tag::owner, 6}, {Tag::user, 6, in}, {Tag::group, 0}, {Tag::mask, 6}, {Tag::other, 0}})), 0);
  EXPECT_EQ(mode(file), 0660u);
  EXPECT_EQ(as_user(in, opens(file)), 0);
  EXPECT_EQ(as_user(out, opens(file)), EACCES);
  // chmod cuts the mask, and with it what the name was given.
  ASSERT_EQ(::chmod(file.c_str(), 0600), 0) << errno;
  EXPECT_EQ(as_user(in, opens(file)), EACCES);

  // The umask is taken where there is no default ACL, and is not where there is one.
  const std::string dir = path / "d";
  const mode_t before = ::umask(077);
  EXPECT_EQ(::mkdir(dir.c_str(), 0777), 0) << errno;
  EXPECT_EQ(mode(dir), 0700u);
  EXPECT_EQ(set(dir, meta::acl_default_name, acl_value({{Tag::owner, 7}, {Tag::user, 6, in}, {Tag::group, 0}, {Tag::mask, 7}, {Tag::other, 0}})), 0);
  EXPECT_EQ(::chmod(dir.c_str(), 0711), 0) << errno;
  const std::string within = dir + "/f";
  const int inherited = ::open(within.c_str(), O_CREAT | O_RDWR, 0666);
  ::umask(before);
  ASSERT_GE(inherited, 0) << errno;
  EXPECT_EQ(::close(inherited), 0);
  EXPECT_EQ(mode(within), 0660u);
  EXPECT_EQ(as_user(in, opens(within)), 0);
  EXPECT_EQ(as_user(out, opens(within)), EACCES);
  EXPECT_EQ(::close(top), 0);
}

TEST_F(FuseSessionTest, ADirectorySomethingIsMountedOnIsBusy) {  // K.10, R.10
  started(options());
  const std::string dir = path / "d";
  const std::string other = path / "e";
  ASSERT_EQ(::mkdir(dir.c_str(), 0755), 0) << errno;
  ASSERT_EQ(::mkdir(other.c_str(), 0755), 0) << errno;
  ASSERT_EQ(::mount("tmpfs", dir.c_str(), "tmpfs", 0, "size=1m"), 0) << errno;
  EXPECT_EQ(::rmdir(dir.c_str()) == 0 ? 0 : errno, EBUSY);
  EXPECT_EQ(::rename(dir.c_str(), (path / "moved").c_str()) == 0 ? 0 : errno, EBUSY);
  EXPECT_EQ(::rename(other.c_str(), dir.c_str()) == 0 ? 0 : errno, EBUSY);
  EXPECT_EQ(::umount2(dir.c_str(), 0), 0) << errno;
  EXPECT_EQ(::rmdir(dir.c_str()), 0) << errno;
  EXPECT_EQ(::rmdir(other.c_str()), 0) << errno;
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
      dannan::status::ScopedLogger(std::make_shared<dannan::status::NullSink>(), "fuse"));
  ASSERT_FALSE(session_->start().has_value());
  ASSERT_EQ(::umount2(path.c_str(), MNT_DETACH), 0) << errno;
  EXPECT_EQ(told.get_future().wait_for(deadline), std::future_status::ready);
  session_->stop();
  EXPECT_EQ(lost.load(), 1);
}

TEST_F(FuseSessionTest, APathCoveredByAnotherFilesystemIsRefused) {
  ASSERT_EQ(::mount("tmpfs", path.c_str(), "tmpfs", 0, "size=1m"), 0) << errno;
  adapters::FuseSession fuse(mount, options(), strand, [this] { ++lost; }, dannan::status::ScopedLogger(std::make_shared<dannan::status::NullSink>(), "fuse"));
  EXPECT_TRUE(fuse.start().has_value());
  EXPECT_EQ(state(), mount::MountState::other);
  fuse.stop();
  EXPECT_EQ(state(), mount::MountState::other);
  EXPECT_EQ(::umount2(path.c_str(), 0), 0) << errno;
}

TEST_F(FuseSessionTest, AStaleMountOfAthsIsDetachedBeforeMounting) {
  // A first session's mount left behind: its loop ended, its mount not taken down.
  {
    auto first = std::make_unique<adapters::FuseSession>(
        mount, options(), strand, [] {}, dannan::status::ScopedLogger(std::make_shared<dannan::status::NullSink>(), "fuse"));
    ASSERT_FALSE(first->start().has_value());
    ASSERT_EQ(state(), mount::MountState::ours);
    // The second session finds Ath's mount at the top and detaches it.
    adapters::FuseSession second(mount, options(), strand, [] {}, dannan::status::ScopedLogger(std::make_shared<dannan::status::NullSink>(), "fuse"));
    EXPECT_FALSE(second.start().has_value());
    EXPECT_EQ(state(), mount::MountState::ours);
    second.stop();
    first->stop();
  }
  EXPECT_EQ(state(), mount::MountState::missing);
}

// A real mount beside another node's locks on the same file. What the other node does runs on the
// strand, as everything of the mount's does.
class FuseSessionLockTest : public FuseSessionTest {
 protected:
  using Fault = dannan::contract::Fault;

  void SetUp() override {
    FuseSessionTest::SetUp();
    if (IsSkipped()) return;
    started(options());
    name = path / "f";
    fd = ::open(name.c_str(), O_RDWR | O_CREAT, 0644);
    ASSERT_GE(fd, 0) << errno;
    struct stat st{};
    ASSERT_EQ(::fstat(fd, &st), 0) << errno;
    file.ino = st.st_ino;
    auto answered = std::make_shared<std::promise<meta::Generation>>();
    auto generation = answered->get_future();
    filesystem.getattr({file.ino, 0}, deadline, strand, [answered](auto out) { answered->set_value(out.value.value.generation); });
    ASSERT_EQ(generation.wait_for(deadline), std::future_status::ready);
    file.generation = generation.get();
  }

  Fault other_asks(lock::Holder holder) {
    return settled([&](auto done) { other.locks.try_lock(want(holder), deadline, strand, done); });
  }
  Fault other_gives_up(lock::Holder holder) {
    return settled([&](auto done) { other.locks.unlock(file, holder, 0, lock::last_byte, deadline, strand, done); });
  }
  // Waits for the lock: a release reaches the mount after the close that caused it has returned.
  Fault other_waits(lock::Holder holder) {
    return settled([&](auto done) { other.locks.lock(want(holder), strand, done); });
  }

  static struct flock whole_file(int16_t type) {
    struct flock lock{};
    lock.l_type = type;
    lock.l_whence = SEEK_SET;
    return lock;
  }
  int record(int command, int16_t type) const {
    struct flock lock = whole_file(type);
    return ::fcntl(fd, command, &lock) == 0 ? 0 : errno;
  }
  // Until the kernel's request for a lock has reached the mount and waits there.
  bool lock_waited_for() const {
    const auto end = std::chrono::steady_clock::now() + deadline;
    while (mount.lock_waits() == 0 && std::chrono::steady_clock::now() < end) std::this_thread::yield();
    return mount.lock_waits() != 0;
  }

  const lock::Holder process{lock::Kind::record, 1};
  const lock::Holder description{lock::Kind::flock, 1};
  MountLocks other{cluster, tasks, time, strand, 2};
  std::filesystem::path name;
  int fd = -1;
  meta::InodeRef file;

 private:
  lock::Want want(lock::Holder holder) const { return {file, holder, 12, {0, lock::last_byte, lock::Mode::write}}; }
  template <typename Call>
  Fault settled(Call call) {
    auto answered = std::make_shared<std::promise<Fault>>();
    auto fault = answered->get_future();
    call([answered](lock::Outcome<> out) { answered->set_value(out.fault); });
    if (fault.wait_for(deadline) != std::future_status::ready) {
      ADD_FAILURE() << "never answered";
      return Fault::timed_out;
    }
    return fault.get();
  }
};

TEST_F(FuseSessionLockTest, ARecordLockHoldsAcrossNodesUntilItsProcessCloses) {  // P.1, P.2, P.3
  ASSERT_EQ(record(F_SETLK, F_WRLCK), 0);
  EXPECT_EQ(other_asks(process), Fault::conflict);
  EXPECT_EQ(record(F_SETLK, F_UNLCK), 0);
  EXPECT_EQ(other_asks(process), Fault::none);
  EXPECT_EQ(record(F_SETLK, F_WRLCK), EAGAIN);
  struct flock found = whole_file(F_WRLCK);
  ASSERT_EQ(::fcntl(fd, F_GETLK, &found), 0) << errno;
  EXPECT_EQ(found.l_type, F_WRLCK);
  EXPECT_EQ(found.l_start, 0);
  EXPECT_EQ(found.l_len, 0);
  EXPECT_EQ(found.l_pid, 0);
  ASSERT_EQ(other_gives_up(process), Fault::none);
  found = whole_file(F_WRLCK);
  ASSERT_EQ(::fcntl(fd, F_GETLK, &found), 0) << errno;
  EXPECT_EQ(found.l_type, F_UNLCK);

  // Any descriptor of the process's will do, and the close answers once the lock has gone.
  ASSERT_EQ(record(F_SETLK, F_WRLCK), 0);
  const int second = ::open(name.c_str(), O_RDONLY);
  ASSERT_GE(second, 0) << errno;
  EXPECT_EQ(::close(second), 0) << errno;
  EXPECT_EQ(other_asks(process), Fault::none);
  EXPECT_EQ(::close(fd), 0) << errno;
}

TEST_F(FuseSessionLockTest, AnOpenFileDescriptionLockGoesWithItsDescription) {  // P.2
  ASSERT_EQ(record(F_OFD_SETLK, F_WRLCK), 0);
  const int second = ::open(name.c_str(), O_RDONLY);
  ASSERT_GE(second, 0) << errno;
  EXPECT_EQ(::close(second), 0) << errno;
  EXPECT_EQ(other_asks(process), Fault::conflict);
  EXPECT_EQ(::close(fd), 0) << errno;
  EXPECT_EQ(other_waits(process), Fault::none);
}

TEST_F(FuseSessionLockTest, AFlockGoesWithItsLastDescriptor) {  // P.1, P.2
  ASSERT_EQ(::flock(fd, LOCK_EX | LOCK_NB), 0) << errno;
  EXPECT_EQ(other_asks(description), Fault::conflict);
  // A record lock is of another kind and is not kept out.
  EXPECT_EQ(other_asks(process), Fault::none);
  ASSERT_EQ(::flock(fd, LOCK_UN), 0) << errno;
  EXPECT_EQ(other_asks(description), Fault::none);
  EXPECT_EQ(::flock(fd, LOCK_SH | LOCK_NB), -1);
  EXPECT_EQ(errno, EWOULDBLOCK);
  ASSERT_EQ(other_gives_up(description), Fault::none);

  ASSERT_EQ(::flock(fd, LOCK_EX | LOCK_NB), 0) << errno;
  const int copy = ::dup(fd);
  EXPECT_EQ(::close(fd), 0) << errno;
  EXPECT_EQ(other_asks(description), Fault::conflict);
  EXPECT_EQ(::close(copy), 0) << errno;
  EXPECT_EQ(other_waits(description), Fault::none);
}

TEST_F(FuseSessionLockTest, AWaitEndsWhenTheLockGoes) {  // P.4
  ASSERT_EQ(other_asks(process), Fault::none);
  auto waiting = std::async(std::launch::async, [this] { return record(F_SETLKW, F_WRLCK); });
  EXPECT_TRUE(lock_waited_for());
  EXPECT_EQ(waiting.wait_for(std::chrono::seconds(0)), std::future_status::timeout);
  EXPECT_EQ(other_gives_up(process), Fault::none);
  EXPECT_EQ(waiting.get(), 0);
  EXPECT_EQ(::close(fd), 0) << errno;
}

TEST_F(FuseSessionLockTest, ASignalEndsAWait) {  // P.4, C.5
  struct sigaction quiet{};
  struct sigaction before{};
  quiet.sa_handler = [](int) {};
  ASSERT_EQ(::sigaction(SIGUSR1, &quiet, &before), 0);
  ASSERT_EQ(other_asks(description), Fault::none);
  int got = 0;
  std::thread waiter([&] { got = ::flock(fd, LOCK_EX) == 0 ? 0 : errno; });
  EXPECT_TRUE(lock_waited_for());
  ::pthread_kill(waiter.native_handle(), SIGUSR1);
  waiter.join();
  EXPECT_EQ(got, EINTR);
  EXPECT_EQ(::sigaction(SIGUSR1, &before, nullptr), 0);
  EXPECT_EQ(::close(fd), 0) << errno;
}

}  // namespace
}  // namespace ath::test
