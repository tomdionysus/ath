//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// The merged engine's stored form (ath/merged/format.h), against its specification:
// - decision 29: the head carries the prefixes as policy, which no ordinary commit moves, and no
//   counter (decision 50);
// - decision 64: an inode number is a 24-bit prefix above a 40-bit counter; the head gives each
//   prefix to one node, a node may hold several and numbers under its newest, and a prefix of 0,
//   past 2^24 - 1 or out of order is refused;
// - decision 51: a record carries its birth stamp, read back as written;
// - decision 30: one record per file under its inode number, a name index under (parent, name), a
//   listing index under (parent, inode) and a conflict under its alternative's inode, kind and dot;
// - decision 40: a keyed file holds its size and stored byte count alone, and each extent is an entry under (inode, end),
//   ordered within the file, naming its piece; the largest file is 2^63 - 1 bytes;
// - decision 43: a conflict's keyed alternative holds its extents as entries of the same form under
//   the conflict's key, ordered by end;
// - decision 45: the volume's record is one entry under 'v', holding the extent size, a power of two
//   within its bounds, in a layout of its own version, and names no piece;
// - decision 82 (M.28): the volume's placement is one entry under 'p', in a layout of its own version;
//   only `whole` is taken, and `filling` and `spread` are refused by name;
// - decision 66 (M.14): a file's further name is an entry under a number of its own, naming the file
//   and holding its place and stamps; a name entry names the file and the further name's number; a
//   record holds its count of further names, and is unnamed (parent 0) only while some stand, a
//   directory never having one;
// - M.13: a record names every piece its extents point at, inline or in a child sequence, and a
//   conflict names its alternative's;
// - every reader refuses what it does not understand, a form it takes reads back to its own bytes,
//   and a delta applied to its parent gives the head it was made from.

#include <gtest/gtest.h>

#include <algorithm>
#include <functional>
#include <limits>
#include <memory>
#include <stdexcept>

#include "ath/merged/format.h"

namespace ath::merged {
namespace {

using dagda::heads::MemoryTreeNodeStore;
using dagda::heads::TreeChildReader;
using dagda::heads::TreeChildWriter;
using dannan::net::DecodeError;
using dannan::net::Reader;
using dannan::net::Writer;

NodeId node(uint8_t tag) {
  NodeId out;
  out.bytes.fill(tag);
  return out;
}

Stamp stamp(int64_t time, uint8_t author, uint64_t sequence) {
  Stamp out;
  out.time = time;
  out.node = node(author);
  out.dot.author = node(static_cast<uint8_t>(author + 100));
  out.dot.sequence = sequence;
  return out;
}

data::PieceRef piece(uint8_t tag, uint64_t size) {
  data::PieceRef out;
  out.name = Bytes(data::piece_name_size, tag);
  out.object = Bytes(object_id_size, tag);
  out.size = size;
  return out;
}

FileRecord root() {
  FileRecord out;
  out.ino = meta::root_ino;
  out.type = meta::Type::directory;
  out.mode = 0755;
  return out;
}

// A regular file under the root with `extents` extents, each from its own piece.
FileRecord file(Ino ino, const std::string& name, size_t extents) {
  FileRecord out;
  out.ino = ino;
  out.type = meta::Type::regular;
  out.mode = 0644;
  out.uid = 501;
  out.gid = 20;
  out.mtime = 1000;
  out.ctime = 1001;
  out.parent = meta::root_ino;
  out.name = name;
  out.born = stamp(9, 1, 1);
  out.name_stamp = stamp(10, 1, 1);
  out.content_stamp = stamp(11, 1, 2);
  out.attr_stamp = stamp(12, 1, 3);
  for (size_t i = 0; i < extents; ++i) EXPECT_TRUE(out.extents.write(i * 10, piece(static_cast<uint8_t>(i + 1), 10), 0, 10, out.content_stamp));
  return out;
}

class MergedFormatTest : public ::testing::Test {
 protected:
  Item round_trip(const Item& item, bool with_children = true) {
    TreeChildWriter writer(store, form, values);
    Writer out;
    values.encode(out, item, writer);
    const Bytes bytes = out.take();
    Reader in(bytes);
    const TreeChildReader children(store, form);
    auto back = values.decode(in, children, with_children);
    in.finish();
    return back;
  }

  dagda::heads::TreeReferences references(const Item& item) {
    TreeChildWriter writer(store, form, values);
    return values.references(item, writer);
  }

