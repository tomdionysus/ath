//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// The removal of lock tables nobody holds a lock in (ath/lock/collector.h; M.16, decision 101):
// - a table with no owner goes once its place has been quiet, and the floor covers its fence first; many
//   go under one raise;
// - a table with an owner stays, as does one a lock was taken in, or whose fence rose, since it was looked at;
// - with no majority for a table or for the floor nothing goes, and it is tried again after a longer wait;
//   a removal whose answer was lost is settled;
// - the places remembered are bounded, and looked at early when they are many; a walk is asked for once for
//   those left out, whether a majority answers or not;
// - after a stop has answered nothing is asked of the registers;
// - a mount's locks say when they hold nothing at a place, and the next holder of a place whose table went
//   still waits for what the last one wrote.

#include <gtest/gtest.h>

#include <boost/asio/io_context.hpp>
#include <chrono>
#include <memory>
#include <optional>
#include <vector>

#include "ath/lock/collector.h"
#include "ath/lock/register_locks.h"
#include "ath/test/fakes/fs_fakes.h"
#include "ath/test/fakes/lock_fakes.h"

namespace ath::lock {
namespace {

using namespace std::chrono_literals;
using dagda::heads::HeadClock;
using dagda::heads::NodeId;
using dannan::contract::Fault;

constexpr Collecting settings{.quiet = 10s, .longest = 40s, .call = 5s, .places = 8, .batch = 4};
// By when a place given up now has been looked at, with nothing in the way.
constexpr auto looked_at = 2 * settings.quiet;

NodeId node_of(uint8_t number) {
  NodeId id;
  id.bytes.fill(number);
  return id;
}

Place place_of(uint64_t number) { return Place(meta::InodeRef{number, 1}); }

Table given_up(uint8_t author, uint64_t sequence) {
  Table table;
  table.raise({{node_of(author), sequence}});
  return table;
}

Table taken(Table table) {
  table.set({LeaseId{9}, Kind::record, 1}, 10, {{0, last_byte, Mode::write}});
  return table;
}

class CollectorTest : public ::testing::Test {
 protected:
  void release(uint64_t number) {
    collector.released(place_of(number));
    tasks.drain();
  }
  // Runs until the floor has been raised, and no further.
  void run_to_the_raise() {
    collector.released(place_of(1));
    ASSERT_TRUE(tasks.pass_until(looked_at, [this] { return registers.floor_raises > 0; }));
    ASSERT_EQ(registers.changes, 0);
  }
  // Gives up more places than are remembered, from `first` on, with no majority to remove any.
  void overfill(uint64_t first) {
    registers.cut_off = true;
    for (uint64_t number = first; number < first + 2 * settings.places; ++number) release(number);
  }

