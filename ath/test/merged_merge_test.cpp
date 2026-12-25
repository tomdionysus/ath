//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// The merged engine's merge (ath/merged/merge.h), against docs/operations.md Part 3 and decision 21:
// - changes neither side saw of the other both stand, and the directories they touch are recounted;
// - M.8: a removal stands when the remover saw everything done to the file; a change it did not see
//   brings the file back;
// - M.7: two content changes that did not see each other: the later stands, the other is a content
//   conflict; a keyed loser's extents go with it, under the conflict's key (decision 43), as do a
//   keyed name-clash loser's, and a conflict resolved takes them with it;
// - M.9: a file renamed on one side and changed on the other ends under its new name, changed;
// - M.10: a directory removed while a file was made in it comes back;
// - M.11a: two moves forming a cycle: the later stands, the earlier is undone and kept;
// - M.11, M.11b: two files for one name: a directory holding entries keeps it; else the later; a
//   file that gives way is a name conflict, a directory holding entries is renamed beside it;
//   a file that gives way again with a change the conflict had not seen replaces it, and a name
//   conflict stands against a head that has not seen its file's every change (M.12);
// - a head behind the other changes nothing of the other's;
// - the heads' order changes nothing but the merge parent;
// - the delta, applied to the primary, gives the merged head; the claims name the pieces brought;
// - two nodes for one prefix refuse the merge;
// - a node restored from a backup that commits before it has its peers' heads loses no
//   acknowledged file, neither to a reused dot nor to a reused inode number (design 4.8);
// - decision 51: two files born under one number both stand; the later born moves to a number
//   derived from its number and birth, the same whichever head is primary and in a later merge,
//   with its children, its extents and its conflicts;
// - decision 45: heads of one volume merge, their one record left alone; heads holding two volume
//   records are of two volumes, and refuse the merge;
// - decision 82 (M.28): a volume's placement is the side's whose clock covers the other's changes,
//   whatever their times; where neither has seen the other, or both, what holds more, on the changes
//   of both; the same whichever head is primary.

#include "ath/merged/merge.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdio>
#include <initializer_list>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "ath/merged/edit.h"
#include "ath/test/fakes/merged_fakes.h"

namespace ath::merged {
namespace {

using dagda::heads::MemoryTreeNodeStore;
using meta::Attr;
using meta::Caller;
using meta::NewNode;
using meta::RenameFlag;
using meta::root_ino;
using meta::Type;

NodeId node(uint8_t tag) {
  NodeId out;
  out.bytes.fill(tag);
  return out;
}

data::PieceRef piece(uint8_t tag, uint64_t size) {
  data::PieceRef out;
  out.name = Bytes(data::piece_name_size, tag);
  out.object = Bytes(object_id_size, tag);
  out.size = size;
  return out;
}

meta::SetAttr set_mode(uint32_t mode) {
  meta::SetAttr out;
  out.mode = mode;
  return out;
}

NewNode regular(uint32_t mode = 0644) { return NewNode{Type::regular, mode, 0, {}}; }
NewNode directory(uint32_t mode = 0755) { return NewNode{Type::directory, mode, 0, {}}; }

const Caller owner{501, 20, {}};

// One line of history: a tree and the clock of what it has seen.
struct Branch {
  std::optional<ObjectId> root;
  HeadClock clock;
};

class MergedMergeTest : public ::testing::Test {
 protected:
  // The common base: the root, founded by node 1.
  MergedMergeTest() {
    on(base, 1, [](Edit& e) { return e.found(Edit::Root{0, 0, 0777}).error; });
  }

  // A change on `branch` by node `author`, under its own prefix, later than every change before.
  template <class Operation>
  void on(Branch& branch, uint8_t author, Operation operation) {
    const uint16_t prefix = author;
    const uint64_t sequence = ++_sequences[author];
    Stamp stamp{++_time, node(author), Dot{node(dot_author(author)), sequence}};
    Edit change(tree, branch.root, store, stamp, prefix, draws.draw());
    ASSERT_EQ(operation(change), meta::Error::none);
    if (!change.changes().empty()) branch.root = tree.update(branch.root ? *branch.root : tree.build({}, store), store, change.changes());
    branch.clock[stamp.dot.author] = sequence;
  }

  // The dot author node `author` commits under: a new one after each restore.
  uint8_t dot_author(uint8_t author) { return static_cast<uint8_t>(author + 100 + 20 * _restores[author]); }

  Attr make(Branch& branch, uint8_t author, Ino parent, const std::string& name, const NewNode& made) {
    Attr out;
    on(branch, author, [&](Edit& e) {
      const auto reply = e.make(parent, name, made, owner);
      out = reply.value;
      return reply.error;
    });
    return out;
  }

  dagda::heads::State state(const Branch& branch) const {
    Head head;
    head.clock = branch.clock;
    head.root = branch.root;
    for (uint8_t n = 1; n <= 3; ++n) head.prefixes[n] = node(n);
    return std::make_shared<const Head>(head);
  }

  // The merge of `primary` and `secondary`, as Dagda asks for it.
  Merge::Result merge(const Branch& primary, const Branch& secondary) { return merge_states(state(primary), state(secondary)); }

  Merge::Result merge_states(const dagda::heads::State& p, const dagda::heads::State& s) {
    dagda::heads::Record first;
    first.generation = 2;
    first.hash.bytes.fill(1);
    dagda::heads::Record second;
    second.generation = 2;
    second.hash.bytes.fill(2);
    const dagda::heads::TreePause pause;
    const dagda::heads::MergeHeads heads{first, second, p, s, store, store, pause};
    return merger.merge(std::nullopt, heads);
  }

  // The merged head, which must be there.
  Branch merged(const Merge::Result& result) {
    EXPECT_TRUE(result.why.empty()) << result.why;
    Branch out;
    if (!result.state) return out;
    const Head& head = Codec::head_of(result.state);
    out.root = head.root;
    out.clock = head.clock;
    return out;
  }

  Edit reader(const Branch& branch) { return Edit(tree, branch.root, store, Stamp{}, 0, nullptr); }

  std::optional<Attr> find(const Branch& branch, Ino parent, const std::string& name) {
    const auto reply = reader(branch).lookup(parent, name);
    if (!reply.ok()) return std::nullopt;
    return reply.value;
  }

  Attr attr(const Branch& branch, Ino ino) {
    const auto reply = reader(branch).getattr(ino);
    EXPECT_TRUE(reply.ok()) << meta::error_name(reply.error);
    return reply.value;
  }

  std::vector<std::string> names(const Branch& branch, Ino dir) {
    std::vector<std::string> out;
    const auto page = reader(branch).readdir(dir, 0, meta::readdir_page_max);
    EXPECT_TRUE(page.ok());
    for (const auto& entry : page.value.entries) {
      if (entry.name != "." && entry.name != "..") out.push_back(entry.name);
    }
    std::sort(out.begin(), out.end());
    return out;
  }

  FileRecord record(const Branch& branch, Ino ino) {
    const auto found = tree.lookup(*branch.root, file_key(ino), store);
    EXPECT_TRUE(found.has_value());
    return found ? std::get<FileRecord>(*found) : FileRecord{};
  }

  std::map<std::string, Item> everything(const Branch& branch) {
    std::map<std::string, Item> out;
    tree.for_each_with_prefix(*branch.root, store, "", [&](const std::string& key, const Item& item) { out.emplace(key, item); });
    return out;
  }

  std::vector<Conflict> conflicts(const Branch& branch) {
    std::vector<Conflict> out;
    for (const auto& [key, item] : everything(branch)) {
      if (key[0] == 'x') out.push_back(std::get<Conflict>(item));
    }
    return out;
  }

  // Every directory's counts agree with its listing.
  void counts_agree(const Branch& branch) {
    for (const auto& [key, item] : everything(branch)) {
      if (key[0] != 'f') continue;
      const auto& file = std::get<FileRecord>(item);
      if (file.type != Type::directory) continue;
      uint64_t entries = 0;
      uint32_t subdirs = 0;
      for (const auto& name : names(branch, file.ino)) {
        ++entries;
        if (find(branch, file.ino, name)->type == Type::directory) ++subdirs;
      }
      EXPECT_EQ(file.entries, entries) << "directory " << file.ino;
      EXPECT_EQ(file.subdirs, subdirs) << "directory " << file.ino;
    }
  }

  // Node `author` restored from a backup, as Dagda 0.8.6's guard does it: it commits under a new
  // dot author from its first change on, so it reuses no dot; its prefix, and so its numbers, stay.
  void restore(uint8_t author) {
    ++_restores[author];
    _sequences[author] = 0;
  }

  const Values values;
  const Tree tree{values, tree_form()};
  const Codec codec{tree};
  const Merge merger{tree};
  MemoryTreeNodeStore store;
  test::DrawFake draws{3};
  Branch base;

