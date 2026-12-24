//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// A file's stamped ranges and their merge (ath/merged/ranges.h), against docs/operations.md M.7a and
// decision 68:
// - a write, a punch and a shrink each stamp the bytes they change and no others; growing changes the
//   size alone;
// - ranges one change laid that continue one another are one, and two changes' stay apart;
// - a write or a growth past a shrunken size leaves the gap under the shrink's stamp;
// - a punch of the piece the size rests on sets the size, so one stamp never stands for two sizes;
// - ranges out of order, empty, or outside their piece or the largest file are refused;
// - merged, each range is the side's whose change to it stands, whichever side is the primary;
// - a side yields a change only where the two changed one range unseen, and then its latest;
// - the size is the one set by the change that stands, and no less than the end of the data.
//
// And against M.7b and decision 71, for appends:
// - an append goes at the end and leaves the size last set alone;
// - a change at an offset inside the appends fixes those up to the last it touches, and no others;
// - appends neither side saw both stand, ordered by group and then stamp, so a group is never split;
// - an append the other side saw and no longer holds stays gone;
// - appends out of order, apart, before other ranges or without a piece are refused.

#include <gtest/gtest.h>

#include <algorithm>
#include <optional>
#include <set>
#include <vector>

#include "ath/merged/ranges.h"

