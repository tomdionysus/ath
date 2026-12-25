//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// The lock registers on Dannan's real agreement, three nodes in its simulated world (M.16, decision 73;
// the port's contract, ath/lock/ports.h):
//
//   - a change made on one node is what every node reads, and one that declines answers what it declined;
//   - with no majority nothing is written, and the answer says so; a change that may have been made
//     answers `failed`, and asking again settles it;
//   - bytes that do not read back are refused, and never written over;
//   - the floor is one clock for every node, joined and never lowered; a table with nothing in it has no
//     register;
//   - a lease that ended reads as none, and no node keeps anything of it;
//   - a watcher hears of a place's table changed on another node, and of nothing else;
//   - a file and each name in a directory have a table each, and a register's name reads back as its
//     place or as none.

#include <gtest/gtest.h>

#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "ath/adapters/agreed_lock_registers.h"
#include "ath/lock/register_form.h"
#include "dannan/test/fixtures/sim/agreement.h"

namespace ath::adapters {
namespace {

using namespace std::chrono_literals;
using dannan::contract::Fault;
using dannan::test::sim::Cluster;
using dannan::test::sim::NetworkFaults;
using dannan::test::sim::World;
using lock::LeaseCount;
using lock::Outcome;
using lock::Stands;
using lock::Table;

constexpr lock::Deadline deadline = 2s;
constexpr uint64_t many_steps = 100000;
const meta::InodeRef file{7, 9};
const lock::LeaseId lease{1, 2, 3};

class AgreedLockRegistersTest : public ::testing::Test {
 protected:
  AgreedLockRegistersTest() : cluster(world, 3, NetworkFaults{}) {
    // Every node asks for the notices, as the composition root does.
    cluster.options_for = [this](size_t i) {
      dannan::agree::ServeOptions out;
      out.on_committed = [this, i](const dannan::agree::Notice& notice) { nodes.at(i)->locks.on_committed(notice); };
      return out;
    };
    for (size_t i = 0; i < cluster.size(); ++i) {
      cluster.crash(i);
      cluster.restart(i);
      nodes.push_back(std::make_unique<Node>(cluster, i));
    }
  }

  struct Node {
    Node(Cluster& cluster, size_t i) : registers(cluster.agreement(i), Cluster::space, cluster.time()), locks(registers) {}
    dannan::agree::Registers registers;
    AgreedLockRegisters locks;
  };

  template <typename T, typename Call>
  Outcome<T> ask(Call call) {
    auto got = std::make_shared<std::optional<Outcome<T>>>();
    call(world.io.get_executor(), [got](Outcome<T> answer) {
      EXPECT_FALSE(got->has_value()) << "answered twice";
      *got = std::move(answer);
    });
    EXPECT_FALSE(got->has_value()) << "answered inline";
    if (!world.run_until([&] { return got->has_value(); }, many_steps)) return Outcome<T>::failure(Fault::cancelled, "never answered");
    return **got;
  }

  Outcome<Stands<Table>> change(size_t node, lock::Registers::TableEdit edit) {
    return ask<Stands<Table>>([&](auto executor, auto done) { nodes.at(node)->locks.change(file, edit, deadline, executor, done); });
  }
  Outcome<Table> read(size_t node) {
    return ask<Table>([&](auto executor, auto done) { nodes.at(node)->locks.read(file, deadline, executor, done); });
  }
  Outcome<Stands<LeaseCount>> change_lease(size_t node, lock::Registers::LeaseEdit edit) {
    return ask<Stands<LeaseCount>>([&](auto executor, auto done) { nodes.at(node)->locks.change_lease(lease, edit, deadline, executor, done); });
  }
  Outcome<LeaseCount> read_lease(size_t node) {
    return ask<LeaseCount>([&](auto executor, auto done) { nodes.at(node)->locks.read_lease(lease, deadline, executor, done); });
  }