 private:
  int64_t _time = 1000;
  std::map<uint8_t, uint64_t> _sequences;
  std::map<uint8_t, unsigned> _restores;
};

TEST_F(MergedMergeTest, ChangesNeitherSawBothStand) {
  const Attr d = make(base, 1, root_ino, "d", directory());
  Branch a = base, b = base;
  make(a, 2, root_ino, "a", regular());
  make(b, 3, d.ino, "b", regular());
  const Branch m = merged(merge(a, b));
  EXPECT_EQ(names(m, root_ino), (std::vector<std::string>{"a", "d"}));
  EXPECT_EQ(names(m, d.ino), (std::vector<std::string>{"b"}));
  EXPECT_EQ(record(m, root_ino).entries, 2u);
  EXPECT_EQ(record(m, root_ino).subdirs, 1u);
  EXPECT_EQ(record(m, d.ino).entries, 1u);
  EXPECT_TRUE(conflicts(m).empty());
  counts_agree(m);
}

TEST_F(MergedMergeTest, ARemovalStandsOnlyWhenTheRemoverSawEverything) {
  make(base, 1, root_ino, "f", regular());
  const Attr g = make(base, 1, root_ino, "g", regular());
  Branch a = base, b = base;
  on(a, 2, [](Edit& e) { return e.unlink(root_ino, "f", owner).error; });
  on(a, 2, [](Edit& e) { return e.unlink(root_ino, "g", owner).error; });
  on(b, 3, [&](Edit& e) { return e.setattr(g.ino, set_mode(0600), owner).error; });
  const Branch m = merged(merge(a, b));
  EXPECT_FALSE(find(m, root_ino, "f").has_value());
  const auto kept = find(m, root_ino, "g");
  ASSERT_TRUE(kept.has_value());
  EXPECT_EQ(kept->mode & 07777, 0600u);
  counts_agree(m);
}

// Design 4.8: node 2 is restored from a backup taken before it made "f", and makes "g" before it
// has its peers' heads. It commits under a new dot author (Dagda 0.8.6's guard), so "g" is not
// taken as seen; it draws the number "f" was given, which its backup does not hold. Both files were
// acknowledged, and both must stand, each under its own inode.
TEST_F(MergedMergeTest, ANodeRestoredFromABackupLosesNoAcknowledgedFile) {
  make(base, 1, root_ino, "d", directory());
  Branch backup = base;
  draws.line_up({77});
  const Attr f = make(base, 2, root_ino, "f", regular());
  const Branch peers = base;
  restore(2);
  draws.line_up({77});
  const Attr g = make(backup, 2, root_ino, "g", regular());
  ASSERT_EQ(f.ino, g.ino);
  const Branch m = merged(merge(peers, backup));
  const auto kept_f = find(m, root_ino, "f");
  const auto kept_g = find(m, root_ino, "g");
  ASSERT_TRUE(kept_f.has_value()) << "the file made before the restore was lost";
  ASSERT_TRUE(kept_g.has_value()) << "the file made after the restore was lost";
  EXPECT_NE(kept_f->ino, kept_g->ino) << "two files share inode " << f.ino << " (g was given " << g.ino << ")";
  counts_agree(m);
}

TEST_F(MergedMergeTest, TwoFilesBornUnderOneNumberBothStandWhicheverHeadIsPrimary) {
  Branch a = base, b = base;
  draws.line_up({500});
  const Attr f = make(a, 2, root_ino, "f", regular());
  restore(2);
  draws.line_up({500});
  const Attr g = make(b, 2, root_ino, "g", directory());
  ASSERT_EQ(f.ino, g.ino);
  const auto one = merge(a, b);
  const auto two = merge(b, a);
  const Branch m = merged(one);
  EXPECT_EQ(everything(m), everything(merged(two)));
  const auto kept_f = find(m, root_ino, "f");
  const auto kept_g = find(m, root_ino, "g");
  ASSERT_TRUE(kept_f && kept_g);
  // The earlier born keeps its number; the later moves, under the same prefix.
  EXPECT_EQ(kept_f->ino, f.ino);
  EXPECT_NE(kept_g->ino, g.ino);
  EXPECT_EQ(ino_prefix(kept_g->ino), ino_prefix(g.ino));
  EXPECT_EQ(kept_g->type, Type::directory);
  EXPECT_EQ(record(m, kept_g->ino).born, record(b, g.ino).born);
  EXPECT_EQ(record(m, kept_f->ino).born, record(a, f.ino).born);
  EXPECT_EQ(record(m, root_ino).entries, 2u);
  counts_agree(m);
  // Nothing is left under the number for the file that moved: no second name, listing or record.
  size_t listed = 0;
  for (const auto& [key, item] : everything(m)) {
    if (key[0] == 'l') ++listed;
  }
  EXPECT_EQ(listed, 2u);
}

TEST_F(MergedMergeTest, AMovedDirectoryTakesItsChildrenAndALaterMergeAgrees) {
  Branch a = base, b = base;
  draws.line_up({600});
  const Attr f = make(a, 2, root_ino, "f", regular());
  restore(2);
  draws.line_up({600});
  const Attr g = make(b, 2, root_ino, "g", directory());
  ASSERT_EQ(f.ino, g.ino);
  const Attr h = make(b, 2, g.ino, "h", regular());
  for (const bool b_primary : {false, true}) {
    const auto result = b_primary ? merge(b, a) : merge(a, b);
    const Branch m = merged(result);
    const auto moved = find(m, root_ino, "g");
    ASSERT_TRUE(moved.has_value()) << b_primary;
    EXPECT_EQ(names(m, moved->ino), (std::vector<std::string>{"h"})) << b_primary;
    EXPECT_EQ(record(m, h.ino).parent, moved->ino) << b_primary;
    EXPECT_EQ(attr(m, f.ino).type, Type::regular) << b_primary;
    counts_agree(m);
    const auto pa = b_primary ? state(b) : state(a);
    EXPECT_EQ(Codec::head_of(codec.apply_delta(pa, result.delta, &store)), Codec::head_of(result.state)) << b_primary;
  }
  // A head that has merged meets b again, which still holds "g" under the number it left: the
  // file is found where it moved to, and changes made to it there and on b both stand.
  Branch m = merged(merge(a, b));
  const Ino moved = find(m, root_ino, "g")->ino;
  on(m, 1, [&](Edit& e) { return e.setattr(moved, set_mode(0700), owner).error; });
  make(b, 2, g.ino, "i", regular());
  for (const bool b_primary : {false, true}) {
    const Branch again = merged(b_primary ? merge(b, m) : merge(m, b));
    const auto kept = find(again, root_ino, "g");
    ASSERT_TRUE(kept.has_value()) << b_primary;
    EXPECT_EQ(kept->ino, moved) << b_primary;
    EXPECT_EQ(kept->mode & 07777, 0700u) << b_primary;
    EXPECT_EQ(names(again, moved), (std::vector<std::string>{"h", "i"})) << b_primary;
    EXPECT_EQ(names(again, root_ino), (std::vector<std::string>{"f", "g"})) << b_primary;
    EXPECT_EQ(attr(again, f.ino).type, Type::regular) << b_primary;
    counts_agree(again);
  }
}

TEST_F(MergedMergeTest, AMovedFileTakesItsConflicts) {
  Branch a = base, b = base;
  draws.line_up({700});
  const Attr f = make(a, 2, root_ino, "f", regular());
  restore(2);
  draws.line_up({700});
  const Attr g = make(b, 2, root_ino, "g", regular());
  ASSERT_EQ(f.ino, g.ino);
  Branch b1 = b, b2 = b;
  on(b1, 3, [&](Edit& e) { return e.setattr(g.ino, set_mode(0600), owner).error; });
  on(b2, 2, [&](Edit& e) { return e.setattr(g.ino, set_mode(0640), owner).error; });
  b = merged(merge(b1, b2));
  ASSERT_EQ(conflicts(b).size(), 1u);
  for (const bool b_primary : {false, true}) {
    const Branch m = merged(b_primary ? merge(b, a) : merge(a, b));
    const auto moved = find(m, root_ino, "g");
    ASSERT_TRUE(moved.has_value()) << b_primary;
    const auto found = conflicts(m);
    ASSERT_EQ(found.size(), 1u) << b_primary;
    EXPECT_EQ(found[0].alternative.ino, moved->ino) << b_primary;
    EXPECT_EQ(found[0].alternative.mode & 07777, conflicts(b)[0].alternative.mode & 07777) << b_primary;
  }
}

TEST_F(MergedMergeTest, ConcurrentContentChangesKeepTheEarlierAsAConflict) {
  const Attr f = make(base, 1, root_ino, "f", regular());
  Branch a = base, b = base;
  on(a, 2, [&](Edit& e) { return e.setattr(f.ino, set_mode(0600), owner).error; });
  on(b, 3, [&](Edit& e) { return e.setattr(f.ino, set_mode(0640), owner).error; });
  const auto result = merge(a, b);
  const Branch m = merged(result);
  EXPECT_EQ(attr(m, f.ino).mode & 07777, 0640u);
  const auto found = conflicts(m);
  ASSERT_EQ(found.size(), 1u);
  EXPECT_EQ(found[0].kind, Conflict::Kind::content);
  EXPECT_EQ(found[0].alternative.ino, f.ino);
  EXPECT_EQ(found[0].alternative.mode & 07777, 0600u);
  EXPECT_EQ(found[0].installed, record(m, f.ino).changed());
  EXPECT_EQ(found[0].yielded, record(a, f.ino).attr_stamp);
  EXPECT_EQ(result.conflicts_created, 1u);

  // A head that has seen both changes and the conflict carries no second one.
  Branch c = m;
  on(c, 2, [&](Edit& e) { return e.setattr(f.ino, set_mode(0644), owner).error; });
  const Branch again = merged(merge(c, m));
  EXPECT_EQ(attr(again, f.ino).mode & 07777, 0644u);
  EXPECT_EQ(conflicts(again).size(), 1u);
}

// M.24, M.27: attributes are the file's entries. Of two unseen attribute changes the later side's
// entries stand under the file, and the earlier side's, every one of them, are kept under the
// conflict; whichever head is the primary.
TEST_F(MergedMergeTest, AContentConflictKeepsTheEarlierSidesAttributes) {
  const Attr f = make(base, 1, root_ino, "f", regular());
  on(base, 1, [&](Edit& e) { return e.setxattr(f.ino, "user.a", Bytes{1}, meta::XattrFlag::either, owner).error; });
  on(base, 1, [&](Edit& e) { return e.setxattr(f.ino, "user.kept", Bytes{9}, meta::XattrFlag::either, owner).error; });
  Branch a = base, b = base;
  on(a, 2, [&](Edit& e) { return e.setxattr(f.ino, "user.a", Bytes{2}, meta::XattrFlag::either, owner).error; });
  on(a, 2, [&](Edit& e) { return e.removexattr(f.ino, "user.kept", owner).error; });
  on(b, 3, [&](Edit& e) { return e.setxattr(f.ino, "user.a", Bytes{3}, meta::XattrFlag::either, owner).error; });
  on(b, 3, [&](Edit& e) { return e.setxattr(f.ino, "user.b", Bytes{4}, meta::XattrFlag::either, owner).error; });
  for (const bool b_primary : {false, true}) {
    const auto pa = b_primary ? state(b) : state(a);
    const auto result = merge_states(pa, b_primary ? state(a) : state(b));
    const Branch m = merged(result);
    std::map<std::string, Item> standing, kept;
    for (const auto& [key, item] : everything(m)) {
      if (key.starts_with(xattr_prefix(f.ino))) standing.emplace(key, item);
    }
    EXPECT_EQ(standing, (std::map<std::string, Item>{{xattr_key(f.ino, "user.a"), XattrEntry{Bytes{3}}},
                                                     {xattr_key(f.ino, "user.b"), XattrEntry{Bytes{4}}},
                                                     {xattr_key(f.ino, "user.kept"), XattrEntry{Bytes{9}}}}))
        << b_primary;
    const auto found = conflicts(m);
    ASSERT_EQ(found.size(), 1u) << b_primary;
    EXPECT_EQ(found[0].kind, Conflict::Kind::content) << b_primary;
    const std::string ckey = conflict_key(found[0]);
    for (const auto& [key, item] : everything(m)) {
      if (key.starts_with(conflict_xattr_prefix(ckey))) kept.emplace(key, item);
    }
    EXPECT_EQ(kept, (std::map<std::string, Item>{{conflict_xattr_key(ckey, "user.a"), XattrEntry{Bytes{2}}}})) << b_primary;
    EXPECT_EQ(Codec::head_of(codec.apply_delta(pa, result.delta, &store)), Codec::head_of(result.state)) << b_primary;
  }
}

TEST_F(MergedMergeTest, ASeenChangeYieldsWithoutAConflict) {
  const Attr f = make(base, 1, root_ino, "f", regular());
  Branch a = base;
  on(a, 2, [&](Edit& e) { return e.setattr(f.ino, set_mode(0600), owner).error; });
  Branch b = a;
  on(b, 3, [&](Edit& e) { return e.setattr(f.ino, set_mode(0640), owner).error; });
  // a is behind b: b's change stands, whichever head is the primary.
  for (const auto& m : {merged(merge(a, b)), merged(merge(b, a))}) {
    EXPECT_EQ(attr(m, f.ino).mode & 07777, 0640u);
    EXPECT_TRUE(conflicts(m).empty());
    EXPECT_EQ(everything(m), everything(b));
  }
}

// The range merge (M.7a, decision 68). A page is 4096 bytes; each change lays a piece of its own.
class MergedMergeRangeTest : public MergedMergeTest {
 protected:
  static constexpr uint64_t page = 4096;

