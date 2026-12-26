//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// A mount's locks in the registers (ath/lock/register_locks.h), against P.1 to P.5, M.16 and decisions 73
// and 84, with two mounts on one cluster's registers and time moved by the test:
// - a lock excludes across mounts, a non-blocking request answers conflict, a blocking one waits until
//   granted or interrupted, and an interrupted one holds nothing;
// - a write lock given up publishes the head first and raises the fence; a read lock publishes nothing;
//   a lock is granted only once this node's head covers the fence, and given back when it does not;
// - so it is when the table was removed and its fence is in the floor alone: the floor is read once the
//   holder is in the table, unless the table's fence has it, and only a holder that reached it says so;
// - fsync under a write lock raises the fence, and under none does nothing;
// - a name in a directory has a lock of its own, and a confirm raises its fence only while the cluster's
//   table still has the lock, keeps the lock, and fails or times out otherwise (M.15, decision 76);
// - a lease is renewed while a lock is held; one not renewed for the period and the margin is ended by
//   a waiter, never sooner, and never while it moves; an ended one's locks do not refuse anyone;
// - a holder whose lease is in doubt waits, goes on when it is renewed, and is lost when it ended;
// - a client's lease lives as long as the client asks, for a period from its last asking, whatever of its
//   requests still waits on the node; and it is told when a holder's locks were lost;
// - an unlock no majority took is made once one can; a change whose answer was lost is settled;
// - a client's lock moves to its new store node's lease only while its old lease stands, before and after the
//   change; what had ended is lost though nobody took the range, and nothing of it is left behind;
// - once the cluster is founded again nothing of the last founding is held, asked for or written: its lease
//   is ended, and a lock taken anew waits for the fence like a first one.

#include <gtest/gtest.h>

#include <algorithm>
#include <boost/asio/io_context.hpp>
#include <chrono>
#include <map>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "ath/lock/register_locks.h"
#include "ath/test/fakes/fs_fakes.h"
#include "ath/test/fakes/lock_fakes.h"

namespace ath::lock {
namespace {

using namespace std::chrono_literals;
using dagda::heads::HeadClock;
using dannan::contract::Fault;

const meta::InodeRef file{42, 7};
// A name in the directory of that number.
const Place entry{file, "entry"};
constexpr uint64_t whole = last_byte;

HeadClock clock_of(uint8_t author, uint64_t sequence) {
  dagda::heads::NodeId id;
  id.bytes.fill(author);
  return {{id, sequence}};
}

// Steady time, and the tasks waiting on it.
struct World {
  boost::asio::io_context io;
  test::TimeFake time;
  test::LockCluster cluster;
  test::TasksFake tasks{io, time};

  dannan::contract::Schedule schedule() { return tasks.schedule(); }
  void drain() { tasks.drain(); }
  void pass(std::chrono::milliseconds by) { tasks.pass(by); }
};

struct Mount {
  using Answer = Locks::Answer;

  Mount(World& in, uint8_t tag, Renewal renewal = Renewal::by_timer)
      : world(in),
        registers(in.cluster),
        locks(
            registers, fence, in.time, in.schedule(),
            [this, tag] {
              LeaseId id{};
              id[0] = tag;
              id[1] = ++drawn;
              return id;
            },
            [this](const Place& place) { released.push_back(place); }, in.io.get_executor(), Timing{}, renewal,
            dannan::status::ScopedLogger(std::make_shared<dannan::status::NullSink>(), "lock")) {}

