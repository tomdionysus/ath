//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// A file's lock table (ath/lock/table.h), against its rules:
// - P.1: a write lock excludes every other owner's lock on the bytes it covers, a read lock another
//   owner's write lock; an owner never excludes itself;
// - P.3: ranges merge and split as POSIX says, and a conflict names one lock, the first;
// - M.16: flock's locks and record locks do not exclude each other; the fence is joined and never
//   lowered; a write lock dropped or turned into a read lock is one to publish first;
// - P.5: a lease's locks go together;
// - decision 73: setting an owner's ranges twice is the same as once; the stored form is version 1,
//   read back as written, and anything else is refused.

#include <gtest/gtest.h>

#include <algorithm>

#include "ath/lock/table.h"

namespace ath::lock {
namespace {

using dagda::heads::HeadClock;

LeaseId lease(uint8_t tag) {
  LeaseId out;
  out.fill(tag);
  return out;
}

Owner owner(uint8_t mount, uint64_t id, Kind kind = Kind::record) { return Owner{lease(mount), kind, id}; }

dagda::heads::NodeId node(uint8_t tag) {
  dagda::heads::NodeId out;
  out.bytes.fill(tag);
  return out;
}

Range read_lock(uint64_t first, uint64_t last) { return {first, last, Mode::read}; }
Range write_lock(uint64_t first, uint64_t last) { return {first, last, Mode::write}; }

TEST(LockRanges, ALockLaidOnNothingIsHeldAsAsked) { EXPECT_EQ(lay({}, 10, 19, Mode::write), (Ranges{write_lock(10, 19)})); }

TEST(LockRanges, UnlockingTheMiddleSplitsALock) { EXPECT_EQ(lay({write_lock(0, 99)}, 40, 59, std::nullopt), (Ranges{write_lock(0, 39), write_lock(60, 99)})); }

TEST(LockRanges, ADifferentModeInTheMiddleSplitsALock) {
  EXPECT_EQ(lay({write_lock(0, 99)}, 40, 59, Mode::read), (Ranges{write_lock(0, 39), read_lock(40, 59), write_lock(60, 99)}));
}

TEST(LockRanges, LocksOfOneModeThatTouchAreOne) {
  EXPECT_EQ(lay({read_lock(0, 9), read_lock(20, 29)}, 10, 19, Mode::read), (Ranges{read_lock(0, 29)}));
  EXPECT_EQ(lay({read_lock(0, 9)}, 11, 19, Mode::read), (Ranges{read_lock(0, 9), read_lock(11, 19)}));
  EXPECT_EQ(lay({read_lock(0, 9)}, 10, 19, Mode::write), (Ranges{read_lock(0, 9), write_lock(10, 19)}));
}

TEST(LockRanges, ALockReplacesEveryLockItCovers) {
  EXPECT_EQ(lay({read_lock(0, 9), write_lock(20, 29), read_lock(40, 49)}, 5, 44, Mode::write), (Ranges{read_lock(0, 4), write_lock(5, 44), read_lock(45, 49)}));
}

TEST(LockRanges, UnlockingWhatIsNotHeldChangesNothing) {
  EXPECT_EQ(lay({write_lock(10, 19)}, 0, 9, std::nullopt), (Ranges{write_lock(10, 19)}));
  EXPECT_EQ(lay({write_lock(10, 19)}, 20, last_byte, std::nullopt), (Ranges{write_lock(10, 19)}));
}

TEST(LockRanges, ALockMayReachTheLastByte) {
  EXPECT_EQ(lay({write_lock(0, last_byte)}, last_byte, last_byte, std::nullopt), (Ranges{write_lock(0, last_byte - 1)}));
  EXPECT_EQ(lay({write_lock(0, last_byte - 1)}, last_byte, last_byte, Mode::write), (Ranges{write_lock(0, last_byte)}));
  EXPECT_EQ(lay({read_lock(5, last_byte)}, 0, last_byte, std::nullopt), Ranges{});
}

TEST(LockRanges, AWriteLockDroppedOrTurnedToReadIsGivenUp) {
  EXPECT_TRUE(gives_up_write({write_lock(0, 9)}, {}));
  EXPECT_TRUE(gives_up_write({write_lock(0, 9)}, {read_lock(0, 9)}));
  EXPECT_TRUE(gives_up_write({write_lock(0, 9)}, {write_lock(0, 8)}));
  EXPECT_TRUE(gives_up_write({write_lock(0, 9)}, {write_lock(0, 3), write_lock(5, 9)}));
}

TEST(LockRanges, AReadLockDroppedOrAWriteLockKeptIsNotGivenUp) {
  EXPECT_FALSE(gives_up_write({read_lock(0, 9)}, {}));
  EXPECT_FALSE(gives_up_write({write_lock(0, 9)}, {write_lock(0, 9)}));
  EXPECT_FALSE(gives_up_write({write_lock(5, 9)}, {write_lock(0, 20)}));
  EXPECT_FALSE(gives_up_write({}, {write_lock(0, 9)}));
}

TEST(LockTable, AWriteLockExcludesEveryOtherOwner) {
  Table table;
  table.set(owner(1, 7), 70, {write_lock(10, 19)});
  const Table::Conflict held{owner(1, 7), 70, write_lock(10, 19)};
  EXPECT_EQ(table.conflict(owner(2, 7), read_lock(19, 30)), held);
  EXPECT_EQ(table.conflict(owner(1, 8), write_lock(0, 10)), held);
  EXPECT_FALSE(table.conflict(owner(2, 7), write_lock(0, 9)));
  EXPECT_FALSE(table.conflict(owner(2, 7), write_lock(20, last_byte)));
}

TEST(LockTable, ReadLocksShareAndExcludeAWriter) {
  Table table;
  table.set(owner(1, 7), 70, {read_lock(10, 19)});
  EXPECT_FALSE(table.conflict(owner(2, 7), read_lock(0, last_byte)));
  EXPECT_EQ(table.conflict(owner(2, 7), write_lock(0, last_byte)), (Table::Conflict{owner(1, 7), 70, read_lock(10, 19)}));
}

TEST(LockTable, AnOwnerNeverExcludesItself) {
  Table table;
  table.set(owner(1, 7), 70, {write_lock(0, last_byte)});
  EXPECT_FALSE(table.conflict(owner(1, 7), write_lock(5, 6)));
}

TEST(LockTable, FlockAndRecordLocksDoNotExcludeEachOther) {
  Table table;
  table.set(owner(1, 7, Kind::flock), 70, {write_lock(0, last_byte)});
  EXPECT_FALSE(table.conflict(owner(2, 7, Kind::record), write_lock(0, 9)));
  EXPECT_TRUE(table.conflict(owner(2, 7, Kind::flock), read_lock(0, last_byte)));
}

TEST(LockTable, AConflictNamesTheLockThatBeginsFirst) {
  Table table;
  table.set(owner(1, 1), 11, {write_lock(50, 59)});
  table.set(owner(2, 2), 22, {write_lock(10, 19), write_lock(80, 89)});
  EXPECT_EQ(table.conflict(owner(3, 3), read_lock(0, last_byte)), (Table::Conflict{owner(2, 2), 22, write_lock(10, 19)}));
  EXPECT_EQ(table.conflict(owner(3, 3), read_lock(30, last_byte)), (Table::Conflict{owner(1, 1), 11, write_lock(50, 59)}));
}

TEST(LockTable, AListConflictsWhereAnyOfItsRangesDoes) {
  Table table;
  table.set(owner(1, 1), 11, {write_lock(50, 59)});
  EXPECT_EQ(table.conflict(owner(2, 2), Ranges{write_lock(0, 9), read_lock(55, 70)}), (Table::Conflict{owner(1, 1), 11, write_lock(50, 59)}));
  EXPECT_FALSE(table.conflict(owner(2, 2), Ranges{write_lock(0, 9), read_lock(60, 70)}));
  EXPECT_FALSE(table.conflict(owner(2, 2), Ranges{}));
}

TEST(LockTable, SettingAnOwnersRangesTwiceIsAsOnce) {
  Table once;
  once.set(owner(1, 7), 70, {write_lock(10, 19)});
  Table twice = once;
  twice.set(owner(1, 7), 70, {write_lock(10, 19)});
  EXPECT_EQ(twice, once);
  twice.set(owner(1, 7), 70, {});
  EXPECT_EQ(twice, Table{});
  EXPECT_EQ(twice.held(owner(1, 7)), Ranges{});
}

TEST(LockTable, ALeasesLocksGoTogether) {
  Table table;
  table.set(owner(1, 1), 11, {write_lock(0, 9)});
  table.set(owner(1, 2, Kind::flock), 12, {read_lock(0, last_byte)});
  table.set(owner(2, 1), 21, {write_lock(20, 29)});
  EXPECT_TRUE(table.drop(lease(1)));
  EXPECT_EQ(table.owners().size(), 1u);
  EXPECT_EQ(table.held(owner(2, 1)), (Ranges{write_lock(20, 29)}));
  EXPECT_FALSE(table.drop(lease(1)));
}

TEST(LockTable, TheFenceIsJoinedAndNeverLowered) {
  Table table;
  table.raise(HeadClock{{node(1), 5}, {node(2), 9}});
  table.raise(HeadClock{{node(1), 7}, {node(2), 3}, {node(3), 1}});
  EXPECT_EQ(table.fence(), (HeadClock{{node(1), 7}, {node(2), 9}, {node(3), 1}}));
}

TEST(LockTable, TheFenceStandsWhenEveryLockHasGone) {
  Table table;
  table.set(owner(1, 1), 11, {write_lock(0, 9)});
  table.raise(HeadClock{{node(1), 5}});
  table.drop(lease(1));
  EXPECT_EQ(table.fence(), (HeadClock{{node(1), 5}}));
}

Table full() {
  Table table;
  table.raise(HeadClock{{node(1), 5}, {node(9), 77}});
  table.set(owner(1, 1), 11, {write_lock(0, 9), read_lock(10, 19), write_lock(40, last_byte)});
  table.set(owner(1, 1, Kind::flock), 11, {read_lock(0, last_byte)});
  table.set(owner(2, 5), 25, {read_lock(12, 14)});
  return table;
}

TEST(LockTableForm, ReadsBackAsWritten) {
  Table floored = full();
  floored.set_floor();
  for (const Table& table : {Table{}, full(), floored}) {
    const auto back = Table::decode(table.encode());
    ASSERT_TRUE(back);
    EXPECT_EQ(*back, table);
    EXPECT_EQ(back->has_floor(), table.has_floor());
  }
}

// Whether the fence has the floor is the byte after the version.
TEST(LockTableForm, RefusesAFloorMarkThatIsNeitherYesNorNo) {
  data::Bytes bytes = full().encode();
  ASSERT_EQ(bytes.at(1), 0);
  bytes.at(1) = 1;
  const auto marked = Table::decode(bytes);
  ASSERT_TRUE(marked);
  EXPECT_TRUE(marked->has_floor());
  bytes.at(1) = 2;
  EXPECT_FALSE(Table::decode(bytes));
}

TEST(LockTableForm, RefusesACutOrAnExtendedForm) {
  const data::Bytes whole = full().encode();
  for (size_t size = 0; size < whole.size(); ++size) EXPECT_FALSE(Table::decode(std::span(whole).first(size))) << size;
  data::Bytes longer(whole.size() + 1);
  std::copy(whole.begin(), whole.end(), longer.begin());
  EXPECT_FALSE(Table::decode(longer));
}

TEST(LockTableForm, RefusesAnotherVersion) {
  data::Bytes bytes = full().encode();
  ASSERT_EQ(bytes[0], 1);
  bytes[0] = 2;
  EXPECT_FALSE(Table::decode(bytes));
}

// One owner's entry is the lease (16), the kind (1), the id (8), the process (4), a count (4), then its
// ranges of 17 each: first (8), last (8), mode (1). Before it: the version (1), the floor's mark (1), an
// empty clock's count (4) and the owners' count (4).
constexpr size_t owner_at = 10;
constexpr size_t ranges_at = owner_at + 33;

data::Bytes one_owner(Ranges ranges) {
  Table table;
  table.set(owner(1, 1), 11, std::move(ranges));
  return table.encode();
}

TEST(LockTableForm, RefusesAKindOrAModeItDoesNotKnow) {
  const data::Bytes good = one_owner({write_lock(0, 9)});
  ASSERT_EQ(good.size(), ranges_at + 17);
  for (const size_t at : {owner_at + 16, ranges_at + 16}) {
    for (const uint8_t value : {uint8_t{0}, uint8_t{3}}) {
      data::Bytes bytes = good;
      bytes[at] = value;
      EXPECT_FALSE(Table::decode(bytes)) << at;
    }
  }
}

TEST(LockTableForm, RefusesRangesOutOfOrderTouchingOrPastTheLastByte) {
  const data::Bytes good = one_owner({write_lock(0, 9), write_lock(20, 29)});
  // The second range's first byte: touching the first range, inside it, and past its own last.
  for (const uint8_t first : {uint8_t{10}, uint8_t{5}, uint8_t{30}}) {
    data::Bytes bytes = good;
    bytes[ranges_at + 17 + 7] = first;
    EXPECT_FALSE(Table::decode(bytes)) << int{first};
  }
  data::Bytes past = good;
  past[ranges_at + 17 + 8] = 0x80;
  EXPECT_FALSE(Table::decode(past));
}

TEST(LockTableForm, RefusesAnOwnerHoldingNothingOrOwnersOutOfOrder) {
  data::Bytes nothing = one_owner({write_lock(0, 9)});
  nothing.resize(ranges_at);
  nothing[ranges_at - 1] = 0;
  EXPECT_FALSE(Table::decode(nothing));

  Table table;
  table.set(owner(1, 1), 11, {read_lock(0, 9)});
  table.set(owner(1, 2), 12, {read_lock(0, 9)});
  const data::Bytes good = table.encode();
  // The first owner's id made the second's, then past it.
  for (const uint8_t id : {uint8_t{2}, uint8_t{3}}) {
    data::Bytes bytes = good;
    bytes[owner_at + 17 + 7] = id;
    EXPECT_FALSE(Table::decode(bytes)) << int{id};
  }
}

}  // namespace
}  // namespace ath::lock