  MergedMergeRangeTest() { f = make(base, 1, root_ino, "f", regular()).ino; }

  void write(Branch& branch, uint8_t author, uint8_t tag, uint64_t first, uint64_t pages) {
    on(branch, author, [&](Edit& e) { return e.write(f, first * page, piece(tag, pages * page), 0, pages * page, owner).error; });
  }
  void punch(Branch& branch, uint8_t author, uint64_t first, uint64_t pages) {
    on(branch, author, [&](Edit& e) { return e.punch(f, first * page, pages * page, owner).error; });
  }
  void resize(Branch& branch, uint8_t author, uint64_t pages) {
    meta::SetAttr set;
    set.size = pages * page;
    on(branch, author, [&](Edit& e) { return e.setattr(f, set, owner).error; });
  }

  // One flush's append of a page for each tag, a commit each, in the group of the first.
  void append(Branch& branch, uint8_t author, const std::vector<uint8_t>& tags) {
    Stamp group;
    for (const uint8_t tag : tags) {
      on(branch, author, [&](Edit& e) {
        const auto laid = e.append(f, group, piece(tag, page), 0, page, owner);
        group = laid.value.group;
        return laid.error;
      });
    }
  }

  // The file page by page, up to its size: the tag of the piece each page is from, 0 for a hole.
  std::vector<int> pages(const Branch& branch) {
    const auto range = reader(branch).extents(f, 0, meta::extents_range_max);
    EXPECT_TRUE(range.ok()) << meta::error_name(range.error);
    std::vector<int> out;
    for (uint64_t at = 0; at < range.value.size; at += page) {
      const auto runs = range.value.read(at, page);
      EXPECT_EQ(runs.size(), 1u);
      out.push_back(runs.empty() || runs[0].hole() ? 0 : runs[0].piece->name[0]);
    }
    return out;
  }