  Want want(uint64_t holder, Mode mode, uint64_t first = 0, uint64_t last = whole) const {
    return {file, {Kind::record, holder}, static_cast<uint32_t>(holder * 10), {first, last, mode}};
  }
  Answer into(std::optional<Fault>& got) {
    return [&got](Outcome<> outcome) { got = outcome.fault; };
  }
  // Both give what was answered at once, and nothing for a request still waiting, whose answer is dropped.
  std::optional<Fault> try_lock(uint64_t holder, Mode mode, uint64_t first = 0, uint64_t last = whole) {
    const auto got = std::make_shared<std::optional<Fault>>();
    locks.try_lock(want(holder, mode, first, last), 5s, world.io.get_executor(), [got](Outcome<> outcome) { *got = outcome.fault; });
    world.drain();
    return *got;
  }
  std::optional<Fault> unlock(uint64_t holder, uint64_t first = 0, uint64_t last = whole) {
    const auto got = std::make_shared<std::optional<Fault>>();
    locks.unlock(file, {Kind::record, holder}, first, last, 5s, world.io.get_executor(), [got](Outcome<> outcome) { *got = outcome.fault; });
    world.drain();
    return *got;
  }
  // As unlock, the table being removed before anybody hears that it changed.
  std::optional<Fault> locks_given_up_and_removed(uint64_t holder) {
    const auto got = std::make_shared<std::optional<Fault>>();
    locks.unlock(file, {Kind::record, holder}, 0, whole, 5s, world.io.get_executor(), [got](Outcome<> outcome) { *got = outcome.fault; });
    world.io.restart();
    while (world.cluster.table(file).fence().empty() && world.io.poll_one() > 0) {
    }
    world.cluster.remove(file);
    world.drain();
    return *got;
  }
  std::optional<Fault> try_lock_at(const Place& place, uint64_t holder) {
    const auto got = std::make_shared<std::optional<Fault>>();
    Want asked = want(holder, Mode::write);
    asked.place = place;
    locks.try_lock(asked, 5s, world.io.get_executor(), [got](Outcome<> outcome) { *got = outcome.fault; });
    world.drain();
    return *got;
  }
  // Of the lock on `entry`.
  std::optional<Fault> confirm(uint64_t holder) {
    const auto got = std::make_shared<std::optional<Fault>>();
    locks.confirm(entry, {Kind::record, holder}, 5s, world.io.get_executor(), [got](Outcome<> outcome) { *got = outcome.fault; });
    world.drain();
    return *got;
  }
  World& world;
  test::RegistersFake registers;
  test::FenceFake fence;
  uint8_t drawn = 0;
  std::vector<Place> released;
  RegisterLocks locks;
};

class LocksTest : public ::testing::Test {
 protected:
  // The answers of requests still waiting outlive the mounts.
  std::optional<Fault> first_answer;
  std::optional<Fault> second_answer;
  World world;
  Mount a{world, 1};
  Mount b{world, 2};
};

TEST_F(LocksTest, AWriteLockExcludesTheOtherMountUntilItIsGivenUp) {
  EXPECT_EQ(a.try_lock(1, Mode::write), Fault::none);
  EXPECT_EQ(b.try_lock(1, Mode::read), Fault::conflict);
  EXPECT_EQ(a.unlock(1), Fault::none);
  EXPECT_EQ(b.try_lock(1, Mode::read), Fault::none);
}

TEST_F(LocksTest, TwoHoldersOfOneMountExcludeEachOther) {
  EXPECT_EQ(a.try_lock(1, Mode::write, 0, 9), Fault::none);
  EXPECT_EQ(a.try_lock(2, Mode::write, 9, 9), Fault::conflict);
  EXPECT_EQ(a.try_lock(2, Mode::write, 10, 19), Fault::none);
}

TEST_F(LocksTest, AMountSaysWhenItHoldsNothingAtAPlace) {
  ASSERT_EQ(a.try_lock(1, Mode::write, 0, 9), Fault::none);
  ASSERT_EQ(a.try_lock(2, Mode::write, 10, 19), Fault::none);
  a.locks.lock(a.want(3, Mode::write, 0, 9), world.io.get_executor(), a.into(first_answer));
  world.drain();
  ASSERT_EQ(a.unlock(2), Fault::none);
  EXPECT_TRUE(a.released.empty());
  // The one that waited has it now.
  ASSERT_EQ(a.unlock(1), Fault::none);
  world.drain();
  ASSERT_EQ(first_answer, Fault::none);
  EXPECT_TRUE(a.released.empty());
  ASSERT_EQ(a.unlock(3), Fault::none);
  EXPECT_EQ(a.released, std::vector<Place>{Place(file)});
}

TEST_F(LocksTest, AWaiterIsGrantedWhenTheLockIsGivenUp) {
  ASSERT_EQ(a.try_lock(1, Mode::write), Fault::none);
  b.locks.lock(b.want(1, Mode::write), world.io.get_executor(), b.into(first_answer));
  world.drain();
  EXPECT_FALSE(first_answer);
  ASSERT_EQ(a.unlock(1), Fault::none);
  world.drain();
  EXPECT_EQ(first_answer, Fault::none);
  EXPECT_EQ(a.try_lock(1, Mode::read), Fault::conflict);
}

TEST_F(LocksTest, ALockGivenUpWhileTheWaiterLooksAtItsLeaseIsGrantedAtOnce) {
  ASSERT_EQ(a.try_lock(1, Mode::write), Fault::none);
  b.locks.lock(b.want(1, Mode::write), world.io.get_executor(), b.into(first_answer));
  // The waiter has been refused, and has yet to read the holder's lease and wait.
  world.io.restart();
  while (b.registers.changes < 1 && world.io.poll_one() > 0) {
  }
  ASSERT_EQ(b.registers.changes, 1);
  ASSERT_EQ(b.registers.lease_reads, 0);
  LeaseId holding{};
  holding[0] = 1;
  holding[1] = 1;
  Table given_up = world.cluster.table(file);
  ASSERT_FALSE(given_up.held({holding, Kind::record, 1}).empty());
  given_up.set({holding, Kind::record, 1}, 0, {});
  world.cluster.put(file, given_up);
  world.drain();
  EXPECT_EQ(b.registers.lease_reads, 1);
  EXPECT_EQ(first_answer, Fault::none);
}

TEST_F(LocksTest, AnInterruptedWaiterHoldsNothing) {
  ASSERT_EQ(a.try_lock(1, Mode::write), Fault::none);
  const auto ticket = b.locks.lock(b.want(1, Mode::write), world.io.get_executor(), b.into(first_answer));
  world.drain();
  b.locks.interrupt(ticket);
  world.drain();
  EXPECT_EQ(first_answer, Fault::cancelled);
  ASSERT_EQ(a.unlock(1), Fault::none);
  world.pass(10s);
  EXPECT_EQ(world.cluster.table(file).owners().size(), 0u);
}

TEST_F(LocksTest, ABoundedWaitIsGrantedWhenTheLockIsGivenUp) {
  ASSERT_EQ(a.try_lock(1, Mode::write), Fault::none);
  b.locks.lock_by(b.want(1, Mode::write), 5s, world.io.get_executor(), b.into(first_answer));
  world.pass(4s);
  EXPECT_FALSE(first_answer);
  ASSERT_EQ(a.unlock(1), Fault::none);
  world.drain();
  EXPECT_EQ(first_answer, Fault::none);
}

TEST_F(LocksTest, ABoundedWaitEndsAtItsDeadlineHoldingNothing) {
  ASSERT_EQ(a.try_lock(1, Mode::write), Fault::none);
  b.locks.lock_by(b.want(1, Mode::write), 5s, world.io.get_executor(), b.into(first_answer));
  world.pass(6s);
  EXPECT_EQ(first_answer, Fault::timed_out);
  ASSERT_EQ(a.unlock(1), Fault::none);
  world.pass(10s);
  EXPECT_EQ(world.cluster.table(file).owners().size(), 0u);
}

TEST_F(LocksTest, ABoundedWaitWhoseHeadNeverCoversTheFenceGivesTheLockBack) {
  ASSERT_EQ(a.try_lock(1, Mode::write), Fault::none);
  a.fence.advance(clock_of(1, 5));
  ASSERT_EQ(a.unlock(1), Fault::none);
  b.locks.lock_by(b.want(1, Mode::write), 5s, world.io.get_executor(), b.into(first_answer));
  world.pass(4s);
  EXPECT_FALSE(first_answer);
  EXPECT_EQ(world.cluster.table(file).owners().size(), 1u);
  world.pass(2s);
  EXPECT_EQ(first_answer, Fault::timed_out);
  EXPECT_EQ(world.cluster.table(file).owners().size(), 0u);
}

TEST_F(LocksTest, ABoundedWaitWithoutAMajorityTimesOut) {
  b.registers.cut_off = true;
  b.locks.lock_by(b.want(1, Mode::write), 5s, world.io.get_executor(), b.into(first_answer));
  world.pass(4s);
  EXPECT_FALSE(first_answer);
  world.pass(2s);
  EXPECT_EQ(first_answer, Fault::timed_out);
}

TEST_F(LocksTest, AHolderMayUnlockWhileItWaitsForAnotherLock) {
  ASSERT_EQ(a.try_lock(1, Mode::write, 0, 9), Fault::none);
  ASSERT_EQ(b.try_lock(1, Mode::write, 20, 29), Fault::none);
  a.locks.lock(a.want(1, Mode::write, 20, 29), world.io.get_executor(), a.into(first_answer));
  world.drain();
  EXPECT_EQ(a.unlock(1, 0, 9), Fault::none);
  EXPECT_FALSE(first_answer);
  EXPECT_EQ(b.try_lock(1, Mode::write, 0, 9), Fault::none);
}

TEST_F(LocksTest, AWriteLockGivenUpPublishesAndRaisesTheFence) {
  ASSERT_EQ(a.try_lock(1, Mode::write), Fault::none);
  a.fence.advance(clock_of(1, 5));
  ASSERT_EQ(a.unlock(1), Fault::none);
  EXPECT_EQ(a.fence.publishes, 1);
  EXPECT_EQ(world.cluster.table(file).fence(), clock_of(1, 5));
}

TEST_F(LocksTest, AWriteLockTurnedIntoAReadLockPublishesToo) {
  ASSERT_EQ(a.try_lock(1, Mode::write), Fault::none);
  a.fence.advance(clock_of(1, 5));
  ASSERT_EQ(a.try_lock(1, Mode::read, 0, 9), Fault::none);
  EXPECT_EQ(world.cluster.table(file).fence(), clock_of(1, 5));
}

TEST_F(LocksTest, AReadLockGivenUpPublishesNothing) {
  ASSERT_EQ(a.try_lock(1, Mode::read), Fault::none);
  a.fence.advance(clock_of(1, 5));
  ASSERT_EQ(a.unlock(1), Fault::none);
  EXPECT_EQ(a.fence.publishes, 0);
  EXPECT_TRUE(world.cluster.table(file).fence().empty());
}

TEST_F(LocksTest, ALockIsGrantedOnlyOnceTheHeadCoversTheFence) {
  ASSERT_EQ(a.try_lock(1, Mode::write), Fault::none);
  a.fence.advance(clock_of(1, 5));
  ASSERT_EQ(a.unlock(1), Fault::none);
  b.locks.lock(b.want(1, Mode::read), world.io.get_executor(), b.into(first_answer));
  world.drain();
  EXPECT_FALSE(first_answer);
  b.fence.advance(clock_of(1, 4));
  world.drain();
  EXPECT_FALSE(first_answer);
  b.fence.advance(clock_of(1, 5));
  world.drain();
  EXPECT_EQ(first_answer, Fault::none);
}

TEST_F(LocksTest, ATryWhoseHeadNeverCoversTheFenceGivesTheLockBack) {
  ASSERT_EQ(a.try_lock(1, Mode::write), Fault::none);
  a.fence.advance(clock_of(1, 5));
  ASSERT_EQ(a.unlock(1), Fault::none);
  b.locks.try_lock(b.want(1, Mode::write), 5s, world.io.get_executor(), b.into(first_answer));
  world.drain();
  EXPECT_EQ(world.cluster.table(file).owners().size(), 1u);
  world.time.advance(5s);
  b.fence.time_out();
  world.drain();
  EXPECT_EQ(first_answer, Fault::conflict);
  EXPECT_EQ(world.cluster.table(file).owners().size(), 0u);
}

TEST_F(LocksTest, ALockOnATableThatWasRemovedWaitsForWhatItsLastHolderWrote) {
  ASSERT_EQ(a.try_lock(1, Mode::write), Fault::none);
  a.fence.advance(clock_of(1, 5));
  ASSERT_EQ(a.unlock(1), Fault::none);
  world.cluster.remove(file);
  b.locks.lock(b.want(1, Mode::read), world.io.get_executor(), b.into(first_answer));
  world.drain();
  EXPECT_FALSE(first_answer);
  b.fence.advance(clock_of(1, 5));
  world.drain();
  EXPECT_EQ(first_answer, Fault::none);
}

TEST_F(LocksTest, ALockTakenGivenUpAndRemovedJustBeforeTheChangeIsWaitedFor) {
  ASSERT_EQ(a.try_lock(1, Mode::write), Fault::none);
  a.fence.advance(clock_of(1, 5));
  b.locks.lock(b.want(1, Mode::write), world.io.get_executor(), b.into(first_answer));
  world.drain();
  ASSERT_FALSE(first_answer);
  ASSERT_EQ(b.registers.floor_reads, 0) << "a floor read before the change is made may be too old";
  ASSERT_EQ(a.locks_given_up_and_removed(1), Fault::none);
  world.pass(10s);
  EXPECT_FALSE(first_answer);
  b.fence.advance(clock_of(1, 5));
  world.pass(10s);
  EXPECT_EQ(first_answer, Fault::none);
}

TEST_F(LocksTest, AnOwnerThatDiedBeforeItReachedTheFloorLeavesItToTheNext) {
  ASSERT_EQ(a.try_lock(1, Mode::write), Fault::none);
  a.fence.advance(clock_of(1, 5));
  ASSERT_EQ(a.unlock(1), Fault::none);
  world.cluster.remove(file);
  // A mount that wrote itself in, and died.
  Table left;
  const LeaseId dead{9};
  left.set({dead, Kind::record, 1}, 10, {{0, whole, Mode::write}});
  world.cluster.put(file, left);
  b.locks.lock(b.want(1, Mode::write), world.io.get_executor(), b.into(first_answer));
  world.pass(10s);
  EXPECT_FALSE(first_answer);
  EXPECT_EQ(world.cluster.table(file).owners().size(), 1u);
  b.fence.advance(clock_of(1, 5));
  world.pass(10s);
  EXPECT_EQ(first_answer, Fault::none);
}

TEST_F(LocksTest, AFenceRaisedByAHolderThatReachedTheFloorHasIt) {
  ASSERT_EQ(a.try_lock(1, Mode::write), Fault::none);
  EXPECT_EQ(a.registers.floor_reads, 1);
  EXPECT_FALSE(world.cluster.table(file).has_floor());
  ASSERT_EQ(a.unlock(1), Fault::none);
  EXPECT_TRUE(world.cluster.table(file).has_floor());
  ASSERT_EQ(b.try_lock(1, Mode::write), Fault::none);
  EXPECT_EQ(b.registers.floor_reads, 0);
}

TEST_F(LocksTest, AnUnlockAskedAgainAfterTheTableWentDoesNotClaimTheFloor) {
  ASSERT_EQ(a.try_lock(1, Mode::write), Fault::none);
  a.fence.advance(clock_of(1, 5));
  a.registers.lose_answers = 1;
  a.unlock(1);
  ASSERT_EQ(a.registers.lose_answers, 0);
  ASSERT_TRUE(world.cluster.table(file).owners().empty()) << "made, though its answer was lost";
  // Before it is asked again, another has the lock, writes, and gives it up, and the table goes.
  b.fence.advance(clock_of(1, 5));
  ASSERT_EQ(b.try_lock(1, Mode::write), Fault::none);
  b.fence.advance(clock_of(2, 9));
  ASSERT_EQ(b.unlock(1), Fault::none);
  world.cluster.remove(file);
  const int made = a.registers.made;
  world.pass(5s);
  ASSERT_GT(a.registers.made, made) << "asked again";
  a.locks.lock(a.want(2, Mode::write), world.io.get_executor(), a.into(first_answer));
  world.drain();
  EXPECT_FALSE(first_answer);
  a.fence.advance(clock_of(2, 9));
  world.drain();
  EXPECT_EQ(first_answer, Fault::none);
}

TEST_F(LocksTest, ATableOnlyEverReadLockedDoesNotHaveTheFloor) {
  ASSERT_EQ(a.try_lock(1, Mode::read), Fault::none);
  ASSERT_EQ(a.unlock(1), Fault::none);
  EXPECT_FALSE(world.cluster.table(file).has_floor());
  ASSERT_EQ(b.try_lock(1, Mode::read), Fault::none);
  EXPECT_EQ(b.registers.floor_reads, 1);
}

TEST_F(LocksTest, ATryThatCannotReadTheFloorGivesTheLockBack) {
  a.registers.no_floor = true;
  EXPECT_EQ(a.try_lock(1, Mode::write), Fault::conflict);
  EXPECT_EQ(world.cluster.table(file).owners().size(), 0u);
  EXPECT_FALSE(world.cluster.table(file).has_floor());
}

TEST_F(LocksTest, AWaiterThatCannotReadTheFloorIsGrantedOnceItCan) {
  a.registers.no_floor = true;
  a.locks.lock(a.want(1, Mode::write), world.io.get_executor(), a.into(first_answer));
  world.pass(2s);
  EXPECT_FALSE(first_answer);
  a.registers.no_floor = false;
  world.pass(10s);
  EXPECT_EQ(first_answer, Fault::none);
}

TEST_F(LocksTest, AnFsyncUnderAWriteLockRaisesTheFence) {
  a.fence.advance(clock_of(1, 5));
  a.locks.record(file, 5s, world.io.get_executor(), a.into(first_answer));
  world.drain();
  EXPECT_EQ(first_answer, Fault::none);
  EXPECT_EQ(a.fence.publishes, 0);
  ASSERT_EQ(a.try_lock(1, Mode::write), Fault::none);
  a.locks.record(file, 5s, world.io.get_executor(), a.into(second_answer));
  world.drain();
  EXPECT_EQ(second_answer, Fault::none);
  EXPECT_EQ(world.cluster.table(file).fence(), clock_of(1, 5));
  EXPECT_EQ(world.cluster.table(file).owners().size(), 1u);
}

TEST_F(LocksTest, AnFsyncWhoseHeadNoMajorityTakesFails) {
  ASSERT_EQ(a.try_lock(1, Mode::write), Fault::none);
  a.fence.cut_off = true;
  a.locks.record(file, 5s, world.io.get_executor(), a.into(first_answer));
  world.pass(6s);
  ASSERT_TRUE(first_answer);
  EXPECT_NE(first_answer, Fault::none);
}

TEST_F(LocksTest, ANameIsLockedApartFromItsDirectoryAndFromOtherNames) {
  EXPECT_EQ(a.try_lock_at(entry, 1), Fault::none);
  EXPECT_EQ(b.try_lock_at(entry, 1), Fault::conflict);
  EXPECT_EQ(b.try_lock_at(file, 1), Fault::none);
  EXPECT_EQ(b.try_lock_at({file, "other"}, 1), Fault::none);
  EXPECT_EQ(b.try_lock_at({meta::InodeRef{43, 7}, "entry"}, 1), Fault::none);
  EXPECT_EQ(b.try_lock_at({meta::InodeRef{42, 8}, "entry"}, 1), Fault::none);
}

TEST_F(LocksTest, AWaiterForANameSeesWhatItsLastHolderConfirmed) {
  ASSERT_EQ(a.try_lock_at(entry, 1), Fault::none);
  Want want = b.want(1, Mode::write);
  want.place = entry;
  b.locks.lock(want, world.io.get_executor(), b.into(first_answer));
  world.drain();
  a.fence.advance(clock_of(1, 5));
  EXPECT_EQ(a.confirm(1), Fault::none);
  EXPECT_FALSE(first_answer) << "a confirm gave the lock up";
  a.locks.forget(entry, {Kind::record, 1}, 5s, world.io.get_executor(), a.into(second_answer));
  world.drain();
  ASSERT_EQ(second_answer, Fault::none);
  EXPECT_FALSE(first_answer) << "granted before the head covered what was confirmed";
  b.fence.advance(clock_of(1, 5));
  world.drain();
  EXPECT_EQ(first_answer, Fault::none);
}

TEST_F(LocksTest, AConfirmRaisesTheFenceAndKeepsTheLock) {
  ASSERT_EQ(a.try_lock_at(entry, 1), Fault::none);
  a.fence.advance(clock_of(1, 5));
  EXPECT_EQ(a.confirm(1), Fault::none);
  EXPECT_EQ(world.cluster.table(entry).fence(), clock_of(1, 5));
  EXPECT_EQ(world.cluster.table(entry).owners().size(), 1u);
}

// The other mount has the lock and this one has not heard: only the table can say so.
TEST_F(LocksTest, AConfirmOfALockAnotherHasTakenFailsAndRaisesNothing) {
  ASSERT_EQ(a.try_lock_at(entry, 1), Fault::none);
  a.registers.cut_off = true;
  Want want = b.want(1, Mode::write);
  want.place = entry;
  b.locks.lock(want, world.io.get_executor(), b.into(first_answer));
  world.pass(40s);
  ASSERT_EQ(first_answer, Fault::none);
  a.registers.cut_off = false;
  a.fence.advance(clock_of(1, 5));
  EXPECT_EQ(a.confirm(1), Fault::failed);
  EXPECT_EQ(a.fence.publishes, 1) << "refused before the table was asked";
  EXPECT_TRUE(world.cluster.table(entry).fence().empty());
  // Once it has heard, it says so at once.
  world.pass(5s);
  EXPECT_EQ(a.confirm(1), Fault::failed);
  EXPECT_EQ(a.fence.publishes, 1);
}

TEST_F(LocksTest, AConfirmOfALockNeverHeldFails) {
  ASSERT_EQ(a.try_lock_at(entry, 1), Fault::none);
  EXPECT_EQ(a.confirm(2), Fault::failed);
  EXPECT_EQ(a.fence.publishes, 0);
}

TEST_F(LocksTest, AConfirmNoMajorityTakesTimesOutAtItsDeadline) {
  ASSERT_EQ(a.try_lock_at(entry, 1), Fault::none);
  a.fence.cut_off = true;
  a.locks.confirm(entry, {Kind::record, 1}, 5s, world.io.get_executor(), a.into(first_answer));
  world.pass(4s);
  EXPECT_FALSE(first_answer);
  world.pass(2s);
  EXPECT_EQ(first_answer, Fault::timed_out);
  a.fence.cut_off = false;
  a.registers.cut_off = true;
  a.locks.confirm(entry, {Kind::record, 1}, 5s, world.io.get_executor(), a.into(second_answer));
  world.pass(6s);
  EXPECT_EQ(second_answer, Fault::timed_out);
}

TEST_F(LocksTest, AConfirmWhoseAnswerWasLostIsAskedAgain) {
  ASSERT_EQ(a.try_lock_at(entry, 1), Fault::none);
  a.fence.advance(clock_of(1, 5));
  a.registers.lose_answers = 1;
  a.locks.confirm(entry, {Kind::record, 1}, 5s, world.io.get_executor(), a.into(first_answer));
  world.drain();
  EXPECT_FALSE(first_answer);
  world.pass(3s);
  EXPECT_EQ(first_answer, Fault::none);
  EXPECT_EQ(world.cluster.table(entry).fence(), clock_of(1, 5));
}

TEST_F(LocksTest, ALeaseIsKeptWhileALockIsHeldAndEndedAfter) {
  ASSERT_EQ(a.try_lock(1, Mode::write), Fault::none);
  EXPECT_EQ(world.cluster.leases(), 1u);
  b.locks.lock(b.want(1, Mode::write), world.io.get_executor(), b.into(first_answer));
  world.pass(120s);
  EXPECT_FALSE(first_answer);
  EXPECT_EQ(world.cluster.table(file).owners().size(), 1u);
  ASSERT_EQ(a.unlock(1), Fault::none);
  world.drain();
  EXPECT_EQ(first_answer, Fault::none);
  ASSERT_EQ(b.unlock(1), Fault::none);
  world.pass(60s);
  EXPECT_EQ(world.cluster.leases(), 0u);
}

TEST_F(LocksTest, ADeadHoldersLockGoesAfterThePeriodAndTheMarginAndNotBefore) {
  ASSERT_EQ(a.try_lock(1, Mode::write), Fault::none);
  a.registers.cut_off = true;
  b.locks.lock(b.want(1, Mode::write), world.io.get_executor(), b.into(first_answer));
  world.pass(32900ms);
  EXPECT_FALSE(first_answer);
  world.pass(5s);
  EXPECT_EQ(first_answer, Fault::none);
}

TEST_F(LocksTest, ATryMeetingAnEndedLeaseTakesTheLock) {
  ASSERT_EQ(a.try_lock(1, Mode::write), Fault::none);
  LeaseId id{};
  id[0] = 1;
  id[1] = 1;
  ASSERT_TRUE(world.cluster.lease(id));
  world.cluster.put_lease(id, std::nullopt);
  EXPECT_EQ(b.try_lock(1, Mode::write), Fault::none);
  EXPECT_EQ(world.cluster.table(file).owners().size(), 1u);
}

TEST_F(LocksTest, AHolderInDoubtWaitsAndGoesOnOnceRenewed) {
  ASSERT_EQ(a.try_lock(1, Mode::write), Fault::none);
  a.locks.stands(file, {Kind::record, 1}, 5s, world.io.get_executor(), a.into(first_answer));
  world.drain();
  EXPECT_EQ(first_answer, Fault::none);
  a.registers.cut_off = true;
  world.pass(31s);
  a.locks.stands(file, {Kind::record, 1}, 60s, world.io.get_executor(), a.into(second_answer));
  world.pass(5s);
  EXPECT_FALSE(second_answer);
  a.registers.cut_off = false;
  world.pass(5s);
  EXPECT_EQ(second_answer, Fault::none);
}

TEST_F(LocksTest, AHolderInDoubtTimesOutAtItsDeadline) {
  ASSERT_EQ(a.try_lock(1, Mode::write), Fault::none);
  a.registers.cut_off = true;
  world.pass(31s);
  a.locks.stands(file, {Kind::record, 1}, 5s, world.io.get_executor(), a.into(first_answer));
  world.pass(6s);
  EXPECT_EQ(first_answer, Fault::timed_out);
}

TEST_F(LocksTest, AHolderWhoseLeaseEndedIsLostUntilForgotten) {
  ASSERT_EQ(a.try_lock(1, Mode::write), Fault::none);
  a.registers.cut_off = true;
  b.locks.lock(b.want(1, Mode::write), world.io.get_executor(), b.into(second_answer));
  world.pass(40s);
  ASSERT_EQ(second_answer, Fault::none);
  a.registers.cut_off = false;
  world.pass(5s);
  const Holder holder{Kind::record, 1};
  a.locks.stands(file, holder, 5s, world.io.get_executor(), a.into(first_answer));
  world.drain();
  EXPECT_EQ(first_answer, Fault::failed);
  // Another holder of the mount held nothing, and takes locks under a new lease.
  EXPECT_EQ(a.try_lock(2, Mode::write), Fault::conflict);
  ASSERT_EQ(b.unlock(1), Fault::none);
  EXPECT_EQ(a.try_lock(2, Mode::write), Fault::none);
  first_answer.reset();
  a.locks.forget(file, holder, 5s, world.io.get_executor(), a.into(first_answer));
  world.drain();
  EXPECT_EQ(first_answer, Fault::none);
  a.locks.stands(file, holder, 5s, world.io.get_executor(), a.into(first_answer));
  world.drain();
  EXPECT_EQ(first_answer, Fault::none);
}

TEST_F(LocksTest, AnUnlockNoMajorityTookIsMadeOnceOneCan) {
  ASSERT_EQ(a.try_lock(1, Mode::write), Fault::none);
  a.registers.cut_off = true;
  a.locks.unlock(file, {Kind::record, 1}, 0, whole, 5s, world.io.get_executor(), a.into(first_answer));
  world.pass(6s);
  EXPECT_EQ(first_answer, Fault::timed_out);
  EXPECT_EQ(world.cluster.table(file).owners().size(), 1u);
  a.registers.cut_off = false;
  world.pass(5s);
  EXPECT_EQ(world.cluster.table(file).owners().size(), 0u);
}

TEST_F(LocksTest, ATryWithNoMajorityAnswersConflictAtItsDeadline) {
  a.registers.cut_off = true;
  a.locks.try_lock(a.want(1, Mode::write), 5s, world.io.get_executor(), a.into(first_answer));
  world.pass(4s);
  EXPECT_FALSE(first_answer);
  world.pass(2s);
  EXPECT_EQ(first_answer, Fault::conflict);
}

TEST_F(LocksTest, ALockWhoseAnswerWasLostIsSettledAndHeldOnce) {
  ASSERT_EQ(a.try_lock(1, Mode::read, 0, 0), Fault::none);
  a.registers.lose_answers = 1;
  a.locks.try_lock(a.want(1, Mode::write, 10, 19), 5s, world.io.get_executor(), a.into(first_answer));
  world.pass(4s);
  EXPECT_EQ(first_answer, Fault::none);
  const auto table = world.cluster.table(file);
  ASSERT_EQ(table.owners().size(), 1u);
  EXPECT_EQ(table.owners().begin()->second.ranges, (Ranges{{0, 0, Mode::read}, {10, 19, Mode::write}}));
}

// A change in doubt may yet be found by a later one, until a change is made after it.
TEST_F(LocksTest, AChangeInDoubtThatMeetsAConflictIsPutBehindAnother) {
  // The lease's own change is made first, and answered.
  ASSERT_EQ(a.try_lock(2, Mode::read, 90, 99), Fault::none);
  a.registers.lose_answers = 1;
  a.locks.try_lock(a.want(1, Mode::write, 0, 9), 5s, world.io.get_executor(), a.into(first_answer));
  world.drain();
  // As if no majority had it: the other mount finds the bytes free.
  world.cluster.put(file, Table{});
  ASSERT_EQ(b.try_lock(1, Mode::write, 0, 9), Fault::none);
  const int before = a.registers.made;
  world.pass(3s);
  EXPECT_EQ(first_answer, Fault::conflict);
  EXPECT_EQ(a.registers.made, before + 1);
}

TEST_F(LocksTest, ALockIsNotGrantedOnceTheLeaseIsInDoubt) {
  b.fence.advance(clock_of(2, 5));
  ASSERT_EQ(b.try_lock(1, Mode::write), Fault::none);
  ASSERT_EQ(b.unlock(1), Fault::none);
  a.locks.lock(a.want(1, Mode::write), world.io.get_executor(), a.into(first_answer));
  world.drain();
  ASSERT_EQ(a.fence.waiting(), 1u);
  a.registers.cut_off = true;
  world.pass(31s);
  a.fence.advance(clock_of(2, 5));
  world.drain();
  EXPECT_FALSE(first_answer);
  a.registers.cut_off = false;
  world.pass(5s);
  EXPECT_EQ(first_answer, Fault::none);
}

TEST_F(LocksTest, ATryGivenBackLeavesNothingStrongerThanItWasMade) {
  ASSERT_EQ(a.try_lock(1, Mode::write, 0, 9), Fault::none);
  b.fence.advance(clock_of(2, 5));
  ASSERT_EQ(b.try_lock(1, Mode::write, 10, 19), Fault::none);
  ASSERT_EQ(b.unlock(1), Fault::none);
  a.locks.try_lock(a.want(1, Mode::read, 0, 19), 5s, world.io.get_executor(), a.into(first_answer));
  world.drain();
  ASSERT_EQ(a.fence.waiting(), 1u);
  a.fence.time_out();
  world.drain();
  EXPECT_EQ(first_answer, Fault::conflict);
  const auto table = world.cluster.table(file);
  ASSERT_EQ(table.owners().size(), 1u);
  EXPECT_EQ(table.owners().begin()->second.ranges, (Ranges{{0, 9, Mode::read}}));
}

TEST_F(LocksTest, GetlkNamesTheProcessOnItsOwnMountOnly) {
  ASSERT_EQ(a.try_lock(1, Mode::write, 5, 9), Fault::none);
  std::optional<Table::Conflict> found;
  const auto into = [&](Outcome<std::optional<Table::Conflict>> outcome) { found = outcome.value; };
  a.locks.test(a.want(2, Mode::read), 5s, world.io.get_executor(), into);
  world.drain();
  ASSERT_TRUE(found);
  EXPECT_EQ(found->pid, 10u);
  EXPECT_EQ(found->range, (Range{5, 9, Mode::write}));
  b.locks.test(b.want(1, Mode::read), 5s, world.io.get_executor(), into);
  world.drain();
  ASSERT_TRUE(found);
  EXPECT_EQ(found->pid, 0u);
  b.locks.test(b.want(1, Mode::read, 10, 19), 5s, world.io.get_executor(), into);
  world.drain();
  EXPECT_FALSE(found);
}

TEST_F(LocksTest, StoppingGivesUpEveryLockAndTheLease) {
  ASSERT_EQ(a.try_lock(1, Mode::write, 0, 9), Fault::none);
  ASSERT_EQ(a.try_lock(2, Mode::read, 20, 29), Fault::none);
  a.fence.advance(clock_of(1, 5));
  a.locks.stop(5s, world.io.get_executor(), a.into(first_answer));
  world.drain();
  EXPECT_EQ(first_answer, Fault::none);
  EXPECT_EQ(world.cluster.table(file).owners().size(), 0u);
  EXPECT_EQ(world.cluster.table(file).fence(), clock_of(1, 5));
  EXPECT_EQ(world.cluster.leases(), 0u);
  EXPECT_EQ(a.try_lock(1, Mode::write), Fault::cancelled);
}

TEST_F(LocksTest, NothingOfTheLastFoundingIsHeldInTheNext) {
  ASSERT_EQ(a.try_lock(1, Mode::write), Fault::none);
  a.fence.advance(clock_of(1, 5));
  a.locks.founded();
  world.drain();
  EXPECT_EQ(world.cluster.leases(), 0u);
  EXPECT_EQ(a.released, std::vector<Place>{Place(file)});
  EXPECT_EQ(b.try_lock(1, Mode::write), Fault::none);
  EXPECT_EQ(a.unlock(1), Fault::none);
  EXPECT_EQ(a.fence.publishes, 0);
  EXPECT_TRUE(world.cluster.table(file).fence().empty());
}

// The place may be another file's now, whose last holder's writes this node has yet to see.
TEST_F(LocksTest, BytesHeldInTheLastFoundingWaitForTheFenceInTheNext) {
  ASSERT_EQ(a.try_lock(1, Mode::write), Fault::none);
  a.locks.founded();
  Table other;
  other.raise(clock_of(9, 3));
  world.cluster.put(file, other);
  a.locks.lock(a.want(1, Mode::write), world.io.get_executor(), a.into(first_answer));
  world.drain();
  EXPECT_FALSE(first_answer);
  EXPECT_EQ(a.fence.waiting(), 1u);
  a.fence.advance(clock_of(9, 3));
  world.drain();
  EXPECT_EQ(first_answer, Fault::none);
}

TEST_F(LocksTest, ALockWaitedForInTheLastFoundingIsNotGrantedInTheNext) {
  ASSERT_EQ(b.try_lock(1, Mode::write), Fault::none);
  a.locks.lock(a.want(1, Mode::write), world.io.get_executor(), a.into(first_answer));
  world.drain();
  ASSERT_FALSE(first_answer);
  a.locks.founded();
  world.drain();
  EXPECT_EQ(first_answer, Fault::failed);
  ASSERT_EQ(b.unlock(1), Fault::none);
  world.pass(5s);
  EXPECT_EQ(world.cluster.table(file).owners().size(), 0u);
}

// A clock of the last founding's head in the next one's fence might never be covered.
TEST_F(LocksTest, ARecordUnderWayRaisesNoFenceOfTheNextFounding) {
  ASSERT_EQ(a.try_lock(1, Mode::write), Fault::none);
  a.fence.advance(clock_of(1, 5));
  a.registers.cut_off = true;
  a.locks.record(file, 60s, world.io.get_executor(), a.into(first_answer));
  world.drain();
  ASSERT_EQ(a.fence.publishes, 1);
  ASSERT_FALSE(first_answer);
  a.locks.founded();
  world.cluster.put(file, Table{});
  a.registers.cut_off = false;
  world.pass(10s);
  EXPECT_EQ(first_answer, Fault::failed);
  EXPECT_TRUE(world.cluster.table(file).fence().empty());
}

TEST_F(LocksTest, ARecordAnsweredAfterTheNextFoundingFails) {
  ASSERT_EQ(a.try_lock(1, Mode::write), Fault::none);
  a.locks.record(file, 60s, world.io.get_executor(), a.into(first_answer));
  // The head is published, and the change of the table made with its answer behind the founding.
  world.io.restart();
  while (a.fence.publishes < 1 && world.io.poll_one() > 0) {
  }
  ASSERT_EQ(a.fence.publishes, 1);
  a.locks.founded();
  world.pass(3s);
  EXPECT_EQ(first_answer, Fault::failed);
}

TEST_F(LocksTest, AnUnlockUnderWayRaisesNoFenceOfTheNextFounding) {
  ASSERT_EQ(a.try_lock(1, Mode::write, 0, 19), Fault::none);
  a.fence.advance(clock_of(1, 5));
  a.registers.cut_off = true;
  a.locks.unlock(file, {Kind::record, 1}, 0, 9, 60s, world.io.get_executor(), a.into(first_answer));
  world.drain();
  ASSERT_EQ(a.fence.publishes, 1);
  ASSERT_FALSE(first_answer);
  a.locks.founded();
  world.cluster.put(file, Table{});
  a.registers.cut_off = false;
  world.pass(10s);
  EXPECT_EQ(first_answer, Fault::none);
  EXPECT_TRUE(world.cluster.table(file).fence().empty());
  EXPECT_EQ(world.cluster.table(file).owners().size(), 0u);
}

// A client's session: its lease is renewed when it asks.
class ClientLeaseTest : public LocksTest {
 protected:
  std::optional<Fault> keep(Deadline deadline = 5s) {
    const auto got = std::make_shared<std::optional<Fault>>();
    client.locks.keep(deadline, world.io.get_executor(), [got](Outcome<> outcome) { *got = outcome.fault; });
    world.drain();
    return *got;
  }
  // Whether the lock of `holder` stands now, without waiting for it to.
  std::optional<Fault> stands(uint64_t holder) {
    const auto got = std::make_shared<std::optional<Fault>>();
    client.locks.stands(file, {Kind::record, holder}, 1ms, world.io.get_executor(), [got](Outcome<> outcome) { *got = outcome.fault; });
    world.pass(1ms);
    return *got;
  }