  // Writes `bytes` as `name`'s value, beneath the adapter.
  void put_raw(const data::Bytes& name, const data::Bytes& bytes) {
    std::optional<bool> made;
    nodes.at(0)->registers.change(
        name,
        [bytes](const auto&) {
          dannan::agree::Changed out;
          out.values = {bytes};
          return out;
        },
        deadline, world.io.get_executor(), [&](const dannan::agree::Outcome& outcome) { made = outcome.committed; });
    ASSERT_TRUE(world.run_until([&] { return made.has_value(); }, many_steps));
    ASSERT_TRUE(*made);
  }
  std::optional<data::Bytes> raw(const data::Bytes& name) {
    std::optional<dannan::agree::Outcome> got;
    nodes.at(0)->registers.read(name, deadline, world.io.get_executor(), [&](const dannan::agree::Outcome& outcome) { got = outcome; });
    if (!world.run_until([&] { return got.has_value(); }, many_steps) || !got->committed) {
      ADD_FAILURE() << "the register was not read";
      return std::nullopt;
    }
    return got->values.at(0);
  }
  // Lets the world run for `ms` more.
  void pass(uint64_t ms) {
    bool over = false;
    world.after(ms, [&] { over = true; });
    ASSERT_TRUE(world.run_until([&] { return over; }, many_steps));
  }
  // How many nodes keep anything under `name`.
  size_t keeping(const data::Bytes& name) {
    size_t out = 0;
    const auto slot = dannan::agree::slot_of(name, Cluster::slots);
    for (size_t i = 0; i < cluster.size(); ++i) out += cluster.store(i).state(slot, name) ? 1 : 0;
    return out;
  }

  static std::optional<Table> lock_it(const Table& now) {
    Table next = now;
    next.set({lease, lock::Kind::record, 5}, 50, {{0, 9, lock::Mode::write}});
    return next;
  }
  static std::optional<LeaseCount> begin(const LeaseCount&) { return std::optional<LeaseCount>(std::in_place, 1); }
  static std::optional<LeaseCount> end(const LeaseCount& now) {
    if (!now) return std::nullopt;
    return std::optional<LeaseCount>(std::in_place, std::nullopt);
  }