  Ino f = 0;
};

TEST_F(MergedMergeRangeTest, WritesToDifferentRangesBothStand) {
  write(base, 1, 1, 0, 4);
  Branch a = base, b = base;
  write(a, 2, 2, 0, 1);
  write(b, 3, 3, 2, 1);
  for (const auto& m : {merged(merge(a, b)), merged(merge(b, a))}) {
    EXPECT_EQ(pages(m), (std::vector<int>{2, 1, 3, 1}));
    EXPECT_TRUE(conflicts(m).empty());
  }
}

TEST_F(MergedMergeRangeTest, OnlyTheOverlapGoesToTheLaterAndTheOtherFileIsKeptWhole) {
  Branch a = base, b = base;
  write(a, 2, 2, 0, 2);
  write(b, 3, 3, 1, 2);
  for (const auto& m : {merged(merge(a, b)), merged(merge(b, a))}) {
    EXPECT_EQ(pages(m), (std::vector<int>{2, 3, 3}));
    const auto found = conflicts(m);
    ASSERT_EQ(found.size(), 1u);
    const auto kept = found[0].alternative.extents.ranges();
    ASSERT_EQ(kept.size(), 1u);
    EXPECT_EQ(kept[0].piece, piece(2, 2 * page));
    EXPECT_EQ(kept[0].length, 2 * page);
  }
}

// M.7b: both nodes' appends stand, one flush's kept together, and nothing is a conflict.
TEST_F(MergedMergeRangeTest, AppendsOnBothSidesBothStand) {
  write(base, 1, 1, 0, 1);
  Branch a = base, b = base;
  append(a, 2, {2, 3});
  append(b, 3, {4});
  append(a, 2, {5});
  for (const auto& m : {merged(merge(a, b)), merged(merge(b, a))}) {
    EXPECT_EQ(pages(m), (std::vector<int>{1, 2, 3, 4, 5}));
    EXPECT_TRUE(conflicts(m).empty());
  }
}

// M.3: three nodes' appends give one file in whatever order their heads merge.
TEST_F(MergedMergeRangeTest, ThreeNodesAppendsConvergeInAnyOrder) {
  Branch a = base, b = base, c = base;
  append(a, 2, {2});
  append(b, 3, {3});
  append(c, 4, {4});
  const std::vector<int> all{2, 3, 4};
  EXPECT_EQ(pages(merged(merge(merged(merge(a, b)), c))), all);
  EXPECT_EQ(pages(merged(merge(a, merged(merge(c, b))))), all);
  EXPECT_EQ(pages(merged(merge(b, merged(merge(c, a))))), all);
}

// A hole punched is a change, though it leaves nothing to compare but its stamp.
TEST_F(MergedMergeRangeTest, APunchStandsBesideAWriteElsewhere) {
  write(base, 1, 1, 0, 4);
  Branch a = base, b = base;
  punch(a, 2, 0, 1);
  write(b, 3, 3, 2, 1);
  for (const auto& m : {merged(merge(a, b)), merged(merge(b, a))}) {
    EXPECT_EQ(pages(m), (std::vector<int>{0, 1, 3, 1}));
    EXPECT_TRUE(conflicts(m).empty());
  }
}

TEST_F(MergedMergeRangeTest, AShrinkStandsBesideAWriteBeforeIt) {
  write(base, 1, 1, 0, 4);
  Branch a = base, b = base;
  resize(a, 2, 2);
  write(b, 3, 3, 0, 1);
  for (const auto& m : {merged(merge(a, b)), merged(merge(b, a))}) {
    EXPECT_EQ(pages(m), (std::vector<int>{3, 1}));
    EXPECT_TRUE(conflicts(m).empty());
  }
}

// Two rewrites from empty overlap everywhere: the later's bytes and its size, nothing of the other's.
TEST_F(MergedMergeRangeTest, TwoRewritesAreNeverMixed) {
  write(base, 1, 1, 0, 4);
  Branch a = base, b = base;
  resize(a, 2, 0);
  write(a, 2, 2, 0, 3);
  resize(b, 3, 0);
  write(b, 3, 3, 0, 1);
  for (const auto& m : {merged(merge(a, b)), merged(merge(b, a))}) {
    EXPECT_EQ(pages(m), (std::vector<int>{3}));
    EXPECT_EQ(conflicts(m).size(), 1u);
  }
}

// M.24: attributes merge beside the data.
TEST_F(MergedMergeRangeTest, AnAttributeChangeStandsBesideAWrite) {
  Branch a = base, b = base;
  write(a, 2, 2, 0, 1);
  on(b, 3, [&](Edit& e) { return e.setattr(f, set_mode(0600), owner).error; });
  for (const auto& m : {merged(merge(a, b)), merged(merge(b, a))}) {
    EXPECT_EQ(pages(m), (std::vector<int>{2}));
    EXPECT_EQ(attr(m, f).mode & 07777, 0600u);
    EXPECT_TRUE(conflicts(m).empty());
  }
}

// M.8: a remover that saw only the later of two merged writes has not seen the file's changes.
TEST_F(MergedMergeRangeTest, ARemovalThatSawOnlyTheLaterOfTwoMergedWritesYields) {
  Branch a = base, b = base;
  write(a, 2, 2, 0, 1);
  write(b, 3, 3, 1, 1);
  const Branch both = merged(merge(a, b));
  Branch c = b;
  on(c, 1, [&](Edit& e) { return e.unlink(root_ino, "f", owner).error; });
  for (const auto& m : {merged(merge(both, c)), merged(merge(c, both))}) {
    ASSERT_TRUE(find(m, root_ino, "f").has_value());
    EXPECT_EQ(pages(m), (std::vector<int>{2, 3}));
  }
}

// Decision 69: each side wins one page and loses the other, so each side's file is kept whole.
TEST_F(MergedMergeRangeTest, EachSideThatLosesARangeIsKept) {
  Branch a = base, b = base;
  write(a, 2, 2, 0, 1);
  write(b, 3, 3, 0, 1);
  write(b, 3, 4, 1, 1);
  write(a, 2, 5, 1, 1);
  for (const auto& m : {merged(merge(a, b)), merged(merge(b, a))}) {
    EXPECT_EQ(pages(m), (std::vector<int>{3, 5}));
    std::set<std::vector<int>> kept;
    for (const auto& conflict : conflicts(m)) {
      EXPECT_EQ(conflict.kind, Conflict::Kind::content);
      std::vector<int> tags;
      for (const auto& range : conflict.alternative.extents.ranges()) tags.push_back(range.piece ? range.piece->name[0] : 0);
      kept.insert(tags);
    }
    EXPECT_EQ(kept, (std::set<std::vector<int>>{{2, 5}, {3, 4}}));
    EXPECT_EQ(conflicts(m).size(), 2u);
  }
}

// A merge keeps b's size and a's page past it, so the size rests on the page. A punch of that page
// leaves the size, and sets it: the merge with a head that still has the page gives one size either way.
TEST_F(MergedMergeRangeTest, APunchOfThePageTheSizeRestsOnSetsTheSize) {
  Branch a = base, b = base;
  write(a, 2, 2, 5, 1);
  resize(b, 3, 5);
  const Branch m = merged(merge(a, b));
  ASSERT_EQ(pages(m), (std::vector<int>{0, 0, 0, 0, 0, 2}));
  Branch c = m, d = m;
  punch(c, 2, 5, 1);
  EXPECT_EQ(pages(c), (std::vector<int>{0, 0, 0, 0, 0, 0}));
  write(d, 3, 3, 0, 1);
  for (const auto& n : {merged(merge(c, d)), merged(merge(d, c))}) EXPECT_EQ(pages(n), (std::vector<int>{3, 0, 0, 0, 0, 0}));
}

// Decision 70: a time a caller set back stands over the other side's unchanged one, and yields to the
// later time of a write it had not seen.
TEST_F(MergedMergeRangeTest, ATimeSetBackStandsUnlessTheOtherSideWrote) {
  write(base, 1, 1, 0, 1);
  meta::SetAttr times;
  times.mtime = meta::TimeSet{meta::TimeSet::Kind::given, 42};
  Branch a = base, b = base;
  on(a, 2, [&](Edit& e) { return e.setattr(f, times, owner).error; });
  make(b, 3, root_ino, "other", regular());
  ASSERT_GT(attr(base, f).mtime, 42);
  for (const auto& m : {merged(merge(a, b)), merged(merge(b, a))}) {
    EXPECT_EQ(attr(m, f).mtime, 42);
    EXPECT_EQ(attr(m, f).ctime, attr(a, f).ctime);
  }
  write(b, 3, 3, 0, 1);
  for (const auto& m : {merged(merge(a, b)), merged(merge(b, a))}) {
    EXPECT_EQ(attr(m, f).mtime, attr(b, f).mtime);
    EXPECT_EQ(attr(m, f).ctime, attr(b, f).ctime);
    EXPECT_TRUE(conflicts(m).empty());
  }
}

// M.19, M.24: an atime a caller set stands with the attributes, beside the other side's write, and is not
// raised to the other side's.
TEST_F(MergedMergeRangeTest, AnAtimeSetStandsBesideAWrite) {
  const auto set_atime = [&](Branch& branch, uint8_t author, int64_t to) {
    meta::SetAttr times;
    times.atime = meta::TimeSet{meta::TimeSet::Kind::given, to};
    on(branch, author, [&](Edit& e) { return e.setattr(f, times, owner).error; });
  };
  set_atime(base, 1, 500);
  Branch a = base, b = base;
  set_atime(a, 2, 42);
  write(b, 3, 3, 0, 1);
  for (const auto& m : {merged(merge(a, b)), merged(merge(b, a))}) {
    EXPECT_EQ(attr(m, f).atime, 42);
    EXPECT_EQ(attr(m, f).mtime, attr(b, f).mtime);
    EXPECT_TRUE(conflicts(m).empty());
  }
}

// M.19: reads noted on both sides leave the later, in either order, and are no conflict.
TEST_F(MergedMergeRangeTest, TheLaterOfTwoReadsStands) {
  const auto read = [&](Branch& branch, uint8_t author) { on(branch, author, [&](Edit& e) { return e.note_read(f).error; }); };
  Branch a = base, b = base;
  read(a, 2);
  read(b, 3);
  ASSERT_LT(attr(a, f).atime, attr(b, f).atime);
  for (const auto& m : {merged(merge(a, b)), merged(merge(b, a))}) {
    EXPECT_EQ(attr(m, f), attr(b, f));
    EXPECT_TRUE(conflicts(m).empty());
  }
}

// M.19: a read is not a change that keeps a file the other side removed.
TEST_F(MergedMergeRangeTest, AReadDoesNotKeepAFileTheOtherSideRemoved) {
  Branch a = base, b = base;
  on(a, 2, [&](Edit& e) { return e.unlink(root_ino, "f", owner).error; });
  on(b, 3, [&](Edit& e) { return e.note_read(f).error; });
  for (const auto& m : {merged(merge(a, b)), merged(merge(b, a))}) {
    EXPECT_FALSE(find(m, root_ino, "f"));
    EXPECT_TRUE(conflicts(m).empty());
  }
}

// M.3: the size a merge gives does not outlive the data that raised it. The shrink is later than one
// extension and earlier than the other.
TEST_F(MergedMergeRangeTest, ThreeSizesConvergeInAnyOrder) {
  write(base, 1, 1, 0, 1);
  Branch a = base, b = base, c = base;
  write(b, 3, 3, 4, 1);
  resize(c, 1, 0);
  write(a, 2, 2, 1, 1);
  const auto first = pages(merged(merge(merged(merge(a, b)), c)));
  EXPECT_EQ(first, (std::vector<int>{0, 2}));
  EXPECT_EQ(pages(merged(merge(merged(merge(b, c)), a))), first);
  EXPECT_EQ(pages(merged(merge(merged(merge(a, c)), b))), first);
}

TEST_F(MergedMergeTest, ARenameAndAChangeBothStand) {
  const Attr f = make(base, 1, root_ino, "f", regular());
  const Attr d = make(base, 1, root_ino, "d", directory());
  Branch a = base, b = base;
  on(a, 2, [&](Edit& e) { return e.rename(root_ino, "f", d.ino, "h", RenameFlag::none, owner).error; });
  on(b, 3, [&](Edit& e) { return e.setattr(f.ino, set_mode(0600), owner).error; });
  const Branch m = merged(merge(a, b));
  EXPECT_FALSE(find(m, root_ino, "f").has_value());
  const auto moved = find(m, d.ino, "h");
  ASSERT_TRUE(moved.has_value());
  EXPECT_EQ(moved->ino, f.ino);
  EXPECT_EQ(moved->mode & 07777, 0600u);
  EXPECT_TRUE(conflicts(m).empty());
  counts_agree(m);
}

TEST_F(MergedMergeTest, ARemovedDirectoryComesBackForAFileMadeInIt) {
  const Attr d = make(base, 1, root_ino, "d", directory());
  const Attr e = make(base, 1, d.ino, "e", directory());
  Branch a = base, b = base;
  on(a, 2, [&](Edit& x) { return x.rmdir(d.ino, "e", owner).error; });
  on(a, 2, [](Edit& x) { return x.rmdir(root_ino, "d", owner).error; });
  const Attr x = make(b, 3, e.ino, "x", regular());
  for (const auto& m : {merged(merge(a, b)), merged(merge(b, a))}) {
    EXPECT_EQ(names(m, root_ino), (std::vector<std::string>{"d"}));
    EXPECT_EQ(names(m, d.ino), (std::vector<std::string>{"e"}));
    EXPECT_EQ(find(m, e.ino, "x")->ino, x.ino);
    counts_agree(m);
  }
}

TEST_F(MergedMergeTest, TwoMovesFormingACycleUndoTheEarlier) {
  const Attr p = make(base, 1, root_ino, "p", directory());
  const Attr q = make(base, 1, root_ino, "q", directory());
  Branch a = base, b = base;
  on(a, 2, [&](Edit& e) { return e.rename(root_ino, "p", q.ino, "p", RenameFlag::none, owner).error; });
  on(b, 3, [&](Edit& e) { return e.rename(root_ino, "q", p.ino, "q", RenameFlag::none, owner).error; });
  for (const auto& m : {merged(merge(a, b)), merged(merge(b, a))}) {
    // b's move is the later and stands; a's is undone.
    EXPECT_EQ(names(m, root_ino), (std::vector<std::string>{"p"}));
    EXPECT_EQ(names(m, p.ino), (std::vector<std::string>{"q"}));
    EXPECT_TRUE(names(m, q.ino).empty());
    const auto found = conflicts(m);
    ASSERT_EQ(found.size(), 1u);
    EXPECT_EQ(found[0].kind, Conflict::Kind::cycle);
    EXPECT_EQ(found[0].alternative.ino, p.ino);
    EXPECT_EQ(found[0].alternative.parent, q.ino);
    counts_agree(m);
  }
}

TEST_F(MergedMergeTest, TwoFilesForOneNameKeepTheLater) {
  Branch a = base, b = base;
  const Attr first = make(a, 2, root_ino, "n", regular());
  const Attr second = make(b, 3, root_ino, "n", regular());
  for (const auto& m : {merged(merge(a, b)), merged(merge(b, a))}) {
    EXPECT_EQ(find(m, root_ino, "n")->ino, second.ino);
    EXPECT_EQ(names(m, root_ino), (std::vector<std::string>{"n"}));
    const auto found = conflicts(m);
    ASSERT_EQ(found.size(), 1u);
    EXPECT_EQ(found[0].kind, Conflict::Kind::name);
    EXPECT_EQ(found[0].alternative.ino, first.ino);
    EXPECT_EQ(found[0].installed, record(m, second.ino).name_stamp);
    counts_agree(m);
  }
}

TEST_F(MergedMergeTest, AFileThatGivesWayAgainKeepsTheChangeItCameBackWith) {
  Branch a = base, b = base;
  const Attr first = make(a, 2, root_ino, "n", regular());
  make(b, 3, root_ino, "n", regular());
  Branch c = a;
  on(c, 2, [&](Edit& e) { return e.setattr(first.ino, set_mode(0600), owner).error; });
  const Branch m = merged(merge(a, b));
  // `c` changed the file where the name conflict was not yet seen: it comes back, gives way again,
  // and the conflict keyed alike holds the change.
  for (const auto& again : {merged(merge(m, c)), merged(merge(c, m))}) {
    const auto found = conflicts(again);
    ASSERT_EQ(found.size(), 1u);
    EXPECT_EQ(found[0].kind, Conflict::Kind::name);
    EXPECT_EQ(found[0].alternative.ino, first.ino);
    EXPECT_EQ(found[0].alternative.mode & 07777, 0600u);
    EXPECT_EQ(names(again, root_ino), (std::vector<std::string>{"n"}));
    counts_agree(again);
  }
}

TEST_F(MergedMergeTest, ANameConflictStandsAgainstAHeadThatHasNotSeenItsFilesChange) {
  Branch a = base, b = base;
  const Attr first = make(a, 2, root_ino, "n", regular());
  make(b, 3, root_ino, "n", regular());
  Branch c = a;
  on(c, 2, [&](Edit& e) { return e.setattr(first.ino, set_mode(0600), owner).error; });
  const Branch held = merged(merge(merged(merge(a, b)), c));
  // `d` saw both names, the first removed and the second made, but not the first's change: it has
  // not seen the conflict's every half (M.12), and does not resolve it.
  Branch d = a;
  on(d, 1, [](Edit& e) { return e.unlink(root_ino, "n", owner).error; });
  const Branch other = merged(merge(d, b));
  ASSERT_TRUE(conflicts(other).empty());
  for (const auto& m : {merged(merge(held, other)), merged(merge(other, held))}) {
    const auto found = conflicts(m);
    ASSERT_EQ(found.size(), 1u);
    EXPECT_EQ(found[0].alternative.ino, first.ino);
    EXPECT_EQ(found[0].alternative.mode & 07777, 0600u);
    counts_agree(m);
  }
}

TEST_F(MergedMergeTest, ADirectoryHoldingEntriesKeepsItsName) {
  Branch a = base, b = base;
  const Attr dir = make(a, 2, root_ino, "n", directory());
  make(a, 2, dir.ino, "x", regular());
  const Attr file = make(b, 3, root_ino, "n", regular());
  const Branch m = merged(merge(a, b));
  EXPECT_EQ(find(m, root_ino, "n")->ino, dir.ino);
  const auto found = conflicts(m);
  ASSERT_EQ(found.size(), 1u);
  EXPECT_EQ(found[0].alternative.ino, file.ino);
  counts_agree(m);
}

TEST_F(MergedMergeTest, ADirectoryHoldingEntriesThatGivesWayIsRenamedBeside) {
  Branch a = base, b = base;
  const Attr earlier = make(a, 2, root_ino, "n", directory());
  make(a, 2, earlier.ino, "x", regular());
  const Attr later = make(b, 3, root_ino, "n", directory());
  make(b, 3, later.ino, "y", regular());
  char tail[32];
  std::snprintf(tail, sizeof tail, "n.conflict-%016llx", static_cast<unsigned long long>(earlier.ino));
  for (const auto& m : {merged(merge(a, b)), merged(merge(b, a))}) {
    EXPECT_EQ(find(m, root_ino, "n")->ino, later.ino);
    const auto beside = find(m, root_ino, tail);
    ASSERT_TRUE(beside.has_value());
    EXPECT_EQ(beside->ino, earlier.ino);
    EXPECT_EQ(names(m, earlier.ino), (std::vector<std::string>{"x"}));
    EXPECT_EQ(names(m, later.ino), (std::vector<std::string>{"y"}));
    EXPECT_TRUE(conflicts(m).empty());
    counts_agree(m);
  }
}

TEST_F(MergedMergeTest, TheOrderOfTheHeadsChangesOnlyTheParent) {
  const Attr f = make(base, 1, root_ino, "f", regular());
  Branch a = base, b = base;
  make(a, 2, root_ino, "a", directory());
  on(a, 2, [&](Edit& e) { return e.setattr(f.ino, set_mode(0600), owner).error; });
  make(b, 3, root_ino, "a", regular());
  on(b, 3, [&](Edit& e) { return e.setattr(f.ino, set_mode(0640), owner).error; });
  const auto one = merge(a, b);
  const auto two = merge(b, a);
  ASSERT_TRUE(one.state && two.state);
  EXPECT_EQ(everything(merged(one)), everything(merged(two)));
  Head left = Codec::head_of(one.state);
  Head right = Codec::head_of(two.state);
  left.merge_parents.clear();
  right.merge_parents.clear();
  left.root.reset();
  right.root.reset();
  EXPECT_EQ(left, right);
}

TEST_F(MergedMergeTest, TheDeltaGivesTheMergedHeadAndTheClaimsNameThePieces) {
  const Attr f = make(base, 1, root_ino, "f", regular());
  Branch a = base, b = base;
  make(a, 2, root_ino, "a", regular());
  on(a, 2, [&](Edit& e) { return e.setattr(f.ino, set_mode(0600), owner).error; });
  on(b, 3, [&](Edit& e) { return e.write(f.ino, 0, piece(7, 100), 0, 100, owner).error; });
  const auto pa = state(a);
  const auto result = merge_states(pa, state(b));
  ASSERT_TRUE(result.state);
  ASSERT_FALSE(result.delta.empty());
  codec.check_delta(result.delta);
  const auto applied = codec.apply_delta(pa, result.delta, &store);
  EXPECT_EQ(Codec::head_of(applied), Codec::head_of(result.state));
  bool named = false;
  for (const auto& object : result.claims.data) named = named || Bytes(object.bytes.begin(), object.bytes.end()) == piece(7, 100).object;
  EXPECT_TRUE(named);
  EXPECT_EQ(Codec::head_of(result.state).merge_parents.size(), 1u);
}

// ---- Hard links (M.14, decision 66) --------------------------------------------

class MergedMergeLinkTest : public MergedMergeTest {
 protected:
  // A further name for `ino`, given on `branch` by node `author`; returns its number.
  Ino link(Branch& branch, uint8_t author, Ino ino, Ino parent, const std::string& name) {
    on(branch, author, [&](Edit& e) { return e.link(ino, parent, name, owner).error; });
    return number_of(branch, parent, name);
  }