namespace ath::merged {
namespace {

Stamp stamp(int64_t time) {
  Stamp out;
  out.time = time;
  out.node.bytes.fill(1);
  out.dot.author.bytes.fill(1);
  out.dot.sequence = static_cast<uint64_t>(time);
  return out;
}

data::PieceRef piece(uint8_t tag, uint64_t size) {
  data::PieceRef out;
  out.name = data::Bytes(data::piece_name_size, tag);
  out.object = data::Bytes(32, tag);
  out.size = size;
  return out;
}

Range laid(uint64_t offset, uint64_t length, uint8_t tag, uint64_t size, uint64_t piece_offset, int64_t time) {
  return Range{offset, length, piece(tag, size), piece_offset, stamp(time)};
}

Range hole(uint64_t offset, uint64_t length, int64_t time) { return Range{offset, length, std::nullopt, 0, stamp(time)}; }

const Stamp born = stamp(1);

TEST(MergedRangesTest, EachChangeStampsWhatItChanges) {
  Ranges r;
  ASSERT_TRUE(r.write(0, piece(1, 100), 0, 100, stamp(2)));
  ASSERT_TRUE(r.write(40, piece(2, 10), 0, 10, stamp(3)));
  r.punch(60, 10, stamp(4));
  EXPECT_EQ(r.ranges(), (std::vector<Range>{laid(0, 40, 1, 100, 0, 2), laid(40, 10, 2, 10, 0, 3), laid(50, 10, 1, 100, 50, 2), hole(60, 10, 4),
                                            laid(70, 30, 1, 100, 70, 2)}));
  EXPECT_EQ(r.size(), 100u);
  EXPECT_EQ(r.bounds(), (Bounds{100, stamp(2), Stamp{}}));
}

TEST(MergedRangesTest, OnlyOneChangesNeighboursAreJoined) {
  Ranges r;
  ASSERT_TRUE(r.write(0, piece(1, 30), 0, 10, stamp(2)));
  ASSERT_TRUE(r.write(10, piece(1, 30), 10, 10, stamp(2)));
  EXPECT_EQ(r.ranges(), (std::vector<Range>{laid(0, 20, 1, 30, 0, 2)}));
  ASSERT_TRUE(r.write(20, piece(1, 30), 20, 10, stamp(3)));
  EXPECT_EQ(r.count(), 2u);
}

TEST(MergedRangesTest, AShrinkStampsTheTailAndTheGapAWriteLeaves) {
  Ranges r;
  ASSERT_TRUE(r.write(0, piece(1, 100), 0, 100, stamp(2)));
  ASSERT_TRUE(r.truncate(50, stamp(3)));
  EXPECT_EQ(r.ranges(), (std::vector<Range>{laid(0, 50, 1, 100, 0, 2)}));
  EXPECT_EQ(r.bounds(), (Bounds{50, stamp(3), stamp(3)}));
  ASSERT_TRUE(r.write(80, piece(2, 10), 0, 10, stamp(4)));
  EXPECT_EQ(r.ranges(), (std::vector<Range>{laid(0, 50, 1, 100, 0, 2), hole(50, 30, 3), laid(80, 10, 2, 10, 0, 4)}));
  EXPECT_EQ(r.bounds(), (Bounds{90, stamp(4), stamp(3)}));
}

TEST(MergedRangesTest, GrowingChangesTheSizeAlone) {
  Ranges r;
  ASSERT_TRUE(r.truncate(100, stamp(2)));
  EXPECT_EQ(r.count(), 0u);
  EXPECT_EQ(r.bounds(), (Bounds{100, stamp(2), Stamp{}}));
  // The size it has: no change, and so no stamp.
  ASSERT_TRUE(r.truncate(100, stamp(3)));
  EXPECT_EQ(r.bounds().size_stamp, stamp(2));
  EXPECT_FALSE(r.truncate(data::max_file_size + 1, stamp(4)));
  EXPECT_EQ(r.size(), 100u);
}

TEST(MergedRangesTest, APunchOfThePieceTheSizeRestsOnSetsTheSize) {
  // As a merge leaves it: one side's size, the other's piece past it.
  auto r = Ranges::of(Bounds{50, stamp(3), Stamp{}}, {laid(80, 10, 2, 10, 0, 2)});
  ASSERT_TRUE(r.has_value());
  EXPECT_EQ(r->size(), 90u);
  r->punch(85, 100, stamp(4));
  EXPECT_EQ(r->size(), 90u);
  EXPECT_EQ(r->bounds(), (Bounds{90, stamp(4), Stamp{}}));
  EXPECT_EQ(r->ranges(), (std::vector<Range>{laid(80, 5, 2, 10, 0, 2), hole(85, 5, 4)}));
  // At or past the size there is nothing to punch.
  r->punch(90, 10, stamp(5));
  EXPECT_EQ(r->count(), 2u);
}

TEST(MergedRangesTest, RangesThatCannotStandAreRefused) {
  const Bounds bounds{100, stamp(2), Stamp{}};
  EXPECT_TRUE(Ranges::of(bounds, {laid(0, 10, 1, 10, 0, 2), hole(10, 10, 2)}).has_value());
  EXPECT_FALSE(Ranges::of(bounds, {hole(10, 10, 2), laid(0, 10, 1, 10, 0, 2)}).has_value());
  EXPECT_FALSE(Ranges::of(bounds, {laid(0, 10, 1, 10, 0, 2), hole(9, 10, 2)}).has_value());
  EXPECT_FALSE(Ranges::of(bounds, {hole(0, 0, 2)}).has_value());
  EXPECT_FALSE(Ranges::of(bounds, {laid(0, 10, 1, 10, 1, 2)}).has_value());
  EXPECT_FALSE(Ranges::of(bounds, {Range{0, 10, std::nullopt, 1, stamp(2)}}).has_value());
  EXPECT_FALSE(Ranges::of(bounds, {hole(data::max_file_size, 1, 2)}).has_value());
  EXPECT_FALSE(Ranges::of(Bounds{data::max_file_size + 1, stamp(2), Stamp{}}, {}).has_value());
  Ranges r;
  EXPECT_FALSE(r.write(0, piece(1, 10), 5, 6, stamp(2)));
  EXPECT_FALSE(r.write(0, piece(1, 10), 0, 0, stamp(2)));
  EXPECT_FALSE(r.write(data::max_file_size, piece(1, 10), 0, 1, stamp(2)));
  EXPECT_EQ(r, Ranges{});
}

// Two sides of one file, and the changes each has seen, by their times.
struct Sides {
  Ranges primary;
  Ranges secondary;
  std::set<int64_t> primary_saw;
  std::set<int64_t> secondary_saw;

  Sides swapped() const { return Sides{secondary, primary, secondary_saw, primary_saw}; }

