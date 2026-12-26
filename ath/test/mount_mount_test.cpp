//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// The mount (ath/mount/mount.h), from docs/operations.md and design 4.12:
//
// - Every refusal reaches the kernel as its errno; the map is total and one-to-one (ENFILE, EBADF).
// - N.1, N.3, K.9: an entry answered raises the inode's lookup count and the session holds the inode
//   while the count is above 0; forget lowers it, and a file with no names is freed when the last
//   count goes.
// - L.3: readdirplus raises the count of every entry it sent, except "." and "..".
// - X.4: an extended attribute or a listing asked with size 0 answers its length; a short buffer
//   answers ERANGE.
// - C.5: an interrupt while a request waits answers EINTR.
// - C.7: a request the engine did not decide waits for the cluster and is tried again, for the mount's
//   bound in all and then answers EIO, or at once where the bound is nought; a call under way when the
//   bound passes keeps its answer; a wait for a lock has no bound; a change that timed out is not tried again.
// - C.8: past the in-flight bound a request answers EAGAIN at once.
// - Files: create, write, read, flush and release through the mount; a handle refuses an access it
//   was not opened for (EBADF); fallocate punches, zeroes and refuses a reservation (EOPNOTSUPP).
// - Decision 52: an entry carries its file's generation, and a request on the inode names it; once
//   another file stands under the number, getattr, setattr and a handle's commit answer ESTALE and
//   leave the other file as it was, and a fresh lookup names the new file.
// - P.1 to P.5: a lock in the way answers EAGAIN, or is waited for until it goes, an interrupt (EINTR)
//   or the stop (EIO); F_GETLK answers the lock in the way or none; a close gives up its process's
//   record locks and a release every lock taken through the handle; once a lock is lost, ftruncate and
//   fallocate through its descriptor answer EIO and change nothing.
// - Waits for locks have a bound of their own (ENOLCK), and what gives something up is never refused.
// - Decision 109: once the cluster is founded again, an inode the kernel knew before answers ESTALE until
//   a new entry names it, the root excepted; its hold is let go, and a new entry takes its own. An entry
//   that comes late from the last founding is that founding's, and a create does not cross from one to the
//   next.
// - Every request is answered exactly once.

#include "ath/mount/mount.h"

#include <fcntl.h>
#include <gtest/gtest.h>
#include <sys/stat.h>

#include <boost/asio/io_context.hpp>
#include <boost/asio/strand.hpp>
#include <cerrno>
#include <chrono>
#include <limits>
#include <memory>
#include <optional>
#include <set>
#include <string>

#include "ath/fs/filesystem.h"
#include "ath/mount/errno.h"
#include "ath/test/fakes/data_fakes.h"
#include "ath/test/fakes/fs_fakes.h"
#include "ath/test/fakes/lock_fakes.h"
#include "ath/test/fakes/meta_fakes.h"
#include "ath/test/fakes/mount_fakes.h"

namespace ath::test {
namespace {

using dannan::contract::Fault;
using meta::Error;
using meta::root_ino;
using Kind = ReplyFake::Kind;

constexpr meta::SessionId session = 7;
const meta::Caller alice{1000, 100, {}};
constexpr uint64_t capacity_bytes = uint64_t{1} << 30;

data::Bytes text(const std::string& value) { return data::Bytes(value.begin(), value.end()); }

class MountTest : public ::testing::Test {
 protected:
  explicit MountTest(mount::Options options = mount::Options{}, fs::Limits limits = fs::Limits{})
      : metadata(wall, meta::Namespace::Root{0, 0, 0777}),
        cutter(1024),
        strand(boost::asio::make_strand(io)),
        filesystem(fs::Ports{metadata, pieces, hash, cutter, pins, held.locks}, time, tasks.schedule(), strand, session, limits,
                   dannan::status::ScopedLogger(std::make_shared<dannan::status::NullSink>(), "fs")),
        mount(
            filesystem, tasks.schedule(), strand, reach.port(), [] { return capacity_bytes; }, options,
            dannan::status::ScopedLogger(std::make_shared<dannan::status::NullSink>(), "mount")) {}

  void run() {
    io.restart();
    io.run();
  }

  // Runs `call` with a fresh reply until nothing is left to do, and checks it was answered once.
  template <typename Call>
  std::shared_ptr<ReplyFake> ask(Call call, size_t fits = std::numeric_limits<size_t>::max()) {
    auto reply = std::make_shared<ReplyFake>(fits);
    call(reply);
    run();
    EXPECT_EQ(reply->answers, 1) << "answered other than once";
    return reply;
  }

  meta::Ino made(const std::string& name, meta::Type type = meta::Type::regular, meta::Ino parent = root_ino) {
    const auto reply = ask([&](auto r) { mount.make(parent, name, meta::NewNode{type, 0755, 0, {}}, alice, r); });
    EXPECT_EQ(reply->kind, Kind::entry);
    return reply->attributes.ino;
  }

  // The cluster is founded again, and the mount is told as the root tells it.
  void founded() {
    filesystem.founded();
    mount.founded();
    run();
  }