  // The number a name is held under: its file's for a first name, its own for a further name.
  Ino number_of(const Branch& branch, Ino parent, const std::string& name) {
    const auto found = tree.lookup(*branch.root, name_key(parent, name), store);
    EXPECT_TRUE(found.has_value()) << name;
    if (!found) return 0;
    const auto& held = std::get<NameLink>(*found);
    return held.link != 0 ? held.link : held.ino;
  }
};

// renumber_names: a further name drawn under a number a file was given where it was not yet seen (a
// node restored from a backup). Both stand, whichever head is primary; the name moves, under the
// same prefix, and its file keeps both its names.
TEST_F(MergedMergeLinkTest, AFileAndAFurtherNameBornUnderOneNumberBothStand) {
  const Attr t = make(base, 1, root_ino, "t", regular());
  Branch a = base, b = base;
  draws.line_up({700});
  const Attr f = make(a, 2, root_ino, "f", regular());
  restore(2);
  draws.line_up({700});
  const Ino drawn = link(b, 2, t.ino, root_ino, "n");
  ASSERT_EQ(drawn, f.ino);
  const Branch m = merged(merge(a, b));
  EXPECT_EQ(everything(m), everything(merged(merge(b, a))));
  EXPECT_EQ(names(m, root_ino), (std::vector<std::string>{"f", "n", "t"}));
  EXPECT_EQ(find(m, root_ino, "f")->ino, f.ino);
  ASSERT_TRUE(find(m, root_ino, "n"));
  EXPECT_EQ(find(m, root_ino, "n")->ino, t.ino);
  EXPECT_EQ(find(m, root_ino, "n")->nlink, 2u);
  const Ino moved = number_of(m, root_ino, "n");
  EXPECT_NE(moved, f.ino);
  EXPECT_EQ(ino_prefix(moved), ino_prefix(f.ino));
  EXPECT_EQ(record(m, t.ino).links, 1u);
  EXPECT_EQ(record(m, root_ino).entries, 3u);
  counts_agree(m);
}

// renumber_names: two further names drawn under one number, the later where the earlier was not yet
// seen. Both stand, whichever head is primary; the later born moves.
TEST_F(MergedMergeLinkTest, TwoFurtherNamesBornUnderOneNumberBothStand) {
  const Attr t = make(base, 1, root_ino, "t", regular());
  const Attr u = make(base, 1, root_ino, "u", regular());
  Branch a = base, b = base;
  draws.line_up({710});
  const Ino p = link(a, 2, t.ino, root_ino, "p");
  restore(2);
  draws.line_up({710});
  const Ino q = link(b, 2, u.ino, root_ino, "q");
  ASSERT_EQ(p, q);
  const Branch m = merged(merge(a, b));
  EXPECT_EQ(everything(m), everything(merged(merge(b, a))));
  EXPECT_EQ(names(m, root_ino), (std::vector<std::string>{"p", "q", "t", "u"}));
  EXPECT_EQ(find(m, root_ino, "p")->ino, t.ino);
  EXPECT_EQ(find(m, root_ino, "q")->ino, u.ino);
  EXPECT_EQ(number_of(m, root_ino, "p"), p);
  EXPECT_NE(number_of(m, root_ino, "q"), q);
  EXPECT_EQ(record(m, t.ino).links, 1u);
  EXPECT_EQ(record(m, u.ino).links, 1u);
  counts_agree(m);
}

// follow: a file moved to a new number takes its further names with it; none is left naming the
// number it left, which the other file keeps.
TEST_F(MergedMergeLinkTest, AMovedFilesFurtherNamesFollowIt) {
  const Attr d = make(base, 1, root_ino, "d", directory());
  Branch a = base, b = base;
  draws.line_up({720});
  const Attr f = make(a, 2, root_ino, "f", regular());
  restore(2);
  draws.line_up({720, 721});
  const Attr g = make(b, 2, root_ino, "g", regular());
  link(b, 2, g.ino, d.ino, "g2");
  ASSERT_EQ(f.ino, g.ino);
  const Branch m = merged(merge(a, b));
  EXPECT_EQ(everything(m), everything(merged(merge(b, a))));
  const auto moved = find(m, root_ino, "g");
  const auto named = find(m, d.ino, "g2");
  ASSERT_TRUE(moved && named);
  EXPECT_NE(moved->ino, f.ino);
  EXPECT_EQ(named->ino, moved->ino);
  EXPECT_EQ(moved->nlink, 2u);
  EXPECT_EQ(find(m, root_ino, "f")->nlink, 1u);
  EXPECT_EQ(record(m, moved->ino).links, 1u);
  EXPECT_EQ(record(m, f.ino).links, 0u);
  counts_agree(m);
}

// recount and readdir: names given and taken on both sides leave each file's count of names and
// each directory's entries as the merged listing has them, and readdir lists each name once.
TEST_F(MergedMergeLinkTest, CountsAndListingsAgreeAfterNamesChangeOnBothSides) {
  const Attr d = make(base, 1, root_ino, "d", directory());
  const Attr t = make(base, 1, root_ino, "t", regular());
  link(base, 1, t.ino, d.ino, "t1");
  Branch a = base, b = base;
  link(a, 2, t.ino, d.ino, "t2");
  on(a, 2, [&](Edit& e) { return e.unlink(d.ino, "t1", owner).error; });
  link(b, 3, t.ino, root_ino, "t3");
  on(b, 3, [&](Edit& e) { return e.rename(root_ino, "t", d.ino, "t4", RenameFlag::none, owner).error; });
  for (const bool b_primary : {false, true}) {
    const Branch m = merged(b_primary ? merge(b, a) : merge(a, b));
    EXPECT_EQ(names(m, root_ino), (std::vector<std::string>{"d", "t3"})) << b_primary;
    EXPECT_EQ(names(m, d.ino), (std::vector<std::string>{"t2", "t4"})) << b_primary;
    EXPECT_EQ(record(m, t.ino).links, 2u) << b_primary;
    EXPECT_EQ(attr(m, t.ino).nlink, 3u) << b_primary;
    EXPECT_EQ(record(m, root_ino).entries, 2u) << b_primary;
    EXPECT_EQ(record(m, d.ino).entries, 2u) << b_primary;
    counts_agree(m);
  }
}

// ---- Keyed files (decisions 40, 41) -------------------------------------------

class MergedMergeKeyedTest : public MergedMergeTest {
 protected:
  // Lays `count` one-byte extents on `branch`, each a gap apart and from its own place in one piece,
  // so none joins and the file keys its extents past held_extents_max.
  void scatter(Branch& branch, uint8_t author, Ino ino, size_t count) {
    for (size_t i = 0; i < count; ++i) {
      on(branch, author, [&](Edit& e) { return e.write(ino, 10 * i, piece(1, 1 << 20), 2 * i, 1, owner).error; });
    }
  }

  // The file's extents over its first range: every file these tests lay fits in one.
  data::ExtentRange extents(const Branch& branch, Ino ino) {
    const auto reply = reader(branch).extents(ino, 0, meta::extents_range_max);
    EXPECT_TRUE(reply.ok()) << meta::error_name(reply.error);
    return reply.value;
  }

  std::map<std::string, Item> entries(const Branch& branch, Ino ino) {
    std::map<std::string, Item> out;
    tree.for_each_with_prefix(*branch.root, store, extent_prefix(ino), [&](const std::string& key, const Item& item) { out.emplace(key, item); });
    return out;
  }

  // Every conflict extent entry of a file ('y', decision 43).
  std::map<std::string, Item> conflict_entries(const Branch& branch, Ino ino) {
    std::map<std::string, Item> out;
    tree.for_each_with_prefix(*branch.root, store, conflict_extents_prefix(ino), [&](const std::string& key, const Item& item) { out.emplace(key, item); });
    return out;
  }

  // The file's 'e' entries on `branch` as the conflict under `key` holds them.
  std::map<std::string, Item> as_conflict(const Branch& branch, Ino ino, const std::string& key) {
    std::map<std::string, Item> out;
    for (const auto& [at, item] : entries(branch, ino)) out.emplace(conflict_extent_key(key, extent_of_key(at)->second), item);
    return out;
  }

