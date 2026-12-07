//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// The write buffer's rules (ath/fs/write_buffer.h): a later write wins over an earlier one where they
// overlap; ranges that meet are joined, so they never overlap or touch; the byte count is what is
// buffered, never more; truncate, drop and slice cut exactly at their bounds; restore puts older bytes
// back beneath newer ones.

#include <gtest/gtest.h>

#include <cstdint>
#include <string>

#include "ath/fs/write_buffer.h"

namespace ath::fs {
namespace {

data::Bytes bytes_of(const std::string& text) { return data::Bytes(text.begin(), text.end()); }

// The buffer laid over `size` dots from offset 0.
std::string view(const WriteBuffer& buffer, size_t size) {
  data::Bytes out(size, '.');
  buffer.overlay(0, out);
  return std::string(out.begin(), out.end());
}

TEST(WriteBufferTest, ALaterWriteWinsWhereTheyOverlap) {
  WriteBuffer buffer;
  buffer.add(2, bytes_of("aaaa"));
  buffer.add(4, bytes_of("bbbb"));
  EXPECT_EQ(view(buffer, 10), "..aabbbb..");
  EXPECT_EQ(buffer.bytes(), 6u);
  EXPECT_EQ(buffer.end(), 8u);
  EXPECT_EQ(buffer.ranges().size(), 1u);
}

TEST(WriteBufferTest, RangesThatMeetAreJoined) {
  WriteBuffer buffer;
  buffer.add(0, bytes_of("ab"));
  buffer.add(4, bytes_of("ef"));
  EXPECT_EQ(buffer.ranges().size(), 2u);
  buffer.add(2, bytes_of("cd"));
  ASSERT_EQ(buffer.ranges().size(), 1u);
  EXPECT_EQ(buffer.ranges().begin()->second, bytes_of("abcdef"));
  EXPECT_EQ(buffer.bytes(), 6u);
}

TEST(WriteBufferTest, AWriteCoveringSeveralRangesReplacesThem) {
  WriteBuffer buffer;
  buffer.add(1, bytes_of("a"));
  buffer.add(4, bytes_of("b"));
  buffer.add(7, bytes_of("c"));
  buffer.add(0, bytes_of("XXXXXXXXX"));
  EXPECT_EQ(view(buffer, 10), "XXXXXXXXX.");
  EXPECT_EQ(buffer.bytes(), 9u);
  EXPECT_EQ(buffer.ranges().size(), 1u);
}

TEST(WriteBufferTest, TruncateDropsWhatLiesAtOrPastTheSize) {  // D.7
  WriteBuffer buffer;
  buffer.add(0, bytes_of("abcd"));
  buffer.add(8, bytes_of("ef"));
  buffer.truncate(2);
  EXPECT_EQ(view(buffer, 10), "ab........");
  EXPECT_EQ(buffer.bytes(), 2u);
  EXPECT_EQ(buffer.end(), 2u);
  buffer.truncate(0);
  EXPECT_TRUE(buffer.empty());
  EXPECT_EQ(buffer.end(), 0u);
}

TEST(WriteBufferTest, DropCutsARangeInTwo) {  // D.9
  WriteBuffer buffer;
  buffer.add(0, bytes_of("abcdefgh"));
  buffer.drop(2, 3);
  EXPECT_EQ(view(buffer, 8), "ab...fgh");
  EXPECT_EQ(buffer.bytes(), 5u);
  EXPECT_EQ(buffer.ranges().size(), 2u);
}

TEST(WriteBufferTest, SliceKeepsOnlyTheRangeAndItsOffsets) {
  WriteBuffer buffer;
  buffer.add(0, bytes_of("abcdefgh"));
  const WriteBuffer part = buffer.slice(3, 2);
  EXPECT_EQ(view(part, 8), "...de...");
  EXPECT_EQ(part.bytes(), 2u);
  EXPECT_EQ(buffer.bytes(), 8u);
}

TEST(WriteBufferTest, OverlayAtAnOffsetCopiesOnlyWhatFalls) {
  WriteBuffer buffer;
  buffer.add(4, bytes_of("abcd"));
  data::Bytes out(4, '.');
  buffer.overlay(6, out);
  EXPECT_EQ(std::string(out.begin(), out.end()), "cd..");
}

TEST(WriteBufferTest, TakeEmptiesAndRestorePutsOlderBytesBeneath) {
  WriteBuffer buffer;
  buffer.add(0, bytes_of("oooooo"));
  const WriteBuffer::Ranges taken = buffer.take();
  EXPECT_TRUE(buffer.empty());
  EXPECT_EQ(buffer.bytes(), 0u);
  buffer.add(2, bytes_of("NN"));
  buffer.restore(taken);
  EXPECT_EQ(view(buffer, 8), "ooNNoo..");
  EXPECT_EQ(buffer.bytes(), 6u);
  EXPECT_EQ(buffer.ranges().size(), 1u);
}

TEST(WriteBufferTest, AnEmptyWriteBuffersNothing) {
  WriteBuffer buffer;
  buffer.add(5, data::Bytes{});
  EXPECT_TRUE(buffer.empty());
  EXPECT_EQ(buffer.end(), 0u);
}

}  // namespace
}  // namespace ath::fs