  boost::asio::io_context io;
  WallFake wall;
  TimeFake time;
  MetadataFake metadata;
  PieceStoreFake pieces;
  HashFake hash;
  CutterFake cutter;
  StagePinsFake pins;
  ReachFake reach;
  dannan::contract::Executor strand;
  LockCluster cluster;
  TasksFake tasks{io, time};
  MountLocks held{cluster, tasks, time, strand, 1};
  fs::Filesystem filesystem;
  mount::Mount mount;
};

mount::Options not_waiting() {
  mount::Options options;
  options.cluster_wait = std::chrono::milliseconds(0);
  return options;
}

mount::Options one_at_a_time() {
  mount::Options options;
  options.in_flight = 1;
  options.lock_waits = 1;
  return options;
}

class MountNotWaitingTest : public MountTest {
 protected:
  MountNotWaitingTest() : MountTest(not_waiting()) {}
};

class MountBoundTest : public MountTest {
 protected:
  MountBoundTest() : MountTest(one_at_a_time()) {}
};

TEST(MountErrno, EveryRefusalHasItsOwnErrno) {
  std::set<int> seen;
  for (int i = static_cast<int>(Error::no_entry); i <= static_cast<int>(meta::error_last); ++i) {
    if (static_cast<Error>(i) == Error::io) continue;
    const int number = mount::errno_of(static_cast<Error>(i));
    EXPECT_NE(number, 0) << meta::error_name(static_cast<Error>(i));
    EXPECT_NE(number, EIO) << meta::error_name(static_cast<Error>(i));
    EXPECT_TRUE(seen.insert(number).second) << "two refusals share " << number;
  }
  EXPECT_EQ(mount::errno_of(Error::no_entry), ENOENT);
  EXPECT_EQ(mount::errno_of(Error::too_many_files), ENFILE);
  EXPECT_EQ(mount::errno_of(Error::bad_handle), EBADF);
  EXPECT_EQ(mount::errno_of(Error::stale), ESTALE);
  EXPECT_EQ(mount::errno_of(Error::no_address), ENXIO);
  // The one that says the write's fate is not known.
  EXPECT_EQ(mount::errno_of(Error::io), EIO);
  EXPECT_EQ(mount::errno_of(Error::none), EIO);
}

TEST(MountMode, TypesComeFromTheModesFileType) {
  EXPECT_EQ(mount::type_of_mode(S_IFREG | 0644), meta::Type::regular);
  EXPECT_EQ(mount::type_of_mode(S_IFDIR | 0755), meta::Type::directory);
  EXPECT_EQ(mount::type_of_mode(S_IFLNK | 0777), meta::Type::symlink);
  EXPECT_EQ(mount::type_of_mode(S_IFIFO), meta::Type::fifo);
  EXPECT_EQ(mount::type_of_mode(S_IFSOCK), meta::Type::socket);
  EXPECT_EQ(mount::type_of_mode(S_IFCHR), meta::Type::char_device);
  EXPECT_EQ(mount::type_of_mode(S_IFBLK), meta::Type::block_device);
  EXPECT_FALSE(mount::type_of_mode(0644).has_value());
}

// fallocate(2): PUNCH_HOLE only with KEEP_SIZE; ZERO_RANGE with or without it; mode 0 and KEEP_SIZE
// alone reserve. COLLAPSE_RANGE, INSERT_RANGE, UNSHARE_RANGE and any mix are not given.
TEST(MountMode, FallocateModesAsTheProtocolCarriesThem) {
  EXPECT_EQ(mount::allocate_of_mode(0), mount::Allocate::reserve);
  EXPECT_EQ(mount::allocate_of_mode(0x01), mount::Allocate::reserve);
  EXPECT_EQ(mount::allocate_of_mode(0x03), mount::Allocate::punch);
  EXPECT_EQ(mount::allocate_of_mode(0x10), mount::Allocate::zero);
  EXPECT_EQ(mount::allocate_of_mode(0x11), mount::Allocate::zero_keep_size);
  EXPECT_FALSE(mount::allocate_of_mode(0x02).has_value());
  EXPECT_FALSE(mount::allocate_of_mode(0x08).has_value());
  EXPECT_FALSE(mount::allocate_of_mode(0x20).has_value());
  EXPECT_FALSE(mount::allocate_of_mode(0x40).has_value());
  EXPECT_FALSE(mount::allocate_of_mode(0x12).has_value());
}

// renameat2(2): no flag, or exactly one of NOREPLACE, EXCHANGE and WHITEOUT.
TEST(MountMode, RenameFlagsAsTheProtocolCarriesThem) {
  EXPECT_EQ(mount::rename_flag_of(0), meta::RenameFlag::none);
  EXPECT_EQ(mount::rename_flag_of(1), meta::RenameFlag::noreplace);
  EXPECT_EQ(mount::rename_flag_of(2), meta::RenameFlag::exchange);
  EXPECT_EQ(mount::rename_flag_of(4), meta::RenameFlag::whiteout);
  EXPECT_FALSE(mount::rename_flag_of(3).has_value());
  EXPECT_FALSE(mount::rename_flag_of(8).has_value());
}

TEST_F(MountTest, AnEntryRaisesTheLookupCountAndHoldsTheInode) {  // N.1, N.3
  const meta::Ino ino = made("f");
  EXPECT_EQ(mount.lookups(ino), 1u);
  EXPECT_TRUE(mount.held(ino));
  const auto again = ask([&](auto r) { mount.lookup(root_ino, "f", r); });
  ASSERT_EQ(again->kind, Kind::entry);
  EXPECT_EQ(again->attributes.ino, ino);
  EXPECT_EQ(mount.lookups(ino), 2u);
  mount.forget(ino, 1);
  run();
  EXPECT_EQ(mount.lookups(ino), 1u);
  EXPECT_TRUE(mount.held(ino));
  mount.forget(ino, 1);
  run();
  EXPECT_EQ(mount.lookups(ino), 0u);
  EXPECT_FALSE(mount.held(ino));
}

TEST_F(MountTest, AFileWithNoNamesGoesWithTheLastLookup) {  // K.9
  const meta::Ino ino = made("f");
  const auto removed = ask([&](auto r) { mount.unlink(root_ino, "f", alice, r); });
  ASSERT_EQ(removed->kind, Kind::error);
  EXPECT_EQ(removed->errnum, 0);
  EXPECT_TRUE(metadata.space().has(ino));
  const auto attr = ask([&](auto r) { mount.getattr(ino, r); });
  EXPECT_EQ(attr->kind, Kind::attr);
  mount.forget(ino, 1);
  run();
  EXPECT_FALSE(metadata.space().has(ino));
}

TEST_F(MountTest, ARefusalReachesTheKernelAsItsErrno) {
  const auto missing = ask([&](auto r) { mount.lookup(root_ino, "nothing", r); });
  ASSERT_EQ(missing->kind, Kind::error);
  EXPECT_EQ(missing->errnum, ENOENT);
  made("d", meta::Type::directory);
  const auto twice = ask([&](auto r) { mount.make(root_ino, "d", meta::NewNode{meta::Type::directory, 0755, 0, {}}, alice, r); });
  ASSERT_EQ(twice->kind, Kind::error);
  EXPECT_EQ(twice->errnum, EEXIST);
}

TEST_F(MountTest, ReaddirplusCountsEveryEntryButDotAndDotDot) {  // L.3
  const meta::Ino a = made("a");
  const meta::Ino b = made("b");
  mount.forget(a, 1);
  mount.forget(b, 1);
  run();
  const auto listing = ask([&](auto r) { mount.readdir(root_ino, 0, 4096, true, r); });
  ASSERT_EQ(listing->kind, Kind::directory);
  EXPECT_TRUE(listing->plus);
  ASSERT_EQ(listing->listed.size(), 4u);
  EXPECT_EQ(listing->listed[0].name, ".");
  EXPECT_EQ(listing->listed[1].name, "..");
  EXPECT_EQ(mount.lookups(root_ino), 0u);
  EXPECT_EQ(mount.lookups(a), 1u);
  EXPECT_EQ(mount.lookups(b), 1u);
  EXPECT_TRUE(mount.held(a));
}

TEST_F(MountTest, OnlyTheEntriesThatFitAreCountedAndTheListingResumesAfterThem) {  // L.1, L.3
  const meta::Ino a = made("a");
  const meta::Ino b = made("b");
  mount.forget(a, 1);
  mount.forget(b, 1);
  run();
  const auto first = ask([&](auto r) { mount.readdir(root_ino, 0, 4096, true, r); }, 3);
  ASSERT_EQ(first->listed.size(), 3u);
  const meta::DirEntry last = first->listed[2];
  EXPECT_EQ(mount.lookups(last.attr.ino), 1u);
  const meta::Ino other = last.attr.ino == a ? b : a;
  EXPECT_EQ(mount.lookups(other), 0u);
  const auto rest = ask([&](auto r) { mount.readdir(root_ino, last.cookie, 4096, false, r); });
  ASSERT_EQ(rest->listed.size(), 1u);
  EXPECT_EQ(rest->listed[0].attr.ino, other);
  EXPECT_EQ(mount.lookups(other), 0u);
}

TEST_F(MountTest, AnAttributeAskedWithSizeZeroAnswersItsLength) {  // X.4
  const meta::Ino ino = made("f");
  const auto set = ask([&](auto r) { mount.setxattr(ino, "user.colour", text("blue"), meta::XattrFlag::either, alice, r); });
  ASSERT_EQ(set->errnum, 0);
  const auto size = ask([&](auto r) { mount.getxattr(ino, "user.colour", 0, alice, r); });
  ASSERT_EQ(size->kind, Kind::xattr_size);
  EXPECT_EQ(size->size, 4u);
  const auto short_buffer = ask([&](auto r) { mount.getxattr(ino, "user.colour", 3, alice, r); });
  ASSERT_EQ(short_buffer->kind, Kind::error);
  EXPECT_EQ(short_buffer->errnum, ERANGE);
  const auto value = ask([&](auto r) { mount.getxattr(ino, "user.colour", 4, alice, r); });
  ASSERT_EQ(value->kind, Kind::data);
  EXPECT_EQ(value->bytes, text("blue"));
}

TEST_F(MountTest, AListingOfAttributesIsNulSeparatedAndSizedAsOne) {  // X.4
  const meta::Ino ino = made("f");
  ask([&](auto r) { mount.setxattr(ino, "user.a", text("1"), meta::XattrFlag::either, alice, r); });
  ask([&](auto r) { mount.setxattr(ino, "user.bb", text("2"), meta::XattrFlag::either, alice, r); });
  const auto size = ask([&](auto r) { mount.listxattr(ino, 0, alice, r); });
  ASSERT_EQ(size->kind, Kind::xattr_size);
  EXPECT_EQ(size->size, 15u);
  const auto names = ask([&](auto r) { mount.listxattr(ino, 15, alice, r); });
  ASSERT_EQ(names->kind, Kind::data);
  EXPECT_EQ(names->bytes, data::Bytes({'u', 's', 'e', 'r', '.', 'a', 0, 'u', 's', 'e', 'r', '.', 'b', 'b', 0}));
  const auto short_buffer = ask([&](auto r) { mount.listxattr(ino, 14, alice, r); });
  EXPECT_EQ(short_buffer->errnum, ERANGE);
}

TEST_F(MountTest, AnInodeOfTheLastFoundingIsStaleUntilANewEntryNamesIt) {  // decision 109
  const meta::Ino ino = made("f");
  founded();
  EXPECT_FALSE(mount.held(ino));
  const auto old = ask([&](auto r) { mount.getattr(ino, r); });
  ASSERT_EQ(old->kind, Kind::error);
  EXPECT_EQ(old->errnum, ESTALE);
  EXPECT_EQ(ask([&](auto r) { mount.open(ino, O_RDONLY, alice, r); })->errnum, ESTALE);
  EXPECT_EQ(ask([&](auto r) { mount.getattr(root_ino, r); })->kind, Kind::attr);
  ASSERT_EQ(ask([&](auto r) { mount.lookup(root_ino, "f", r); })->kind, Kind::entry);
  EXPECT_TRUE(mount.held(ino));
  EXPECT_EQ(ask([&](auto r) { mount.getattr(ino, r); })->kind, Kind::attr);
  // The kernel forgets every entry it was given, whichever founding gave it.
  EXPECT_EQ(mount.lookups(ino), 2u);
  mount.forget(ino, 2);
  run();
  EXPECT_EQ(mount.lookups(ino), 0u);
  EXPECT_FALSE(mount.held(ino));
}

TEST_F(MountTest, TheHoldsOfTheLastFoundingAreLetGo) {  // decision 109, K.9
  const meta::Ino ino = made("f");
  ASSERT_EQ(ask([&](auto r) { mount.unlink(root_ino, "f", alice, r); })->errnum, 0);
  ASSERT_TRUE(metadata.space().has(ino));
  founded();
  EXPECT_FALSE(metadata.space().has(ino));
}

TEST_F(MountTest, AHoldUnderWayAtANewFoundingIsLetGoAfterIt) {  // decision 109
  const meta::Ino ino = made("f");
  mount.forget(ino, 1);
  run();
  metadata.hold_answers(true);
  auto reply = std::make_shared<ReplyFake>();
  mount.lookup(root_ino, "f", reply);
  run();
  metadata.release_answers();
  run();
  ASSERT_EQ(reply->kind, Kind::entry);
  ASSERT_EQ(metadata.held(), 1u) << "no hold is under way";
  founded();
  metadata.hold_answers(false);
  metadata.release_answers();
  run();
  EXPECT_FALSE(mount.held(ino));
  ASSERT_EQ(ask([&](auto r) { mount.unlink(root_ino, "f", alice, r); })->errnum, 0);
  EXPECT_FALSE(metadata.space().has(ino)) << "the last founding's hold stands";
}

TEST_F(MountTest, AnEntryThatComesLateIsTheLastFoundings) {  // decision 109
  const meta::Ino ino = made("f");
  metadata.hold_answers(true);
  auto reply = std::make_shared<ReplyFake>();
  mount.lookup(root_ino, "f", reply);
  run();
  founded();
  metadata.hold_answers(false);
  metadata.release_answers();
  run();
  EXPECT_EQ(reply->answers, 1);
  ASSERT_EQ(reply->kind, Kind::entry);
  EXPECT_FALSE(mount.held(ino));
  EXPECT_EQ(ask([&](auto r) { mount.getattr(ino, r); })->errnum, ESTALE);
}

TEST_F(MountTest, ACreateDoesNotCrossToAnotherFounding) {  // decision 109
  metadata.hold_answers(true);
  auto reply = std::make_shared<ReplyFake>();
  mount.create(root_ino, "f", 0644, 0, O_RDWR, alice, reply);
  run();
  ASSERT_EQ(metadata.held(), 1u);
  founded();
  metadata.hold_answers(false);
  metadata.release_answers();
  run();
  EXPECT_EQ(reply->answers, 1);
  ASSERT_EQ(reply->kind, Kind::error);
  EXPECT_EQ(reply->errnum, EIO);
}

TEST_F(MountTest, ARequestThatWaitsIsStaleOnceTheClusterIsFoundedAgain) {  // decision 109, C.7
  const meta::Ino ino = made("f");
  metadata.fail_next(Fault::unavailable);
  auto reply = std::make_shared<ReplyFake>();
  mount.getattr(ino, reply);
  run();
  ASSERT_EQ(mount.waiting(), 1u);
  founded();
  reach.reach();
  run();
  EXPECT_EQ(reply->answers, 1);
  ASSERT_EQ(reply->kind, Kind::error);
  EXPECT_EQ(reply->errnum, ESTALE);
}

TEST_F(MountTest, ARequestTheEngineDidNotDecideWaitsForTheCluster) {  // C.7
  const meta::Ino ino = made("f");
  metadata.fail_next(Fault::unavailable);
  auto reply = std::make_shared<ReplyFake>();
  mount.getattr(ino, reply);
  run();
  EXPECT_EQ(reply->answers, 0);
  EXPECT_EQ(mount.waiting(), 1u);
  EXPECT_EQ(reach.subscriptions(), 1u);
  reach.reach();
  run();
  EXPECT_EQ(reply->answers, 1);
  EXPECT_EQ(reply->kind, Kind::attr);
  EXPECT_EQ(mount.waiting(), 0u);
  EXPECT_EQ(mount.in_flight(), 0u);
}

TEST_F(MountTest, OneSubscriptionServesEveryWaitingRequest) {  // C.7, bounded work
  const meta::Ino ino = made("f");
  metadata.fail_next(Fault::unavailable, 3);
  std::vector<std::shared_ptr<ReplyFake>> replies;
  for (int i = 0; i < 3; ++i) {
    replies.push_back(std::make_shared<ReplyFake>());
    mount.getattr(ino, replies.back());
  }
  run();
  EXPECT_EQ(mount.waiting(), 3u);
  EXPECT_EQ(reach.subscriptions(), 1u);
  reach.reach();
  run();
  for (const auto& reply : replies) EXPECT_EQ(reply->kind, Kind::attr);
}

TEST_F(MountTest, AnInterruptWhileWaitingAnswersEintr) {  // C.5
  const meta::Ino ino = made("f");
  metadata.fail_next(Fault::unavailable);
  auto reply = std::make_shared<ReplyFake>();
  mount.getattr(ino, reply);
  run();
  ASSERT_EQ(mount.waiting(), 1u);
  reply->interrupt();
  run();
  EXPECT_EQ(reply->answers, 1);
  EXPECT_EQ(reply->errnum, EINTR);
  EXPECT_EQ(mount.waiting(), 0u);
  EXPECT_EQ(mount.in_flight(), 0u);
  reach.reach();
  run();
  EXPECT_EQ(reply->answers, 1);
}

TEST_F(MountTest, AnInterruptDuringAnEngineCallIsKeptForTheWaitAfterIt) {  // C.5
  const meta::Ino ino = made("f");
  metadata.fail_next(Fault::unavailable);
  auto reply = std::make_shared<ReplyFake>();
  mount.getattr(ino, reply);
  reply->interrupt();
  run();
  EXPECT_EQ(reply->answers, 1);
  EXPECT_EQ(reply->errnum, EINTR);
  EXPECT_EQ(mount.waiting(), 0u);
}

TEST_F(MountTest, AnInterruptLeavesACallTheEngineDecidesToItsAnswer) {  // C.5
  const meta::Ino ino = made("f");
  auto reply = std::make_shared<ReplyFake>();
  mount.getattr(ino, reply);
  reply->interrupt();
  run();
  EXPECT_EQ(reply->answers, 1);
  EXPECT_EQ(reply->kind, Kind::attr);
}

TEST_F(MountTest, AChangeThatTimedOutIsNotTriedAgain) {  // C.5: it may have committed
  metadata.fail_next(Fault::timed_out);
  const auto reply = ask([&](auto r) { mount.make(root_ino, "d", meta::NewNode{meta::Type::directory, 0755, 0, {}}, alice, r); });
  EXPECT_EQ(reply->errnum, EIO);
  EXPECT_EQ(mount.waiting(), 0u);
}

TEST_F(MountTest, AReadThatTimedOutIsTriedAgain) {  // C.7
  const meta::Ino ino = made("f");
  metadata.fail_next(Fault::timed_out);
  auto reply = std::make_shared<ReplyFake>();
  mount.getattr(ino, reply);
  run();
  EXPECT_EQ(mount.waiting(), 1u);
  reach.reach();
  run();
  EXPECT_EQ(reply->kind, Kind::attr);
}

TEST_F(MountTest, AWaitForTheClusterEndsWithEioAtItsBound) {  // C.7
  const meta::Ino ino = made("f");
  metadata.fail_next(Fault::unavailable);
  auto reply = std::make_shared<ReplyFake>();
  mount.getattr(ino, reply);
  tasks.pass(std::chrono::milliseconds(29999));
  EXPECT_EQ(reply->answers, 0);
  ASSERT_EQ(mount.waiting(), 1u);
  tasks.pass(std::chrono::milliseconds(1));
  EXPECT_EQ(reply->answers, 1);
  EXPECT_EQ(reply->errnum, EIO);
  EXPECT_EQ(mount.waiting(), 0u);
  EXPECT_EQ(mount.in_flight(), 0u);
  reach.reach();
  run();
  EXPECT_EQ(reply->answers, 1);
}

TEST_F(MountTest, ARequestTriedAgainKeepsItsFirstBound) {  // C.7
  const meta::Ino ino = made("f");
  metadata.fail_next(Fault::unavailable, 2);
  auto reply = std::make_shared<ReplyFake>();
  mount.getattr(ino, reply);
  tasks.pass(std::chrono::seconds(20));
  reach.reach();
  run();
  ASSERT_EQ(mount.waiting(), 1u);
  tasks.pass(std::chrono::seconds(10));
  EXPECT_EQ(reply->answers, 1);
  EXPECT_EQ(reply->errnum, EIO);
}

TEST_F(MountTest, ACallUnderWayAtTheBoundKeepsItsAnswer) {  // C.7
  const meta::Ino ino = made("f");
  metadata.fail_next(Fault::unavailable);
  auto reply = std::make_shared<ReplyFake>();
  mount.getattr(ino, reply);
  tasks.pass(std::chrono::seconds(20));
  ASSERT_EQ(mount.waiting(), 1u);
  metadata.hold_answers(true);
  reach.reach();
  tasks.pass(std::chrono::seconds(11));
  EXPECT_EQ(reply->answers, 0);
  metadata.hold_answers(false);
  metadata.release_answers();
  run();
  EXPECT_EQ(reply->answers, 1);
  EXPECT_EQ(reply->kind, Kind::attr);
}

TEST_F(MountTest, ACallUnderWayAtTheBoundIsNotTriedAgain) {  // C.7
  const meta::Ino ino = made("f");
  metadata.fail_next(Fault::unavailable, 2);
  auto reply = std::make_shared<ReplyFake>();
  mount.getattr(ino, reply);
  tasks.pass(std::chrono::seconds(20));
  ASSERT_EQ(mount.waiting(), 1u);
  metadata.hold_answers(true);
  reach.reach();
  tasks.pass(std::chrono::seconds(11));
  ASSERT_EQ(reply->answers, 0) << "no call was under way";
  metadata.hold_answers(false);
  metadata.release_answers();
  run();
  EXPECT_EQ(reply->answers, 1);
  EXPECT_EQ(reply->errnum, EIO);
  EXPECT_EQ(mount.waiting(), 0u);
}

TEST_F(MountNotWaitingTest, ABoundOfNoughtAnswersEioAtOnce) {  // C.7
  const meta::Ino ino = made("f");
  metadata.fail_next(Fault::unavailable);
  const auto reply = ask([&](auto r) { mount.getattr(ino, r); });
  EXPECT_EQ(reply->errnum, EIO);
  EXPECT_EQ(mount.waiting(), 0u);
}

TEST_F(MountBoundTest, PastTheBoundARequestAnswersEagainAtOnce) {  // C.8
  metadata.hold_answers(true);
  auto first = std::make_shared<ReplyFake>();
  mount.getattr(root_ino, first);
  auto second = std::make_shared<ReplyFake>();
  mount.getattr(root_ino, second);
  EXPECT_EQ(second->answers, 1);
  EXPECT_EQ(second->errnum, EAGAIN);
  run();
  EXPECT_EQ(first->answers, 0);
  metadata.hold_answers(false);
  metadata.release_answers();
  run();
  EXPECT_EQ(first->kind, Kind::attr);
  EXPECT_EQ(mount.in_flight(), 0u);
  const auto third = ask([&](auto r) { mount.getattr(root_ino, r); });
  EXPECT_EQ(third->kind, Kind::attr);
}

TEST_F(MountTest, StopAnswersEveryWaitingRequestAndRefusesLaterOnes) {
  const meta::Ino ino = made("f");
  metadata.fail_next(Fault::unavailable);
  auto reply = std::make_shared<ReplyFake>();
  mount.getattr(ino, reply);
  run();
  ASSERT_EQ(mount.waiting(), 1u);
  mount.stop();
  run();
  EXPECT_EQ(reply->errnum, EIO);
  const auto later = ask([&](auto r) { mount.getattr(ino, r); });
  EXPECT_EQ(later->errnum, EIO);
}

TEST_F(MountTest, ACreateHandsOnTheCallersUmask) {  // K.3
  const auto created = ask([&](auto r) { mount.create(root_ino, "f", S_IFREG | 0666, 027, O_RDWR, alice, r); });
  ASSERT_EQ(created->kind, Kind::create);
  EXPECT_EQ(created->attributes.mode, 0640u);
}

TEST_F(MountTest, AFileIsCreatedWrittenReadAndReleased) {  // D.1, D.11, K.1
  const auto created = ask([&](auto r) { mount.create(root_ino, "f", S_IFREG | 0644, 0, O_RDWR, alice, r); });
  ASSERT_EQ(created->kind, Kind::create);
  const meta::Ino ino = created->attributes.ino;
  const fs::Handle handle = created->handle;
  EXPECT_EQ(mount.lookups(ino), 1u);
  const auto wrote = ask([&](auto r) { mount.write(handle, 0, text("hello"), r); });
  ASSERT_EQ(wrote->kind, Kind::written);
  EXPECT_EQ(wrote->count, 5u);
  const auto got = ask([&](auto r) { mount.read(handle, 0, 100, r); });
  ASSERT_EQ(got->kind, Kind::data);
  EXPECT_EQ(got->bytes, text("hello"));
  const auto flushed = ask([&](auto r) { mount.flush(handle, r); });
  EXPECT_EQ(flushed->errnum, 0);
  EXPECT_EQ(metadata.space().extents(ino, 0, 0).value.size, 5u);
  const auto released = ask([&](auto r) { mount.release(handle, r); });
  EXPECT_EQ(released->errnum, 0);
}

TEST_F(MountTest, AHandleRefusesAnAccessItWasNotOpenedFor) {  // EBADF
  const meta::Ino ino = made("f");
  const auto opened = ask([&](auto r) { mount.open(ino, O_RDONLY, alice, r); });
  ASSERT_EQ(opened->kind, Kind::open);
  const auto wrote = ask([&](auto r) { mount.write(opened->handle, 0, text("x"), r); });
  EXPECT_EQ(wrote->errnum, EBADF);
  const auto read = ask([&](auto r) { mount.read(opened->handle, 0, 10, r); });
  EXPECT_EQ(read->kind, Kind::data);
}

#ifdef O_NOATIME
fs::Limits noting_reads() {
  fs::Limits limits;
  limits.relatime = true;
  return limits;
}

class MountRelatimeTest : public MountTest {
 protected:
  MountRelatimeTest() : MountTest(mount::Options{}, noting_reads()) {}
};

TEST_F(MountRelatimeTest, AFileOpenedWithNoatimeIsReadWithoutANote) {  // T.6
  const meta::Ino ino = made("f");
  const auto quiet = ask([&](auto r) { mount.open(ino, O_RDONLY | O_NOATIME, alice, r); });
  ASSERT_EQ(quiet->kind, Kind::open);
  EXPECT_EQ(ask([&](auto r) { mount.read(quiet->handle, 0, 10, r); })->kind, Kind::data);
  EXPECT_TRUE(metadata.reads_noted.empty());
  const auto plain = ask([&](auto r) { mount.open(ino, O_RDONLY, alice, r); });
  EXPECT_EQ(ask([&](auto r) { mount.read(plain->handle, 0, 10, r); })->kind, Kind::data);
  EXPECT_EQ(metadata.reads_noted, std::vector<meta::Ino>{ino});
}
#endif

TEST_F(MountTest, OpenWithTruncEmptiesTheFile) {  // D.7
  const auto created = ask([&](auto r) { mount.create(root_ino, "f", S_IFREG | 0644, 0, O_WRONLY, alice, r); });
  ask([&](auto r) { mount.write(created->handle, 0, text("hello"), r); });
  ask([&](auto r) { mount.release(created->handle, r); });
  const auto opened = ask([&](auto r) { mount.open(created->attributes.ino, O_WRONLY | O_TRUNC, alice, r); });
  ASSERT_EQ(opened->kind, Kind::open);
  const auto attr = ask([&](auto r) { mount.getattr(created->attributes.ino, r); });
  EXPECT_EQ(attr->attributes.size, 0u);
}

TEST_F(MountTest, FallocatePunchesZeroesAndRefusesAReservation) {  // D.9, decision 17
  const auto created = ask([&](auto r) { mount.create(root_ino, "f", S_IFREG | 0644, 0, O_RDWR, alice, r); });
  const meta::Ino ino = created->attributes.ino;
  ask([&](auto r) { mount.write(created->handle, 0, text("abcdefgh"), r); });
  const auto punched = ask([&](auto r) { mount.fallocate(ino, mount::Allocate::punch, 2, 3, alice, r); });
  EXPECT_EQ(punched->errnum, 0);
  const auto got = ask([&](auto r) { mount.read(created->handle, 0, 100, r); });
  EXPECT_EQ(got->bytes, data::Bytes({'a', 'b', 0, 0, 0, 'f', 'g', 'h'}));
  const auto kept = ask([&](auto r) { mount.fallocate(ino, mount::Allocate::zero_keep_size, 6, 10, alice, r); });
  EXPECT_EQ(kept->errnum, 0);
  EXPECT_EQ(ask([&](auto r) { mount.getattr(ino, r); })->attributes.size, 8u);
  const auto zeroed = ask([&](auto r) { mount.fallocate(ino, mount::Allocate::zero, 6, 10, alice, r); });
  EXPECT_EQ(zeroed->errnum, 0);
  EXPECT_EQ(ask([&](auto r) { mount.getattr(ino, r); })->attributes.size, 16u);
  const auto reserved = ask([&](auto r) { mount.fallocate(ino, mount::Allocate::reserve, 0, 100, alice, r); });
  EXPECT_EQ(reserved->errnum, EOPNOTSUPP);
  const auto empty = ask([&](auto r) { mount.fallocate(ino, mount::Allocate::punch, 0, 0, alice, r); });
  EXPECT_EQ(empty->errnum, EINVAL);
}

TEST_F(MountTest, DataAndHolesAreSoughtThroughAHandle) {  // D.10
  const auto created = ask([&](auto r) { mount.create(root_ino, "f", S_IFREG | 0644, 0, O_RDWR, alice, r); });
  ask([&](auto r) { mount.write(created->handle, 10, text("abc"), r); });
  const auto data_at = ask([&](auto r) { mount.seek(created->handle, 0, meta::Seek::data, r); });
  ASSERT_EQ(data_at->kind, Kind::position);
  EXPECT_EQ(data_at->offset, 10u);
  const auto hole_at = ask([&](auto r) { mount.seek(created->handle, 11, meta::Seek::hole, r); });
  EXPECT_EQ(hole_at->offset, 13u);
  EXPECT_EQ(ask([&](auto r) { mount.seek(created->handle, 13, meta::Seek::hole, r); })->errnum, ENXIO);
}

// The mount beside another node's, which asks for locks on the same files.
class MountLockTest : public MountTest {
 protected:
  explicit MountLockTest(mount::Options options = mount::Options{}) : MountTest(options) {
    const auto created = ask([&](auto r) { mount.create(root_ino, "f", S_IFREG | 0644, 0, O_RDWR, alice, r); });
    ino = created->attributes.ino;
    handle = created->handle;
    file = {ino, created->attributes.generation};
  }

