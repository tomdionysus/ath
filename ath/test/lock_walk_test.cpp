//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// The walk of the lock registers a node keeps (ath/lock/walk.h; M.16, P.5, decision 101):
// - every table with no owner goes, on whichever page it is, those a full collector left out among them;
// - a lease not renewed for as long as a waiter gives it is ended, with locks or without, and its locks go;
//   one renewed meanwhile stays, with its locks;
// - a dead mount is waited for once, however many tables name it;
// - with no majority nothing goes, and the page is taken again; an end whose answer was lost is settled;
// - a walk asked for during another follows it; after a stop has answered nothing more is asked.

#include <gtest/gtest.h>

#include <boost/asio/io_context.hpp>
#include <chrono>
#include <memory>
#include <optional>

#include "ath/lock/collector.h"
#include "ath/lock/walk.h"
#include "ath/test/fakes/fs_fakes.h"
#include "ath/test/fakes/lock_fakes.h"

namespace ath::lock {
namespace {

using namespace std::chrono_literals;
using dagda::heads::HeadClock;
using dagda::heads::NodeId;
using dannan::contract::Fault;

constexpr Walking settings{.lasts = 33s, .call = 5s, .again = 2s, .longest = 16s, .page = 2};
constexpr Collecting collecting{.quiet = 10s, .longest = 40s, .call = 5s, .places = 8, .batch = 4};
constexpr LeaseId dead{9};
constexpr LeaseId living{7};

HeadClock clock_of(uint64_t sequence) {
  NodeId id;
  id.bytes.fill(1);
  return {{id, sequence}};
}

Place place_of(uint64_t number) { return Place(meta::InodeRef{number, 1}); }

Table held_by(const LeaseId& lease, uint64_t sequence) {
  Table table;
  table.raise(clock_of(sequence));
  table.set({lease, Kind::record, 1}, 10, {{0, 9, Mode::write}});
  return table;
}

Table given_up(uint64_t sequence) {
  Table table;
  table.raise(clock_of(sequence));
  return table;
}

class LockWalkTest : public ::testing::Test {
 protected:
  void begin() {
    walk.begin();
    tasks.drain();
  }
  static dannan::status::ScopedLogger logger() { return dannan::status::ScopedLogger(std::make_shared<dannan::status::NullSink>(), "lock"); }