  std::optional<Fault> kept;
  Mount client{world, 3, Renewal::when_asked};
};

TEST_F(ClientLeaseTest, ALeaseAskedForInTimeKeepsItsLocks) {
  ASSERT_EQ(client.try_lock(1, Mode::write), Fault::none);
  b.locks.lock(b.want(1, Mode::write), world.io.get_executor(), b.into(first_answer));
  for (int asked = 0; asked < 6; ++asked) {
    world.pass(20s);
    ASSERT_EQ(keep(), Fault::none);
  }
  EXPECT_FALSE(first_answer);
  EXPECT_EQ(stands(1), Fault::none);
}

TEST_F(ClientLeaseTest, ALeaseNoLongerAskedForEndsThoughItsNodeRuns) {
  ASSERT_EQ(client.try_lock(1, Mode::write), Fault::none);
  b.locks.lock(b.want(1, Mode::write), world.io.get_executor(), b.into(first_answer));
  world.pass(32900ms);
  EXPECT_FALSE(first_answer);
  world.pass(5s);
  EXPECT_EQ(first_answer, Fault::none);
  EXPECT_EQ(keep(), Fault::failed);
}

TEST_F(ClientLeaseTest, AWaitingRequestDoesNotKeepTheLeaseOfAClientThatHasGone) {
  ASSERT_EQ(client.try_lock(1, Mode::write, 0, 9), Fault::none);
  ASSERT_EQ(b.try_lock(1, Mode::write, 20, 29), Fault::none);
  client.locks.lock(client.want(2, Mode::write, 20, 29), world.io.get_executor(), client.into(second_answer));
  b.locks.lock(b.want(2, Mode::write, 0, 9), world.io.get_executor(), b.into(first_answer));
  world.pass(40s);
  EXPECT_FALSE(second_answer);
  EXPECT_EQ(first_answer, Fault::none);
}

TEST_F(ClientLeaseTest, ALeaseIsGoodFromTheAskingAndNotFromTheRenewal) {
  ASSERT_EQ(client.try_lock(1, Mode::write), Fault::none);
  client.registers.cut_off = true;
  world.pass(10s);
  client.locks.keep(60s, world.io.get_executor(), client.into(kept));
  world.pass(15s);
  EXPECT_FALSE(kept);
  client.registers.cut_off = false;
  world.pass(5s);
  EXPECT_EQ(kept, Fault::none);
  world.pass(9s);
  EXPECT_EQ(stands(1), Fault::none);
  // The period from the asking is over; from the renewal it would run for 15 s more.
  world.pass(2s);
  EXPECT_EQ(stands(1), Fault::timed_out);
  EXPECT_EQ(keep(), Fault::none);
  EXPECT_EQ(stands(1), Fault::none);
}

TEST_F(ClientLeaseTest, AskingForALockKeepsTheOthersFromThen) {
  ASSERT_EQ(client.try_lock(1, Mode::write, 0, 9), Fault::none);
  b.locks.lock(b.want(1, Mode::write, 0, 9), world.io.get_executor(), b.into(first_answer));
  world.pass(15s);
  ASSERT_EQ(client.try_lock(2, Mode::write, 200, 209), Fault::none);
  world.pass(29s);
  EXPECT_FALSE(first_answer);
}

TEST_F(ClientLeaseTest, AnAskingDuringARenewalIsAnsweredByOneOfItsOwn) {
  ASSERT_EQ(client.try_lock(1, Mode::write), Fault::none);
  const int before = client.registers.lease_changes;
  client.locks.keep(5s, world.io.get_executor(), client.into(first_answer));
  // The renewal is made, and its answer still on its way.
  world.io.restart();
  world.io.poll_one();
  ASSERT_EQ(client.registers.lease_changes, before + 1);
  world.time.advance(4s);
  client.locks.keep(5s, world.io.get_executor(), client.into(second_answer));
  world.drain();
  EXPECT_EQ(first_answer, Fault::none);
  EXPECT_EQ(second_answer, Fault::none);
  EXPECT_EQ(client.registers.lease_changes, before + 2);
  world.pass(28s);
  EXPECT_EQ(stands(1), Fault::none);
}

TEST_F(ClientLeaseTest, AskingWithNothingHeldTakesNoLease) {
  EXPECT_EQ(keep(), Fault::none);
  EXPECT_EQ(world.cluster.leases(), 0u);
}

TEST_F(ClientLeaseTest, ALeaseWithNothingLeftToKeepIsEnded) {
  ASSERT_EQ(client.try_lock(1, Mode::write), Fault::none);
  world.pass(15s);
  ASSERT_EQ(client.unlock(1), Fault::none);
  world.pass(15s);
  EXPECT_EQ(world.cluster.leases(), 0u);
}

TEST_F(ClientLeaseTest, AskingWithNoMajorityTimesOut) {
  ASSERT_EQ(client.try_lock(1, Mode::write), Fault::none);
  client.registers.cut_off = true;
  client.locks.keep(5s, world.io.get_executor(), client.into(kept));
  world.pass(4s);
  EXPECT_FALSE(kept);
  world.pass(2s);
  EXPECT_EQ(kept, Fault::timed_out);
}

TEST_F(ClientLeaseTest, EveryAskingTellsOfALostHolderUntilItIsForgotten) {
  ASSERT_EQ(client.try_lock(1, Mode::write, 0, 9), Fault::none);
  LeaseId id{};
  id[0] = 3;
  id[1] = 1;
  ASSERT_TRUE(world.cluster.lease(id));
  world.cluster.put_lease(id, std::nullopt);
  EXPECT_EQ(keep(), Fault::failed);
  // Another holder's lock is under a new lease, and the first is still lost.
  ASSERT_EQ(client.try_lock(2, Mode::write, 20, 29), Fault::none);
  EXPECT_EQ(keep(), Fault::failed);
  EXPECT_EQ(stands(1), Fault::failed);
  EXPECT_EQ(stands(2), Fault::none);
  client.locks.forget(file, {Kind::record, 1}, 5s, world.io.get_executor(), client.into(first_answer));
  world.drain();
  ASSERT_EQ(first_answer, Fault::none);
  EXPECT_EQ(keep(), Fault::none);
}

TEST_F(ClientLeaseTest, StoppingAnswersAnAskingStillWaiting) {
  ASSERT_EQ(client.try_lock(1, Mode::write), Fault::none);
  client.registers.cut_off = true;
  client.locks.keep(60s, world.io.get_executor(), client.into(kept));
  world.drain();
  ASSERT_FALSE(kept);
  client.locks.stop(5s, world.io.get_executor(), client.into(first_answer));
  world.drain();
  EXPECT_EQ(kept, Fault::cancelled);
  EXPECT_EQ(keep(), Fault::cancelled);
}

TEST_F(LocksTest, ALockWhoseLeaseEndedWhileItWaitedForTheFenceIsTakenAgain) {
  ASSERT_EQ(b.try_lock(1, Mode::write, 0, 9), Fault::none);
  b.fence.advance(clock_of(2, 5));
  ASSERT_EQ(b.unlock(1), Fault::none);
  a.locks.lock(a.want(1, Mode::write, 0, 9), world.io.get_executor(), a.into(first_answer));
  world.drain();
  ASSERT_FALSE(first_answer);
  LeaseId ended{};
  ended[0] = 1;
  ended[1] = 1;
  ASSERT_TRUE(world.cluster.lease(ended));
  world.cluster.put_lease(ended, std::nullopt);
  world.pass(11s);
  // Another holder's request has begun a new lease, which the first one's change was not made under.
  a.locks.lock(a.want(2, Mode::write, 20, 29), world.io.get_executor(), a.into(second_answer));
  world.drain();
  a.fence.advance(clock_of(2, 5));
  world.pass(5s);
  ASSERT_EQ(first_answer, Fault::none);
  LeaseId begun = ended;
  begun[1] = 2;
  EXPECT_EQ(world.cluster.table(file).held({begun, Kind::record, 1}), (Ranges{{0, 9, Mode::write}}));
}

// A client's locks when it moves from the store node `old` to `next` (decision 89, M.37).
class TakeOverTest : public LocksTest {
 protected:
  using Got = std::shared_ptr<std::optional<Outcome<RegisterLocks::Moved>>>;