  static fs::LockAsk want(lock::Holder holder, uint64_t first = 0, uint64_t last = lock::last_byte) { return {holder, 11, {first, last, lock::Mode::write}}; }
  int locks(fs::LockAsk what) {
    return ask([&](auto r) { mount.set_lock(handle, what, false, r); })->errnum;
  }
  std::shared_ptr<ReplyFake> waits(fs::LockAsk what) {
    auto reply = std::make_shared<ReplyFake>();
    mount.set_lock(handle, what, true, reply);
    run();
    return reply;
  }
  Fault other_asks(lock::Holder holder, uint64_t first = 0, uint64_t last = lock::last_byte) {
    std::optional<Fault> got;
    other.locks.try_lock({file, holder, 12, {first, last, lock::Mode::write}}, std::chrono::seconds(5), strand, [&](lock::Outcome<> out) { got = out.fault; });
    run();
    EXPECT_TRUE(got.has_value()) << "never answered";
    return got.value_or(Fault::failed);
  }
  void other_gives_up(lock::Holder holder) {
    other.locks.unlock(file, holder, 0, lock::last_byte, std::chrono::seconds(5), strand, [](lock::Outcome<>) {});
    run();
  }

  const lock::Holder process{lock::Kind::record, 1};
  const lock::Holder another{lock::Kind::record, 2};
  const lock::Holder description{lock::Kind::flock, 1};
  MountLocks other{cluster, tasks, time, strand, 2};
  meta::Ino ino = 0;
  fs::Handle handle = 0;
  meta::InodeRef file;
};

mount::Options exclusive_by_cluster() {
  mount::Options options;
  options.cluster_exclusive = true;
  return options;
}

// A mount set to have the cluster decide O_EXCL and RENAME_NOREPLACE.
class MountExclusiveTest : public MountTest {
 protected:
  MountExclusiveTest() : MountTest(exclusive_by_cluster()) {}
};

TEST_F(MountExclusiveTest, OnlyAnExclusiveCreateAsksTheCluster) {  // M.15
  EXPECT_EQ(ask([&](auto r) { mount.create(root_ino, "f", S_IFREG | 0644, 0, O_RDWR | O_CREAT, alice, r); })->kind, Kind::create);
  made("d", meta::Type::directory);
  EXPECT_EQ(held.registers.changes, 0);
  const auto exclusive = ask([&](auto r) { mount.create(root_ino, "g", S_IFREG | 0644, 0, O_RDWR | O_CREAT | O_EXCL, alice, r); });
  EXPECT_EQ(exclusive->kind, Kind::create);
  EXPECT_GT(held.registers.changes, 0);
}

TEST_F(MountExclusiveTest, OnlyARenameThatDoesNotReplaceAsksTheCluster) {  // M.15
  made("f");
  EXPECT_EQ(ask([&](auto r) { mount.rename(root_ino, "f", root_ino, "g", meta::RenameFlag::none, alice, r); })->errnum, 0);
  EXPECT_EQ(held.registers.changes, 0);
  EXPECT_EQ(ask([&](auto r) { mount.rename(root_ino, "g", root_ino, "h", meta::RenameFlag::noreplace, alice, r); })->errnum, 0);
  EXPECT_GT(held.registers.changes, 0);
}

TEST_F(MountExclusiveTest, WithoutAMajorityAnExclusiveCreateAnswersEioAndIsNotTriedAgain) {  // M.15
  held.registers.cut_off = true;
  auto reply = std::make_shared<ReplyFake>();
  mount.create(root_ino, "f", S_IFREG | 0644, 0, O_RDWR | O_CREAT | O_EXCL, alice, reply);
  tasks.pass(std::chrono::seconds(29));
  EXPECT_EQ(reply->answers, 0);
  tasks.pass(std::chrono::seconds(2));
  EXPECT_EQ(reply->answers, 1);
  EXPECT_EQ(reply->errnum, EIO);
  EXPECT_EQ(mount.waiting(), 0u);
  EXPECT_EQ(ask([&](auto r) { mount.lookup(root_ino, "f", r); })->errnum, ENOENT);
}

TEST_F(MountTest, AMountNotSetToDecidesExclusiveCreatesAlone) {  // M.15
  EXPECT_EQ(ask([&](auto r) { mount.create(root_ino, "f", S_IFREG | 0644, 0, O_RDWR | O_CREAT | O_EXCL, alice, r); })->kind, Kind::create);
  EXPECT_EQ(ask([&](auto r) { mount.rename(root_ino, "f", root_ino, "g", meta::RenameFlag::noreplace, alice, r); })->errnum, 0);
  EXPECT_EQ(held.registers.changes, 0);
}

class MountLockNotWaitingTest : public MountLockTest {
 protected:
  MountLockNotWaitingTest() : MountLockTest(not_waiting()) {}
};

class MountLockBoundTest : public MountLockTest {
 protected:
  MountLockBoundTest() : MountLockTest(one_at_a_time()) {}
};

TEST_F(MountLockTest, ALockInTheWayAnswersEagain) {  // P.4
  ASSERT_EQ(other_asks(process), Fault::none);
  EXPECT_EQ(locks(want(process)), EAGAIN);
  EXPECT_EQ(mount.waiting(), 0u);
  other_gives_up(process);
  EXPECT_EQ(locks(want(process)), 0);
  EXPECT_EQ(other_asks(process), Fault::conflict);
}

TEST_F(MountLockTest, AWaitIsGrantedWhenTheOtherNodeGivesUp) {  // P.4
  ASSERT_EQ(other_asks(process), Fault::none);
  const auto waiting = waits(want(process));
  EXPECT_EQ(waiting->answers, 0);
  EXPECT_EQ(mount.lock_waits(), 1u);
  EXPECT_EQ(mount.in_flight(), 0u);
  other_gives_up(process);
  EXPECT_EQ(waiting->answers, 1);
  EXPECT_EQ(waiting->errnum, 0);
  EXPECT_EQ(mount.lock_waits(), 0u);
  EXPECT_EQ(other_asks(process), Fault::conflict);
}

TEST_F(MountLockTest, AWaitForALockOutlastsTheClustersBound) {  // C.7, P.4, M.16
  held.registers.cut_off = true;
  const auto waiting = waits(want(process));
  tasks.pass(std::chrono::seconds(31));
  ASSERT_EQ(mount.waiting(), 1u) << "the cluster was not missed";
  tasks.pass(std::chrono::seconds(60));
  EXPECT_EQ(waiting->answers, 0);
  held.registers.cut_off = false;
  reach.reach();
  tasks.pass(std::chrono::seconds(5));
  EXPECT_EQ(waiting->answers, 1);
  EXPECT_EQ(waiting->errnum, 0);
}

TEST_F(MountLockNotWaitingTest, AWaitForALockIsNotEndedByABoundOfNought) {  // C.7, P.4, M.16
  held.registers.cut_off = true;
  const auto waiting = waits(want(process));
  tasks.pass(std::chrono::seconds(31));
  EXPECT_EQ(waiting->answers, 0);
  ASSERT_EQ(mount.waiting(), 1u) << "the cluster was not missed";
  waiting->interrupt();
  run();
  EXPECT_EQ(waiting->answers, 1);
  EXPECT_EQ(waiting->errnum, EINTR);
}

TEST_F(MountLockTest, AnInterruptEndsAWaitForALock) {  // P.4, C.5
  ASSERT_EQ(other_asks(process), Fault::none);
  const auto waiting = waits(want(process));
  ASSERT_EQ(waiting->answers, 0);
  waiting->interrupt();
  run();
  EXPECT_EQ(waiting->answers, 1);
  EXPECT_EQ(waiting->errnum, EINTR);
  EXPECT_EQ(mount.lock_waits(), 0u);
  other_gives_up(process);
  EXPECT_EQ(other_asks(another), Fault::none);
}

TEST_F(MountLockTest, AnInterruptBeforeTheWaitBeganEndsIt) {  // P.4, C.5
  ASSERT_EQ(other_asks(process), Fault::none);
  const auto waiting = std::make_shared<ReplyFake>();
  waiting->interrupted_already = true;
  mount.set_lock(handle, want(process), true, waiting);
  run();
  EXPECT_EQ(waiting->answers, 1);
  EXPECT_EQ(waiting->errnum, EINTR);
}

TEST_F(MountLockTest, StoppingTheFilesystemEndsAWaitWithEio) {
  ASSERT_EQ(other_asks(process), Fault::none);
  const auto waiting = waits(want(process));
  ASSERT_EQ(waiting->answers, 0);
  mount.stop();
  filesystem.stop(std::chrono::seconds(5), strand, [](auto) {});
  run();
  EXPECT_EQ(waiting->answers, 1);
  EXPECT_EQ(waiting->errnum, EIO);
}

TEST_F(MountLockTest, ATestAnswersTheLockInTheWayOrNone) {  // P.3
  const auto test = [&] { return ask([&](auto r) { mount.test_lock(handle, want(process), r); }); };
  const auto none = test();
  ASSERT_EQ(none->kind, Kind::lock);
  EXPECT_FALSE(none->conflict.has_value());
  ASSERT_EQ(other_asks(process, 3, 7), Fault::none);
  const auto found = test();
  ASSERT_EQ(found->kind, Kind::lock);
  ASSERT_TRUE(found->conflict.has_value());
  EXPECT_EQ(found->conflict->range.first, 3u);
  EXPECT_EQ(found->conflict->range.last, 7u);
  EXPECT_EQ(found->conflict->pid, 0u);
}

TEST_F(MountLockTest, AnUnlockGivesUpTheBytesNamed) {  // P.1
  ASSERT_EQ(locks(want(process, 0, 19)), 0);
  EXPECT_EQ(ask([&](auto r) { mount.drop_lock(handle, process, 0, 9, r); })->errnum, 0);
  EXPECT_EQ(other_asks(process, 0, 9), Fault::none);
  EXPECT_EQ(other_asks(process, 10, 19), Fault::conflict);
}

TEST_F(MountLockTest, ACloseGivesUpItsProcessesRecordLocksAndAReleaseTheRest) {  // P.2
  ASSERT_EQ(locks(want(process, 0, 9)), 0);
  ASSERT_EQ(locks(want(another, 10, 19)), 0);
  ASSERT_EQ(locks(want(description)), 0);
  EXPECT_EQ(ask([&](auto r) { mount.close(handle, process.id, r); })->errnum, 0);
  EXPECT_EQ(other_asks(process, 0, 9), Fault::none);
  EXPECT_EQ(other_asks(process, 10, 19), Fault::conflict);
  EXPECT_EQ(other_asks(description), Fault::conflict);
  EXPECT_EQ(ask([&](auto r) { mount.release(handle, r); })->errnum, 0);
  EXPECT_EQ(other_asks(process, 10, 19), Fault::none);
  EXPECT_EQ(other_asks(description), Fault::none);
}

TEST_F(MountLockTest, AnInterruptedCloseLeavesItsLocksToRelease) {  // P.2, C.5
  ASSERT_EQ(locks(want(process)), 0);
  ask([&](auto r) { mount.write(handle, 0, text("hello"), r); });
  pieces.fail_next(Fault::unavailable);
  auto closing = std::make_shared<ReplyFake>();
  mount.close(handle, process.id, closing);
  run();
  ASSERT_EQ(closing->answers, 0);
  closing->interrupt();
  run();
  EXPECT_EQ(closing->errnum, EINTR);
  EXPECT_EQ(other_asks(process), Fault::conflict);
  EXPECT_EQ(ask([&](auto r) { mount.release(handle, r); })->errnum, 0);
  EXPECT_EQ(other_asks(process), Fault::none);
  EXPECT_EQ(metadata.space().extents(ino, 0, 0).value.size, 5u);
}

TEST_F(MountLockTest, AfterALostLockNothingIsChangedThroughItsDescriptor) {  // P.5
  ask([&](auto r) { mount.write(handle, 0, text("hello"), r); });
  ASSERT_EQ(ask([&](auto r) { mount.flush(handle, r); })->errnum, 0);
  ASSERT_EQ(locks(want(process)), 0);
  held.end_lease();
  tasks.pass(std::chrono::seconds(11));
  meta::SetAttr shorter;
  shorter.size = 1;
  EXPECT_EQ(ask([&](auto r) { mount.setattr(ino, shorter, alice, r, handle); })->errnum, EIO);
  EXPECT_EQ(ask([&](auto r) { mount.fallocate(ino, mount::Allocate::zero, 0, 9, alice, r, handle); })->errnum, EIO);
  EXPECT_EQ(ask([&](auto r) { mount.getattr(ino, r); })->attributes.size, 5u);
  // By the file's name there is no descriptor to have lost anything.
  const auto by_name = ask([&](auto r) { mount.setattr(ino, shorter, alice, r); });
  ASSERT_EQ(by_name->kind, Kind::attr);
  EXPECT_EQ(by_name->attributes.size, 1u);
}

TEST_F(MountLockTest, AChangeThroughADescriptorWhoseLocksStandIsMade) {  // P.5
  ASSERT_EQ(locks(want(process)), 0);
  meta::SetAttr longer;
  longer.size = 4;
  const auto grown = ask([&](auto r) { mount.setattr(ino, longer, alice, r, handle); });
  ASSERT_EQ(grown->kind, Kind::attr);
  EXPECT_EQ(grown->attributes.size, 4u);
  EXPECT_EQ(ask([&](auto r) { mount.fallocate(ino, mount::Allocate::zero, 0, 9, alice, r, handle); })->errnum, 0);
  EXPECT_EQ(ask([&](auto r) { mount.getattr(ino, r); })->attributes.size, 9u);
}

TEST_F(MountLockBoundTest, WaitsForLocksHaveABoundOfTheirOwn) {  // C.8
  ASSERT_EQ(other_asks(process), Fault::none);
  const auto first = waits(want(process));
  ASSERT_EQ(first->answers, 0);
  const auto second = waits(want(another));
  EXPECT_EQ(second->answers, 1);
  EXPECT_EQ(second->errnum, ENOLCK);
  // The one waiting keeps no other request out.
  EXPECT_EQ(ask([&](auto r) { mount.getattr(ino, r); })->kind, Kind::attr);
  other_gives_up(process);
  EXPECT_EQ(first->errnum, 0);
}

TEST_F(MountLockBoundTest, WhatGivesALockUpIsTakenPastTheBound) {  // C.8, P.2
  ASSERT_EQ(locks(want(process, 0, 9)), 0);
  ASSERT_EQ(locks(want(another, 0, 9)), EAGAIN);
  ASSERT_EQ(locks(want(another, 10, 19)), 0);
  ASSERT_EQ(locks(want(description)), 0);
  metadata.hold_answers(true);
  auto busy = std::make_shared<ReplyFake>();
  mount.getattr(ino, busy);
  auto refused = std::make_shared<ReplyFake>();
  mount.getattr(ino, refused);
  ASSERT_EQ(refused->errnum, EAGAIN);
  // In the kernel's order: a release comes once every other call through the handle was answered.
  EXPECT_EQ(ask([&](auto r) { mount.drop_lock(handle, process, 0, 9, r); })->errnum, 0);
  EXPECT_EQ(ask([&](auto r) { mount.close(handle, another.id, r); })->errnum, 0);
  EXPECT_EQ(busy->answers, 0);
  EXPECT_EQ(mount.in_flight(), 1u);
  auto released = std::make_shared<ReplyFake>();
  mount.release(handle, released);
  EXPECT_EQ(mount.in_flight(), 2u);
  run();
  // It ends in the metadata, whose answers are held.
  metadata.hold_answers(false);
  metadata.release_answers();
  run();
  EXPECT_EQ(busy->kind, Kind::attr);
  EXPECT_EQ(released->answers, 1);
  EXPECT_EQ(released->errnum, 0);
  EXPECT_EQ(mount.in_flight(), 0u);
  EXPECT_EQ(other_asks(process, 0, 19), Fault::none);
  EXPECT_EQ(other_asks(description), Fault::none);
}

TEST_F(MountTest, OpendirTakesDirectoriesOnly) {
  const meta::Ino file = made("f");
  const auto refused = ask([&](auto r) { mount.opendir(file, r); });
  EXPECT_EQ(refused->errnum, ENOTDIR);
  const auto opened = ask([&](auto r) { mount.opendir(root_ino, r); });
  EXPECT_EQ(opened->kind, Kind::open);
  const auto closed = ask([&](auto r) { mount.directory_done(r); });
  EXPECT_EQ(closed->errnum, 0);
}

TEST_F(MountTest, StatfsReportsTheCapacityBesideTheUsage) {  // F.1
  made("f");
  const auto usage = ask([&](auto r) { mount.statfs(r); });
  ASSERT_EQ(usage->kind, Kind::usage);
  EXPECT_EQ(usage->stat.block_size, 4096u);
  EXPECT_EQ(usage->stat.blocks, capacity_bytes / 4096);
  EXPECT_LE(usage->stat.blocks_free, usage->stat.blocks);
  EXPECT_GE(usage->stat.files, 2u);
  EXPECT_EQ(usage->stat.max_name, meta::name_max);
}

TEST_F(MountTest, StatfsUnderAQuotaReportsTheQuotaAsTheCapacity) {  // F.1, M.41
  made("f");
  const auto statfs = [&] { return ask([&](auto r) { mount.statfs(r); })->stat; };
  const uint64_t files = statfs().files - statfs().files_free;
  metadata.quota = {10 * 4096, files + 3};
  EXPECT_EQ(statfs().blocks, 10u);
  EXPECT_EQ(statfs().blocks_free, 10u);
  EXPECT_EQ(statfs().files, files + 3);
  EXPECT_EQ(statfs().files_free, 3u);
  // Bounded in files alone, and already past it, as after a merge.
  metadata.quota = {0, 1};
  EXPECT_EQ(statfs().blocks, capacity_bytes / 4096);
  EXPECT_EQ(statfs().files, files);
  EXPECT_EQ(statfs().files_free, 0u);
}

TEST_F(MountTest, ASymlinkReadsBackItsTarget) {  // N.4, K.6
  const auto made_link = ask([&](auto r) { mount.make(root_ino, "l", meta::NewNode{meta::Type::symlink, 0777, 0, "target/path"}, alice, r); });
  ASSERT_EQ(made_link->kind, Kind::entry);
  const auto target = ask([&](auto r) { mount.readlink(made_link->attributes.ino, r); });
  ASSERT_EQ(target->kind, Kind::link_target);
  EXPECT_EQ(target->target, "target/path");
}

TEST_F(MountTest, AnEntryCarriesItsFilesGeneration) {  // decision 52
  const auto entry = ask([&](auto r) { mount.make(root_ino, "f", meta::NewNode{meta::Type::regular, 0644, 0, {}}, alice, r); });
  ASSERT_EQ(entry->kind, Kind::entry);
  EXPECT_EQ(entry->attributes.generation, meta::Namespace::generation);
  const meta::Ino ino = entry->attributes.ino;
  metadata.rebirth(ino);
  const auto found = ask([&](auto r) { mount.lookup(root_ino, "f", r); });
  ASSERT_EQ(found->kind, Kind::entry);
  EXPECT_EQ(found->attributes.generation, meta::Namespace::generation + 1);
  // The kernel's entry now names the file under the number.
  const auto attr = ask([&](auto r) { mount.getattr(ino, r); });
  EXPECT_EQ(attr->kind, Kind::attr);
}

TEST_F(MountTest, AFileBornUnderTheNumberSinceAnswersEstale) {  // decision 52
  const auto created = ask([&](auto r) { mount.create(root_ino, "f", S_IFREG | 0644, 0, O_RDWR, alice, r); });
  ASSERT_EQ(created->kind, Kind::create);
  const meta::Ino ino = created->attributes.ino;
  const fs::Handle handle = created->handle;
  // Another file now stands under the number, as after a renumbering at a merge.
  metadata.rebirth(ino);
  EXPECT_EQ(ask([&](auto r) { mount.getattr(ino, r); })->errnum, ESTALE);
  meta::SetAttr chmod;
  chmod.mode = 0600;
  EXPECT_EQ(ask([&](auto r) { mount.setattr(ino, chmod, alice, r); })->errnum, ESTALE);
  // The write is buffered; its commit names the file the handle was opened on.
  ask([&](auto r) { mount.write(handle, 0, text("hello"), r); });
  EXPECT_EQ(ask([&](auto r) { mount.flush(handle, r); })->errnum, ESTALE);
  EXPECT_EQ(ask([&](auto r) { mount.read(handle, 0, 10, r); })->errnum, ESTALE);
  // The other file is as it was.
  const auto other = metadata.space().getattr(ino);
  ASSERT_TRUE(other.ok());
  EXPECT_EQ(other.value.mode & 07777, 0644u);
  EXPECT_EQ(other.value.size, 0u);
  ask([&](auto r) { mount.release(handle, r); });
}

}  // namespace
}  // namespace ath::test