  World world{61};
  std::vector<std::unique_ptr<Node>> nodes;
  Cluster cluster;
};

TEST_F(AgreedLockRegistersTest, AChangeOnOneNodeIsReadOnEveryNode) {
  const auto empty = read(1);
  ASSERT_TRUE(empty.ok()) << empty.message;
  EXPECT_EQ(empty.value, Table());

  const auto made = change(0, lock_it);
  ASSERT_TRUE(made.ok()) << made.message;
  EXPECT_TRUE(made.value.changed);
  EXPECT_EQ(made.value.value, *lock_it(Table()));
  for (size_t n = 0; n < nodes.size(); ++n) {
    const auto seen = read(n);
    ASSERT_TRUE(seen.ok()) << seen.message;
    EXPECT_EQ(seen.value, made.value.value) << "node " << n;
  }
}

TEST_F(AgreedLockRegistersTest, ADeclineAnswersWhatItDeclined) {
  ASSERT_TRUE(change(0, lock_it).ok());
  const auto declined = change(1, [](const Table&) { return std::nullopt; });
  ASSERT_TRUE(declined.ok()) << declined.message;
  EXPECT_FALSE(declined.value.changed);
  EXPECT_EQ(declined.value.value, *lock_it(Table()));
}

TEST_F(AgreedLockRegistersTest, WithNoMajorityNothingIsWritten) {
  // Node 0 reaches nobody.
  for (size_t other : {size_t{1}, size_t{2}}) cluster.block(0, other);
  EXPECT_EQ(change(0, lock_it).fault, Fault::unavailable);
  EXPECT_EQ(read(0).fault, Fault::unavailable);
  EXPECT_EQ(read_lease(0).fault, Fault::unavailable);
  cluster.unblock_all();
  const auto seen = read(1);
  ASSERT_TRUE(seen.ok()) << seen.message;
  EXPECT_EQ(seen.value, Table());
}

TEST_F(AgreedLockRegistersTest, AChangeInDoubtSaysSoAndIsSettledByAskingAgain) {
  // The others hear node 0's accept and their answers are lost: cut off once the edit has run, which is
  // after the promises came and before the accepts go.
  const auto doubted = change(0, [this](const Table& now) {
    for (size_t other : {size_t{1}, size_t{2}}) cluster.block(other, 0);
    return lock_it(now);
  });
  EXPECT_EQ(doubted.fault, Fault::failed) << doubted.message;
  cluster.unblock_all();
  const auto settled = change(0, lock_it);
  ASSERT_TRUE(settled.ok()) << settled.message;
  const auto seen = read(2);
  ASSERT_TRUE(seen.ok()) << seen.message;
  EXPECT_EQ(seen.value, *lock_it(Table()));
}

TEST_F(AgreedLockRegistersTest, TheFloorIsReadOnEveryNodeAndIsEmptyBeforeItIsWritten) {
  using dagda::heads::HeadClock;
  const auto floor = [this](size_t node) {
    return ask<HeadClock>([&](auto executor, auto done) { nodes.at(node)->locks.read_floor(deadline, executor, done); });
  };
  const auto empty = floor(1);
  ASSERT_TRUE(empty.ok()) << empty.message;
  EXPECT_TRUE(empty.value.empty());

  dagda::heads::NodeId author;
  author.bytes.fill(3);
  const HeadClock clock{{author, 12}};
  put_raw(lock::floor_name(), lock::encode_floor(clock));
  for (size_t n = 0; n < nodes.size(); ++n) {
    const auto seen = floor(n);
    ASSERT_TRUE(seen.ok()) << seen.message;
    EXPECT_EQ(seen.value, clock) << "node " << n;
  }
  EXPECT_FALSE(lock::place_named(lock::floor_name()));

  put_raw(lock::floor_name(), data::Bytes{99, 1, 2});
  EXPECT_EQ(floor(0).fault, Fault::invalid);
  for (size_t other : {size_t{1}, size_t{2}}) cluster.block(0, other);
  EXPECT_EQ(floor(0).fault, Fault::unavailable);
}

TEST_F(AgreedLockRegistersTest, TheFloorIsRaisedByAnyNodeAndNeverLowered) {
  using dagda::heads::HeadClock;
  dagda::heads::NodeId one;
  dagda::heads::NodeId two;
  one.bytes.fill(1);
  two.bytes.fill(2);
  const auto raise = [this](size_t node, const HeadClock& by) {
    return ask<HeadClock>([&](auto executor, auto done) { nodes.at(node)->locks.raise_floor(by, deadline, executor, done); });
  };
  // A node that never wrote the floor asks before it writes, so with no majority nothing is written.
  for (size_t other : {size_t{1}, size_t{2}}) cluster.block(0, other);
  EXPECT_EQ(raise(0, {{two, 50}}).fault, Fault::unavailable);
  cluster.unblock_all();
  const auto first = raise(0, {{one, 5}});
  ASSERT_TRUE(first.ok()) << first.message;
  EXPECT_EQ(first.value, (HeadClock{{one, 5}}));
  const auto second = raise(1, {{one, 3}, {two, 9}});
  ASSERT_TRUE(second.ok()) << second.message;
  EXPECT_EQ(second.value, (HeadClock{{one, 5}, {two, 9}}));
  // Covered already: answered as raised.
  const auto third = raise(2, {{one, 4}});
  ASSERT_TRUE(third.ok()) << third.message;
  EXPECT_EQ(third.value, second.value);

  for (size_t other : {size_t{1}, size_t{2}}) cluster.block(0, other);
  // One that did may write at once (the agreement's fast path), so this one is in doubt until asked again.
  EXPECT_EQ(raise(0, {{one, 7}}).fault, Fault::failed);
  cluster.unblock_all();
  const auto settled = raise(0, {{one, 7}});
  ASSERT_TRUE(settled.ok()) << settled.message;
  EXPECT_EQ(settled.value, (HeadClock{{one, 7}, {two, 9}}));

  const data::Bytes strange{99, 1, 2};
  put_raw(lock::floor_name(), strange);
  EXPECT_EQ(raise(0, {{one, 7}}).fault, Fault::invalid);
  EXPECT_EQ(raw(lock::floor_name()), strange);
}

TEST_F(AgreedLockRegistersTest, ATableWithNothingInItHasNoRegister) {
  ASSERT_TRUE(change(0, lock_it).ok());
  ASSERT_TRUE(raw(lock::table_name(file)));
  const auto emptied = change(1, [](const Table&) { return Table(); });
  ASSERT_TRUE(emptied.ok()) << emptied.message;
  EXPECT_TRUE(emptied.value.changed);
  EXPECT_EQ(emptied.value.value, Table());
  EXPECT_FALSE(raw(lock::table_name(file)));
  EXPECT_EQ(read(2).value, Table());
}

TEST_F(AgreedLockRegistersTest, BytesThatDoNotReadBackAreRefusedAndKept) {
  const data::Bytes strange{99, 1, 2};
  put_raw(lock::table_name(file), strange);
  put_raw(lock::lease_name(lease), strange);
  EXPECT_EQ(read(1).fault, Fault::invalid);
  EXPECT_EQ(change(1, lock_it).fault, Fault::invalid);
  EXPECT_EQ(read_lease(1).fault, Fault::invalid);
  EXPECT_EQ(change_lease(1, begin).fault, Fault::invalid);
  EXPECT_EQ(raw(lock::table_name(file)), strange);
  EXPECT_EQ(raw(lock::lease_name(lease)), strange);
}

TEST_F(AgreedLockRegistersTest, ALeaseThatEndedIsForgottenOnEveryNode) {
  const auto begun = change_lease(0, begin);
  ASSERT_TRUE(begun.ok()) << begun.message;
  EXPECT_TRUE(begun.value.changed);
  EXPECT_EQ(begun.value.value, LeaseCount(1));
  const auto seen = read_lease(1);
  ASSERT_TRUE(seen.ok()) << seen.message;
  EXPECT_EQ(seen.value, LeaseCount(1));
  pass(1000);
  EXPECT_EQ(keeping(lock::lease_name(lease)), 3u) << "a lease in use was forgotten";

  const auto ended = change_lease(1, end);
  ASSERT_TRUE(ended.ok()) << ended.message;
  EXPECT_TRUE(ended.value.changed);
  EXPECT_FALSE(ended.value.value);
  EXPECT_TRUE(world.run_until([&] { return keeping(lock::lease_name(lease)) == 0; }, many_steps)) << "the ended lease was kept";
  const auto gone = read_lease(0);
  ASSERT_TRUE(gone.ok()) << gone.message;
  EXPECT_FALSE(gone.value);
}

TEST_F(AgreedLockRegistersTest, ALeaseEndedInDoubtIsForgottenWhenTheEndIsAskedAgain) {
  ASSERT_TRUE(change_lease(0, begin).ok());
  const auto doubted = change_lease(0, [this](const LeaseCount& now) {
    for (size_t other : {size_t{1}, size_t{2}}) cluster.block(other, 0);
    return end(now);
  });
  EXPECT_EQ(doubted.fault, Fault::failed) << doubted.message;
  cluster.unblock_all();
  const auto again = change_lease(0, end);
  ASSERT_TRUE(again.ok()) << again.message;
  EXPECT_FALSE(again.value.value);
  EXPECT_TRUE(world.run_until([&] { return keeping(lock::lease_name(lease)) == 0; }, many_steps)) << "the ended lease was kept";
}

TEST_F(AgreedLockRegistersTest, AWatcherHearsOfATableChangedElsewhere) {
  std::vector<lock::Place> heard;
  const auto token = nodes.at(2)->locks.watch(world.io.get_executor(), [&](const lock::Place& changed) { heard.push_back(changed); });
  ASSERT_TRUE(change_lease(0, begin).ok());
  pass(1000);
  EXPECT_TRUE(heard.empty()) << "a lease was told as a file's table";

  ASSERT_TRUE(change(0, lock_it).ok());
  ASSERT_TRUE(world.run_until([&] { return !heard.empty(); }, many_steps)) << "the change was never heard of";
  EXPECT_EQ(heard.front(), lock::Place(file));

  nodes.at(2)->locks.unwatch(token);
  pass(1000);
  heard.clear();
  ASSERT_TRUE(change(0, [](const Table&) { return std::optional<Table>(std::in_place); }).ok());
  pass(1000);
  EXPECT_TRUE(heard.empty()) << "told after unwatch";
}

TEST_F(AgreedLockRegistersTest, ANameHasATableOfItsOwnAndIsHeardOfElsewhere) {
  const lock::Place entry{file, "entry"};
  std::vector<lock::Place> heard;
  nodes.at(2)->locks.watch(world.io.get_executor(), [&](const lock::Place& changed) { heard.push_back(changed); });
  const auto made = ask<Stands<Table>>([&](auto executor, auto done) { nodes.at(0)->locks.change(entry, lock_it, deadline, executor, done); });
  ASSERT_TRUE(made.ok()) << made.message;
  ASSERT_TRUE(world.run_until([&] { return !heard.empty(); }, many_steps)) << "the change was never heard of";
  EXPECT_EQ(heard.front(), entry);
  const auto seen = ask<Table>([&](auto executor, auto done) { nodes.at(1)->locks.read(entry, deadline, executor, done); });
  ASSERT_TRUE(seen.ok()) << seen.message;
  EXPECT_EQ(seen.value, *lock_it(Table()));
  const auto directory = read(1);
  ASSERT_TRUE(directory.ok()) << directory.message;
  EXPECT_EQ(directory.value, Table());
}

// M.15, M.16: a register's name names one place, and only what table_name makes is read as one.
TEST(LockRegisterNames, EachPlaceReadsBackFromItsOwnNameAndNothingElseDoes) {
  const std::vector<lock::Place> places{file, {file, "a"}, {file, "b"}, {file, std::string(meta::name_max, 'n')}, {meta::InodeRef{7, 10}, "a"}};
  // Reading each back as itself also says that no two share a name.
  for (const lock::Place& place : places) EXPECT_EQ(lock::place_named(lock::table_name(place)), place);
  for (const std::string& bad : {std::string("."), std::string(".."), std::string("a/b"), std::string("a\0b", 3), std::string(meta::name_max + 1, 'n')}) {
    EXPECT_FALSE(lock::place_named(lock::table_name({file, bad}))) << bad;
  }
  EXPECT_FALSE(lock::place_named(lock::table_name({meta::InodeRef{7, 0}, "a"})));
  EXPECT_FALSE(lock::place_named(lock::lease_name(lease)));
  data::Bytes longer = lock::table_name({file, "a"});
  longer.push_back(0);
  EXPECT_FALSE(lock::place_named(longer));
  // The tag of a name in a directory, with an empty name.
  data::Bytes empty = lock::table_name({file, "a"});
  empty.pop_back();
  empty.at(empty.size() - 1) = 0;
  EXPECT_FALSE(lock::place_named(empty));
}

TEST(LockRegisterNames, ALeaseReadsBackFromItsOwnNameAndNothingElseDoes) {
  EXPECT_EQ(lock::lease_named(lock::lease_name(lease)), lease);
  data::Bytes longer = lock::lease_name(lease);
  longer.push_back(0);
  EXPECT_FALSE(lock::lease_named(longer));
  data::Bytes shorter = lock::lease_name(lease);
  shorter.pop_back();
  EXPECT_FALSE(lock::lease_named(shorter));
  EXPECT_FALSE(lock::lease_named({}));
  EXPECT_FALSE(lock::lease_named(lock::floor_name()));
  EXPECT_FALSE(lock::lease_named(lock::table_name(file)));
}

}  // namespace
}  // namespace ath::adapters
