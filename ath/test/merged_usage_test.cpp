//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// What lies under a directory (ath/merged/usage.h), against decision 100:
// - the directory itself and every file with a name below it, each once however many names it has
//   there, with its stored bytes and its attributes' names and values; a punched range is nothing;
// - of the volume's root it is what statfs gives, and the attributes;
// - brought to a later tree by the difference it is what a walk of that tree gives, for every kind of
//   change: a make, a write, a punch, an unlink, attributes, further names in and out, the first name
//   gone while others stand, a directory moved in, out and within, and many of these at once; and
//   between two trees neither of which came from the other, as a merge's are;
// - a directory that is gone, or is of another generation, holds nothing;
// - a difference that cannot be read is a walk, and says so; a tree that cannot be, or a stop, leaves
//   the count.

#include <gtest/gtest.h>

#include <cstdint>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "ath/merged/edit.h"
#include "ath/merged/usage.h"
#include "ath/test/fakes/merged_fakes.h"
#include "dannan/net/codec.h"

namespace ath::merged {
namespace {

using dagda::heads::MemoryTreeNodeStore;
using dagda::heads::TreeNodeStore;
using meta::Caller;
using meta::NewNode;
using meta::RenameFlag;
using meta::root_ino;
using meta::Type;
using Took = SubtreeUsage::Took;

const Caller superuser{0, 0, {}};

class Lines : public dannan::status::LogSink {
 public:
  bool enabled(dannan::status::LogLevel) const noexcept override { return true; }
  void write(dannan::status::LogLevel, std::string_view, std::string_view message) override { said.emplace_back(message); }
  std::vector<std::string> said;
};

// A store some of whose nodes have gone.
class Lossy final : public TreeNodeStore {
 public:
  explicit Lossy(MemoryTreeNodeStore& under) : _under(under) {}
  ObjectId put(std::span<const uint8_t> node) override { return _under.put(node); }
  std::optional<Bytes> get(const ObjectId& id) const override { return lost.contains(id) ? std::nullopt : _under.get(id); }
  std::set<ObjectId> lost;

 private:
  MemoryTreeNodeStore& _under;
};

// A volume with two directories, one of them counted.
class SubtreeUsageTest : public ::testing::Test {
 protected:
  SubtreeUsageTest() {
    change([](Edit& e) { return e.found(Edit::Root{0, 0, 0777}); });
    counted = directory(root_ino, "counted");
    aside = directory(root_ino, "aside");
    usage.emplace(usage_of(counted));
  }

  template <class Operation>
  void change(Operation operation) {
    Stamp stamp;
    stamp.time = 1000 + static_cast<int64_t>(++_sequence);
    stamp.node.bytes.fill(1);
    stamp.dot.author.bytes.fill(101);
    stamp.dot.sequence = _sequence;
    Edit edit(tree, root, store, stamp, 1, [this] { return ++_drawn; });
    const auto reply = operation(edit);
    ASSERT_TRUE(reply.ok()) << meta::error_name(reply.error);
    root = tree.update(root ? *root : tree.build({}, store), store, edit.changes());
  }

  Ino make(Ino parent, const std::string& name, Type type) {
    Ino made = 0;
    change([&](Edit& e) {
      auto reply = e.make(parent, name, NewNode{type, 0755, 0, {}}, superuser);
      made = reply.value.ino;
      return reply;
    });
    return made;
  }
  Ino directory(Ino parent, const std::string& name) { return make(parent, name, Type::directory); }
  void write(Ino ino, uint64_t offset, uint64_t length) {
    data::PieceRef piece;
    ++_piece;
    piece.name = Bytes(data::piece_name_size, _piece);
    piece.object = Bytes(object_id_size, _piece);
    piece.size = length;
    change([&](Edit& e) { return e.write(ino, offset, piece, 0, length, superuser); });
  }
  // A regular file of `length` bytes.
  Ino file(Ino parent, const std::string& name, uint64_t length) {
    const Ino made = make(parent, name, Type::regular);
    if (length > 0) write(made, 0, length);
    return made;
  }
  void punch(Ino ino, uint64_t offset, uint64_t length) {
    change([&](Edit& e) { return e.punch(ino, offset, length, superuser); });
  }
  void truncate(Ino ino, uint64_t size) {
    meta::SetAttr set;
    set.size = size;
    change([&](Edit& e) { return e.setattr(ino, set, superuser); });
  }
  void link(Ino ino, Ino parent, const std::string& name) {
    change([&](Edit& e) { return e.link(ino, parent, name, superuser); });
  }
  void unlink(Ino parent, const std::string& name) {
    change([&](Edit& e) { return e.unlink(parent, name, superuser); });
  }
  void rmdir(Ino parent, const std::string& name) {
    change([&](Edit& e) { return e.rmdir(parent, name, superuser); });
  }
  void rename(Ino from, const std::string& name, Ino to, const std::string& new_name, RenameFlag flag = RenameFlag::none) {
    change([&](Edit& e) { return e.rename(from, name, to, new_name, flag, superuser); });
  }
  void set_attribute(Ino ino, const std::string& name, size_t size) {
    change([&](Edit& e) { return e.setxattr(ino, name, Bytes(size, 1), meta::XattrFlag::either, superuser); });
  }
  void remove_attribute(Ino ino, const std::string& name) {
    change([&](Edit& e) { return e.removexattr(ino, name, superuser); });
  }