  int walks = 0;
  boost::asio::io_context io;
  test::TimeFake time;
  test::LockCluster cluster;
  test::TasksFake tasks{io, time};
  test::RegistersFake registers{cluster};
  Collector collector{registers,        [this] { ++walks; },
                      tasks.schedule(), io.get_executor(),
                      settings,         dannan::status::ScopedLogger(std::make_shared<dannan::status::NullSink>(), "collector")};
};

TEST_F(CollectorTest, TablesWithNoOwnerGoUnderOneRaiseOfTheFloor) {
  cluster.put(place_of(1), given_up(1, 5));
  cluster.put(place_of(2), given_up(1, 7));
  cluster.put(place_of(3), given_up(2, 3));
  // Only ever read-locked: it has no fence.
  Table read_only;
  read_only.set_floor();
  cluster.put(place_of(4), read_only);
  for (uint64_t number = 1; number <= 4; ++number) release(number);
  tasks.pass(looked_at);
  EXPECT_EQ(cluster.tables(), 0U);
  EXPECT_EQ(cluster.floor(), (HeadClock{{node_of(1), 7}, {node_of(2), 3}}));
  EXPECT_EQ(registers.floor_raises, 1);
}

TEST_F(CollectorTest, APlaceLockedAgainAndAgainIsLeftUntilItIsQuiet) {
  cluster.put(place_of(1), given_up(1, 5));
  for (int i = 0; i < 6; ++i) {
    release(1);
    tasks.pass(settings.quiet - 1s);
    EXPECT_EQ(registers.reads, 0);
  }
  tasks.pass(looked_at);
  EXPECT_EQ(cluster.tables(), 0U);
}

TEST_F(CollectorTest, ATableWithAnOwnerStaysAndIsNotLookedAtAgain) {
  const Table held = taken(given_up(1, 5));
  cluster.put(place_of(1), held);
  release(1);
  tasks.pass(looked_at);
  EXPECT_EQ(registers.reads, 1);
  tasks.pass(10 * looked_at);
  EXPECT_EQ(cluster.table(place_of(1)), held);
  EXPECT_EQ(registers.reads, 1);
  EXPECT_EQ(registers.changes, 0);
  EXPECT_EQ(registers.floor_raises, 0);
}

TEST_F(CollectorTest, ALockTakenSinceTheLookStays) {
  cluster.put(place_of(1), given_up(1, 5));
  run_to_the_raise();
  const Table held = taken(cluster.table(place_of(1)));
  cluster.put(place_of(1), held);
  tasks.drain();
  EXPECT_EQ(registers.changes, 1);
  EXPECT_EQ(cluster.table(place_of(1)), held);
}

TEST_F(CollectorTest, ATableWhoseFenceRoseSinceTheLookStays) {
  cluster.put(place_of(1), given_up(1, 5));
  run_to_the_raise();
  cluster.put(place_of(1), given_up(1, 6));
  tasks.drain();
  EXPECT_EQ(registers.changes, 1);
  EXPECT_EQ(cluster.table(place_of(1)), given_up(1, 6));
  EXPECT_EQ(cluster.floor(), (HeadClock{{node_of(1), 5}}));
}

TEST_F(CollectorTest, NothingGoesWhileTheFloorIsNotRaised) {
  cluster.put(place_of(1), given_up(1, 5));
  registers.no_floor = true;
  release(1);
  tasks.pass(looked_at);
  EXPECT_EQ(registers.floor_raises, 1);
  EXPECT_EQ(registers.changes, 0);
  EXPECT_EQ(cluster.tables(), 1U);
  registers.no_floor = false;
  tasks.pass(4 * looked_at);
  EXPECT_EQ(cluster.tables(), 0U);
}

TEST_F(CollectorTest, WithNoMajorityTheWaitDoublesToItsBoundAndIsShortAgainAfter) {
  cluster.put(place_of(1), given_up(1, 5));
  registers.cut_off = true;
  release(1);
  tasks.pass(looked_at);
  EXPECT_EQ(registers.reads, 1);
  tasks.pass(2 * settings.quiet - 1s);
  EXPECT_EQ(registers.reads, 1);
  tasks.pass(600s);
  const int before = registers.reads;
  tasks.pass(10 * 2 * settings.longest);
  EXPECT_EQ(registers.reads - before, 10);

  registers.cut_off = false;
  tasks.pass(2 * settings.longest);
  EXPECT_EQ(cluster.tables(), 0U);
  cluster.put(place_of(2), given_up(1, 6));
  release(2);
  tasks.pass(looked_at);
  EXPECT_EQ(cluster.tables(), 0U);
}

TEST_F(CollectorTest, ARemovalWhoseAnswerWasLostIsSettled) {
  cluster.put(place_of(1), given_up(1, 5));
  registers.lose_answers = 1;
  release(1);
  tasks.pass(looked_at);
  EXPECT_EQ(cluster.tables(), 0U);
  tasks.pass(4 * looked_at);
  EXPECT_EQ(registers.reads, 2);
  EXPECT_EQ(registers.changes, 1);
  tasks.pass(10 * looked_at);
  EXPECT_EQ(registers.reads, 2);
}

TEST_F(CollectorTest, ManyPlacesAreLookedAtEarlyAndByTheBatch) {
  for (uint64_t number = 1; number <= 6; ++number) {
    cluster.put(place_of(number), given_up(1, number));
    release(number);
  }
  // Three quarters of the bound, and no time has passed.
  EXPECT_EQ(cluster.tables(), 0U);
  EXPECT_EQ(registers.floor_raises, 2);
  // None was left out.
  EXPECT_EQ(walks, 0);
}

TEST_F(CollectorTest, PlacesLeftOutAskForOneWalkEvenWithNoMajority) {
  overfill(1);
  tasks.pass(4 * settings.longest);
  EXPECT_EQ(walks, 1);
  // Those remembered are tried again, and nothing more was left out.
  tasks.pass(10 * settings.longest);
  EXPECT_EQ(walks, 1);
}

TEST_F(CollectorTest, PlacesLeftOutLaterAskForAnotherWalk) {
  overfill(1);
  tasks.pass(4 * settings.longest);
  overfill(100);
  tasks.pass(4 * settings.longest);
  EXPECT_EQ(walks, 2);
}

TEST_F(CollectorTest, NoWalkIsAskedForAfterAStop) {
  overfill(1);
  collector.stop(io.get_executor(), [](Outcome<>) {});
  tasks.pass(4 * settings.longest);
  EXPECT_EQ(walks, 0);
}

TEST_F(CollectorTest, NoMoreThanTheBoundIsRemembered) {
  registers.cut_off = true;
  for (uint64_t number = 1; number <= 20; ++number) {
    cluster.put(place_of(number), given_up(1, number));
    release(number);
  }
  registers.cut_off = false;
  tasks.pass(20 * settings.longest);
  EXPECT_EQ(cluster.tables(), 20U - settings.places);
}

TEST_F(CollectorTest, AStopAnswersOnceNoCallIsUnderWayAndNothingFollows) {
  cluster.put(place_of(1), given_up(1, 5));
  ASSERT_NO_FATAL_FAILURE(run_to_the_raise());
  std::optional<Fault> stopped;
  // The raise has been answered by now, and the removal it leads to is under way when the stop is run.
  size_t left = 1;
  collector.stop(io.get_executor(), [&](Outcome<> outcome) {
    stopped = outcome.fault;
    left = cluster.tables();
  });
  tasks.drain();
  EXPECT_EQ(stopped, Fault::none);
  EXPECT_EQ(left, 0U);
  cluster.put(place_of(1), given_up(1, 6));
  const int reads = registers.reads;
  release(1);
  tasks.pass(10 * looked_at);
  EXPECT_EQ(registers.reads, reads);
  EXPECT_EQ(cluster.tables(), 1U);
}

TEST_F(CollectorTest, PlacesHandedInAreLookedAtNowAndAnsweredOnceSettled) {
  const Table held = taken(given_up(1, 5));
  cluster.put(place_of(1), given_up(1, 5));
  cluster.put(place_of(2), held);
  std::optional<Fault> answer;
  size_t left = 0;
  collector.collect({place_of(1), place_of(2)}, io.get_executor(), [&](Outcome<> outcome) {
    answer = outcome.fault;
    left = cluster.tables();
  });
  tasks.drain();
  EXPECT_EQ(answer, Fault::none);
  EXPECT_EQ(left, 1U);
  EXPECT_EQ(cluster.table(place_of(2)), held);
}

TEST_F(CollectorTest, PlacesHandedInDuringABatchFollowIt) {
  cluster.put(place_of(1), given_up(1, 5));
  cluster.put(place_of(2), given_up(1, 6));
  ASSERT_NO_FATAL_FAILURE(run_to_the_raise());
  std::optional<Fault> answer;
  collector.collect({place_of(2)}, io.get_executor(), [&](Outcome<> outcome) { answer = outcome.fault; });
  tasks.drain();
  EXPECT_EQ(answer, Fault::none);
  EXPECT_EQ(cluster.tables(), 0U);
  EXPECT_EQ(registers.floor_raises, 2);
}

TEST_F(CollectorTest, PlacesHandedInAndNotSettledAreTheCallersToAskForAgain) {
  cluster.put(place_of(1), given_up(1, 5));
  registers.no_floor = true;
  std::optional<Fault> answer;
  collector.collect({place_of(1)}, io.get_executor(), [&](Outcome<> outcome) { answer = outcome.fault; });
  tasks.drain();
  EXPECT_EQ(answer, Fault::unavailable);
  tasks.pass(10 * looked_at);
  EXPECT_EQ(registers.reads, 1);
}

TEST_F(CollectorTest, AStopAnswersPlacesHandedInAndNotBegun) {
  cluster.put(place_of(1), given_up(1, 5));
  cluster.put(place_of(2), given_up(1, 6));
  ASSERT_NO_FATAL_FAILURE(run_to_the_raise());
  std::optional<Fault> before;
  std::optional<Fault> after;
  collector.collect({place_of(2)}, io.get_executor(), [&](Outcome<> outcome) { before = outcome.fault; });
  collector.stop(io.get_executor(), [](Outcome<>) {});
  collector.collect({place_of(2)}, io.get_executor(), [&](Outcome<> outcome) { after = outcome.fault; });
  tasks.drain();
  EXPECT_EQ(before, Fault::cancelled);
  EXPECT_EQ(after, Fault::cancelled);
  EXPECT_EQ(cluster.table(place_of(2)), given_up(1, 6));
}

TEST_F(CollectorTest, TheNextHolderOfACollectedPlaceWaitsForWhatTheLastOneWrote) {
  test::MountLocks first(cluster, tasks, time, io.get_executor(), 1);
  test::MountLocks second(cluster, tasks, time, io.get_executor(), 2);
  first.released = [this](const Place& place) { collector.released(place); };
  const HeadClock written{{node_of(1), 5}};
  const Place place = place_of(1);
  const Holder holder{Kind::record, 1};
  const Want want{place, holder, 10, {0, last_byte, Mode::write}};
  std::optional<Fault> answer;
  const auto into = [&answer](Outcome<> outcome) { answer = outcome.fault; };

  first.locks.try_lock(want, 5s, io.get_executor(), into);
  tasks.drain();
  ASSERT_EQ(answer, Fault::none);
  first.fence.advance(written);
  first.locks.unlock(place, holder, 0, last_byte, 5s, io.get_executor(), into);
  tasks.drain();
  ASSERT_EQ(cluster.table(place).fence(), written);
  tasks.pass(looked_at);
  ASSERT_EQ(cluster.tables(), 0U);

  answer.reset();
  second.locks.try_lock(want, 5s, io.get_executor(), into);
  tasks.drain();
  EXPECT_FALSE(answer);
  second.fence.advance(written);
  tasks.drain();
  EXPECT_EQ(answer, Fault::none);
}

}  // namespace
}  // namespace ath::lock