  bool claims(const Merge::Result& result, const data::PieceRef& piece) {
    for (const auto& object : result.claims.data) {
      if (Bytes(object.bytes.begin(), object.bytes.end()) == piece.object) return true;
    }
    return false;
  }
};

TEST_F(MergedMergeKeyedTest, TheContentSidesEntriesStandWhicheverHeadIsPrimary) {
  const Attr f = make(base, 1, root_ino, "f", regular());
  scatter(base, 1, f.ino, 2 * held_extents_max);
  ASSERT_TRUE(record(base, f.ino).keyed);
  Branch a = base, b = base;
  // b writes over extents 10 to 12 and punches 40 to 41; a renames, seeing nothing of b's.
  on(b, 3, [&](Edit& e) { return e.write(f.ino, 100, piece(9, 50), 0, 25, owner).error; });
  on(b, 3, [&](Edit& e) { return e.punch(f.ino, 400, 15, owner).error; });
  on(a, 2, [&](Edit& e) { return e.rename(root_ino, "f", root_ino, "g", RenameFlag::none, owner).error; });
  const auto want = extents(b, f.ino);
  for (const bool b_primary : {false, true}) {
    const auto pa = b_primary ? state(b) : state(a);
    const auto result = merge_states(pa, b_primary ? state(a) : state(b));
    const Branch m = merged(result);
    EXPECT_EQ(extents(m, f.ino), want) << b_primary;
    EXPECT_EQ(entries(m, f.ino), entries(b, f.ino)) << b_primary;
    EXPECT_EQ(record(m, f.ino).stored, record(b, f.ino).stored) << b_primary;
    EXPECT_TRUE(find(m, root_ino, "g").has_value()) << b_primary;
    EXPECT_TRUE(conflicts(m).empty()) << b_primary;
    // Only a merge onto a's tree brings b's new piece.
    EXPECT_EQ(claims(result, piece(9, 50)), !b_primary);
    const auto applied = codec.apply_delta(pa, result.delta, &store);
    EXPECT_EQ(Codec::head_of(applied), Codec::head_of(result.state));
  }
}

TEST_F(MergedMergeKeyedTest, AKeyedFileMadeOnOneSideComesWithItsEntries) {
  Branch a = base, b = base;
  make(a, 2, root_ino, "a", regular());
  const Attr g = make(b, 3, root_ino, "g", regular());
  scatter(b, 3, g.ino, held_extents_max + 5);
  ASSERT_TRUE(record(b, g.ino).keyed);
  const Branch m = merged(merge(a, b));
  EXPECT_EQ(extents(m, g.ino), extents(b, g.ino));
  EXPECT_EQ(entries(m, g.ino).size(), held_extents_max + 5);
  EXPECT_EQ(names(m, root_ino), (std::vector<std::string>{"a", "g"}));
}

TEST_F(MergedMergeKeyedTest, AMovedKeyedFileTakesItsEntries) {
  Branch a = base, b = base;
  draws.line_up({800});
  const Attr f = make(a, 2, root_ino, "f", regular());
  scatter(a, 2, f.ino, held_extents_max + 3);
  restore(2);
  draws.line_up({800});
  const Attr g = make(b, 2, root_ino, "g", regular());
  ASSERT_EQ(f.ino, g.ino);
  scatter(b, 2, g.ino, held_extents_max + 5);
  ASSERT_TRUE(record(a, f.ino).keyed && record(b, g.ino).keyed);
  for (const bool b_primary : {false, true}) {
    const auto pa = b_primary ? state(b) : state(a);
    const auto result = merge_states(pa, b_primary ? state(a) : state(b));
    const Branch m = merged(result);
    const auto moved = find(m, root_ino, "g");
    ASSERT_TRUE(moved.has_value()) << b_primary;
    EXPECT_EQ(extents(m, moved->ino), extents(b, g.ino)) << b_primary;
    EXPECT_EQ(entries(m, moved->ino).size(), held_extents_max + 5) << b_primary;
    EXPECT_EQ(extents(m, f.ino), extents(a, f.ino)) << b_primary;
    EXPECT_EQ(entries(m, f.ino), entries(a, f.ino)) << b_primary;
    EXPECT_EQ(Codec::head_of(codec.apply_delta(pa, result.delta, &store)), Codec::head_of(result.state)) << b_primary;
  }
}

TEST_F(MergedMergeKeyedTest, AKeyedWinnerReplacesAHeldMapAndAHeldWinnerClearsTheEntries) {
  const Attr f = make(base, 1, root_ino, "f", regular());
  scatter(base, 1, f.ino, 4);
  ASSERT_FALSE(record(base, f.ino).keyed);
  Branch a = base, b = base;
  scatter(b, 3, f.ino, held_extents_max + 1);
  ASSERT_TRUE(record(b, f.ino).keyed);
  // a's record is base's; b saw base, so b's keyed content stands on a's tree.
  const Branch m = merged(merge(a, b));
  EXPECT_EQ(extents(m, f.ino), extents(b, f.ino));
  EXPECT_TRUE(record(m, f.ino).keyed);
  // And the other way: a head that saw b's keyed file and replaced it by a held one wins over b.
  Branch c = m;
  on(c, 2, [&](Edit& e) { return e.unlink(root_ino, "f", owner).error; });
  const Attr h = make(c, 2, root_ino, "f", regular());
  on(c, 2, [&](Edit& e) { return e.write(h.ino, 0, piece(5, 10), 0, 10, owner).error; });
  const Branch n = merged(merge(b, c));
  EXPECT_EQ(find(n, root_ino, "f")->ino, h.ino);
  EXPECT_EQ(extents(n, h.ino).size, 10u);
  counts_agree(n);
}

// M.7a over entries: writes to different ranges of a keyed file both stand, whichever head is primary.
TEST_F(MergedMergeKeyedTest, WritesToDifferentRangesOfAKeyedFileBothStand) {
  const Attr f = make(base, 1, root_ino, "f", regular());
  scatter(base, 1, f.ino, held_extents_max + 1);
  Branch both = base;
  Branch a = base, b = base;
  on(a, 2, [&](Edit& e) { return e.write(f.ino, 0, piece(7, 5), 0, 5, owner).error; });
  on(b, 3, [&](Edit& e) { return e.write(f.ino, 20, piece(8, 5), 0, 5, owner).error; });
  on(both, 2, [&](Edit& e) { return e.write(f.ino, 0, piece(7, 5), 0, 5, owner).error; });
  on(both, 2, [&](Edit& e) { return e.write(f.ino, 20, piece(8, 5), 0, 5, owner).error; });
  for (const bool flip : {false, true}) {
    const auto pa = flip ? state(b) : state(a);
    const auto result = merge_states(pa, flip ? state(a) : state(b));
    const Branch m = merged(result);
    EXPECT_EQ(extents(m, f.ino), extents(both, f.ino)) << flip;
    EXPECT_EQ(entries(m, f.ino).size(), entries(both, f.ino).size()) << flip;
    EXPECT_EQ(record(m, f.ino).stored, record(both, f.ino).stored) << flip;
    EXPECT_TRUE(conflicts(m).empty()) << flip;
    EXPECT_TRUE(claims(result, flip ? piece(7, 5) : piece(8, 5))) << flip;
    EXPECT_EQ(Codec::head_of(codec.apply_delta(pa, result.delta, &store)), Codec::head_of(result.state)) << flip;
  }
}

// Decision 70: a merge keeps b's size and a's data past it, so the size rests on an entry. A later
// merge whose heads hold that entry alike still counts it.
TEST_F(MergedMergeKeyedTest, AnEntryBothSidesHoldPastTheSizeLastSetStillGivesTheSize) {
  const Attr f = make(base, 1, root_ino, "f", regular());
  scatter(base, 1, f.ino, held_extents_max + 1);
  Branch a = base, b = base;
  on(a, 2, [&](Edit& e) { return e.write(f.ino, 5000, piece(7, 5), 0, 5, owner).error; });
  meta::SetAttr grown;
  grown.size = 1000;
  on(b, 3, [&](Edit& e) { return e.setattr(f.ino, grown, owner).error; });
  const Branch m = merged(merge(a, b));
  ASSERT_EQ(attr(m, f.ino).size, 5005u);
  ASSERT_EQ(record(m, f.ino).extents.bounds().size_set, 1000u);
  Branch c = m, d = m;
  on(c, 2, [&](Edit& e) { return e.write(f.ino, 0, piece(8, 5), 0, 5, owner).error; });
  on(d, 3, [&](Edit& e) { return e.write(f.ino, 20, piece(9, 5), 0, 5, owner).error; });
  for (const auto& n : {merged(merge(c, d)), merged(merge(d, c))}) {
    EXPECT_EQ(attr(n, f.ino).size, 5005u);
    EXPECT_TRUE(conflicts(n).empty());
  }
}

// Decision 72: two nodes' appends to a log cost what was appended, however long the log they share.
TEST_F(MergedMergeKeyedTest, AMergeOfALogReadsWhatWasAppendedAndNotTheLog) {
  std::map<size_t, size_t> reads;
  for (const size_t held : {2 * held_extents_max, 32 * held_extents_max}) {
    const Attr f = make(base, 1, root_ino, "log" + std::to_string(held), regular());
    const auto append = [&](Branch& branch, uint8_t author, uint8_t tag) {
      on(branch, author, [&](Edit& e) { return e.append(f.ino, Stamp{}, piece(tag, 10), 0, 10, owner).error; });
    };
    for (size_t i = 0; i < held; ++i) append(base, 1, 1);
    ASSERT_TRUE(record(base, f.ino).keyed);
    Branch a = base, b = base;
    append(a, 2, 2);
    append(b, 3, 3);
    append(a, 2, 4);
    for (const bool flip : {false, true}) {
      const auto pa = flip ? state(b) : state(a), pb = flip ? state(a) : state(b);
      store.forget_reads();
      const auto result = merge_states(pa, pb);
      reads[held] = std::max(reads[held], store.reads());
      const Branch m = merged(result);
      EXPECT_EQ(attr(m, f.ino).size, 10 * (held + 3)) << flip;
      EXPECT_EQ(record(m, f.ino).stored, 10 * (held + 3)) << flip;
      EXPECT_EQ(entries(m, f.ino).size(), held + 3) << flip;
      const auto last = reader(m).extents(f.ino, 10 * (held - 1), 40);
      ASSERT_TRUE(last.ok()) << flip;
      std::vector<int> tags;
      for (const auto& extent : last.value.extents) tags.push_back(extent.piece.name[0]);
      EXPECT_EQ(tags, (std::vector<int>{1, 2, 3, 4})) << flip;
      EXPECT_TRUE(conflicts(m).empty()) << flip;
    }
  }
  EXPECT_LE(reads[32 * held_extents_max], 2 * reads[2 * held_extents_max]);
}

// Decision 72: an append both sides hold alike after one they do not is given to the merge. `a` and `b`
// each merged `c`, whose append is later than theirs, so it lies at one place in both.
TEST_F(MergedMergeKeyedTest, AnAppendHeldAlikeAfterOneThatDiffersIsKept) {
  const Attr f = make(base, 1, root_ino, "log", regular());
  const auto append = [&](Branch& branch, uint8_t author, uint8_t tag) {
    on(branch, author, [&](Edit& e) { return e.append(f.ino, Stamp{}, piece(tag, 10), 0, 10, owner).error; });
  };
  const size_t held = 2 * held_extents_max;
  for (size_t i = 0; i < held; ++i) append(base, 1, 1);
  ASSERT_TRUE(record(base, f.ino).keyed);
  Branch a = base, b = base, c = base;
  append(a, 2, 2);
  append(b, 3, 3);
  append(c, 4, 4);
  const Branch ac = merged(merge(a, c)), bc = merged(merge(b, c));
  const auto tail = [&](const Branch& branch) {
    std::vector<int> tags;
    const auto last = reader(branch).extents(f.ino, 10 * held, 100);
    for (const auto& extent : last.value.extents) tags.push_back(extent.piece.name[0]);
    return tags;
  };
  ASSERT_EQ(tail(ac), (std::vector<int>{2, 4}));
  ASSERT_EQ(tail(bc), (std::vector<int>{3, 4}));
  for (const auto& m : {merged(merge(ac, bc)), merged(merge(bc, ac))}) {
    EXPECT_EQ(tail(m), (std::vector<int>{2, 3, 4}));
    EXPECT_EQ(attr(m, f.ino).size, 10 * (held + 3));
    EXPECT_EQ(record(m, f.ino).stored, 10 * (held + 3));
    EXPECT_EQ(entries(m, f.ino).size(), held + 3);
    EXPECT_TRUE(conflicts(m).empty());
  }
}

// Decision 72: the merged file ends before the appends both sides hold alike, so they move to its end.
// `a` set the size to 30. On `b` the size set is 10 and a hole of the shrink before it lies past that.
TEST_F(MergedMergeKeyedTest, AppendsBothSidesHoldAlikeMoveWithTheEndOfTheRest) {
  const Attr f = make(base, 1, root_ino, "f", regular());
  const auto stamped = [&](int64_t time, uint8_t author, uint64_t sequence) { return Stamp{time, node(author), Dot{node(dot_author(author)), sequence}}; };
  const Stamp shrunk = stamped(2000, 1, 100), appended = stamped(2001, 1, 101), of_a = stamped(2002, 2, 1), of_b = stamped(2003, 3, 1);
  base.clock[shrunk.dot.author] = 101;
  const auto lay = [&](const Bounds& bounds, const Stamp& last, bool hole) {
    Branch out = base;
    FileRecord file = record(base, f.ino);
    file.extents = *Ranges::of(bounds, {});
    file.keyed = true;
    file.apart_size = 50;
    file.stored = 20;
    file.content_stamp = last;
    Tree::Changes changes;
    changes[file_key(f.ino)] = file;
    if (hole) changes[extent_key(f.ino, 30)] = ExtentEntry{10, 0, std::nullopt, shrunk, {}};
    changes[extent_key(f.ino, 40)] = ExtentEntry{10, 0, piece(4, 10), appended, appended};
    changes[extent_key(f.ino, 50)] = ExtentEntry{10, 0, piece(5, 10), stamped(2002, 1, 101), appended};
    out.root = tree.update(*base.root, store, changes);
    out.clock[last.dot.author] = last.dot.sequence;
    return out;
  };
  const Branch a = lay(Bounds{30, of_a, shrunk}, of_a, false);
  const Branch b = lay(Bounds{10, of_b, Stamp{}}, of_b, true);
  for (const auto& m : {merged(merge(a, b)), merged(merge(b, a))}) {
    EXPECT_EQ(attr(m, f.ino).size, 30u);
    const auto map = extents(m, f.ino);
    ASSERT_EQ(map.extents.size(), 2u);
    EXPECT_EQ(map.extents[0].offset, 10u);
    EXPECT_EQ(map.extents[0].piece, piece(4, 10));
    EXPECT_EQ(map.extents[1].offset, 20u);
    EXPECT_EQ(map.extents[1].piece, piece(5, 10));
  }
}

TEST_F(MergedMergeKeyedTest, OverlappingWritesOnAKeyedFileKeepTheLosersEntriesUnderItsConflict) {
  const Attr f = make(base, 1, root_ino, "f", regular());
  scatter(base, 1, f.ino, held_extents_max + 1);
  Branch a = base, b = base;
  on(a, 2, [&](Edit& e) { return e.write(f.ino, 0, piece(7, 5), 0, 5, owner).error; });
  on(b, 3, [&](Edit& e) { return e.write(f.ino, 0, piece(8, 5), 0, 5, owner).error; });
  std::optional<std::map<std::string, Item>> first;
  Branch m;
  for (const bool flip : {false, true}) {
    const auto pa = flip ? state(b) : state(a);
    const auto result = merge_states(pa, flip ? state(a) : state(b));
    m = merged(result);
    // b's is the later change: its content stands, a's is the conflict, extents and all (decision 43).
    EXPECT_EQ(extents(m, f.ino), extents(b, f.ino)) << flip;
    const auto found = conflicts(m);
    ASSERT_EQ(found.size(), 1u) << flip;
    EXPECT_EQ(found[0].kind, Conflict::Kind::content);
    EXPECT_TRUE(found[0].alternative.keyed);
    EXPECT_EQ(found[0].alternative.content_stamp, record(a, f.ino).content_stamp);
    EXPECT_EQ(conflict_entries(m, f.ino), as_conflict(a, f.ino, conflict_key(found[0]))) << flip;
    EXPECT_TRUE(claims(result, piece(7, 5))) << flip;
    const auto applied = codec.apply_delta(pa, result.delta, &store);
    EXPECT_EQ(Codec::head_of(applied), Codec::head_of(result.state)) << flip;
    if (first) {
      EXPECT_EQ(everything(m), *first);
    }
    first = everything(m);
  }
  // A head that has seen the conflict, merged again, carries the one conflict and its entries once.
  Branch c = m;
  make(c, 2, root_ino, "other", regular());
  const Branch again = merged(merge(c, m));
  EXPECT_EQ(conflicts(again).size(), 1u);
  EXPECT_EQ(conflict_entries(again, f.ino), conflict_entries(m, f.ino));
}

TEST_F(MergedMergeKeyedTest, AKeyedFileThatGivesWayToANameKeepsItsEntriesUnderItsConflict) {
  Branch a = base, b = base;
  const Attr n = make(a, 2, root_ino, "n", regular());
  scatter(a, 2, n.ino, held_extents_max + 3);
  ASSERT_TRUE(record(a, n.ino).keyed);
  const Attr later = make(b, 3, root_ino, "n", regular());
  for (const bool flip : {false, true}) {
    const Branch m = merged(flip ? merge(b, a) : merge(a, b));
    EXPECT_EQ(find(m, root_ino, "n")->ino, later.ino) << flip;
    const auto found = conflicts(m);
    ASSERT_EQ(found.size(), 1u) << flip;
    EXPECT_EQ(found[0].kind, Conflict::Kind::name);
    EXPECT_EQ(found[0].alternative.ino, n.ino);
    EXPECT_EQ(conflict_entries(m, n.ino), as_conflict(a, n.ino, conflict_key(found[0]))) << flip;
    counts_agree(m);
  }
}

TEST_F(MergedMergeKeyedTest, AConflictResolvedTakesItsEntriesWhicheverHeadIsPrimary) {
  const Attr f = make(base, 1, root_ino, "f", regular());
  scatter(base, 1, f.ino, held_extents_max + 1);
  Branch a = base, b = base;
  on(a, 2, [&](Edit& e) { return e.write(f.ino, 0, piece(7, 5), 0, 5, owner).error; });
  on(b, 3, [&](Edit& e) { return e.write(f.ino, 0, piece(8, 5), 0, 5, owner).error; });
  const Branch m = merged(merge(a, b));
  ASSERT_FALSE(conflict_entries(m, f.ino).empty());
  // The file removed by a head that saw the conflict takes the conflict and its entries with it.
  Branch c = m;
  on(c, 2, [](Edit& e) { return e.unlink(root_ino, "f", owner).error; });
  EXPECT_TRUE(conflict_entries(c, f.ino).empty());
  for (const bool flip : {false, true}) {
    const Branch n = merged(flip ? merge(m, c) : merge(c, m));
    EXPECT_FALSE(find(n, root_ino, "f").has_value()) << flip;
    EXPECT_TRUE(conflicts(n).empty()) << flip;
    EXPECT_TRUE(conflict_entries(n, f.ino).empty()) << flip;
  }
}

TEST_F(MergedMergeTest, HeadsOfTwoVolumesRefuseTheMerge) {
  on(base, 1, [](Edit& e) { return e.found_volume(Volume{1 << 20}).error; });
  Branch a = base;
  Branch b = base;
  make(a, 1, root_ino, "a", regular());
  make(b, 2, root_ino, "b", regular());
  // One volume: the record stays as it was.
  const Branch n = merged(merge(a, b));
  const auto volume = reader(n).volume();
  ASSERT_TRUE(volume.ok());
  EXPECT_EQ(volume.value.extent_size, uint64_t{1} << 20);

  // Two foundings, each its own record.
  Branch one;
  Branch two;
  on(one, 1, [](Edit& e) { return e.found(Edit::Root{0, 0, 0777}).error; });
  on(two, 1, [](Edit& e) { return e.found(Edit::Root{0, 0, 0777}).error; });
  on(one, 1, [](Edit& e) { return e.found_volume(Volume{1 << 20}).error; });
  on(two, 1, [](Edit& e) { return e.found_volume(Volume{64 << 10}).error; });
  for (const bool flip : {false, true}) {
    const auto result = flip ? merge(two, one) : merge(one, two);
    EXPECT_FALSE(result.state) << flip;
    EXPECT_FALSE(result.why.empty()) << flip;
  }
}

// ---- The volume's placement (decision 82, M.28) ---------------------------------

using Where = Placement::State;

Stamp change(int64_t time, uint8_t author) { return Stamp{time, node(author), Dot{node(author), 1}}; }

// A clock that has seen the one change of each author named.
HeadClock seen(std::initializer_list<uint8_t> authors) {
  HeadClock out;
  for (const uint8_t author : authors) out[node(author)] = 1;
  return out;
}

// The merge of two placements, which must be the same whichever is primary.
Placement joined(const Placement& a, const HeadClock& a_clock, const Placement& b, const HeadClock& b_clock) {
  const Placement out = merge_placement(a, a_clock, b, b_clock);
  EXPECT_EQ(merge_placement(b, b_clock, a, a_clock), out);
  return out;
}

TEST(MergePlacementTest, TheSideThatSawTheOthersChangeStandsWhateverTheTimes) {
  for (const Where before : {Where::whole, Where::filling, Where::spread}) {
    for (const Where after : {Where::whole, Where::filling, Where::spread}) {
      // Node 2's change saw node 1's, and carries the earlier time and the fewer copies.
      const Placement first{before, 5, {change(900, 1)}};
      const Placement second{after, 2, {change(100, 2)}};
      EXPECT_EQ(joined(first, seen({1}), second, seen({1, 2})), second);
      // Any change has seen the placement as founded.
      EXPECT_EQ(joined(Placement{before, 5, {}}, seen({}), second, seen({2})), second);
    }
  }
}

TEST(MergePlacementTest, ChangesNeitherSawJoinToWhatHoldsMore) {
  const Stamp one = change(100, 1), two = change(200, 2);
  for (const Where a : {Where::whole, Where::filling, Where::spread}) {
    for (const Where b : {Where::whole, Where::filling, Where::spread}) {
      const Where expected = a == b ? a : Where::filling;
      EXPECT_EQ(joined(Placement{a, 2, {one}}, seen({1}), Placement{b, 4, {two}}, seen({2})), (Placement{expected, 4, {one, two}}));
      EXPECT_EQ(joined(Placement{a, 4, {one}}, seen({1}), Placement{b, 2, {two}}, seen({2})), (Placement{expected, 4, {one, two}}));
    }
  }
}

TEST(MergePlacementTest, WhoeverSawOneOfTwoJoinedChangesDoesNotOverrideBoth) {
  const Stamp one = change(100, 1), two = change(200, 2), three = change(300, 3);
  const Placement both{Where::filling, 4, {one, two}};
  // Node 3 saw node 1's change alone: node 2's still counts, and node 1's was left behind.
  EXPECT_EQ(joined(both, seen({1, 2}), Placement{Where::spread, 2, {three}}, seen({1, 3})), (Placement{Where::filling, 4, {two, three}}));
  // Having seen both, it stands.
  const Placement last{Where::spread, 2, {three}};
  EXPECT_EQ(joined(both, seen({1, 2}), last, seen({1, 2, 3})), last);
}

TEST(MergePlacementTest, SidesThatBothSawTheOtherJoinAndKeepTheirChanges) {
  const Stamp one = change(100, 1), two = change(200, 2);
  // The same changes merged by two routes to two states: joined, on the same changes.
  EXPECT_EQ(joined(Placement{Where::whole, 3, {one, two}}, seen({1, 2}), Placement{Where::filling, 4, {one, two}}, seen({1, 2})),
            (Placement{Where::filling, 4, {one, two}}));
  // Each left the other's behind: never as founded, which any change would override.
  EXPECT_EQ(joined(Placement{Where::whole, 3, {one}}, seen({1, 2}), Placement{Where::spread, 3, {two}}, seen({1, 2})),
            (Placement{Where::filling, 3, {one, two}}));
}

TEST_F(MergedMergeTest, AVolumesPlacementIsMergedInItsTree) {
  on(base, 1, [](Edit& e) { return e.found_volume(Volume{1 << 20}).error; });
  base.root = tree.update(*base.root, store, {{placement_key(), Item(Placement{})}});
  // A change to the placement by `author`, on what `branch` has seen.
  const auto place = [&](Branch& branch, uint8_t author, int64_t time, uint32_t copies) {
    const Stamp stamp{time, node(author), Dot{node(static_cast<uint8_t>(author + 200)), 1}};
    branch.root = tree.update(*branch.root, store, {{placement_key(), Item(Placement{Where::whole, copies, {stamp}})}});
    branch.clock[stamp.dot.author] = 1;
    return stamp;
  };
  const auto placed = [&](const Branch& branch) { return std::get<Placement>(everything(branch).at(placement_key())); };

  Branch a = base, b = base;
  const Stamp one = place(a, 1, 5000, 5);
  make(b, 2, root_ino, "b", regular());
  // Changed on one side: it stands, beside the other side's file.
  for (const bool flip : {false, true}) {
    const Branch m = merged(flip ? merge(b, a) : merge(a, b));
    EXPECT_EQ(placed(m), (Placement{Where::whole, 5, {one}})) << flip;
    EXPECT_TRUE(find(m, root_ino, "b").has_value()) << flip;
  }
  // Changed on both, neither seen by the other: the larger number, on both changes.
  const Stamp two = place(b, 2, 4000, 4);
  for (const bool flip : {false, true}) {
    EXPECT_EQ(placed(merged(flip ? merge(b, a) : merge(a, b))), (Placement{Where::whole, 5, {two, one}})) << flip;
  }
  // A change that saw both stands, though its time is the earliest and its number the smallest.
  Branch c = merged(merge(a, b));
  const Stamp three = place(c, 3, 3000, 1);
  for (const bool flip : {false, true}) {
    EXPECT_EQ(placed(merged(flip ? merge(a, c) : merge(c, a))), (Placement{Where::whole, 1, {three}})) << flip;
  }
}

TEST_F(MergedMergeTest, PlacementsOfTwoVolumesRefuseTheMerge) {
  Branch with = base, without = base, other = base;
  with.root = tree.update(*base.root, store, {{placement_key(), Item(Placement{})}});
  make(without, 2, root_ino, "b", regular());
  // Founded apart: two that no change made, and differ.
  other.root = tree.update(*base.root, store, {{placement_key(), Item(Placement{Where::whole, 4, {}})}});
  for (const auto& [p, s] : {std::pair(with, without), std::pair(without, with), std::pair(with, other), std::pair(other, with)}) {
    const auto result = merge(p, s);
    EXPECT_FALSE(result.state);
    EXPECT_FALSE(result.why.empty());
  }
}

// ---- A client's capability (design 4.3) -----------------------------------------

// One issued by `author`'s first change.
CapabilityEntry issued_by(uint8_t author) {
  CapabilityEntry entry;
  entry.certificate.fill(7);
  entry.root = meta::InodeRef(root_ino, 9);
  entry.expires_ms = 5000;
  entry.issued = change(100, author);
  return entry;
}

TEST(MergeCapabilityTest, RevokedOnEitherSideIsRevoked) {
  const auto live = issued_by(1);
  auto revoked = live;
  revoked.revoked = true;
  EXPECT_EQ(merge_capability(live, revoked), revoked);
  EXPECT_EQ(merge_capability(revoked, live), revoked);
  EXPECT_EQ(merge_capability(live, live), live);
}

TEST(MergeCapabilityTest, TwoThatDifferUnderOneIdMergeAlikeEitherWayRound) {
  const auto one = issued_by(1);
  auto wider = one;
  wider.expires_ms = 9000;
  auto revoked = wider;
  revoked.revoked = true;
  const auto merged = merge_capability(one, wider);
  EXPECT_EQ(merge_capability(wider, one), merged);
  // One of the two whole, never terms from both.
  EXPECT_TRUE(merged == one || merged == wider);
  // The same one, and revoked, whichever of them the revocation is on.
  auto expected = merged;
  expected.revoked = true;
  EXPECT_EQ(merge_capability(one, revoked), expected);
  EXPECT_EQ(merge_capability(revoked, one), expected);
}

TEST(MergeCapabilityTest, TwoThatDifferInTheirQuotaAloneMergeAlikeEitherWayRound) {
  auto one = issued_by(1);
  one.quota = {1 << 20, 0};
  auto other = one;
  other.quota = {0, 100};
  const auto merged = merge_capability(one, other);
  EXPECT_EQ(merge_capability(other, one), merged);
  EXPECT_TRUE(merged == one || merged == other);
}

TEST_F(MergedMergeTest, ACapabilityIsMergedByWhatEachSideHasSeen) {
  const std::string key = capability_key(CapabilityKey{});
  const auto put = [&](Branch& branch, const CapabilityEntry& entry) {
    branch.root = tree.update(*branch.root, store, {{key, Item(entry)}});
    branch.clock[entry.issued.dot.author] = entry.issued.dot.sequence;
  };
  const auto held = [&](const Branch& branch) -> std::optional<CapabilityEntry> {
    const auto all = everything(branch);
    const auto at = all.find(key);
    return at == all.end() ? std::nullopt : std::optional(std::get<CapabilityEntry>(at->second));
  };
  const auto entry = issued_by(201);
  auto revoked = entry;
  revoked.revoked = true;

  // Issued on one side, which the other has not heard of.
  Branch with = base, without = base;
  put(with, entry);
  make(without, 2, root_ino, "b", regular());
  // The other side had it, and revoked it; and had it, and removed it.
  Branch ended = with, removed = with;
  put(ended, revoked);
  make(ended, 2, root_ino, "b", regular());
  removed.root = tree.update(*removed.root, store, {{key, std::nullopt}});
  make(removed, 2, root_ino, "b", regular());
  // Something else changes beside it, so that neither head covers the other.
  make(with, 1, root_ino, "a", regular());
  for (const bool flip : {false, true}) {
    EXPECT_EQ(held(merged(flip ? merge(without, with) : merge(with, without))), entry) << flip;
    EXPECT_EQ(held(merged(flip ? merge(ended, with) : merge(with, ended))), revoked) << flip;
    EXPECT_EQ(held(merged(flip ? merge(removed, with) : merge(with, removed))), std::nullopt) << flip;
    EXPECT_EQ(held(merged(flip ? merge(removed, ended) : merge(ended, removed))), std::nullopt) << flip;
  }
}

TEST_F(MergedMergeTest, OnePrefixForTwoNodesRefusesTheMerge) {
  Head p = Codec::head_of(state(base));
  Head s = p;
  s.prefixes[1] = node(4);
  const auto result = merge_states(std::make_shared<const Head>(p), std::make_shared<const Head>(s));
  EXPECT_FALSE(result.state);
  EXPECT_FALSE(result.why.empty());
}

// Decision 64: a node holds several prefixes, each side may give it one the other has not seen, and
// the merge holds every prefix either side gives, each with its one holder.
TEST_F(MergedMergeTest, PrefixesClaimedOnEachSideAreJoined) {
  Head p = Codec::head_of(state(base));
  Head s = p;
  p.prefixes[4] = node(1);
  s.prefixes[5] = node(1);
  s.prefixes[6] = node(2);
  for (const bool flip : {false, true}) {
    const auto result = flip ? merge_states(std::make_shared<const Head>(s), std::make_shared<const Head>(p))
                             : merge_states(std::make_shared<const Head>(p), std::make_shared<const Head>(s));
    ASSERT_TRUE(result.state) << result.why;
    const Head& merged = Codec::head_of(result.state);
    EXPECT_EQ(merged.prefixes.size(), 6u) << flip;
    EXPECT_EQ(merged.prefixes.at(4), node(1)) << flip;
    EXPECT_EQ(merged.prefixes.at(5), node(1)) << flip;
    EXPECT_EQ(merged.prefixes.at(6), node(2)) << flip;
    EXPECT_EQ(newest_prefix(merged, node(1)), 5u) << flip;
  }
}

}  // namespace
}  // namespace ath::merged