  SubtreeUsage usage_of(meta::InodeRef dir) { return SubtreeUsage(tree, dir, dannan::status::ScopedLogger(lines, "usage")); }
  Used walked(meta::InodeRef dir) {
    auto fresh = usage_of(dir);
    EXPECT_EQ(fresh.bring_to(*root, store), Took::walk);
    return fresh.used();
  }

  // Brings the standing count to the tree as it is, which a walk of that tree agrees with.
  void expect(uint64_t bytes, uint64_t inodes, Took took = Took::difference) {
    EXPECT_EQ(usage->bring_to(*root, store), took);
    EXPECT_EQ(usage->used().bytes, bytes) << "brought";
    EXPECT_EQ(usage->used().inodes, inodes) << "brought";
    EXPECT_EQ(usage->at(), root);
    const Used whole = walked(counted);
    EXPECT_EQ(whole.bytes, bytes) << "walked";
    EXPECT_EQ(whole.inodes, inodes) << "walked";
    EXPECT_EQ(lines->said, std::vector<std::string>{});
  }

  const Values values;
  const Tree tree{values, tree_form()};
  MemoryTreeNodeStore store;
  std::optional<ObjectId> root;
  std::shared_ptr<Lines> lines = std::make_shared<Lines>();
  Ino counted = 0;
  Ino aside = 0;
  std::optional<SubtreeUsage> usage;