  const Values values;
  const dagda::heads::TreeForm form = tree_form();
  const Tree tree{values, form};
  MemoryTreeNodeStore store;
};

TEST(MergedFormatInoTest, PrefixIsAboveTheCounter) {
  const Ino ino = make_ino(3, 42);
  EXPECT_EQ(ino, (uint64_t{3} << 40) | 42);
  EXPECT_EQ(ino_prefix(ino), 3);
  EXPECT_EQ(make_ino(prefix_max, ino_counter_max), ~uint64_t{0});
  EXPECT_EQ(prefix_max, (Prefix{1} << 24) - 1);
  EXPECT_EQ(ino_counter_max, (uint64_t{1} << 40) - 1);
  EXPECT_EQ(ino_prefix(make_ino(prefix_max, 7)), prefix_max);
}

TEST(MergedFormatKeyTest, KeysHaveTheirForms) {
  EXPECT_EQ(file_key(1), std::string("f\0\0\0\0\0\0\0\1", 9));
  EXPECT_EQ(name_key(1, "a"), std::string("n\0\0\0\0\0\0\0\1a", 10));
  EXPECT_EQ(listing_key(1, 2), std::string("l\0\0\0\0\0\0\0\1\0\0\0\0\0\0\0\2", 17));
  EXPECT_EQ(listed_ino(listing_key(1, make_ino(2, 5))), make_ino(2, 5));
  EXPECT_FALSE(listed_ino(file_key(1)).has_value());
  EXPECT_EQ(name_key(7, "x").rfind(name_prefix(7), 0), 0u);
  EXPECT_EQ(listing_key(7, 9).rfind(listing_prefix(7), 0), 0u);
}

TEST(MergedFormatKeyTest, ListingOrdersByInode) {
  // A listing resumes past an inode whatever was unlinked meanwhile (L.1 to L.3).
  EXPECT_LT(listing_key(1, 2), listing_key(1, 300));
  EXPECT_LT(listing_key(1, make_ino(9, 1)), listing_key(2, 1));
}

TEST(MergedFormatKeyTest, ConflictKeyIsTheYieldedChangesDotForItsKind) {
  Conflict content{Conflict::Kind::content, stamp(20, 2, 1), stamp(11, 1, 2), file(make_ino(1, 5), "a", 0)};
  Conflict name = content;
  name.kind = Conflict::Kind::name;
  EXPECT_NE(conflict_key(content), conflict_key(name));
  EXPECT_EQ(conflict_key(content).rfind(conflict_prefix(make_ino(1, 5)), 0), 0u);
  // The stamp it lost to is not in the key: one pair is one conflict on every head (M.7).
  Conflict again = content;
  again.installed = stamp(99, 3, 7);
  EXPECT_EQ(conflict_key(content), conflict_key(again));
  // Nor is a later change to the alternative that yielded to nothing (decision 69).
  again.alternative.content_stamp = stamp(12, 1, 3);
  EXPECT_EQ(conflict_key(content), conflict_key(again));
  Conflict other = content;
  other.yielded = stamp(11, 1, 3);
  EXPECT_NE(conflict_key(content), conflict_key(other));
  EXPECT_TRUE(valid_entry(conflict_key(content), content));
  EXPECT_FALSE(valid_entry(conflict_key(content), name));
}

TEST(MergedFormatKeyTest, AnEntryMustAgreeWithItsKey) {
  const auto f = file(make_ino(1, 5), "a", 0);
  EXPECT_TRUE(valid_entry(file_key(f.ino), f));
  EXPECT_FALSE(valid_entry(file_key(f.ino + 1), f));
  EXPECT_FALSE(valid_entry(file_key(f.ino), NameLink{f.ino}));
  EXPECT_TRUE(valid_entry(name_key(1, "a"), NameLink{f.ino}));
  EXPECT_FALSE(valid_entry(name_key(1, "a"), NameLink{0}));
  EXPECT_FALSE(valid_entry(name_key(1, "."), NameLink{f.ino}));
  EXPECT_FALSE(valid_entry(name_key(1, "a/b"), NameLink{f.ino}));
  EXPECT_FALSE(valid_entry(name_prefix(1), NameLink{f.ino}));
  EXPECT_TRUE(valid_entry(listing_key(1, f.ino), Listed{}));
  EXPECT_FALSE(valid_entry(listing_key(1, 0), Listed{}));
  EXPECT_FALSE(valid_key("z"));
  EXPECT_FALSE(valid_key(""));
}

TEST(MergedFormatRecordTest, RecordFaults) {
  EXPECT_FALSE(record_fault(root()).has_value());
  EXPECT_FALSE(record_fault(file(make_ino(1, 1), "a", 2)).has_value());
  auto r = root();
  r.type = meta::Type::regular;
  EXPECT_TRUE(record_fault(r).has_value());
  r = root();
  r.name = "x";
  EXPECT_TRUE(record_fault(r).has_value());
  auto f = file(make_ino(1, 1), "..", 0);
  EXPECT_TRUE(record_fault(f).has_value());
  f = file(make_ino(1, 1), "a", 0);
  f.parent = 0;
  EXPECT_TRUE(record_fault(f).has_value());
  f = file(make_ino(1, 1), "a", 0);
  f.target = "t";
  EXPECT_TRUE(record_fault(f).has_value());
  f.type = meta::Type::symlink;
  EXPECT_FALSE(record_fault(f).has_value());
  f.target = std::string(meta::symlink_max + 1, 't');
  EXPECT_TRUE(record_fault(f).has_value());
  f = file(make_ino(1, 1), "a", 1);
  f.type = meta::Type::directory;
  EXPECT_TRUE(record_fault(f).has_value());
  f = file(make_ino(1, 1), "a", 0);
  f.mode = 0100644;
  EXPECT_TRUE(record_fault(f).has_value());
  // An attribute is an entry of its own (M.27): its value's bound is the entry's.
  EXPECT_TRUE(valid_entry(xattr_key(make_ino(1, 1), "user.big"), XattrEntry{Bytes(meta::xattr_value_max)}));
  EXPECT_FALSE(valid_entry(xattr_key(make_ino(1, 1), "user.big"), XattrEntry{Bytes(meta::xattr_value_max + 1)}));
}

TEST_F(MergedFormatTest, ItemsRoundTrip) {
  EXPECT_EQ(round_trip(root()), Item(root()));
  EXPECT_EQ(round_trip(NameLink{9}), Item(NameLink{9}));
  EXPECT_EQ(round_trip(Listed{}), Item(Listed{}));
  for (size_t extents : {size_t{0}, size_t{1}, size_t{8}, size_t{9}, size_t{300}}) {
    const auto f = file(make_ino(1, extents + 2), "f", extents);
    EXPECT_EQ(round_trip(f), Item(f)) << extents << " extents";
  }
  const Conflict conflict{Conflict::Kind::cycle, stamp(30, 4, 2), stamp(10, 1, 1), file(make_ino(2, 1), "d", 20)};
  EXPECT_EQ(round_trip(conflict), Item(conflict));
}

// M.19: no atime, and one set to any time, 0 and before 1970 included, are told apart.
TEST_F(MergedFormatTest, AnAtimeRoundTripsAndSoDoesNone) {
  auto f = file(make_ino(1, 1), "t", 1);
  for (const auto atime : {std::optional<int64_t>{}, std::optional<int64_t>{0}, std::optional<int64_t>{-5}, std::optional<int64_t>{1002}}) {
    f.atime = atime;
    const Item back = round_trip(f);
    EXPECT_EQ(std::get<FileRecord>(back).atime, atime);
    EXPECT_EQ(back, Item(f));
  }
}

TEST_F(MergedFormatTest, ASparseFileKeepsItsSize) {
  auto f = file(make_ino(1, 1), "s", 0);
  ASSERT_TRUE(f.extents.truncate(1 << 20, f.content_stamp));
  ASSERT_TRUE(f.extents.write(4096, piece(1, 10), 0, 10, f.content_stamp));
  EXPECT_EQ(round_trip(f), Item(f));
}

// Decision 68: a punched range, the bounds and the changes a merge joined are all stored, in the
// record and past its inline bound alike.
TEST_F(MergedFormatTest, PunchedRangesBoundsAndJoinedStampsRoundTrip) {
  for (size_t extents : {size_t{3}, size_t{40}}) {
    auto f = file(make_ino(1, 1), "p", extents);
    f.joined_stamps = {stamp(8, 2, 1), stamp(9, 3, 1)};
    f.extents.punch(5, 10, stamp(12, 2, 2));
    ASSERT_TRUE(f.extents.truncate(10 * extents - 5, stamp(13, 3, 2)));
    ASSERT_TRUE(f.extents.truncate(10 * extents + 50, stamp(14, 2, 3)));
    f.content_stamp = stamp(14, 2, 3);
    ASSERT_EQ(f.extents.bounds(), (Bounds{10 * extents + 50, stamp(14, 2, 3), stamp(13, 3, 2)}));
    EXPECT_EQ(round_trip(f), Item(f)) << extents;
    // A punched range names no DATA.
    size_t pieces = 0;
    for (const auto& range : f.extents.ranges()) pieces += range.piece ? 1 : 0;
    EXPECT_LT(pieces, f.extents.count());
    EXPECT_EQ(references(f).data.size(), pieces) << extents;
  }
}

TEST_F(MergedFormatTest, AReadWithoutChildrenKeepsTheSizeAndIsPartial) {
  const auto f = file(make_ino(1, 1), "big", 20);
  const auto back = std::get<FileRecord>(round_trip(f, false));
  EXPECT_TRUE(back.partial);
  EXPECT_EQ(back.size(), f.size());
  EXPECT_EQ(back.extents.count(), 0u);
  EXPECT_EQ(back.name, f.name);
  EXPECT_EQ(back.content_stamp, f.content_stamp);
  // Few extents live in the record: nothing is left out.
  const auto small = file(make_ino(1, 2), "small", 3);
  EXPECT_EQ(round_trip(small, false), Item(small));
  // A partial record is never written back or counted.
  TreeChildWriter writer(store, form, values);
  Writer out;
  EXPECT_THROW(values.encode(out, back, writer), std::logic_error);
  EXPECT_THROW(references(back), std::logic_error);
}

TEST_F(MergedFormatTest, AnObjectIdThatIsNotDagdasIsRefused) {
  auto f = file(make_ino(1, 1), "a", 0);
  auto p = piece(1, 10);
  p.object = Bytes{1, 2};
  ASSERT_TRUE(f.extents.write(0, p, 0, 10, f.content_stamp));
  TreeChildWriter writer(store, form, values);
  Writer out;
  EXPECT_THROW(values.encode(out, f, writer), std::invalid_argument);
}

TEST_F(MergedFormatTest, ReferencesNameEveryExtentsObject) {
  for (size_t extents : {size_t{0}, size_t{4}, size_t{40}}) {
    const auto f = file(make_ino(1, 1), "a", extents);
    const auto refs = references(f);
    EXPECT_EQ(refs.items, extents);
    ASSERT_EQ(refs.data.size(), extents);
    for (size_t i = 0; i < extents; ++i) EXPECT_EQ(refs.data[i].bytes[0], i + 1);
    // Shape sees in the leaf what references names, and the child root past the inline bound.
    TreeChildWriter writer(store, form, values);
    Writer out;
    values.encode(out, f, writer);
    const Bytes bytes = out.take();
    Reader in(bytes);
    const auto shape = values.shape(in);
    in.finish();
    EXPECT_EQ(shape.items, extents);
    EXPECT_EQ(shape.child_root.has_value(), extents > form.limits.child_inline_max);
    if (!shape.child_root) {
      EXPECT_EQ(shape.data, refs.data);
    }
    Reader skipped(bytes);
    values.skip(skipped);
    EXPECT_EQ(skipped.remaining(), 0u);
  }
  // M.13: a conflict keeps its alternative's pieces alive.
  const Conflict conflict{Conflict::Kind::content, stamp(1, 1, 1), stamp(11, 1, 2), file(make_ino(1, 1), "a", 3)};
  EXPECT_EQ(references(conflict).items, 3u);
  EXPECT_EQ(references(NameLink{4}).items, 0u);
  EXPECT_EQ(references(Listed{}).items, 0u);
}

TEST_F(MergedFormatTest, ChildRecordsAreBoundedByTheirOffsetAndName) {
  Bytes record(240, 7);
  EXPECT_EQ(values.child_boundary(record).size(), 40u);
  const auto data = values.child_data(record);
  ASSERT_TRUE(data.has_value());
  EXPECT_EQ(data->bytes[0], 7);
  EXPECT_THROW(values.child_boundary(Bytes(239)), DecodeError);
  // A punched range's: no name, no object, and past its length, a piece of no offset and no size.
  std::fill(record.begin() + 8, record.begin() + 72, uint8_t{0});
  std::fill(record.begin() + 80, record.begin() + 96, uint8_t{0});
  EXPECT_FALSE(values.child_data(record).has_value());
}

TEST_F(MergedFormatTest, ATreeHoldsTheEntries) {
  const auto r = root();
  const auto f = file(make_ino(1, 1), "a", 12);
  Tree::Entries entries;
  entries[file_key(r.ino)] = r;
  entries[file_key(f.ino)] = f;
  entries[name_key(r.ino, f.name)] = NameLink{f.ino};
  entries[listing_key(r.ino, f.ino)] = Listed{};
  const auto id = tree.build(entries, store);
  EXPECT_EQ(tree.lookup(id, file_key(f.ino), store), std::optional<Item>(f));
  EXPECT_EQ(tree.lookup(id, name_key(r.ino, "a"), store), std::optional<Item>(NameLink{f.ino}));
  EXPECT_FALSE(tree.lookup(id, name_key(r.ino, "b"), store).has_value());
}

TEST_F(MergedFormatTest, UnknownItemsAndFormsAreRefused) {
  const TreeChildReader children(store, form);
  // Nothing, tags 0 and 5, and a name entry naming inode 0.
  for (const Bytes& bytes : {Bytes{}, Bytes{0}, Bytes{5}, Bytes{2, 0, 0, 0, 0, 0, 0, 0, 0}}) {
    Reader in(bytes);
    EXPECT_THROW(values.decode(in, children, true), DecodeError);
  }
}

TEST_F(MergedFormatTest, EveryCutOfAnItemIsRefused) {
  const auto f = file(make_ino(1, 1), "a", 3);
  TreeChildWriter writer(store, form, values);
  Writer out;
  values.encode(out, f, writer);
  const Bytes whole = out.take();
  const TreeChildReader children(store, form);
  for (size_t cut = 0; cut < whole.size(); ++cut) {
    const Bytes part(whole.begin(), whole.begin() + static_cast<std::ptrdiff_t>(cut));
    Reader in(part);
    EXPECT_THROW(values.decode(in, children, true), DecodeError) << cut;
  }
}

TEST_F(MergedFormatTest, AnInlineFormPastTheBoundIsRefused) {
  // The same record written by a writer with a larger inline bound is not this form's.
  const Values wide(64);
  auto wide_form = tree_form();
  wide_form.limits.child_inline_max = 64;
  TreeChildWriter writer(store, wide_form, wide);
  Writer out;
  wide.encode(out, file(make_ino(1, 1), "a", 20), writer);
  const Bytes bytes = out.take();
  Reader in(bytes);
  const TreeChildReader children(store, form);
  EXPECT_THROW(values.decode(in, children, true), DecodeError);
}

Head sample_head() {
  Head head;
  head.floor = 3;
  head.clock[node(1)] = 4;
  head.clock[node(2)] = 1;
  head.merge_parents.push_back(dagda::heads::Hash256{});
  head.root = ObjectId{};
  head.prefixes[1] = node(1);
  head.prefixes[2] = node(2);
  head.application = Bytes{9, 9};
  return head;
}

TEST(MergedFormatHeadTest, HeadRoundTrips) {
  const auto head = sample_head();
  const auto bytes = encode_head(head);
  EXPECT_EQ(decode_head(bytes), head);
  EXPECT_EQ(encode_head(decode_head(bytes)), bytes);
}

TEST(MergedFormatHeadTest, GenesisIsFloorZeroAndHoldsNothing) {
  const auto genesis = decode_head(genesis_payload());
  EXPECT_EQ(genesis.floor, 0u);
  EXPECT_TRUE(genesis.prefixes.empty());
  EXPECT_FALSE(genesis.root.has_value());
  const auto again = encode_head(genesis);
  EXPECT_TRUE(std::equal(again.begin(), again.end(), genesis_payload().begin(), genesis_payload().end()));
  Head bad = genesis;
  bad.prefixes[1] = node(1);
  EXPECT_THROW(encode_head(bad), std::invalid_argument);
  bad = genesis;
  bad.application = Bytes{1};
  EXPECT_THROW(encode_head(bad), std::invalid_argument);
  Bytes longer(genesis_payload().begin(), genesis_payload().end());
  longer.push_back(0);
  EXPECT_THROW(decode_head(longer), DecodeError);
}

TEST(MergedFormatHeadTest, NumberingFaultsAreRefused) {
  auto head = sample_head();
  head.prefixes[prefix_max + 1] = node(3);
  EXPECT_THROW(encode_head(head), std::invalid_argument);
  head = sample_head();
  head.prefixes[0] = node(3);
  EXPECT_THROW(encode_head(head), std::invalid_argument);
  head = sample_head();
  head.application = Bytes(application_max + 1);
  EXPECT_THROW(encode_head(head), std::invalid_argument);
}

// Decision 64: the widest prefix and a node holding several read back as written, and its newest
// is the highest it holds.
TEST(MergedFormatHeadTest, ANodeHoldsSeveralPrefixesToTheWidest) {
  auto head = sample_head();
  head.prefixes[9] = node(1);
  head.prefixes[prefix_max] = node(1);
  const auto bytes = encode_head(head);
  EXPECT_EQ(decode_head(bytes), head);
  EXPECT_EQ(encode_head(decode_head(bytes)), bytes);
  EXPECT_EQ(newest_prefix(head, node(1)), prefix_max);
  EXPECT_EQ(prefixes_held(head, node(1)), 3u);
  EXPECT_EQ(newest_prefix(head, node(2)), 2u);
  EXPECT_EQ(prefixes_held(head, node(2)), 1u);
  EXPECT_EQ(newest_prefix(head, node(5)), 0u);
  EXPECT_EQ(prefixes_held(head, node(5)), 0u);
}

// A stored head whose prefixes are 0, past 2^24 - 1, or out of order is refused as read.
TEST(MergedFormatHeadTest, StoredPrefixFaultsAreRefused) {
  Head head;
  head.floor = 1;
  head.prefixes[1] = node(7);
  head.prefixes[2] = node(8);
  const auto bytes = encode_head(head);
  const NodeId seven = node(7);
  const NodeId eight = node(8);
  const auto first = std::search(bytes.begin(), bytes.end(), seven.bytes.begin(), seven.bytes.end()) - bytes.begin() - 4;
  const auto second = std::search(bytes.begin(), bytes.end(), eight.bytes.begin(), eight.bytes.end()) - bytes.begin() - 4;
  ASSERT_GE(first, 0);
  ASSERT_EQ(second, first + 20);
  EXPECT_EQ(decode_head(bytes), head);

  auto zero = bytes;
  std::fill_n(zero.begin() + first, 4, 0);
  EXPECT_THROW(decode_head(zero), DecodeError);
  auto past = bytes;
  std::fill_n(past.begin() + second, 4, 0xff);
  EXPECT_THROW(decode_head(past), DecodeError);
  auto swapped = bytes;
  std::swap_ranges(swapped.begin() + first, swapped.begin() + first + 20, swapped.begin() + second);
  EXPECT_THROW(decode_head(swapped), DecodeError);
  auto twice = bytes;
  std::copy_n(bytes.begin() + first, 4, twice.begin() + second);
  EXPECT_THROW(decode_head(twice), DecodeError);
}

TEST(MergedFormatHeadTest, ForeignAndCutHeadsAreRefused) {
  auto bytes = encode_head(sample_head());
  for (size_t cut = 0; cut < bytes.size(); ++cut) {
    EXPECT_THROW(decode_head(std::span<const uint8_t>(bytes).first(cut)), DecodeError) << cut;
  }
  auto other = bytes;
  other[7] = '2';
  EXPECT_THROW(decode_head(other), DecodeError);
  bytes.push_back(0);
  EXPECT_THROW(decode_head(bytes), DecodeError);
}

TEST(MergedFormatHeadTest, AClockOutOfOrderIsRefused) {
  Head head;
  head.clock[node(1)] = 1;
  head.clock[node(2)] = 1;
  auto bytes = encode_head(head);
  // The clock follows the magic and floor: a count, then sixteen bytes and a sequence each.
  const size_t first = 8 + 4 + 4;
  std::swap_ranges(bytes.begin() + first, bytes.begin() + first + 24, bytes.begin() + first + 24);
  EXPECT_THROW(decode_head(bytes), DecodeError);
}

TEST(MergedFormatHeadTest, ThePrefixesArePolicy) {
  const Values values;
  const Tree tree(values, tree_form());
  const Codec codec(tree);
  auto head = sample_head();
  const auto fields = codec.head_fields(std::make_shared<const Head>(head));
  EXPECT_EQ(fields.floor, head.floor);
  EXPECT_EQ(fields.clock, head.clock);
  EXPECT_EQ(fields.root, head.root);
  EXPECT_FALSE(fields.policy.empty());
  head.application = Bytes{7};
  EXPECT_EQ(codec.head_fields(std::make_shared<const Head>(head)).policy, fields.policy);
  head.prefixes[3] = node(3);
  EXPECT_NE(codec.head_fields(std::make_shared<const Head>(head)).policy, fields.policy);
  EXPECT_TRUE(codec.head_fields(codec.decode_full(codec.genesis())).policy.empty());
}

TEST(MergedFormatHeadTest, ReplicaMagicsAreAthsAndDistinct) {
  const auto magics = replica_magics();
  const std::vector<dagda::heads::Magic> all{magics.checkpoint, magics.journal, magics.history, magics.heads, magics.author, magics.set_aside};
  for (size_t i = 0; i < all.size(); ++i) {
    EXPECT_EQ(all[i][0], 'A');
    EXPECT_EQ(all[i][7], '1');
    for (size_t j = i + 1; j < all.size(); ++j) EXPECT_NE(all[i], all[j]);
  }
}

class MergedFormatDeltaTest : public MergedFormatTest {
 protected:
  MergedFormatDeltaTest() : codec(tree) {}
  const Codec codec;
};

TEST_F(MergedFormatDeltaTest, ADeltaGivesTheHeadItWasMadeFrom) {
  Head parent = sample_head();
  parent.root.reset();
  HeadDelta delta;
  delta.clock[node(1)] = 5;
  delta.clock[node(3)] = 1;
  delta.merge_parents = std::vector<dagda::heads::Hash256>{};
  const auto r = root();
  const auto f = file(make_ino(1, 11), "a", 10);
  delta.upsert[file_key(r.ino)] = r;
  delta.upsert[file_key(f.ino)] = f;
  delta.upsert[name_key(r.ino, f.name)] = NameLink{f.ino};
  delta.upsert[listing_key(r.ino, f.ino)] = Listed{};
  const auto bytes = encode_delta(delta);
  EXPECT_EQ(decode_delta(bytes), delta);
  codec.check_delta(bytes);

  const auto next = codec.apply_delta(std::make_shared<const Head>(parent), bytes, &store);
  const auto& head = Codec::head_of(next);
  EXPECT_EQ(head.clock.at(node(1)), 5u);
  EXPECT_EQ(head.clock.at(node(2)), 1u);
  EXPECT_EQ(head.clock.at(node(3)), 1u);
  EXPECT_TRUE(head.merge_parents.empty());
  EXPECT_EQ(head.prefixes, parent.prefixes);
  ASSERT_TRUE(head.root.has_value());
  // The tree holds every entry the delta carried.
  for (const auto& [key, item] : delta.upsert) EXPECT_EQ(tree.lookup(*head.root, key, store), std::optional<Item>(item)) << key;
  EXPECT_EQ(codec.encode_after_delta(bytes, next), encode_head(head));

  // An erase on the child removes the key.
  HeadDelta erase;
  erase.erase.push_back(listing_key(r.ino, f.ino));
  const auto after = codec.apply_delta(next, encode_delta(erase), &store);
  EXPECT_FALSE(tree.lookup(*Codec::head_of(after).root, listing_key(r.ino, f.ino), store).has_value());
}

TEST_F(MergedFormatDeltaTest, HeadDeltaSaysOnlyWhatADeltaCan) {
  const auto before = sample_head();
  auto after = before;
  after.clock[node(1)] = 9;
  after.application = Bytes{1};
  const auto delta = head_delta(before, after);
  ASSERT_TRUE(delta.has_value());
  EXPECT_EQ(delta->clock.size(), 1u);
  EXPECT_FALSE(delta->merge_parents.has_value());
  EXPECT_EQ(delta->application, Bytes{1});
  const auto applied = codec.apply_delta(std::make_shared<const Head>(before), encode_delta(*delta), &store);
  EXPECT_EQ(Codec::head_of(applied), after);
  const auto through = codec.encode_delta(std::make_shared<const Head>(before), std::make_shared<const Head>(after));
  ASSERT_TRUE(through.has_value());

  auto moved = before;
  moved.prefixes[9] = node(9);
  EXPECT_FALSE(head_delta(before, moved).has_value());
  moved = before;
  moved.floor = 4;
  EXPECT_FALSE(head_delta(before, moved).has_value());
  moved = before;
  moved.root = ObjectId{{1}};
  EXPECT_FALSE(head_delta(before, moved).has_value());
  moved = before;
  moved.clock[node(1)] = 3;
  EXPECT_FALSE(head_delta(before, moved).has_value());
  Head genesis;
  genesis.floor = 0;
  EXPECT_FALSE(head_delta(genesis, before).has_value());
}

TEST_F(MergedFormatDeltaTest, ADeltaThatCannotApplyIsRefused) {
  const auto parent = std::make_shared<const Head>(sample_head());
  HeadDelta back;
  back.clock[node(1)] = 3;
  EXPECT_THROW(codec.apply_delta(parent, encode_delta(back), &store), DecodeError);
  HeadDelta wide;
  wide.application = Bytes(application_max + 1);
  EXPECT_THROW(encode_delta(wide), std::invalid_argument);
  HeadDelta keys;
  keys.upsert[listing_key(1, 5)] = Listed{};
  EXPECT_THROW(codec.apply_delta(parent, encode_delta(keys), nullptr), DecodeError);
  EXPECT_THROW(codec.apply_delta(codec.decode_full(codec.genesis()), encode_delta(keys), &store), DecodeError);
}

TEST_F(MergedFormatDeltaTest, ForeignAndCutDeltasAreRefused) {
  HeadDelta delta;
  delta.clock[node(1)] = 5;
  delta.upsert[file_key(make_ino(1, 1))] = file(make_ino(1, 1), "a", 2);
  delta.erase.push_back(file_key(make_ino(1, 2)));
  const auto bytes = encode_delta(delta);
  for (size_t cut = 0; cut < bytes.size(); ++cut) {
    EXPECT_THROW(codec.check_delta(std::span<const uint8_t>(bytes).first(cut)), DecodeError) << cut;
  }
  auto longer = bytes;
  longer.push_back(0);
  EXPECT_THROW(codec.check_delta(longer), DecodeError);
  EXPECT_THROW(codec.encode_after_delta(encode_head(sample_head()), codec.decode_full(codec.genesis())), DecodeError);
  // An entry whose key and value disagree is never written.
  HeadDelta wrong;
  wrong.upsert[file_key(make_ino(1, 9))] = file(make_ino(1, 1), "a", 0);
  EXPECT_THROW(encode_delta(wrong), std::invalid_argument);
}

// ---- Extents as keys (decision 40) ---------------------------------------------

ExtentEntry entry(uint8_t tag, uint64_t length, uint64_t piece_offset = 0, uint64_t piece_size = 0) {
  return ExtentEntry{length, piece_offset, piece(tag, piece_size == 0 ? piece_offset + length : piece_size), stamp(11, 1, 2)};
}

ExtentEntry hole(uint64_t length) { return ExtentEntry{length, 0, std::nullopt, stamp(12, 2, 1)}; }

TEST(MergedFormatExtentTest, KeysOrderByEndWithinTheFile) {
  const Ino ino = make_ino(1, 7);
  const auto prefix = extent_prefix(ino);
  EXPECT_EQ(prefix.size(), 9u);
  uint64_t last = 0;
  std::string last_key;
  for (uint64_t end : {uint64_t{1}, uint64_t{255}, uint64_t{256}, uint64_t{1} << 40, data::max_file_size}) {
    const auto key = extent_key(ino, end);
    EXPECT_EQ(key.size(), 17u);
    EXPECT_EQ(key.compare(0, prefix.size(), prefix), 0);
    EXPECT_TRUE(valid_key(key)) << end;
    const auto back = extent_of_key(key);
    ASSERT_TRUE(back.has_value());
    EXPECT_EQ(back->first, ino);
    EXPECT_EQ(back->second, end);
    if (!last_key.empty()) {
      EXPECT_LT(last_key, key) << last << " then " << end;
    }
    last = end;
    last_key = key;
  }
  // The next file's extents sort after every extent of this one.
  EXPECT_LT(extent_key(ino, data::max_file_size), extent_prefix(ino + 1));
  // No extent ends at 0 or past the largest file.
  EXPECT_FALSE(valid_key(extent_key(ino, 0)));
  EXPECT_FALSE(valid_key(extent_key(ino, data::max_file_size + 1)));
  EXPECT_FALSE(valid_key(extent_key(0, 10)));
  EXPECT_FALSE(valid_key(prefix));
  EXPECT_FALSE(valid_key(extent_key(ino, 10) + "x"));
  EXPECT_FALSE(extent_of_key(file_key(ino)).has_value());
  EXPECT_FALSE(extent_of_key(prefix).has_value());
}

TEST(MergedFormatExtentTest, AnEntryMustFitItsPieceAndStartAtOrAfterZero) {
  const Ino ino = make_ino(1, 7);
  EXPECT_TRUE(valid_entry(extent_key(ino, 10), entry(1, 10)));
  EXPECT_TRUE(valid_entry(extent_key(ino, 104), entry(1, 4, 6, 10)));
  EXPECT_TRUE(valid_entry(extent_key(ino, data::max_file_size), entry(1, 10)));
  // The extent would start before the file.
  EXPECT_FALSE(valid_entry(extent_key(ino, 9), entry(1, 10)));
  EXPECT_FALSE(valid_entry(extent_key(ino, 10), entry(1, 0, 0, 10)));
  EXPECT_FALSE(valid_entry(extent_key(ino, 10), entry(1, 5, 6, 10)));
  EXPECT_FALSE(valid_entry(extent_key(ino, 10), entry(1, 10, std::numeric_limits<uint64_t>::max() - 4, 10)));
  auto bad = entry(1, 10);
  bad.piece->object = Bytes{1, 2};
  EXPECT_FALSE(valid_entry(extent_key(ino, 10), bad));
  bad = entry(1, 10);
  bad.piece->name.pop_back();
  EXPECT_FALSE(valid_entry(extent_key(ino, 10), bad));
  // A punched range is an entry too, with a length and nothing of a piece (decision 68).
  EXPECT_TRUE(valid_entry(extent_key(ino, 10), hole(10)));
  EXPECT_FALSE(valid_entry(extent_key(ino, 9), hole(10)));
  EXPECT_FALSE(valid_entry(extent_key(ino, 10), hole(0)));
  bad = hole(10);
  bad.piece_offset = 1;
  EXPECT_FALSE(valid_entry(extent_key(ino, 10), bad));
  // Each form holds only its own value.
  EXPECT_FALSE(valid_entry(extent_key(ino, 10), NameLink{ino}));
  EXPECT_FALSE(valid_entry(file_key(ino), entry(1, 10)));
}

TEST(MergedFormatExtentTest, AConflictsExtentsAreEntriesUnderItsKey) {
  // Decision 43: a keyed alternative's extents are 'y' entries, the 'e' form under the conflict's key.
  const Ino ino = make_ino(1, 7);
  Conflict content{Conflict::Kind::content, stamp(20, 2, 1), stamp(11, 1, 2), file(ino, "a", 0)};
  content.alternative.keyed = true;
  const std::string key = conflict_key(content);
  const std::string prefix = conflict_extent_prefix(key);
  EXPECT_EQ(prefix[0], 'y');
  EXPECT_EQ(prefix.substr(1), key.substr(1));
  // Every conflict of a file is under one prefix, after its 'e' entries' and apart from the next file's.
  EXPECT_EQ(prefix.rfind(conflict_extents_prefix(ino), 0), 0u);
  EXPECT_LT(conflict_extent_key(key, data::max_file_size), conflict_extents_prefix(ino + 1));
  std::string last_key;
  for (uint64_t end : {uint64_t{1}, uint64_t{256}, uint64_t{1} << 40, data::max_file_size}) {
    const auto entry_key = conflict_extent_key(key, end);
    EXPECT_EQ(entry_key.rfind(prefix, 0), 0u);
    EXPECT_TRUE(valid_key(entry_key)) << end;
    const auto back = conflict_extent_of_key(entry_key);
    ASSERT_TRUE(back.has_value());
    EXPECT_EQ(back->first, key);
    EXPECT_EQ(back->second, end);
    EXPECT_FALSE(extent_of_key(entry_key).has_value());
    if (!last_key.empty()) {
      EXPECT_LT(last_key, entry_key) << end;
    }
    last_key = entry_key;
  }
  EXPECT_TRUE(valid_entry(conflict_extent_key(key, 10), entry(1, 10)));
  EXPECT_FALSE(valid_entry(conflict_extent_key(key, 9), entry(1, 10)));
  EXPECT_FALSE(valid_entry(conflict_extent_key(key, 10), content));
  EXPECT_FALSE(valid_key(conflict_extent_key(key, 0)));
  EXPECT_FALSE(valid_key(conflict_extent_key(key, data::max_file_size + 1)));
  EXPECT_FALSE(valid_key(prefix));
  EXPECT_FALSE(valid_key(conflict_extent_key(key, 10) + "x"));
  // A kind no conflict has, and inode 0, are refused.
  std::string odd = conflict_extent_key(key, 10);
  odd[9] = 9;
  EXPECT_FALSE(valid_key(odd));
  EXPECT_FALSE(valid_key(conflict_extent_key(conflict_prefix(0) + key.substr(9), 10)));
  EXPECT_FALSE(conflict_extent_of_key(extent_key(ino, 10)).has_value());
  EXPECT_FALSE(conflict_extent_of_key(key).has_value());
}

TEST(MergedFormatExtentTest, AnAttributeIsAnEntryUnderItsFileAndName) {
  // M.27: 'a' ino name holds one attribute's value; 'b' the same under a conflict's key.
  const Ino ino = make_ino(1, 7);
  const auto key = xattr_key(ino, "user.k");
  EXPECT_EQ(key.rfind(xattr_prefix(ino), 0), 0u);
  EXPECT_TRUE(valid_key(key));
  EXPECT_TRUE(valid_entry(key, XattrEntry{Bytes{1, 2}}));
  EXPECT_TRUE(valid_entry(key, XattrEntry{}));
  const auto back = xattr_of_key(key);
  ASSERT_TRUE(back.has_value());
  EXPECT_EQ(back->first, ino);
  EXPECT_EQ(back->second, "user.k");
  // Each file's attributes lie apart from the next file's.
  EXPECT_LT(xattr_key(ino, std::string(meta::xattr_name_max, '\xff')), xattr_prefix(ino + 1));
  // The faults refused: no name, a name past its bound or holding a NUL, inode 0, another value.
  EXPECT_FALSE(valid_key(xattr_prefix(ino)));
  EXPECT_TRUE(valid_key(xattr_key(ino, std::string(meta::xattr_name_max, 'n'))));
  EXPECT_FALSE(valid_key(xattr_key(ino, std::string(meta::xattr_name_max + 1, 'n'))));
  EXPECT_FALSE(valid_key(xattr_key(ino, std::string("user.\0k", 7))));
  EXPECT_FALSE(valid_key(xattr_key(0, "user.k")));
  EXPECT_FALSE(valid_entry(key, entry(1, 10)));
  EXPECT_FALSE(valid_entry(extent_key(ino, 10), XattrEntry{Bytes{1}}));
  // Content entries: a file's extents and attributes, and the same under another number.
  EXPECT_EQ(content_of_key(key), std::optional<Ino>(ino));
  EXPECT_EQ(content_of_key(extent_key(ino, 10)), std::optional<Ino>(ino));
  EXPECT_FALSE(content_of_key(file_key(ino)).has_value());
  EXPECT_EQ(content_key_for(key, ino + 1), xattr_key(ino + 1, "user.k"));
  EXPECT_EQ(content_key_for(extent_key(ino, 10), ino + 1), extent_key(ino + 1, 10));
  const auto prefixes = content_prefixes(ino);
  EXPECT_EQ(prefixes[0], extent_prefix(ino));
  EXPECT_EQ(prefixes[1], xattr_prefix(ino));

  Conflict content{Conflict::Kind::content, stamp(20, 2, 1), stamp(11, 1, 2), file(ino, "a", 0)};
  const std::string ckey = conflict_key(content);
  const auto kept = conflict_content_key(ckey, key);
  EXPECT_EQ(kept, conflict_xattr_key(ckey, "user.k"));
  EXPECT_EQ(kept.rfind(conflict_xattr_prefix(ckey), 0), 0u);
  EXPECT_EQ(kept.rfind(conflict_contents_prefixes(ino)[1], 0), 0u);
  EXPECT_TRUE(valid_entry(kept, XattrEntry{Bytes{3}}));
  EXPECT_EQ(conflict_content_of_key(kept), std::optional<std::string>(ckey));
  EXPECT_EQ(conflict_content_key(ckey, extent_key(ino, 10)), conflict_extent_key(ckey, 10));
  EXPECT_EQ(conflict_content_of_key(conflict_extent_key(ckey, 10)), std::optional<std::string>(ckey));
  EXPECT_FALSE(conflict_content_of_key(key).has_value());
  EXPECT_FALSE(conflict_content_of_key(ckey).has_value());
  EXPECT_FALSE(valid_key(conflict_xattr_prefix(ckey)));
  std::string odd = kept;
  odd[9] = 9;
  EXPECT_FALSE(valid_key(odd));
  // Moved to another conflict's key, an entry keeps its kind and its tail.
  Conflict other = content;
  other.alternative.ino = ino + 1;
  const std::string okey = conflict_key(other);
  EXPECT_EQ(conflict_content_moved(kept, okey), conflict_xattr_key(okey, "user.k"));
  EXPECT_EQ(conflict_content_moved(conflict_extent_key(ckey, 10), okey), conflict_extent_key(okey, 10));
}

TEST_F(MergedFormatTest, AnAttributeEntryRoundTripsInEveryForm) {
  const XattrEntry value{Bytes{1, 2, 3}};
  EXPECT_EQ(round_trip(value), Item(value));
  EXPECT_EQ(round_trip(XattrEntry{}), Item(XattrEntry{}));
  const XattrEntry largest{Bytes(meta::xattr_value_max, 7)};
  EXPECT_EQ(round_trip(largest), Item(largest));
  HeadDelta delta;
  delta.upsert[xattr_key(make_ino(1, 1), "user.k")] = value;
  EXPECT_EQ(decode_delta(encode_delta(delta)).upsert, delta.upsert);
  // A value past the most a filesystem may set is never written.
  TreeChildWriter writer(store, form, values);
  Writer out;
  EXPECT_THROW(values.encode(out, XattrEntry{Bytes(meta::xattr_value_max + 1)}, writer), std::invalid_argument);
  EXPECT_TRUE(references(value).data.empty());
}

TEST(MergedFormatExtentTest, AKeyedRecordHoldsItsSizeAndBoundsAlone) {
  auto f = file(make_ino(1, 1), "k", 0);
  f.keyed = true;
  ASSERT_TRUE(f.extents.truncate(data::max_file_size, f.content_stamp));
  f.apart_size = data::max_file_size;
  f.stored = data::max_file_size;
  EXPECT_FALSE(record_fault(f).has_value());
  // Its extents lie below its size, so it stores no more than its size.
  f.extents = Ranges{};
  ASSERT_TRUE(f.extents.truncate(100, f.content_stamp));
  f.apart_size = 100;
  f.stored = 100;
  EXPECT_FALSE(record_fault(f).has_value());
  f.stored = 101;
  EXPECT_TRUE(record_fault(f).has_value());
  // Its size may pass the one its bounds set, where a merge kept data past it, and is never less.
  f.stored = 0;
  f.apart_size = 101;
  EXPECT_FALSE(record_fault(f).has_value());
  f.apart_size = 99;
  EXPECT_TRUE(record_fault(f).has_value());
  // A record holding its extents counts them itself.
  auto held = file(make_ino(1, 1), "h", 2);
  held.stored = 1;
  EXPECT_TRUE(record_fault(held).has_value());
  auto g = file(make_ino(1, 1), "k", 1);
  g.keyed = true;
  EXPECT_TRUE(record_fault(g).has_value());
  auto d = root();
  d.keyed = true;
  EXPECT_TRUE(record_fault(d).has_value());
}

TEST_F(MergedFormatTest, ExtentEntriesAndKeyedRecordsRoundTrip) {
  const auto e = entry(3, 1 << 20, 0, 1 << 20);
  EXPECT_EQ(round_trip(e), Item(e));
  EXPECT_EQ(round_trip(hole(1 << 20)), Item(hole(1 << 20)));
  auto f = file(make_ino(1, 1), "k", 0);
  f.keyed = true;
  ASSERT_TRUE(f.extents.truncate(uint64_t{1} << 50, f.content_stamp));
  f.apart_size = (uint64_t{1} << 50) + 1;
  f.stored = (uint64_t{1} << 40) + 3;
  EXPECT_EQ(round_trip(f), Item(f));
  // Read without children it is whole: it has none.
  EXPECT_EQ(round_trip(f, false), Item(f));
  // Nothing past the largest file is written.
  auto bad = entry(1, 0);
  TreeChildWriter writer(store, form, values);
  Writer out;
  EXPECT_THROW(values.encode(out, bad, writer), std::invalid_argument);
}

// M.7b: an append keeps its group in every form: an entry, a record's own ranges and a child sequence.
TEST_F(MergedFormatTest, AnAppendKeepsItsGroup) {
  auto e = entry(3, 10);
  e.group = stamp(10, 1, 1);
  EXPECT_EQ(round_trip(e), Item(e));
  for (const uint64_t count : {uint64_t{2}, uint64_t{40}}) {
    auto f = file(make_ino(1, 1), "a", 0);
    for (uint64_t i = 0; i < count; ++i) ASSERT_TRUE(f.extents.append(piece(3, 10), 0, 10, stamp(10, 1, 1), stamp(10, 1, 1 + i)));
    ASSERT_EQ(f.extents.count(), count);
    EXPECT_FALSE(record_fault(f).has_value());
    EXPECT_EQ(round_trip(f), Item(f));
  }
}

// Decision 88: an append fixed in place keeps the stamp it was laid under in every form.
TEST_F(MergedFormatTest, AFixedAppendKeepsTheStampItWasLaidUnder) {
  auto e = entry(3, 10);
  e.laid = stamp(10, 1, 1);
  EXPECT_EQ(round_trip(e), Item(e));
  for (const uint64_t count : {uint64_t{2}, uint64_t{40}}) {
    auto f = file(make_ino(1, 1), "a", 0);
    for (uint64_t i = 0; i < count; ++i) ASSERT_TRUE(f.extents.append(piece(3, 10), 0, 10, stamp(10, 1, 1), stamp(10, 1, 1 + i)));
    ASSERT_TRUE(f.extents.truncate(1000, stamp(12, 1, 100)));
    ASSERT_EQ(f.extents.count(), count);
    const auto ranges = f.extents.ranges();
    for (uint64_t i = 0; i < count; ++i) EXPECT_EQ(ranges[i].laid, stamp(10, 1, 1 + i));
    EXPECT_FALSE(record_fault(f).has_value());
    EXPECT_EQ(round_trip(f), Item(f));
  }
}

TEST_F(MergedFormatTest, AFixedAppendThatCannotStandIsNotWritten) {
  auto empty = hole(10);
  empty.laid = stamp(10, 1, 1);
  auto grouped = entry(3, 10);
  grouped.group = grouped.laid = stamp(10, 1, 1);
  for (const auto& bad : {empty, grouped}) {
    TreeChildWriter writer(store, form, values);
    Writer out;
    EXPECT_THROW(values.encode(out, bad, writer), std::invalid_argument);
  }
}

TEST_F(MergedFormatTest, AnAppendThatCannotStandIsNotWritten) {
  auto empty = hole(10);
  empty.group = stamp(10, 1, 1);
  TreeChildWriter writer(store, form, values);
  Writer out;
  EXPECT_THROW(values.encode(out, empty, writer), std::invalid_argument);
  // A record's appends start where its other ranges end.
  auto f = file(make_ino(1, 1), "a", 0);
  auto apart = Ranges::of(Bounds{}, {Range{5, 10, piece(3, 10), 0, stamp(11, 1, 2), stamp(11, 1, 2)}});
  ASSERT_TRUE(apart.has_value());
  f.extents = *apart;
  EXPECT_TRUE(record_fault(f).has_value());
}

TEST_F(MergedFormatTest, AnExtentEntryNamesItsPieceAndAKeyedRecordNone) {
  const auto e = entry(3, 10);
  const auto refs = references(e);
  ASSERT_EQ(refs.data.size(), 1u);
  EXPECT_TRUE(std::equal(e.piece->object.begin(), e.piece->object.end(), refs.data[0].bytes.begin()));
  EXPECT_EQ(refs.items, 0u);
  EXPECT_TRUE(references(hole(10)).data.empty());
  auto f = file(make_ino(1, 1), "k", 0);
  f.keyed = true;
  ASSERT_TRUE(f.extents.truncate(1000, f.content_stamp));
  f.apart_size = 1000;
  const auto keyed = references(f);
  EXPECT_TRUE(keyed.data.empty());
  EXPECT_EQ(keyed.items, 0u);
  // The leaf's own reading of the entry agrees.
  TreeChildWriter writer(store, form, values);
  Writer out;
  values.encode(out, e, writer);
  const Bytes bytes = out.take();
  Reader in(bytes);
  const auto shape = values.shape(in);
  in.finish();
  EXPECT_EQ(shape.data, refs.data);
  EXPECT_EQ(shape.items, 0u);
}

TEST(MergedFormatExtentTest, FlatItemsCarryEntriesAndKeyedRecords) {
  auto f = file(make_ino(1, 1), "k", 0);
  f.keyed = true;
  ASSERT_TRUE(f.extents.truncate(uint64_t{1} << 45, f.content_stamp));
  f.apart_size = uint64_t{1} << 45;
  f.stored = 12345;
  for (const Item& item : {Item(entry(2, 77, 3, 100)), Item(hole(77)), Item(f), Item(file(make_ino(1, 2), "i", 3))}) {
    Writer out;
    write_flat_item(out, item);
    const Bytes bytes = out.take();
    Reader in(bytes);
    EXPECT_EQ(read_flat_item(in), item);
    in.finish();
  }
}

// ---- Further names (M.14, decision 66) ------------------------------------------

LinkEntry further(Ino ino, Ino parent, const std::string& name) {
  LinkEntry out;
  out.ino = ino;
  out.file_born = stamp(9, 1, 1);
  out.parent = parent;
  out.name = name;
  out.name_stamp = stamp(20, 2, 4);
  out.born = stamp(19, 2, 3);
  return out;
}

TEST(MergedFormatLinkTest, AFurtherNameIsAnEntryUnderItsOwnNumber) {
  const Ino number = make_ino(1, 77);
  EXPECT_EQ(link_key(5), std::string("h\0\0\0\0\0\0\0\5", 9));
  EXPECT_EQ(link_of_key(link_key(number)), number);
  EXPECT_EQ(link_key(number).rfind(links_prefix(), 0), 0u);
  EXPECT_FALSE(link_of_key(file_key(number)).has_value());
  EXPECT_FALSE(valid_key(link_key(0)));
  EXPECT_FALSE(valid_key(links_prefix()));
  const auto link = further(make_ino(1, 5), meta::root_ino, "b");
  EXPECT_FALSE(link_fault(link).has_value());
  EXPECT_TRUE(valid_entry(link_key(number), link));
  // Its number is no file's, its own file's least of all; it holds only its own value.
  EXPECT_FALSE(valid_entry(link_key(link.ino), link));
  EXPECT_FALSE(valid_entry(link_key(number), file(make_ino(1, 5), "b", 0)));
  EXPECT_FALSE(valid_entry(file_key(number), link));
  auto bad = link;
  bad.ino = 0;
  EXPECT_TRUE(link_fault(bad).has_value());
  bad = link;
  bad.parent = 0;
  EXPECT_TRUE(link_fault(bad).has_value());
  bad = link;
  bad.parent = bad.ino;
  EXPECT_TRUE(link_fault(bad).has_value());
  for (const std::string& name :
       {std::string(), std::string("."), std::string(".."), std::string("a/b"), std::string(1, '\0'), std::string(meta::name_max + 1, 'n')}) {
    bad = link;
    bad.name = name;
    EXPECT_TRUE(link_fault(bad).has_value()) << name.size();
    EXPECT_FALSE(valid_entry(link_key(number), bad));
  }
  // A name entry names the file and, for a further name, the name's number.
  EXPECT_TRUE(valid_entry(name_key(1, "b"), NameLink{link.ino, number}));
  EXPECT_FALSE(valid_entry(name_key(1, "b"), NameLink{link.ino, link.ino}));
  // Listed under the name's number, as a file is under its own.
  EXPECT_TRUE(valid_entry(listing_key(1, number), Listed{}));
}

TEST(MergedFormatLinkTest, AFileIsUnnamedOnlyWhileFurtherNamesStand) {
  auto f = file(make_ino(1, 1), "a", 0);
  f.links = 2;
  EXPECT_FALSE(record_fault(f).has_value());
  f.parent = 0;
  f.name.clear();
  EXPECT_FALSE(record_fault(f).has_value());
  f.links = 0;
  EXPECT_TRUE(record_fault(f).has_value());
  f.links = 1;
  f.name = "a";
  EXPECT_TRUE(record_fault(f).has_value());
  // A directory has one name.
  auto d = file(make_ino(1, 2), "d", 0);
  d.type = meta::Type::directory;
  EXPECT_FALSE(record_fault(d).has_value());
  d.links = 1;
  EXPECT_TRUE(record_fault(d).has_value());
}

TEST_F(MergedFormatTest, AFurtherNameRoundTripsInEveryForm) {
  const auto link = further(make_ino(1, 5), make_ino(1, 9), "b");
  const NameLink named{make_ino(1, 5), make_ino(1, 77)};
  auto unnamed = file(make_ino(1, 5), "a", 2);
  unnamed.parent = 0;
  unnamed.name.clear();
  unnamed.links = 0xffffffff;
  for (const Item& item : {Item(link), Item(named), Item(NameLink{make_ino(1, 5)}), Item(unnamed)}) {
    EXPECT_EQ(round_trip(item), item);
    Writer out;
    write_flat_item(out, item);
    const Bytes bytes = out.take();
    Reader in(bytes);
    EXPECT_EQ(read_flat_item(in), item);
    in.finish();
  }
  HeadDelta delta;
  delta.upsert[link_key(make_ino(1, 77))] = link;
  delta.upsert[name_key(make_ino(1, 9), "b")] = named;
  EXPECT_EQ(decode_delta(encode_delta(delta)).upsert, delta.upsert);
  EXPECT_TRUE(references(link).data.empty());
  // Nothing a reader would refuse is written.
  TreeChildWriter writer(store, form, values);
  Writer refused;
  auto bad = link;
  bad.parent = 0;
  EXPECT_THROW(values.encode(refused, bad, writer), std::invalid_argument);
  EXPECT_THROW(values.encode(refused, NameLink{5, 5}, writer), std::invalid_argument);
  // Every cut of the entry is refused, by the reader and the shape alike.
  Writer out;
  values.encode(out, link, writer);
  const Bytes good = out.take();
  const TreeChildReader children(store, form);
  for (size_t cut = 0; cut < good.size(); ++cut) {
    Reader in(std::span<const uint8_t>(good).first(cut));
    EXPECT_THROW((void)values.decode(in, children, true), DecodeError) << cut;
    Reader shaped(std::span<const uint8_t>(good).first(cut));
    EXPECT_THROW((void)values.shape(shaped), DecodeError) << cut;
  }
  // A further name of inode 0, read: the file's number follows the tag.
  Bytes zero = good;
  for (size_t i = 1; i < 9; ++i) zero[i] = 0;
  Reader zero_in(zero);
  EXPECT_THROW((void)values.decode(zero_in, children, true), DecodeError);
}

// ---- The volume's record (decision 45) ------------------------------------------

TEST(MergedFormatVolumeTest, TheRecordIsOneKeyHoldingABoundedSize) {
  EXPECT_EQ(volume_key(), "v");
  EXPECT_TRUE(valid_key(volume_key()));
  EXPECT_FALSE(valid_key("vv"));
  for (uint64_t size : {volume_extent_min, uint64_t{1} << 20, uint64_t{16} << 20, volume_extent_max}) {
    EXPECT_FALSE(volume_fault(Volume{size}).has_value()) << size;
    EXPECT_TRUE(valid_entry(volume_key(), Volume{size})) << size;
  }
  for (uint64_t size : {uint64_t{0}, volume_extent_min / 2, volume_extent_max * 2, (uint64_t{1} << 20) + 4096, ~uint64_t{0}}) {
    EXPECT_TRUE(volume_fault(Volume{size}).has_value()) << size;
    EXPECT_FALSE(valid_entry(volume_key(), Volume{size})) << size;
  }
  // M.26: the limits a filesystem may set, and no others.
  EXPECT_FALSE(volume_fault(Volume{1 << 20, meta::Limits{14, 255, 1, 8}}).has_value());
  EXPECT_FALSE(volume_fault(Volume{1 << 20, meta::Limits{255, 4095, 65536, 0xffffffff}}).has_value());
  EXPECT_TRUE(volume_fault(Volume{1 << 20, meta::Limits{256, 4095, 65536, 65000}}).has_value());
  EXPECT_TRUE(volume_fault(Volume{1 << 20, meta::Limits{255, 4095, 65536, 7}}).has_value());
  EXPECT_FALSE(valid_entry(volume_key(), Volume{1 << 20, meta::Limits{13, 4095, 65536, 65000}}));
  // Each form holds only its own value.
  EXPECT_FALSE(valid_entry(volume_key(), root()));
  EXPECT_FALSE(valid_entry(file_key(meta::root_ino), Volume{1 << 20}));
}

TEST_F(MergedFormatTest, TheRecordRoundTripsAndNamesNoPiece) {
  const Volume volume{1 << 20};
  EXPECT_EQ(round_trip(volume), Item(volume));
  EXPECT_EQ(round_trip(volume, false), Item(volume));
  const auto refs = references(volume);
  EXPECT_TRUE(refs.data.empty());
  EXPECT_EQ(refs.items, 0u);
  Writer flat;
  write_flat_item(flat, volume);
  const Bytes bytes = flat.take();
  Reader in(bytes);
  EXPECT_EQ(read_flat_item(in), Item(volume));
  in.finish();
  // Every limit it sets comes back as it went.
  const Volume set{64 << 10, meta::Limits{100, 1024, 4096, 0xffffffff}};
  EXPECT_EQ(round_trip(set), Item(set));
  EXPECT_EQ(round_trip(set, false), Item(set));
  // Nothing out of its bounds is written.
  TreeChildWriter writer(store, form, values);
  Writer out;
  EXPECT_THROW(values.encode(out, Volume{3}, writer), std::invalid_argument);
  EXPECT_THROW(values.encode(out, Volume{1 << 20, meta::Limits{255, 4095, 65536, 0}}, writer), std::invalid_argument);
}

TEST_F(MergedFormatTest, TheRecordsReaderRefusesWhatItDoesNotKnow) {
  TreeChildWriter writer(store, form, values);
  const TreeChildReader children(store, form);
  Writer out;
  values.encode(out, Volume{1 << 20}, writer);
  const Bytes good = out.take();
  // The item's tag, the record's own version, the extent size, then the four limits.
  ASSERT_EQ(good.size(), 1u + 1u + 8u + 4u * 4u);
  Bytes later = good;
  later[1] = 2;
  Reader later_in(later);
  EXPECT_THROW((void)values.decode(later_in, children, true), DecodeError);
  // A size not a power of two.
  Bytes odd = good;
  odd[1 + 1 + 7] = 1;
  Reader odd_in(odd);
  EXPECT_THROW((void)values.decode(odd_in, children, true), DecodeError);
  Reader shape_in(odd);
  EXPECT_THROW((void)values.shape(shape_in), DecodeError);
  // A limit out of its bounds: the name limit read as 256.
  Bytes long_names = good;
  long_names[1 + 1 + 8 + 2] = 1;
  long_names[1 + 1 + 8 + 3] = 0;
  Reader long_in(long_names);
  EXPECT_THROW((void)values.decode(long_in, children, true), DecodeError);
  // Cut short, within the extent size and within the limits.
  Reader short_in(std::span<const uint8_t>(good).first(5));
  EXPECT_THROW((void)values.decode(short_in, children, true), DecodeError);
  Reader short_limits_in(std::span<const uint8_t>(good).first(good.size() - 1));
  EXPECT_THROW((void)values.decode(short_limits_in, children, true), DecodeError);
}

// ---- The volume's placement (decision 82) ---------------------------------------

// Whether the reason names the state it refuses.
bool names(const std::optional<std::string>& fault, const std::string& state) { return fault && fault->find(state) != std::string::npos; }

TEST(MergedFormatPlacementTest, OnlyWholeIsTakenAndTheOthersAreRefusedByName) {
  EXPECT_EQ(placement_key(), "p");
  EXPECT_TRUE(valid_key(placement_key()));
  EXPECT_FALSE(valid_key("pp"));
  EXPECT_FALSE(placement_fault(Placement{}).has_value());
  EXPECT_TRUE(valid_entry(placement_key(), Placement{}));
  EXPECT_FALSE(placement_fault(Placement{Placement::State::whole, 1, {stamp(1, 1, 1), stamp(2, 1, 1)}}).has_value());

  EXPECT_TRUE(names(placement_fault(Placement{Placement::State::filling, 3, {}}), "filling"));
  EXPECT_TRUE(names(placement_fault(Placement{Placement::State::spread, 3, {}}), "spread"));
  EXPECT_FALSE(valid_entry(placement_key(), Placement{Placement::State::spread, 3, {}}));
  EXPECT_TRUE(placement_fault(Placement{static_cast<Placement::State>(0), 3, {}}).has_value());
  EXPECT_TRUE(placement_fault(Placement{static_cast<Placement::State>(4), 3, {}}).has_value());
  // No copies; its changes out of order, or one twice.
  EXPECT_TRUE(placement_fault(Placement{Placement::State::whole, 0, {}}).has_value());
  EXPECT_TRUE(placement_fault(Placement{Placement::State::whole, 3, {stamp(2, 1, 1), stamp(1, 1, 1)}}).has_value());
  EXPECT_TRUE(placement_fault(Placement{Placement::State::whole, 3, {stamp(1, 1, 1), stamp(1, 1, 1)}}).has_value());
  // Each form holds only its own value.
  EXPECT_FALSE(valid_entry(placement_key(), Volume{1 << 20}));
  EXPECT_FALSE(valid_entry(volume_key(), Placement{}));
}

TEST_F(MergedFormatTest, ThePlacementRoundTripsAndNamesNoPiece) {
  for (const Placement& placement : {Placement{}, Placement{Placement::State::whole, 5, {stamp(1, 1, 7), stamp(2, 3, 4)}}}) {
    EXPECT_EQ(round_trip(placement), Item(placement));
    EXPECT_EQ(round_trip(placement, false), Item(placement));
    EXPECT_TRUE(references(placement).data.empty());
    Writer flat;
    write_flat_item(flat, placement);
    const Bytes bytes = flat.take();
    Reader in(bytes);
    EXPECT_EQ(read_flat_item(in), Item(placement));
    in.finish();
    HeadDelta delta;
    delta.upsert[placement_key()] = placement;
    EXPECT_EQ(decode_delta(encode_delta(delta)).upsert, delta.upsert);
  }
  // Nothing a reader would refuse is written.
  TreeChildWriter writer(store, form, values);
  Writer out;
  EXPECT_THROW(values.encode(out, Placement{Placement::State::spread, 3, {}}, writer), std::invalid_argument);
}

TEST_F(MergedFormatTest, ThePlacementsReaderRefusesWhatItDoesNotKnow) {
  TreeChildWriter writer(store, form, values);
  const TreeChildReader children(store, form);
  Writer out;
  values.encode(out, Placement{Placement::State::whole, 3, {stamp(1, 1, 7)}}, writer);
  const Bytes good = out.take();
  // The item's tag, the entry's own version, the state, the copies, then the count of its changes.
  ASSERT_EQ(good.size(), 1u + 1u + 1u + 4u + 4u + 48u);
  const auto refused = [&](const Bytes& bytes) {
    std::string why;
    Reader in(bytes);
    try {
      (void)values.decode(in, children, true);
    } catch (const DecodeError& error) {
      why = error.what();
    }
    Reader shaped(bytes);
    EXPECT_THROW((void)values.shape(shaped), DecodeError);
    return why;
  };
  Bytes later = good;
  later[1] = 2;
  EXPECT_NE(refused(later), "");
  Bytes filling = good;
  filling[2] = 2;
  EXPECT_NE(refused(filling).find("filling"), std::string::npos);
  Bytes spread = good;
  spread[2] = 3;
  EXPECT_NE(refused(spread).find("spread"), std::string::npos);
  Bytes unknown = good;
  unknown[2] = 4;
  EXPECT_NE(refused(unknown), "");
  // Every cut, a count past the bytes there are among them.
  for (size_t cut = 0; cut < good.size(); ++cut) EXPECT_NE(refused(Bytes(good.begin(), good.begin() + static_cast<std::ptrdiff_t>(cut))), "") << cut;
}

// ---- A client's capability (design 4.3) -----------------------------------------

CapabilityEntry capability() {
  CapabilityEntry entry;
  entry.certificate.fill(7);
  entry.root = meta::InodeRef(make_ino(1, 5), 9);
  entry.uids = std::set<uint32_t>{1000, 1001};
  entry.gids = std::set<uint32_t>{100};
  entry.expires_ms = 5000;
  entry.quota = {1 << 30, 1000};
  entry.proof.fill(8);
  entry.issued = stamp(1, 1, 7);
  return entry;
}

// `count` ids, from 0.
std::set<uint32_t> ids(size_t count) {
  std::set<uint32_t> out;
  for (uint32_t id = 0; id < count; ++id) out.insert(out.end(), id);
  return out;
}

TEST(MergedFormatCapabilityTest, ItsKeyNamesItAndHoldsNothingElse) {
  CapabilityKey id{};
  id.fill(3);
  const std::string key = capability_key(id);
  EXPECT_EQ(key, "c" + std::string(16, '\3'));
  EXPECT_EQ(capability_of_key(key), id);
  EXPECT_TRUE(valid_key(key));
  for (const std::string& other : {std::string("c"), key + "x", key.substr(0, 16), placement_key(), file_key(meta::root_ino)}) {
    EXPECT_FALSE(capability_of_key(other).has_value()) << other.size();
  }
  EXPECT_FALSE(valid_key("c"));
  EXPECT_FALSE(valid_key(key + "x"));
  EXPECT_FALSE(valid_key(key.substr(0, 16)));

  EXPECT_TRUE(valid_entry(key, capability()));
  EXPECT_FALSE(valid_entry(key, Placement{}));
  EXPECT_FALSE(valid_entry(placement_key(), capability()));
}

TEST(MergedFormatCapabilityTest, OneThatNamesNoRootNoEndOrNobodyIsRefused) {
  EXPECT_FALSE(capability_fault(capability()).has_value());
  const auto refused = [](const std::function<void(CapabilityEntry&)>& change) {
    auto entry = capability();
    change(entry);
    return capability_fault(entry).has_value() && !valid_entry(capability_key(CapabilityKey{}), entry);
  };
  EXPECT_TRUE(refused([](CapabilityEntry& e) { e.root.ino = 0; }));
  // A number alone would name whatever file has it.
  EXPECT_TRUE(refused([](CapabilityEntry& e) { e.root.generation = 0; }));
  EXPECT_TRUE(refused([](CapabilityEntry& e) { e.expires_ms = 0; }));
  EXPECT_TRUE(refused([](CapabilityEntry& e) { e.uids->clear(); }));
  EXPECT_TRUE(refused([](CapabilityEntry& e) { e.gids->clear(); }));
  EXPECT_TRUE(refused([](CapabilityEntry& e) { e.uids = ids(capability_ids_max + 1); }));
  EXPECT_TRUE(refused([](CapabilityEntry& e) { e.gids = ids(capability_ids_max + 1); }));
  // Any user is none named, which is not nobody; and the most there may be is taken.
  EXPECT_FALSE(refused([](CapabilityEntry& e) { e.uids.reset(); }));
  EXPECT_FALSE(refused([](CapabilityEntry& e) { e.uids = ids(capability_ids_max); }));
}

TEST_F(MergedFormatTest, ACapabilityRoundTripsAndNamesNoPiece) {
  auto anyone = capability();
  anyone.uids.reset();
  anyone.gids.reset();
  anyone.read_only = true;
  auto revoked = capability();
  revoked.revoked = true;
  auto any_group = capability();
  any_group.gids.reset();
  auto most = capability();
  most.uids = most.gids = ids(capability_ids_max);
  auto unbounded = capability();
  unbounded.quota = {};
  auto files_only = capability();
  files_only.quota = {0, UINT64_MAX};
  for (const CapabilityEntry& entry : {capability(), anyone, revoked, any_group, most, unbounded, files_only}) {
    EXPECT_EQ(round_trip(entry), Item(entry));
    EXPECT_EQ(round_trip(entry, false), Item(entry));
    EXPECT_TRUE(references(entry).data.empty());
    Writer flat;
    write_flat_item(flat, entry);
    const Bytes bytes = flat.take();
    Reader in(bytes);
    EXPECT_EQ(read_flat_item(in), Item(entry));
    in.finish();
    HeadDelta delta;
    delta.upsert[capability_key(CapabilityKey{})] = entry;
    EXPECT_EQ(decode_delta(encode_delta(delta)).upsert, delta.upsert);
  }
  // Nothing a reader would refuse is written.
  TreeChildWriter writer(store, form, values);
  Writer out;
  auto endless = capability();
  endless.expires_ms = 0;
  EXPECT_THROW(values.encode(out, endless, writer), std::invalid_argument);
}

TEST_F(MergedFormatTest, ACapabilitysReaderRefusesWhatItDoesNotKnow) {
  TreeChildWriter writer(store, form, values);
  const TreeChildReader children(store, form);
  Writer out;
  values.encode(out, capability(), writer);
  const Bytes good = out.take();
  // The item's tag, the entry's own version, its flags, the certificate, the root and its generation,
  // the end, the quota's bytes and files, two users and one group each after its count, the proof, then
  // the stamp.
  constexpr size_t users_at = 1 + 1 + 1 + 32 + 8 + 8 + 8 + 8 + 8;
  constexpr size_t groups_at = users_at + 4 + 2 * 4;
  ASSERT_EQ(good.size(), groups_at + 4 + 4 + 48 + 48);
  const auto refused = [&](const Bytes& bytes) {
    Reader shaped(bytes);
    EXPECT_THROW((void)values.shape(shaped), DecodeError);
    Reader in(bytes);
    EXPECT_THROW((void)values.decode(in, children, true), DecodeError);
  };
  const auto with = [&](size_t at, uint8_t value) {
    Bytes bytes = good;
    bytes.at(at) = value;
    return bytes;
  };
  refused(with(1, 2));
  // A flag not known; and any user, beside a list of them.
  refused(with(2, 0x10));
  refused(with(2, 0x02));
  // One user twice, and two out of order: one capability has one form.
  Bytes twice = good, swapped = good, past = good, nobody;
  for (size_t i = 0; i < 4; ++i) {
    twice.at(users_at + 8 + i) = good.at(users_at + 4 + i);
    swapped.at(users_at + 4 + i) = good.at(users_at + 8 + i);
    swapped.at(users_at + 8 + i) = good.at(users_at + 4 + i);
    past.at(users_at + i) = 0xff;
  }
  refused(twice);
  refused(swapped);
  // A count past the most there may be, and nobody.
  refused(past);
  for (size_t i = 0; i < good.size(); ++i) {
    if (i < groups_at || i >= groups_at + 8) nobody.push_back(good[i]);
    if (i >= groups_at && i < groups_at + 4) nobody.push_back(0);
  }
  refused(nobody);
  for (size_t cut = 0; cut < good.size(); ++cut) refused(Bytes(good.begin(), good.begin() + static_cast<std::ptrdiff_t>(cut)));
}

}  // namespace
}  // namespace ath::merged