  RangesMerged merged() const {
    const auto pick = [&](const Stamp& mine, const Stamp& theirs) {
      if (mine == theirs) return Picked{};
      const bool there = secondary_saw.contains(mine.time), here = primary_saw.contains(theirs.time);
      if (there != here) return Picked{there, false};
      return Picked{mine < theirs, !there};
    };
    const auto saw = [&](bool by_secondary, const Stamp& stamp) { return (by_secondary ? secondary_saw : primary_saw).contains(stamp.time); };
    return merge_ranges(RangeSide{primary.ranges(), primary.bounds(), primary.size()}, RangeSide{secondary.ranges(), secondary.bounds(), secondary.size()},
                        born, pick, saw);
  }
};

// The merge both ways round: the same but for which side yielded.
void expect_merged(const Sides& sides, const std::vector<Range>& ranges, uint64_t size, std::optional<Stamp> primary_yielded,
                   std::optional<Stamp> secondary_yielded) {
  const auto one = sides.merged();
  EXPECT_EQ(one.ranges, ranges);
  EXPECT_EQ(one.size, size);
  EXPECT_EQ(one.primary_yielded, primary_yielded);
  EXPECT_EQ(one.secondary_yielded, secondary_yielded);
  const auto other = sides.swapped().merged();
  EXPECT_EQ(other.ranges, ranges);
  EXPECT_EQ(other.size, size);
  EXPECT_EQ(other.bounds, one.bounds);
  EXPECT_EQ(other.primary_yielded, secondary_yielded);
  EXPECT_EQ(other.secondary_yielded, primary_yielded);
}

TEST(MergedRangesTest, ChangesToDifferentRangesBothStand) {
  Ranges base;
  ASSERT_TRUE(base.write(0, piece(1, 40), 0, 40, stamp(2)));
  Sides sides{base, base, {1, 2, 3}, {1, 2, 4}};
  ASSERT_TRUE(sides.primary.write(0, piece(3, 10), 0, 10, stamp(3)));
  sides.secondary.punch(20, 10, stamp(4));
  expect_merged(sides, {laid(0, 10, 3, 10, 0, 3), laid(10, 10, 1, 40, 10, 2), hole(20, 10, 4), laid(30, 10, 1, 40, 30, 2)}, 40, std::nullopt, std::nullopt);
}

TEST(MergedRangesTest, TheLaterStandsOnlyWhereTheyOverlap) {
  Sides sides{{}, {}, {1, 3}, {1, 4}};
  ASSERT_TRUE(sides.primary.write(0, piece(3, 20), 0, 20, stamp(3)));
  ASSERT_TRUE(sides.secondary.write(10, piece(4, 20), 0, 20, stamp(4)));
  expect_merged(sides, {laid(0, 10, 3, 20, 0, 3), laid(10, 20, 4, 20, 0, 4)}, 30, stamp(3), std::nullopt);
}

TEST(MergedRangesTest, EachSideYieldsTheLatestOfItsChangesThatLost) {
  Sides sides{{}, {}, {1, 2, 4, 7}, {1, 3, 5, 6}};
  ASSERT_TRUE(sides.primary.write(0, piece(2, 10), 0, 10, stamp(2)));
  ASSERT_TRUE(sides.primary.write(10, piece(4, 10), 0, 10, stamp(4)));
  ASSERT_TRUE(sides.primary.write(20, piece(7, 10), 0, 10, stamp(7)));
  ASSERT_TRUE(sides.secondary.write(0, piece(3, 10), 0, 10, stamp(3)));
  ASSERT_TRUE(sides.secondary.write(10, piece(5, 10), 0, 10, stamp(5)));
  ASSERT_TRUE(sides.secondary.write(20, piece(6, 10), 0, 10, stamp(6)));
  expect_merged(sides, {laid(0, 10, 3, 10, 0, 3), laid(10, 10, 5, 10, 0, 5), laid(20, 10, 7, 10, 0, 7)}, 30, stamp(4), stamp(6));
}

TEST(MergedRangesTest, AChangeThatSawTheOtherStandsThoughItsTimeIsEarlier) {
  Sides sides{{}, {}, {1, 9}, {1, 3, 9}};
  ASSERT_TRUE(sides.primary.write(0, piece(1, 10), 0, 10, stamp(9)));
  ASSERT_TRUE(sides.secondary.write(0, piece(1, 10), 0, 10, stamp(9)));
  ASSERT_TRUE(sides.secondary.write(0, piece(3, 10), 0, 10, stamp(3)));
  expect_merged(sides, {laid(0, 10, 3, 10, 0, 3)}, 10, std::nullopt, std::nullopt);
}

TEST(MergedRangesTest, DataPastTheStandingSizeRaisesIt) {
  Sides sides{{}, {}, {1, 3}, {1, 4}};
  ASSERT_TRUE(sides.primary.write(40, piece(3, 10), 0, 10, stamp(3)));
  ASSERT_TRUE(sides.secondary.truncate(20, stamp(4)));
  // Growing changed no range, so nothing yields; the size set is the later's, and the data ends past it.
  expect_merged(sides, {laid(40, 10, 3, 10, 0, 3)}, 50, std::nullopt, std::nullopt);
  EXPECT_EQ(sides.merged().bounds, (Bounds{20, stamp(4), Stamp{}}));
}

TEST(MergedRangesTest, ALaterShrinkTakesAnUnseenWritePastIt) {
  Ranges base;
  ASSERT_TRUE(base.write(0, piece(1, 40), 0, 40, stamp(2)));
  Sides sides{base, base, {1, 2, 3}, {1, 2, 4}};
  ASSERT_TRUE(sides.primary.write(30, piece(3, 10), 0, 10, stamp(3)));
  ASSERT_TRUE(sides.secondary.truncate(20, stamp(4)));
  expect_merged(sides, {laid(0, 20, 1, 40, 0, 2)}, 20, stamp(3), std::nullopt);
}

TEST(MergedRangesTest, AnEarlierShrinkLeavesALaterUnseenWritePastIt) {
  Ranges base;
  ASSERT_TRUE(base.write(0, piece(1, 40), 0, 40, stamp(2)));
  Sides sides{base, base, {1, 2, 4}, {1, 2, 3}};
  ASSERT_TRUE(sides.primary.write(30, piece(4, 10), 0, 10, stamp(4)));
  ASSERT_TRUE(sides.secondary.truncate(20, stamp(3)));
  // Between the shrink's size and the write, the hole is the shrink's.
  expect_merged(sides, {laid(0, 20, 1, 40, 0, 2), hole(20, 10, 3), laid(30, 10, 4, 10, 0, 4)}, 40, std::nullopt, stamp(3));
}

// A whole piece of `length` bytes appended by the change at `time`, in the group of the change at `group`.
Range appended(uint64_t offset, uint64_t length, uint8_t tag, int64_t group, int64_t time) {
  Range out = laid(offset, length, tag, length, 0, time);
  out.group = stamp(group);
  return out;
}

TEST(MergedRangesTest, AnAppendGoesAtTheEndAndLeavesTheSizeLastSet) {
  Ranges r;
  ASSERT_TRUE(r.write(0, piece(1, 10), 0, 10, stamp(2)));
  ASSERT_TRUE(r.append(piece(3, 5), 0, 5, stamp(3), stamp(3)));
  ASSERT_TRUE(r.append(piece(4, 6), 0, 6, stamp(3), stamp(4)));
  EXPECT_EQ(r.ranges(), (std::vector<Range>{laid(0, 10, 1, 10, 0, 2), appended(10, 5, 3, 3, 3), appended(15, 6, 4, 3, 4)}));
  EXPECT_EQ(r.size(), 21u);
  EXPECT_EQ(r.bounds(), (Bounds{10, stamp(2), Stamp{}}));
}

TEST(MergedRangesTest, AWriteInsideTheAppendsFixesThoseUpToTheLastItTouches) {
  Ranges r;
  ASSERT_TRUE(r.append(piece(2, 10), 0, 10, stamp(2), stamp(2)));
  ASSERT_TRUE(r.append(piece(3, 10), 0, 10, stamp(3), stamp(3)));
  ASSERT_TRUE(r.append(piece(4, 10), 0, 10, stamp(4), stamp(4)));
  ASSERT_TRUE(r.write(12, piece(5, 3), 0, 3, stamp(5)));
  EXPECT_EQ(r.ranges(), (std::vector<Range>{laid(0, 10, 2, 10, 0, 5), laid(10, 2, 3, 10, 0, 5), laid(12, 3, 5, 3, 0, 5), laid(15, 5, 3, 10, 5, 5),
                                            appended(20, 10, 4, 4, 4)}));
  EXPECT_EQ(r.bounds(), (Bounds{20, stamp(5), Stamp{}}));
  EXPECT_EQ(r.size(), 30u);
}

TEST(MergedRangesTest, AppendsNeitherSawBothStandInOrder) {
  Ranges base;
  ASSERT_TRUE(base.write(0, piece(1, 10), 0, 10, stamp(2)));
  Sides sides{base, base, {1, 2, 3, 6}, {1, 2, 4}};
  ASSERT_TRUE(sides.primary.append(piece(3, 5), 0, 5, stamp(3), stamp(3)));
  ASSERT_TRUE(sides.primary.append(piece(6, 5), 0, 5, stamp(6), stamp(6)));
  ASSERT_TRUE(sides.secondary.append(piece(4, 7), 0, 7, stamp(4), stamp(4)));
  expect_merged(sides, {laid(0, 10, 1, 10, 0, 2), appended(10, 5, 3, 3, 3), appended(15, 7, 4, 4, 4), appended(22, 5, 6, 6, 6)}, 27, std::nullopt,
                std::nullopt);
}

TEST(MergedRangesTest, AnotherNodesAppendNeverSplitsAGroup) {
  Sides sides{{}, {}, {1, 3, 5}, {1, 4}};
  ASSERT_TRUE(sides.primary.append(piece(3, 5), 0, 5, stamp(3), stamp(3)));
  ASSERT_TRUE(sides.primary.append(piece(5, 5), 0, 5, stamp(3), stamp(5)));
  ASSERT_TRUE(sides.secondary.append(piece(4, 5), 0, 5, stamp(4), stamp(4)));
  expect_merged(sides, {appended(0, 5, 3, 3, 3), appended(5, 5, 5, 3, 5), appended(10, 5, 4, 4, 4)}, 15, std::nullopt, std::nullopt);
}

TEST(MergedRangesTest, AnAppendTheOtherSideSawAndCutStaysGone) {
  Ranges base;
  ASSERT_TRUE(base.append(piece(2, 10), 0, 10, stamp(2), stamp(2)));
  Sides sides{base, base, {1, 2, 3}, {1, 2, 4}};
  ASSERT_TRUE(sides.primary.append(piece(3, 5), 0, 5, stamp(3), stamp(3)));
  ASSERT_TRUE(sides.secondary.truncate(0, stamp(4)));
  // The append the truncate had not seen stands; nothing was lost unseen, so neither side yields.
  expect_merged(sides, {appended(0, 5, 3, 3, 3)}, 5, std::nullopt, std::nullopt);
}

TEST(MergedRangesTest, AnAppendGoesPastAHoleAMergeLeftBeyondTheSize) {
  auto r = Ranges::of(Bounds{10, stamp(4), Stamp{}}, {hole(20, 10, 3)});
  ASSERT_TRUE(r.has_value());
  ASSERT_TRUE(r->append(piece(5, 5), 0, 5, stamp(5), stamp(5)));
  EXPECT_EQ(r->ranges(), (std::vector<Range>{hole(20, 10, 3), appended(30, 5, 5, 5, 5)}));
  EXPECT_EQ(r->size(), 35u);
  EXPECT_TRUE(r->whole());
  // A part of a file may start its appends anywhere past the size; a whole one may not.
  const auto apart = Ranges::of(Bounds{10, stamp(4), Stamp{}}, {appended(30, 5, 5, 5, 5)});
  ASSERT_TRUE(apart.has_value());
  EXPECT_FALSE(apart->whole());
}

TEST(MergedRangesTest, APunchInsideTheAppendsFixesThoseUpToTheLastItTouches) {
  Ranges r;
  ASSERT_TRUE(r.append(piece(2, 10), 0, 10, stamp(2), stamp(2)));
  ASSERT_TRUE(r.append(piece(3, 10), 0, 10, stamp(3), stamp(3)));
  r.punch(5, 5, stamp(4));
  EXPECT_EQ(r.ranges(), (std::vector<Range>{laid(0, 5, 2, 10, 0, 4), hole(5, 5, 4), appended(10, 10, 3, 3, 3)}));
  EXPECT_EQ(r.bounds(), (Bounds{10, stamp(4), Stamp{}}));
  EXPECT_EQ(r.size(), 20u);
}

TEST(MergedRangesTest, AGroupsLaterPieceGoesBeforeALaterGroup) {
  auto r = Ranges::of(Bounds{}, {appended(0, 5, 3, 3, 3), appended(5, 5, 4, 4, 4)});
  ASSERT_TRUE(r.has_value());
  ASSERT_TRUE(r->append(piece(6, 7), 0, 7, stamp(3), stamp(6)));
  EXPECT_EQ(r->ranges(), (std::vector<Range>{appended(0, 5, 3, 3, 3), appended(5, 7, 6, 3, 6), appended(12, 5, 4, 4, 4)}));
}

TEST(MergedRangesTest, AppendsThatCannotStandAreRefused) {
  const Bounds none{};
  EXPECT_TRUE(Ranges::of(none, {appended(0, 5, 3, 3, 3), appended(5, 5, 4, 4, 4)}).has_value());
  // Out of order, with a gap, before a range that is no append, and without a piece.
  EXPECT_FALSE(Ranges::of(none, {appended(0, 5, 4, 4, 4), appended(5, 5, 3, 3, 3)}).has_value());
  EXPECT_FALSE(Ranges::of(none, {appended(0, 5, 3, 3, 3), appended(6, 5, 4, 4, 4)}).has_value());
  EXPECT_FALSE(Ranges::of(none, {appended(0, 5, 3, 3, 3), laid(5, 5, 4, 5, 0, 4)}).has_value());
  Range empty = hole(0, 5, 3);
  empty.group = stamp(3);
  EXPECT_FALSE(Ranges::of(none, {empty}).has_value());
  Ranges r;
  EXPECT_FALSE(r.append(piece(1, 10), 5, 6, stamp(2), stamp(2)));
  EXPECT_FALSE(r.append(piece(1, 10), 0, 0, stamp(2), stamp(2)));
  EXPECT_EQ(r, Ranges{});
}

}  // namespace
}  // namespace ath::merged