  static LeaseId lease_of(uint8_t tag, uint8_t number) {
    LeaseId id{};
    id[0] = tag;
    id[1] = number;
    return id;
  }
  static Owner owner(const LeaseId& lease, uint64_t holder) { return {lease, Kind::record, holder}; }
  Ranges held(const LeaseId& lease, uint64_t holder) const { return world.cluster.table(file).held(owner(lease, holder)); }

  Got ask(uint64_t holder) {
    const Got got = std::make_shared<std::optional<Outcome<RegisterLocks::Moved>>>();
    next.locks.take_over(file, {Kind::record, holder}, static_cast<uint32_t>(holder * 10), before, 5s, world.io.get_executor(),
                         [got](Outcome<RegisterLocks::Moved> outcome) { *got = std::move(outcome); });
    return got;
  }
  Got take_over(uint64_t holder) {
    const Got got = ask(holder);
    world.drain();
    return got;
  }
  static std::optional<Fault> fault(const Got& got) { return *got ? std::optional<Fault>((*got)->fault) : std::nullopt; }
  static Ranges ranges(const Got& got) { return *got ? (*got)->value.ranges : Ranges{}; }
  // Runs what is posted until the change of the table has been made, its answer still on its way.
  void until_changed(int changes) {
    world.io.restart();
    while (next.registers.changes < changes && world.io.poll_one() > 0) {
    }
  }
  // Moves time on while the client asks its new store node to keep its lease.
  void pass_kept(std::chrono::seconds by) {
    for (auto left = by; left > 0s; left -= 5s) {
      world.pass(5s);
      next.locks.keep(5s, world.io.get_executor(), [](Outcome<>) {});
      world.drain();
    }
  }