 private:
  uint64_t _sequence = 0;
  uint64_t _drawn = 0;
  uint8_t _piece = 0;
};

TEST_F(SubtreeUsageTest, ADirectoryWithNothingInItIsOneFile) {
  expect(0, 1, Took::walk);
  EXPECT_EQ(usage->bring_to(*root, store), Took::nothing);
}

TEST_F(SubtreeUsageTest, FilesAreCountedAsTheyAreMadeWrittenAndRemoved) {
  file(counted, "before", 50);
  expect(50, 2, Took::walk);
  const Ino made = file(counted, "file", 100);
  expect(150, 3);
  write(made, 200, 100);
  expect(250, 3);
  write(made, 50, 100);
  expect(300, 3);
  punch(made, 0, 60);
  expect(240, 3);
  truncate(made, 200);
  expect(140, 3);
  truncate(made, 5000);
  expect(140, 3);
  const Ino below = directory(counted, "below");
  file(below, "deep", 7);
  expect(147, 5);
  unlink(below, "deep");
  rmdir(counted, "below");
  expect(140, 3);
  unlink(counted, "file");
  expect(50, 2);
}

TEST_F(SubtreeUsageTest, WhatIsBesideTheDirectoryIsNotCounted) {
  expect(0, 1, Took::walk);
  const Ino made = file(aside, "file", 100);
  set_attribute(made, "user.a", 10);
  set_attribute(root_ino, "user.a", 10);
  file(root_ino, "above", 100);
  expect(0, 1);
}

TEST_F(SubtreeUsageTest, AFileWithItsExtentsInEntriesOfTheirOwnIsCountedWhole) {
  const Ino made = file(counted, "file", 0);
  expect(0, 2, Took::walk);
  for (uint64_t at = 0; at <= held_extents_max; ++at) write(made, at * 100, 10);
  expect(10 * (held_extents_max + 1), 2);
  punch(made, 0, 100);
  expect(10 * held_extents_max, 2);
  rename(counted, "file", aside, "file");
  expect(0, 1);
}

TEST_F(SubtreeUsageTest, AttributesAreCountedByTheirNamesAndValues) {
  const Ino made = file(counted, "file", 100);
  set_attribute(made, "user.a", 10);
  expect(116, 2, Took::walk);
  set_attribute(made, "user.bb", 20);
  expect(143, 2);
  set_attribute(made, "user.a", 3);
  expect(136, 2);
  remove_attribute(made, "user.bb");
  expect(109, 2);
  // The directory's own too, or they would be free.
  set_attribute(counted, "user.a", 1);
  expect(116, 2);
  unlink(counted, "file");
  expect(7, 1);
}

TEST_F(SubtreeUsageTest, AFileIsCountedOnceForAllItsNamesBelow) {
  const Ino made = file(counted, "first", 100);
  expect(100, 2, Took::walk);
  link(made, counted, "second");
  expect(100, 2);
  link(made, aside, "third");
  expect(100, 2);
  // The first name goes while others stand.
  unlink(counted, "first");
  expect(100, 2);
  write(made, 100, 50);
  expect(150, 2);
  unlink(counted, "second");
  expect(0, 1);
  link(made, counted, "fourth");
  expect(150, 2);
  unlink(aside, "third");
  expect(150, 2);
  unlink(counted, "fourth");
  expect(0, 1);
}

TEST_F(SubtreeUsageTest, AFileWithNamesOnBothSidesIsCountedFromAWalkAsFromTheStart) {
  const Ino made = file(aside, "first", 100);
  set_attribute(made, "user.a", 4);
  link(made, counted, "second");
  link(made, counted, "third");
  expect(110, 2, Took::walk);
  rename(counted, "second", aside, "second");
  expect(110, 2);
  rename(counted, "third", aside, "third");
  expect(0, 1);
  rename(aside, "first", counted, "first");
  expect(110, 2);
}

TEST_F(SubtreeUsageTest, ADirectoryMovedTakesAllBelowItAlong) {
  const Ino top = directory(aside, "top");
  const Ino middle = directory(top, "middle");
  const Ino low = file(middle, "low", 100);
  set_attribute(low, "user.a", 4);
  file(top, "high", 30);
  expect(0, 1, Took::walk);
  rename(aside, "top", counted, "top");
  expect(140, 5);
  rename(top, "middle", counted, "middle");
  expect(140, 5);
  rename(counted, "top", aside, "top");
  expect(110, 3);
  rename(counted, "middle", aside, "top", RenameFlag::exchange);
  expect(30, 3);
}

TEST_F(SubtreeUsageTest, ADirectoryMovedTakesTheNamesInItAlone) {
  const Ino top = directory(counted, "top");
  const Ino both = file(top, "both", 100);
  link(both, counted, "stays");
  const Ino out = file(aside, "out", 10);
  link(out, top, "in");
  expect(110, 4, Took::walk);
  rename(counted, "top", aside, "top");
  expect(100, 2);
  rename(aside, "top", counted, "top");
  expect(110, 4);
}

TEST_F(SubtreeUsageTest, ManyChangesAreOneDifference) {
  const Ino top = directory(counted, "top");
  const Ino middle = directory(top, "middle");
  const Ino low = file(middle, "low", 100);
  const Ino gone = file(top, "gone", 1000);
  const Ino further = file(top, "further", 10);
  expect(1110, 6, Took::walk);
  // The middle stays inside by another way, while the top goes with a name of a file that stays.
  rename(top, "middle", counted, "middle");
  link(further, middle, "again");
  rename(counted, "top", aside, "top");
  write(low, 100, 100);
  write(further, 10, 5);
  write(gone, 1000, 1);
  file(top, "new", 1);
  const Ino fresh = directory(counted, "fresh");
  rename(middle, "low", fresh, "low");
  set_attribute(low, "user.a", 4);
  // counted, middle, further, fresh, low.
  expect(225, 5);
}

TEST_F(SubtreeUsageTest, ItFollowsBetweenTreesNeitherOfWhichCameFromTheOther) {
  const Ino top = directory(counted, "top");
  const Ino made = file(top, "file", 100);
  const Ino other = directory(aside, "other");
  file(other, "file", 10);
  expect(100, 3, Took::walk);
  const auto parted = root;
  rename(counted, "top", aside, "top");
  link(made, counted, "kept");
  expect(100, 2);
  const auto one = root;
  root = parted;
  rename(aside, "other", counted, "other");
  write(made, 100, 100);
  const auto two = root;
  expect(210, 5);
  root = one;
  expect(100, 2);
  root = two;
  expect(210, 5);
}

TEST_F(SubtreeUsageTest, ADirectoryThatIsMovedItselfHoldsWhatItHeld) {
  file(counted, "file", 100);
  expect(100, 2, Took::walk);
  rename(root_ino, "counted", aside, "moved");
  expect(100, 2);
  rename(root_ino, "aside", root_ino, "elsewhere");
  expect(100, 2);
}

TEST_F(SubtreeUsageTest, ADirectoryThatIsGoneHoldsNothing) {
  file(counted, "file", 100);
  set_attribute(counted, "user.a", 4);
  expect(110, 2, Took::walk);
  unlink(counted, "file");
  rmdir(root_ino, "counted");
  expect(0, 0);
}

TEST_F(SubtreeUsageTest, ADirectoryOfAnotherGenerationHoldsNothing) {
  file(counted, "file", 100);
  const auto record = tree.lookup(*root, file_key(counted), store);
  ASSERT_TRUE(record);
  const auto generation = generation_of(std::get<FileRecord>(*record).born);
  EXPECT_EQ(walked({counted, generation}), (Used{100, 2}));
  EXPECT_EQ(walked({counted, generation + 1}), (Used{0, 0}));
}

TEST_F(SubtreeUsageTest, TheVolumesRootHoldsWhatStatfsGives) {
  const Ino made = file(counted, "file", 100);
  link(made, aside, "again");
  file(aside, "other", 20);
  const Edit edit(tree, root, store, Stamp{}, 0, {});
  const auto whole = edit.statfs();
  EXPECT_EQ(walked(root_ino), (Used{120, 5}));
  EXPECT_EQ(walked(root_ino).inodes, whole.inodes);
  EXPECT_EQ(walked(root_ino).bytes, whole.bytes);
}

TEST_F(SubtreeUsageTest, ADifferenceThatCannotBeReadIsAWalkAndSaysSo) {
  file(counted, "file", 100);
  expect(100, 2, Took::walk);
  Lossy lossy(store);
  lossy.lost.insert(*root);
  file(counted, "more", 10);
  EXPECT_EQ(usage->bring_to(*root, lossy), Took::walk);
  EXPECT_EQ(usage->used(), (Used{110, 3}));
  EXPECT_EQ(lines->said.size(), 1U);
}

TEST_F(SubtreeUsageTest, ATreeThatCannotBeReadLeavesTheCount) {
  file(counted, "file", 100);
  expect(100, 2, Took::walk);
  const auto before = root;
  file(counted, "more", 10);
  Lossy lossy(store);
  lossy.lost.insert(*root);
  EXPECT_THROW(usage->bring_to(*root, lossy), dannan::net::DecodeError);
  EXPECT_EQ(usage->at(), before);
  EXPECT_EQ(usage->used(), (Used{100, 2}));
  lines->said.clear();
  expect(110, 3);
}

TEST_F(SubtreeUsageTest, AStopLeavesTheCountHoweverLateItComes) {
  const Ino made = file(counted, "file", 100);
  link(made, aside, "again");
  expect(100, 2, Took::walk);
  const auto before = root;
  link(made, counted, "third");
  file(counted, "more", 10);

  size_t pauses = 0;
  auto other = *usage;
  EXPECT_EQ(other.bring_to(*root, store, [&] { ++pauses; }), Took::difference);
  ASSERT_GT(pauses, 0U);
  size_t left = pauses;
  const auto stop = [&] {
    if (--left == 0) throw std::runtime_error("stopping");
  };
  EXPECT_THROW(usage->bring_to(*root, store, stop), std::runtime_error);
  EXPECT_EQ(usage->at(), before);
  EXPECT_EQ(usage->used(), (Used{100, 2}));
  EXPECT_EQ(lines->said, std::vector<std::string>{});
  expect(110, 3);
}

}  // namespace
}  // namespace ath::merged