  boost::asio::io_context io;
  test::TimeFake time;
  test::LockCluster cluster;
  test::TasksFake tasks{io, time};
  test::RegistersFake registers{cluster};
  test::KeptNamesFake kept{cluster};
  Collector collector{registers, [this] { walk.begin(); }, tasks.schedule(), io.get_executor(), collecting, logger()};
  Walk walk{kept,
            registers,
            [this](std::vector<Place> places, Executor executor, Done<Outcome<>> done) {
              collector.collect(std::move(places), std::move(executor), std::move(done));
            },
            tasks.schedule(),
            io.get_executor(),
            settings,
            logger()};
};

TEST_F(LockWalkTest, EveryTableWithNoOwnerGoes) {
  for (uint64_t number = 1; number <= 5; ++number) cluster.put(place_of(number), given_up(number));
  begin();
  EXPECT_EQ(cluster.tables(), 0U);
  EXPECT_EQ(cluster.floor(), clock_of(5));
}

TEST_F(LockWalkTest, TheTablesACollectorLeftOutGo) {
  registers.cut_off = true;
  for (uint64_t number = 1; number <= 20; ++number) {
    cluster.put(place_of(number), given_up(number));
    collector.released(place_of(number));
    tasks.drain();
  }
  registers.cut_off = false;
  tasks.pass(20 * collecting.longest);
  EXPECT_EQ(cluster.tables(), 0U);
}

TEST_F(LockWalkTest, ADeadMountsLocksGoWithItsLease) {
  cluster.put_lease(dead, 4);
  cluster.put(place_of(1), held_by(dead, 5));
  begin();
  tasks.pass(settings.lasts - 1s);
  EXPECT_EQ(cluster.lease(dead), LeaseCount{4});
  EXPECT_EQ(cluster.table(place_of(1)), held_by(dead, 5));
  tasks.pass(1s);
  EXPECT_FALSE(cluster.lease(dead));
  EXPECT_EQ(cluster.tables(), 0U);
  EXPECT_EQ(cluster.floor(), clock_of(5));
}

TEST_F(LockWalkTest, AMountThatRenewsKeepsItsLocksAndTheDeadOnesBesideThemGo) {
  cluster.put_lease(dead, 4);
  cluster.put_lease(living, 4);
  Table both = held_by(living, 5);
  both.set({dead, Kind::flock, 2}, 11, {{0, last_byte, Mode::read}});
  cluster.put(place_of(1), both);
  begin();
  cluster.put_lease(living, 5);
  tasks.pass(settings.lasts);
  EXPECT_EQ(cluster.lease(living), LeaseCount{5});
  EXPECT_FALSE(cluster.lease(dead));
  EXPECT_EQ(cluster.table(place_of(1)), held_by(living, 5));
}

TEST_F(LockWalkTest, ALeaseWithNoLocksIsEndedToo) {
  cluster.put_lease(dead, 1);
  begin();
  tasks.pass(settings.lasts);
  EXPECT_FALSE(cluster.lease(dead));
}

TEST_F(LockWalkTest, ADeadMountIsWaitedForOnce) {
  cluster.put_lease(dead, 4);
  for (uint64_t number = 1; number <= 7; ++number) cluster.put(place_of(number), held_by(dead, number));
  begin();
  tasks.pass(settings.lasts);
  EXPECT_EQ(cluster.tables(), 0U);
  EXPECT_FALSE(cluster.lease(dead));
}

TEST_F(LockWalkTest, LocksOfALeaseEndedBeforeGoWithoutAWait) {
  cluster.put(place_of(1), held_by(dead, 5));
  begin();
  EXPECT_EQ(cluster.tables(), 0U);
}

TEST_F(LockWalkTest, WithNoMajorityNothingGoesAndThePageIsTakenAgain) {
  cluster.put(place_of(1), given_up(5));
  registers.cut_off = true;
  begin();
  EXPECT_EQ(registers.reads, 1);
  tasks.pass(settings.again);
  EXPECT_EQ(registers.reads, 2);
  tasks.pass(settings.again);
  EXPECT_EQ(registers.reads, 2);
  tasks.pass(200s);
  const int before = registers.reads;
  tasks.pass(5 * settings.longest);
  EXPECT_EQ(registers.reads - before, 5);
  EXPECT_EQ(cluster.tables(), 1U);
  registers.cut_off = false;
  tasks.pass(settings.longest);
  EXPECT_EQ(cluster.tables(), 0U);
}

TEST_F(LockWalkTest, APageTheStoreOrTheFloorDidNotAnswerForIsTakenAgain) {
  cluster.put(place_of(1), given_up(5));
  kept.failed = true;
  begin();
  EXPECT_EQ(kept.pages, 1);
  kept.failed = false;
  registers.no_floor = true;
  tasks.pass(settings.again);
  EXPECT_EQ(registers.floor_raises, 1);
  EXPECT_EQ(cluster.tables(), 1U);
  registers.no_floor = false;
  tasks.pass(2 * settings.again);
  EXPECT_EQ(cluster.tables(), 0U);
}

TEST_F(LockWalkTest, AnEndWhoseAnswerWasLostIsSettled) {
  cluster.put_lease(dead, 4);
  cluster.put(place_of(1), held_by(dead, 5));
  begin();
  registers.lose_answers = 1;
  tasks.pass(settings.lasts);
  EXPECT_FALSE(cluster.lease(dead));
  EXPECT_EQ(cluster.tables(), 1U);
  tasks.pass(settings.again);
  EXPECT_EQ(cluster.tables(), 0U);
}

TEST_F(LockWalkTest, AWalkAskedForDuringAnotherFollowsIt) {
  cluster.put_lease(dead, 4);
  cluster.put(place_of(5), held_by(dead, 5));
  begin();
  // The walk is past this one, or has its page in hand without it.
  cluster.put(place_of(1), given_up(6));
  begin();
  tasks.pass(settings.lasts);
  EXPECT_EQ(cluster.tables(), 0U);
  const int pages = kept.pages;
  tasks.pass(10 * settings.lasts);
  EXPECT_EQ(kept.pages, pages);
}

TEST_F(LockWalkTest, AfterAStopNothingMoreIsAsked) {
  cluster.put_lease(dead, 4);
  cluster.put(place_of(1), held_by(dead, 5));
  begin();
  EXPECT_EQ(registers.lease_reads, 1);
  std::optional<Fault> stopped;
  walk.stop(io.get_executor(), [&](Outcome<> outcome) { stopped = outcome.fault; });
  tasks.drain();
  EXPECT_EQ(stopped, Fault::none);
  begin();
  tasks.pass(10 * settings.lasts);
  EXPECT_EQ(cluster.lease(dead), LeaseCount{4});
  EXPECT_EQ(registers.reads, 1);
}

}  // namespace
}  // namespace ath::lock