  const LeaseId before = lease_of(3, 1);
  const LeaseId after = lease_of(4, 1);
  const Ranges low{{0, 9, Mode::write}};
  Mount old{world, 3, Renewal::when_asked};
  Mount next{world, 4, Renewal::when_asked};
};

TEST_F(TakeOverTest, ALockTakenOverIsHeldOnAfterItsOldLeaseHasEnded) {
  ASSERT_EQ(old.try_lock(1, Mode::write, 0, 9), Fault::none);
  const LeaseCount count = world.cluster.lease(before);
  const Got got = take_over(1);
  ASSERT_EQ(fault(got), Fault::none);
  EXPECT_EQ((*got)->value.lease, after);
  EXPECT_EQ(ranges(got), low);
  EXPECT_EQ(world.cluster.table(file).owners().size(), 1u);
  EXPECT_EQ(held(after, 1), low);
  EXPECT_EQ(world.cluster.lease(before), count) << "the old lease is not run here";
  world.cluster.put_lease(before, std::nullopt);
  b.locks.lock(b.want(1, Mode::write, 0, 9), world.io.get_executor(), b.into(first_answer));
  pass_kept(60s);
  EXPECT_FALSE(first_answer);
  EXPECT_EQ(next.unlock(1), Fault::none);
  world.drain();
  EXPECT_EQ(first_answer, Fault::none);
}

TEST_F(TakeOverTest, ALockTakenOverWaitsForTheFloorAndDoesNotClaimItUnreached) {
  ASSERT_EQ(a.try_lock(1, Mode::write), Fault::none);
  a.fence.advance(clock_of(1, 5));
  ASSERT_EQ(a.unlock(1), Fault::none);
  world.cluster.remove(file);
  old.fence.advance(clock_of(1, 5));
  ASSERT_EQ(old.try_lock(1, Mode::write, 0, 9), Fault::none);
  const Got got = take_over(1);
  EXPECT_FALSE(*got);
  world.pass(6s);
  EXPECT_EQ(fault(got), Fault::timed_out);
  ASSERT_EQ(held(after, 1), low);
  // Given up by a node whose head never came as far as the floor.
  ASSERT_EQ(next.unlock(1), Fault::none);
  EXPECT_EQ(world.cluster.table(file).owners().size(), 0u);
  EXPECT_FALSE(world.cluster.table(file).has_floor());
}

TEST_F(TakeOverTest, TheOldLeaseStandsForThePeriodAndTheMarginOnThisNodesClock) {
  ASSERT_EQ(old.try_lock(1, Mode::write, 0, 9), Fault::none);
  ASSERT_EQ(next.try_lock(9, Mode::write), Fault::conflict);
  world.pass(32900ms);
  EXPECT_EQ(fault(take_over(1)), Fault::none);
}

TEST_F(TakeOverTest, JustPastTheOldLeasesEndTheLockIsLostThoughNobodyTookTheRange) {
  ASSERT_EQ(old.try_lock(1, Mode::write, 0, 9), Fault::none);
  ASSERT_EQ(next.try_lock(9, Mode::write), Fault::conflict);
  world.pass(33s);
  EXPECT_EQ(fault(take_over(1)), Fault::failed);
  EXPECT_TRUE(held(after, 1).empty());
  EXPECT_FALSE(world.cluster.lease(before));
  EXPECT_EQ(b.try_lock(1, Mode::write, 0, 9), Fault::none);
}

TEST_F(TakeOverTest, ALockAnotherTookInBetweenIsLost) {
  ASSERT_EQ(old.try_lock(1, Mode::write, 0, 9), Fault::none);
  world.cluster.put_lease(before, std::nullopt);
  ASSERT_EQ(b.try_lock(1, Mode::write, 0, 9), Fault::none);
  EXPECT_EQ(fault(take_over(1)), Fault::failed);
  EXPECT_EQ(world.cluster.table(file).owners().size(), 1u);
  EXPECT_EQ(held(lease_of(2, 1), 1), low);
}

TEST_F(TakeOverTest, ALockWhoseOldLeaseEndsWhileTheChangeIsMadeIsLostAndPutBack) {
  ASSERT_EQ(old.try_lock(1, Mode::write, 0, 9), Fault::none);
  const Got got = ask(1);
  until_changed(1);
  EXPECT_EQ(held(after, 1), low);
  world.cluster.put_lease(before, std::nullopt);
  world.drain();
  EXPECT_EQ(fault(got), Fault::failed);
  EXPECT_TRUE(world.cluster.table(file).owners().empty());
}

TEST_F(TakeOverTest, AChangeInDoubtIsSettled) {
  ASSERT_EQ(old.try_lock(1, Mode::write, 0, 9), Fault::none);
  ASSERT_EQ(next.try_lock(9, Mode::write, 100, 109), Fault::none);
  next.registers.lose_answers = 1;
  const Got got = take_over(1);
  EXPECT_FALSE(fault(got));
  EXPECT_EQ(held(after, 1), low);
  world.pass(3s);
  ASSERT_EQ(fault(got), Fault::none);
  EXPECT_EQ(ranges(got), low);
}

TEST_F(TakeOverTest, AChangeInDoubtWhenTheOldLeaseEndsIsPutBack) {
  ASSERT_EQ(old.try_lock(1, Mode::write, 0, 9), Fault::none);
  ASSERT_EQ(next.try_lock(9, Mode::write, 100, 109), Fault::none);
  next.registers.lose_answers = 1;
  const Got got = take_over(1);
  EXPECT_EQ(held(after, 1), low);
  world.cluster.put_lease(before, std::nullopt);
  world.pass(3s);
  EXPECT_EQ(fault(got), Fault::failed);
  EXPECT_TRUE(held(after, 1).empty());
  EXPECT_FALSE(held(after, 9).empty());
}

TEST_F(TakeOverTest, WhetherTheOldLeaseStoodIsNeverGuessed) {
  ASSERT_EQ(old.try_lock(1, Mode::write, 0, 9), Fault::none);
  const Got got = ask(1);
  until_changed(1);
  EXPECT_EQ(held(after, 1), low);
  next.registers.cut_off = true;
  world.drain();
  EXPECT_FALSE(fault(got));
  world.cluster.put_lease(before, std::nullopt);
  next.registers.cut_off = false;
  world.pass(3s);
  EXPECT_EQ(fault(got), Fault::failed);
  EXPECT_TRUE(world.cluster.table(file).owners().empty());
}

TEST_F(TakeOverTest, ItIsAnsweredOnceThisNodesHeadCoversTheFence) {
  ASSERT_EQ(old.try_lock(1, Mode::write, 0, 9), Fault::none);
  old.fence.advance(clock_of(3, 5));
  old.locks.record(file, 5s, world.io.get_executor(), old.into(first_answer));
  world.drain();
  ASSERT_EQ(first_answer, Fault::none);
  const Got got = take_over(1);
  EXPECT_FALSE(fault(got));
  EXPECT_EQ(held(after, 1), low);
  next.fence.advance(clock_of(3, 5));
  world.drain();
  EXPECT_EQ(fault(got), Fault::none);
}

TEST_F(TakeOverTest, OneThatTimedOutOnceItWasMadeIsAnsweredWhenAskedAgainThoughTheOldLeaseHasEnded) {
  ASSERT_EQ(old.try_lock(1, Mode::write, 0, 9), Fault::none);
  old.fence.advance(clock_of(3, 5));
  old.locks.record(file, 5s, world.io.get_executor(), old.into(first_answer));
  world.drain();
  const Got first = take_over(1);
  world.pass(6s);
  EXPECT_EQ(fault(first), Fault::timed_out);
  world.cluster.put_lease(before, std::nullopt);
  const Got again = take_over(1);
  EXPECT_FALSE(fault(again)) << "the head has still to come";
  next.fence.advance(clock_of(3, 5));
  world.drain();
  ASSERT_EQ(fault(again), Fault::none);
  EXPECT_EQ(ranges(again), low);
}

TEST_F(TakeOverTest, OneThatTimedOutOnceItWasMadeIsGivenUpWithItsHolder) {
  ASSERT_EQ(old.try_lock(1, Mode::write, 0, 9), Fault::none);
  old.fence.advance(clock_of(3, 5));
  old.locks.record(file, 5s, world.io.get_executor(), old.into(first_answer));
  world.drain();
  const Got got = take_over(1);
  EXPECT_EQ(held(after, 1), low);
  world.pass(6s);
  EXPECT_EQ(fault(got), Fault::timed_out);
  next.locks.forget(file, {Kind::record, 1}, 5s, world.io.get_executor(), next.into(second_answer));
  world.drain();
  EXPECT_EQ(second_answer, Fault::none);
  EXPECT_TRUE(world.cluster.table(file).owners().empty());
}

TEST_F(TakeOverTest, WithoutAMajorityItTimesOutAndMayBeAskedAgain) {
  ASSERT_EQ(old.try_lock(1, Mode::write, 0, 9), Fault::none);
  next.registers.cut_off = true;
  const Got got = take_over(1);
  world.pass(4s);
  EXPECT_FALSE(fault(got));
  world.pass(2s);
  EXPECT_EQ(fault(got), Fault::timed_out);
  next.registers.cut_off = false;
  EXPECT_EQ(held(before, 1), low);
  const Got again = take_over(1);
  world.pass(3s);
  EXPECT_EQ(fault(again), Fault::none);
}

TEST_F(TakeOverTest, AFurtherTakeInDoubtOnTheOldNodeIsFound) {
  ASSERT_EQ(old.try_lock(1, Mode::write, 0, 9), Fault::none);
  old.registers.lose_answers = 1;
  ASSERT_FALSE(old.try_lock(1, Mode::read, 20, 29));
  const Got got = take_over(1);
  ASSERT_EQ(fault(got), Fault::none);
  EXPECT_EQ(ranges(got), (Ranges{{0, 9, Mode::write}, {20, 29, Mode::read}}));
  EXPECT_EQ(held(after, 1), ranges(got));
}

TEST_F(TakeOverTest, ALateWriteUnderTheOldLeaseGoesWithIt) {
  ASSERT_EQ(old.try_lock(1, Mode::write, 0, 9), Fault::none);
  ASSERT_EQ(fault(take_over(1)), Fault::none);
  Table late = world.cluster.table(file);
  late.set(owner(before, 1), 10, {{20, 29, Mode::write}});
  world.cluster.put(file, late);
  b.locks.lock(b.want(1, Mode::write, 20, 29), world.io.get_executor(), b.into(first_answer));
  pass_kept(30s);
  EXPECT_FALSE(first_answer);
  pass_kept(10s);
  EXPECT_EQ(first_answer, Fault::none);
  EXPECT_EQ(held(after, 1), low);
}

// The client is not trusted to ask only once.
TEST_F(TakeOverTest, WhatAnotherHasTakenSinceIsNotTakenFromIt) {
  ASSERT_EQ(old.try_lock(1, Mode::write, 0, 9), Fault::none);
  ASSERT_EQ(fault(take_over(1)), Fault::none);
  ASSERT_EQ(next.unlock(1), Fault::none);
  ASSERT_EQ(b.try_lock(1, Mode::write, 0, 9), Fault::none);
  Table late = world.cluster.table(file);
  late.set(owner(before, 1), 10, low);
  world.cluster.put(file, late);
  EXPECT_EQ(fault(take_over(1)), Fault::failed);
  EXPECT_TRUE(held(after, 1).empty());
  EXPECT_EQ(held(lease_of(2, 1), 1), low);
}

TEST_F(TakeOverTest, AFirstTakeInDoubtBlocksItsRangeUntilTheOldLeaseEnds) {
  ASSERT_EQ(old.try_lock(9, Mode::write, 100, 109), Fault::none);
  old.registers.lose_answers = 1;
  ASSERT_FALSE(old.try_lock(1, Mode::write, 0, 9));
  // The old node has gone, and its client with no proof of the lock.
  old.registers.cut_off = true;
  ASSERT_EQ(held(before, 1), low);
  EXPECT_EQ(next.try_lock(1, Mode::write, 0, 9), Fault::conflict);
  next.locks.lock(next.want(1, Mode::write, 0, 9), world.io.get_executor(), next.into(first_answer));
  pass_kept(30s);
  EXPECT_FALSE(first_answer);
  pass_kept(10s);
  EXPECT_EQ(first_answer, Fault::none);
  EXPECT_EQ(held(after, 1), low);
}

TEST_F(TakeOverTest, OneLeaseKeepsAllThatWasTakenOver) {
  ASSERT_EQ(old.try_lock(1, Mode::write, 0, 9), Fault::none);
  ASSERT_EQ(old.try_lock(2, Mode::write, 20, 29), Fault::none);
  const Got first = take_over(1);
  const Got second = take_over(2);
  ASSERT_EQ(fault(first), Fault::none);
  ASSERT_EQ(fault(second), Fault::none);
  EXPECT_EQ((*first)->value.lease, after);
  EXPECT_EQ((*second)->value.lease, after);
  EXPECT_EQ(world.cluster.leases(), 2u);
  std::optional<Outcome<LeaseId>> now;
  next.locks.lease(world.io.get_executor(), [&now](Outcome<LeaseId> outcome) { now = std::move(outcome); });
  world.drain();
  ASSERT_TRUE(now && now->ok());
  EXPECT_EQ(now->value, after);
}

TEST_F(TakeOverTest, AHolderTheRegisterHasNothingOfHasLostItsLock) {
  ASSERT_EQ(old.try_lock(1, Mode::write, 0, 9), Fault::none);
  EXPECT_EQ(fault(take_over(5)), Fault::failed);
  EXPECT_EQ(held(before, 1), low);
  EXPECT_EQ(world.cluster.table(file).owners().size(), 1u);
}

TEST_F(TakeOverTest, StoppingAnswersOneStillWaitingAndHoldsNothing) {
  ASSERT_EQ(old.try_lock(1, Mode::write, 0, 9), Fault::none);
  old.fence.advance(clock_of(3, 5));
  old.locks.record(file, 5s, world.io.get_executor(), old.into(first_answer));
  world.drain();
  const Got got = take_over(1);
  EXPECT_EQ(held(after, 1), low);
  next.locks.stop(5s, world.io.get_executor(), next.into(second_answer));
  world.drain();
  EXPECT_EQ(fault(got), Fault::cancelled);
  EXPECT_EQ(second_answer, Fault::none);
  EXPECT_TRUE(world.cluster.table(file).owners().empty());
  EXPECT_FALSE(world.cluster.lease(after));
}

}  // namespace
}  // namespace ath::lock
