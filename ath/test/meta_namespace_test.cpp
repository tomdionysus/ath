//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// The namespace's rules, from docs/operations.md: C.1, C.2, C.6; N.1, N.2, N.4; T.1 to T.5; K.1 to
// K.10; R.2 to R.9; L.1 to L.3; X.1 to X.3, X.5 to X.7; D.5, D.9; F.1; and Part 1's limits as a
// filesystem sets them (M.26). Each test names the rules it proves.
// Atomicity across clients (R.1, A.1) is the engines' to prove with Dannan's checkers; here every
// member is one step, and a refused one changes nothing.

#include <gtest/gtest.h>

#include <limits>
#include <set>
#include <string>

#include "ath/meta/acl.h"
#include "ath/meta/namespace.h"
#include "ath/meta/rules.h"
#include "ath/test/acl_values.h"
#include "ath/test/fakes/meta_fakes.h"

namespace ath::test {
namespace {

using meta::Acl;
using meta::acl_access_name;
using meta::acl_default_name;
using meta::Attr;
using meta::Caller;
using meta::Error;
using meta::extents_range_max;
using meta::Ino;
using meta::NewNode;
using meta::RenameFlag;
using meta::root_ino;
using meta::Seek;
using meta::SetAttr;
using meta::Sought;
using meta::TimeSet;
using meta::Type;
using meta::XattrFlag;

const Caller root{0, 0, {}};
const Caller alice{1000, 100, {}};
const Caller bob{1001, 101, {}};

NewNode file(uint32_t mode = 0644) { return NewNode{Type::regular, mode, 0, {}}; }
NewNode dir(uint32_t mode = 0755) { return NewNode{Type::directory, mode, 0, {}}; }
NewNode symlink(std::string target) { return NewNode{Type::symlink, 0, 0, std::move(target)}; }

data::PieceRef piece(uint64_t size, uint8_t tag = 1) { return data::PieceRef{data::Bytes(data::piece_name_size, tag), data::Bytes{0xa7, tag}, size}; }

class NamespaceTest : public ::testing::Test {
 protected:
  // A root anyone may write in, as a test's scratch directory is.
  NamespaceTest() : space(wall, meta::Namespace::Root{0, 0, 0777}) {}

  Ino make(Ino parent, const std::string& name, const NewNode& node, const Caller& caller = alice) {
    const auto made = space.make(parent, name, node, caller);
    EXPECT_TRUE(made.ok()) << name << ": " << meta::error_name(made.error);
    return made.value.ino;
  }
  Attr attr(Ino ino) {
    const auto got = space.getattr(ino);
    EXPECT_TRUE(got.ok()) << meta::error_name(got.error);
    return got.value;
  }
  // Moves the wall on, so a time set by the next change differs from every earlier one.
  int64_t tick() {
    wall.advance_us(1000);
    return static_cast<int64_t>(wall.unix_us()) * 1000;
  }
  std::set<std::string> listing(Ino ino) {
    std::set<std::string> names;
    uint64_t after = 0;
    for (;;) {
      const auto page = space.readdir(ino, after, 2);
      EXPECT_TRUE(page.ok());
      for (const auto& entry : page.value.entries) {
        EXPECT_TRUE(names.insert(entry.name).second) << entry.name << " listed twice";
        after = entry.cookie;
      }
      if (page.value.end) return names;
    }
  }

  WallFake wall;
  meta::Namespace space;
};

TEST(NamespaceNames, AreBytesOfOneTo255WithoutSlashOrNul) {  // C.1
  EXPECT_EQ(meta::check_name("a", meta::Limits{}), Error::none);
  EXPECT_EQ(meta::check_name(std::string(255, 'x'), meta::Limits{}), Error::none);
  EXPECT_EQ(meta::check_name("\xff\xfe", meta::Limits{}), Error::none);
  EXPECT_EQ(meta::check_name(std::string(256, 'x'), meta::Limits{}), Error::name_too_long);
  EXPECT_EQ(meta::check_name("", meta::Limits{}), Error::invalid);
  EXPECT_EQ(meta::check_name(".", meta::Limits{}), Error::invalid);
  EXPECT_EQ(meta::check_name("..", meta::Limits{}), Error::invalid);
  EXPECT_EQ(meta::check_name("a/b", meta::Limits{}), Error::invalid);
  EXPECT_EQ(meta::check_name(std::string("a\0b", 3), meta::Limits{}), Error::invalid);
}

TEST_F(NamespaceTest, LookupFindsWhatWasMadeAndRefusesTheRest) {  // N.1, N.2, C.1
  const Ino a = make(root_ino, "a", file());
  const auto found = space.lookup(root_ino, "a");
  ASSERT_TRUE(found.ok());
  EXPECT_EQ(found.value.ino, a);
  EXPECT_EQ(found.value.type, Type::regular);
  EXPECT_EQ(space.lookup(root_ino, "b").error, Error::no_entry);
  EXPECT_EQ(space.lookup(a, "x").error, Error::not_directory);
  EXPECT_EQ(space.lookup(root_ino, std::string(256, 'x')).error, Error::name_too_long);
}

TEST_F(NamespaceTest, ReadlinkGivesTheTargetByteForByte) {  // N.4, K.6
  const std::string target = "../some/where\x01\xff";
  const Ino link = make(root_ino, "l", symlink(target));
  EXPECT_EQ(space.readlink(link).value, target);
  const Attr a = attr(link);
  EXPECT_EQ(a.mode, 0777u);
  EXPECT_EQ(a.size, target.size());
  EXPECT_EQ(space.readlink(make(root_ino, "f", file())).error, Error::invalid);
  EXPECT_EQ(space.make(root_ino, "long", symlink(std::string(4096, 'x')), alice).error, Error::name_too_long);
  EXPECT_TRUE(space.make(root_ino, "max", symlink(std::string(4095, 'x')), alice).ok());
}

TEST_F(NamespaceTest, AnExistingNameIsRefusedAndTheParentTimesAreSet) {  // K.1
  make(root_ino, "a", file());
  const int64_t t = tick();
  EXPECT_EQ(space.make(root_ino, "a", dir(), alice).error, Error::exists);
  EXPECT_EQ(space.make(root_ino, "a", symlink("x"), alice).error, Error::exists);
  EXPECT_LT(attr(root_ino).mtime, t);
  make(root_ino, "b", file());
  EXPECT_EQ(attr(root_ino).mtime, t);
  EXPECT_EQ(attr(root_ino).ctime, t);
}

TEST_F(NamespaceTest, ANewInodeTakesTheCallersOwnerAndASetGidParentsGroup) {  // K.2
  const int64_t t = tick();
  const Attr plain = attr(make(root_ino, "plain", file(0640)));
  EXPECT_EQ(plain.uid, alice.uid);
  EXPECT_EQ(plain.gid, alice.gid);
  EXPECT_EQ(plain.mode, 0640u);
  EXPECT_EQ(plain.atime, t);
  EXPECT_EQ(plain.mtime, t);
  EXPECT_EQ(plain.ctime, t);

  // mkdir under a parent without S_ISGID drops it from the mode asked for (Linux's choice).
  const Ino shared = make(root_ino, "shared", dir(02775), root);
  EXPECT_EQ(attr(shared).mode, 0775u);
  ASSERT_TRUE(space.setattr(shared, SetAttr{02775u, std::nullopt, 500u, std::nullopt, {}, {}}, root).ok());
  const Attr inner_file = attr(make(shared, "f", file()));
  EXPECT_EQ(inner_file.gid, 500u);
  const Attr inner_dir = attr(make(shared, "d", dir(0755)));
  EXPECT_EQ(inner_dir.gid, 500u);
  EXPECT_NE(inner_dir.mode & meta::mode_sgid, 0u);
}

TEST_F(NamespaceTest, MknodKeepsTypesAndDeviceNumbers) {  // K.4
  const Attr chr = attr(make(root_ino, "c", NewNode{Type::char_device, 0600, 0x0501, {}}, root));
  EXPECT_EQ(chr.type, Type::char_device);
  EXPECT_EQ(chr.rdev, 0x0501u);
  const Attr blk = attr(make(root_ino, "b", NewNode{Type::block_device, 0600, 0x0803, {}}, root));
  EXPECT_EQ(blk.rdev, 0x0803u);
  EXPECT_EQ(attr(make(root_ino, "p", NewNode{Type::fifo, 0600, 7, {}})).rdev, 0u);
  EXPECT_EQ(attr(make(root_ino, "s", NewNode{Type::socket, 0600, 0, {}})).type, Type::socket);
}

TEST_F(NamespaceTest, MkdirCountsLinks) {  // K.5, T.1
  EXPECT_EQ(attr(root_ino).nlink, 2u);
  const Ino d = make(root_ino, "d", dir());
  EXPECT_EQ(attr(d).nlink, 2u);
  EXPECT_EQ(attr(root_ino).nlink, 3u);
  make(d, "e", dir());
  make(d, "f", file());
  EXPECT_EQ(attr(d).nlink, 3u);
}

TEST_F(NamespaceTest, LinkAddsANameToAFileOnly) {  // K.7, T.1
  const Ino f = make(root_ino, "f", file());
  const Ino d = make(root_ino, "d", dir());
  EXPECT_EQ(space.link(d, root_ino, "d2", alice).error, Error::not_permitted);
  const int64_t t = tick();
  const auto linked = space.link(f, d, "g", alice);
  ASSERT_TRUE(linked.ok());
  EXPECT_EQ(linked.value.nlink, 2u);
  EXPECT_EQ(linked.value.ctime, t);
  EXPECT_EQ(attr(d).mtime, t);
  EXPECT_EQ(space.lookup(d, "g").value.ino, f);
  EXPECT_EQ(space.link(f, d, "g", alice).error, Error::exists);
}

TEST_F(NamespaceTest, UnlinkRemovesAName) {  // K.8
  const Ino f = make(root_ino, "f", file());
  ASSERT_TRUE(space.link(f, root_ino, "g", alice).ok());
  make(root_ino, "d", dir());
  EXPECT_EQ(space.unlink(root_ino, "d", alice).error, Error::is_directory);
  EXPECT_EQ(space.unlink(root_ino, "none", alice).error, Error::no_entry);
  const int64_t t = tick();
  ASSERT_TRUE(space.unlink(root_ino, "f", alice).ok());
  EXPECT_EQ(attr(f).nlink, 1u);
  EXPECT_EQ(attr(f).ctime, t);
  ASSERT_TRUE(space.unlink(root_ino, "g", alice).ok());
  EXPECT_FALSE(space.has(f));
  EXPECT_EQ(space.getattr(f).error, Error::stale);  // C.6
}

TEST_F(NamespaceTest, AStickyDirectoryLetsOnlyOwnersRemove) {  // K.8, R.9
  const Ino tmp = make(root_ino, "tmp", dir(01777), root);
  make(tmp, "mine", file(), alice);
  make(tmp, "also", file(), alice);
  EXPECT_EQ(space.unlink(tmp, "mine", bob).error, Error::not_permitted);
  EXPECT_EQ(space.rename(tmp, "mine", root_ino, "taken", RenameFlag::none, bob).error, Error::not_permitted);
  make(tmp, "bobs", file(), bob);
  EXPECT_EQ(space.rename(tmp, "bobs", tmp, "mine", RenameFlag::none, bob).error, Error::not_permitted);
  EXPECT_TRUE(space.unlink(tmp, "mine", alice).ok());
  EXPECT_TRUE(space.unlink(tmp, "also", root).ok());
}

TEST_F(NamespaceTest, AnOpenFileOutlivesItsLastName) {  // K.9, D.8, C.6
  const Ino f = make(root_ino, "f", file());
  ASSERT_TRUE(space.hold(f, 7).ok());
  ASSERT_TRUE(space.hold(f, 8).ok());
  ASSERT_TRUE(space.unlink(root_ino, "f", alice).ok());
  EXPECT_EQ(attr(f).nlink, 0u);
  ASSERT_TRUE(space.write(f, 0, piece(10), 0, 10, alice).ok());
  EXPECT_EQ(attr(f).size, 10u);
  ASSERT_TRUE(space.setxattr(f, "user.k", data::Bytes{1}, XattrFlag::either, alice).ok());
  EXPECT_EQ(space.link(f, root_ino, "back", alice).error, Error::no_entry);
  ASSERT_TRUE(space.release(f, 7).ok());
  EXPECT_TRUE(space.has(f));
  ASSERT_TRUE(space.end_session(8).ok());
  EXPECT_FALSE(space.has(f));
  EXPECT_EQ(space.release(f, 8).error, Error::stale);
}

TEST_F(NamespaceTest, ReleaseWithoutAHoldIsRefused) {  // K.9
  const Ino f = make(root_ino, "f", file());
  EXPECT_EQ(space.release(f, 1).error, Error::invalid);
  ASSERT_TRUE(space.hold(f, 1).ok());
  ASSERT_TRUE(space.hold(f, 1).ok());
  ASSERT_TRUE(space.release(f, 1).ok());
  ASSERT_TRUE(space.unlink(root_ino, "f", alice).ok());
  EXPECT_TRUE(space.has(f));
  ASSERT_TRUE(space.release(f, 1).ok());
  EXPECT_FALSE(space.has(f));
}

TEST_F(NamespaceTest, RmdirRemovesOnlyAnEmptyDirectory) {  // K.10
  const Ino d = make(root_ino, "d", dir());
  make(d, "f", file());
  make(root_ino, "f", file());
  EXPECT_EQ(space.rmdir(root_ino, "d", alice).error, Error::not_empty);
  EXPECT_EQ(space.rmdir(root_ino, "f", alice).error, Error::not_directory);
  ASSERT_TRUE(space.unlink(d, "f", alice).ok());
  EXPECT_EQ(attr(root_ino).nlink, 3u);
  ASSERT_TRUE(space.rmdir(root_ino, "d", alice).ok());
  EXPECT_EQ(attr(root_ino).nlink, 2u);
  EXPECT_FALSE(space.has(d));
}

TEST_F(NamespaceTest, AHeldRemovedDirectoryTakesNoNewNames) {  // K.9, K.10
  const Ino d = make(root_ino, "d", dir());
  ASSERT_TRUE(space.hold(d, 1).ok());
  ASSERT_TRUE(space.rmdir(root_ino, "d", alice).ok());
  EXPECT_EQ(attr(d).nlink, 0u);
  EXPECT_EQ(space.make(d, "x", file(), alice).error, Error::no_entry);
  ASSERT_TRUE(space.release(d, 1).ok());
  EXPECT_FALSE(space.has(d));
}

// As the merged engine has it: it lies nowhere, and the directory it was in may be gone.
TEST_F(NamespaceTest, AboveAHeldRemovedDirectoryIsItself) {  // K.9
  const Ino above = make(root_ino, "above", dir());
  const Ino d = make(above, "d", dir());
  ASSERT_TRUE(space.hold(d, 1).ok());
  ASSERT_TRUE(space.rmdir(above, "d", alice).ok());
  const auto page = space.readdir(d, 1, 1);
  ASSERT_TRUE(page.ok());
  ASSERT_EQ(page.value.entries.size(), 1u);
  EXPECT_EQ(page.value.entries[0].attr.ino, d);
  EXPECT_EQ(page.value.entries[0].attr.nlink, 0u);
}

TEST_F(NamespaceTest, RenameOfTwoNamesOfOneInodeChangesNothing) {  // R.2
  const Ino f = make(root_ino, "f", file());
  ASSERT_TRUE(space.link(f, root_ino, "g", alice).ok());
  ASSERT_TRUE(space.rename(root_ino, "f", root_ino, "g", RenameFlag::none, alice).ok());
  EXPECT_EQ(space.lookup(root_ino, "f").value.ino, f);
  EXPECT_EQ(space.lookup(root_ino, "g").value.ino, f);
  EXPECT_EQ(attr(f).nlink, 2u);
  ASSERT_TRUE(space.rename(root_ino, "f", root_ino, "f", RenameFlag::none, alice).ok());
}

TEST_F(NamespaceTest, RenameReplacesByTheTypeRules) {  // R.3
  const Ino a = make(root_ino, "a", dir());
  const Ino empty = make(root_ino, "empty", dir());
  const Ino full = make(root_ino, "full", dir());
  make(full, "x", file());
  make(root_ino, "f", file());
  make(root_ino, "g", file());
  EXPECT_EQ(space.rename(root_ino, "a", root_ino, "full", RenameFlag::none, alice).error, Error::not_empty);
  EXPECT_EQ(space.rename(root_ino, "a", root_ino, "f", RenameFlag::none, alice).error, Error::not_directory);
  EXPECT_EQ(space.rename(root_ino, "f", root_ino, "a", RenameFlag::none, alice).error, Error::is_directory);
  EXPECT_EQ(attr(root_ino).nlink, 5u);
  ASSERT_TRUE(space.rename(root_ino, "a", root_ino, "empty", RenameFlag::none, alice).ok());
  EXPECT_EQ(space.lookup(root_ino, "empty").value.ino, a);
  EXPECT_FALSE(space.has(empty));
  EXPECT_EQ(attr(root_ino).nlink, 4u);
  const Ino g = space.lookup(root_ino, "g").value.ino;
  ASSERT_TRUE(space.rename(root_ino, "f", root_ino, "g", RenameFlag::none, alice).ok());
  EXPECT_FALSE(space.has(g));
  EXPECT_EQ(space.lookup(root_ino, "f").error, Error::no_entry);
}

TEST_F(NamespaceTest, ADirectoryNeverMovesIntoItselfOrBelow) {  // R.4
  const Ino a = make(root_ino, "a", dir());
  const Ino b = make(a, "b", dir());
  const Ino c = make(b, "c", dir());
  EXPECT_EQ(space.rename(root_ino, "a", a, "self", RenameFlag::none, alice).error, Error::invalid);
  EXPECT_EQ(space.rename(root_ino, "a", c, "deep", RenameFlag::none, alice).error, Error::invalid);
  EXPECT_EQ(space.rename(a, "b", root_ino, "a", RenameFlag::exchange, alice).error, Error::invalid);
  ASSERT_TRUE(space.rename(b, "c", root_ino, "c", RenameFlag::none, alice).ok());
  ASSERT_TRUE(space.rename(root_ino, "a", c, "a", RenameFlag::none, alice).ok());
  EXPECT_EQ(space.lookup(c, "a").value.ino, a);
}

TEST_F(NamespaceTest, RenameSetsTimesAndMovesALinkCount) {  // R.5
  const Ino from = make(root_ino, "from", dir());
  const Ino to = make(root_ino, "to", dir());
  const Ino moved = make(from, "d", dir());
  const int64_t t = tick();
  ASSERT_TRUE(space.rename(from, "d", to, "e", RenameFlag::none, alice).ok());
  EXPECT_EQ(attr(moved).ctime, t);
  for (const Ino parent : {from, to}) {
    EXPECT_EQ(attr(parent).mtime, t);
    EXPECT_EQ(attr(parent).ctime, t);
  }
  EXPECT_EQ(attr(from).nlink, 2u);
  EXPECT_EQ(attr(to).nlink, 3u);
  const auto dotdot = space.readdir(moved, 1, 1);
  ASSERT_TRUE(dotdot.ok());
  EXPECT_EQ(dotdot.value.entries.at(0).attr.ino, to);
}

TEST_F(NamespaceTest, RenameFlags) {  // R.6, R.7, R.8
  const Ino f = make(root_ino, "f", file());
  const Ino d = make(root_ino, "d", dir());
  const Ino sub = make(d, "sub", dir());
  EXPECT_EQ(space.rename(root_ino, "f", root_ino, "d", RenameFlag::noreplace, alice).error, Error::exists);
  EXPECT_EQ(space.rename(root_ino, "f", root_ino, "x", RenameFlag::exchange, alice).error, Error::no_entry);
  EXPECT_EQ(space.rename(root_ino, "f", root_ino, "x", RenameFlag::whiteout, alice).error, Error::invalid);
  ASSERT_TRUE(space.rename(root_ino, "f", d, "sub", RenameFlag::exchange, alice).ok());
  EXPECT_EQ(space.lookup(root_ino, "f").value.ino, sub);
  EXPECT_EQ(space.lookup(d, "sub").value.ino, f);
  EXPECT_EQ(attr(d).nlink, 2u);
  EXPECT_EQ(attr(root_ino).nlink, 4u);
  ASSERT_TRUE(space.rename(root_ino, "f", root_ino, "y", RenameFlag::noreplace, alice).ok());
  EXPECT_EQ(space.lookup(root_ino, "y").value.ino, sub);
}

TEST_F(NamespaceTest, InodeNumbersAreKeptThroughRenameAndNeverReused) {  // C.2
  const Ino f = make(root_ino, "f", file());
  ASSERT_TRUE(space.rename(root_ino, "f", root_ino, "g", RenameFlag::none, alice).ok());
  EXPECT_EQ(space.lookup(root_ino, "g").value.ino, f);
  ASSERT_TRUE(space.unlink(root_ino, "g", alice).ok());
  std::set<Ino> seen{root_ino, f};
  for (int i = 0; i < 20; ++i) {
    const Ino n = make(root_ino, "n" + std::to_string(i), file());
    EXPECT_TRUE(seen.insert(n).second);
    ASSERT_TRUE(space.unlink(root_ino, "n" + std::to_string(i), alice).ok());
  }
}

TEST_F(NamespaceTest, BlocksCountStoredData) {  // T.1
  const Ino f = make(root_ino, "f", file());
  ASSERT_TRUE(space.write(f, 1 << 20, piece(1000), 0, 1000, alice).ok());
  const Attr a = attr(f);
  EXPECT_EQ(a.size, (1u << 20) + 1000u);
  EXPECT_EQ(a.blocks, 2u);
}

TEST_F(NamespaceTest, OnlyTheOwnerChangesTheMode) {  // T.2
  const Ino f = make(root_ino, "f", file(0644));
  const SetAttr chmod{02755u, std::nullopt, std::nullopt, std::nullopt, {}, {}};
  EXPECT_EQ(space.setattr(f, chmod, bob).error, Error::not_permitted);
  const int64_t t = tick();
  const auto own = space.setattr(f, chmod, alice);
  ASSERT_TRUE(own.ok());
  EXPECT_EQ(own.value.mode, 02755u);
  EXPECT_EQ(own.value.ctime, t);
  // Alice is not in group 300, so a mode she sets there loses S_ISGID.
  ASSERT_TRUE(space.setattr(f, SetAttr{std::nullopt, std::nullopt, 300u, std::nullopt, {}, {}}, root).ok());
  EXPECT_EQ(space.setattr(f, chmod, alice).value.mode, 0755u);
  EXPECT_EQ(space.setattr(f, chmod, root).value.mode, 02755u);
}

TEST_F(NamespaceTest, OwnershipChangesFollowPrivilege) {  // T.3
  const Ino f = make(root_ino, "f", file(06755));
  const SetAttr to_bob{std::nullopt, bob.uid, std::nullopt, std::nullopt, {}, {}};
  EXPECT_EQ(space.setattr(f, to_bob, alice).error, Error::not_permitted);
  const SetAttr to_other_group{std::nullopt, std::nullopt, 999u, std::nullopt, {}, {}};
  EXPECT_EQ(space.setattr(f, to_other_group, alice).error, Error::not_permitted);
  const Caller member{alice.uid, alice.gid, {200}};
  const auto regrouped = space.setattr(f, SetAttr{std::nullopt, std::nullopt, 200u, std::nullopt, {}, {}}, member);
  ASSERT_TRUE(regrouped.ok());
  EXPECT_EQ(regrouped.value.gid, 200u);
  // Group-executable: both set-ID bits go.
  EXPECT_EQ(regrouped.value.mode, 0755u);

  const Ino g = make(root_ino, "g", file(06644));
  const auto kept = space.setattr(g, SetAttr{std::nullopt, std::nullopt, 200u, std::nullopt, {}, {}}, member);
  EXPECT_EQ(kept.value.mode, 02644u);
  const auto given = space.setattr(g, to_bob, root);
  ASSERT_TRUE(given.ok());
  EXPECT_EQ(given.value.uid, bob.uid);
  EXPECT_EQ(given.value.mode, 02644u);
}

TEST_F(NamespaceTest, SizeTruncatesOrAddsAHole) {  // T.4, D.4
  const Ino f = make(root_ino, "f", file());
  ASSERT_TRUE(space.write(f, 0, piece(100), 0, 100, alice).ok());
  const int64_t t = tick();
  const auto shorter = space.setattr(f, SetAttr{std::nullopt, std::nullopt, std::nullopt, 40u, {}, {}}, alice);
  ASSERT_TRUE(shorter.ok());
  EXPECT_EQ(shorter.value.size, 40u);
  EXPECT_EQ(shorter.value.mtime, t);
  EXPECT_EQ(shorter.value.ctime, t);
  const auto longer = space.setattr(f, SetAttr{std::nullopt, std::nullopt, std::nullopt, 4096u, {}, {}}, alice);
  ASSERT_TRUE(longer.ok());
  EXPECT_EQ(longer.value.size, 4096u);
  const auto segments = space.extents(f, 0, 4096).value.read(0, 4096);
  ASSERT_EQ(segments.size(), 2u);
  EXPECT_TRUE(segments[1].hole());
  EXPECT_EQ(segments[1].offset, 40u);

  const Ino d = make(root_ino, "d", dir());
  const SetAttr any_size{std::nullopt, std::nullopt, std::nullopt, 1u, {}, {}};
  EXPECT_EQ(space.setattr(d, any_size, alice).error, Error::is_directory);
  EXPECT_EQ(space.setattr(make(root_ino, "l", symlink("x")), any_size, alice).error, Error::invalid);
  const SetAttr too_big{std::nullopt, std::nullopt, std::nullopt, data::max_file_size + 1, {}, {}};
  EXPECT_EQ(space.setattr(f, too_big, alice).error, Error::file_too_big);
  EXPECT_EQ(attr(f).size, 4096u);
}

TEST_F(NamespaceTest, TimesAreSetAsGivenOrNow) {  // T.5
  const Ino f = make(root_ino, "f", file(0666));
  const int64_t t = tick();
  const SetAttr given{std::nullopt, std::nullopt, std::nullopt, std::nullopt, TimeSet{TimeSet::Kind::given, -5}, {}};
  const auto set = space.setattr(f, given, alice);
  ASSERT_TRUE(set.ok());
  EXPECT_EQ(set.value.atime, -5);
  EXPECT_LT(set.value.mtime, t);
  EXPECT_EQ(set.value.ctime, t);

  const SetAttr now{std::nullopt, std::nullopt, std::nullopt, std::nullopt, TimeSet{TimeSet::Kind::now, 0}, TimeSet{TimeSet::Kind::now, 0}};
  EXPECT_EQ(space.setattr(f, given, bob).error, Error::not_permitted);
  const int64_t later = tick();
  const auto writable = space.setattr(f, now, bob);
  ASSERT_TRUE(writable.ok());
  EXPECT_EQ(writable.value.atime, later);
  EXPECT_EQ(writable.value.mtime, later);
  const Ino closed = make(root_ino, "closed", file(0644));
  EXPECT_EQ(space.setattr(closed, now, bob).error, Error::access);
}

TEST(NamespaceRelatime, AReadMovesAnAtimeNotLaterThanAChangeOrADayOld) {  // T.6
  constexpr int64_t day = int64_t{24} * 3600 * 1'000'000'000;
  Attr seen;
  seen.atime = 100;
  seen.mtime = seen.ctime = 99;
  EXPECT_FALSE(meta::read_moves_atime(seen, 101));
  EXPECT_FALSE(meta::read_moves_atime(seen, 100 + day - 1));
  EXPECT_TRUE(meta::read_moves_atime(seen, 100 + day));
  seen.mtime = 100;
  EXPECT_TRUE(meta::read_moves_atime(seen, 101));
  seen.mtime = 99;
  seen.ctime = 100;
  EXPECT_TRUE(meta::read_moves_atime(seen, 101));
  // A clock behind the atime moves nothing, and times at the ends of the range are compared, not wrapped.
  seen.ctime = 99;
  EXPECT_FALSE(meta::read_moves_atime(seen, 50));
  seen.atime = std::numeric_limits<int64_t>::max();
  EXPECT_FALSE(meta::read_moves_atime(seen, -100));
  seen.atime = std::numeric_limits<int64_t>::min() + 1;
  seen.mtime = seen.ctime = std::numeric_limits<int64_t>::min();
  EXPECT_TRUE(meta::read_moves_atime(seen, 100));
}

TEST_F(NamespaceTest, AReadNotedMovesTheAtimeAndNothingElse) {  // T.6
  const Ino f = make(root_ino, "f", file());
  const Attr made = attr(f);
  const int64_t first = tick();
  ASSERT_TRUE(space.note_read(f).ok());
  Attr moved = made;
  moved.atime = first;
  EXPECT_EQ(attr(f), moved);
  // Later than every change and young: it stays.
  tick();
  ASSERT_TRUE(space.note_read(f).ok());
  EXPECT_EQ(attr(f), moved);
  // A change since: the next read moves it.
  SetAttr mode;
  mode.mode = 0600;
  tick();
  ASSERT_TRUE(space.setattr(f, mode, alice).ok());
  const int64_t again = tick();
  ASSERT_TRUE(space.note_read(f).ok());
  EXPECT_EQ(attr(f).atime, again);
  EXPECT_LT(attr(f).ctime, again);
  EXPECT_EQ(space.note_read(f + 1000).error, Error::stale);
}

TEST_F(NamespaceTest, AListingGivesEveryEntryOnceAcrossPages) {  // L.1, L.3
  const Ino d = make(root_ino, "d", dir());
  for (int i = 0; i < 9; ++i) make(d, "f" + std::to_string(i), file());
  make(d, "sub", dir());
  const auto names = listing(d);
  EXPECT_EQ(names.size(), 12u);
  EXPECT_TRUE(names.count(".") == 1 && names.count("..") == 1 && names.count("sub") == 1);

  const auto page = space.readdir(d, 0, 100);
  ASSERT_TRUE(page.ok());
  EXPECT_TRUE(page.value.end);
  EXPECT_EQ(page.value.entries.at(0).attr.ino, d);
  EXPECT_EQ(page.value.entries.at(1).attr.ino, root_ino);
  for (const auto& entry : page.value.entries) {
    if (entry.name == "sub") {
      EXPECT_EQ(entry.attr.type, Type::directory);
    }
    if (entry.name == "f0") {
      EXPECT_EQ(entry.attr.type, Type::regular);
    }
  }
  EXPECT_EQ(space.readdir(d, 0, 0).error, Error::invalid);
  EXPECT_EQ(space.readdir(make(root_ino, "file", file()), 0, 10).error, Error::not_directory);
}

TEST_F(NamespaceTest, ACookieStaysValidWhileTheDirectoryChanges) {  // L.1, L.2
  const Ino d = make(root_ino, "d", dir());
  for (int i = 0; i < 6; ++i) make(d, "f" + std::to_string(i), file());
  const auto first = space.readdir(d, 0, 4);
  ASSERT_TRUE(first.ok());
  ASSERT_EQ(first.value.entries.size(), 4u);
  const uint64_t resume = first.value.entries.back().cookie;
  const std::string last = first.value.entries.back().name;
  // The entry the cookie names goes, one already listed goes, and one is added.
  ASSERT_TRUE(space.unlink(d, last, alice).ok());
  ASSERT_TRUE(space.unlink(d, first.value.entries[2].name, alice).ok());
  make(d, "late", file());
  std::set<std::string> rest;
  uint64_t after = resume;
  for (;;) {
    const auto page = space.readdir(d, after, 2);
    ASSERT_TRUE(page.ok());
    for (const auto& entry : page.value.entries) {
      EXPECT_TRUE(rest.insert(entry.name).second);
      after = entry.cookie;
    }
    if (page.value.end) break;
  }
  EXPECT_EQ(rest, (std::set<std::string>{"f2", "f3", "f4", "f5", "late"}));
}

TEST_F(NamespaceTest, AnAclAndTheModeAreKeptTogether) {  // X.6, X.7, T.5
  const auto acl = [](uint16_t owner, uint16_t mask, uint16_t other) {
    return test::acl_value({{Acl::Tag::owner, owner}, {Acl::Tag::user, 6, 4242}, {Acl::Tag::group, 5}, {Acl::Tag::mask, mask}, {Acl::Tag::other, other}});
  };
  const Caller named{4242, 4242, {}};
  const Ino f = make(root_ino, "f", file());
  SetAttr touch;
  touch.atime.kind = touch.mtime.kind = TimeSet::Kind::now;
  SetAttr chmod;
  chmod.mode = 0600;
  ASSERT_TRUE(space.setattr(f, chmod, alice).ok());
  EXPECT_EQ(space.setattr(f, touch, named).error, Error::access);
  EXPECT_EQ(space.setxattr(f, acl_access_name, acl(7, 6, 1), XattrFlag::either, named).error, Error::not_permitted);
  EXPECT_EQ(space.setxattr(f, acl_access_name, data::Bytes{3}, XattrFlag::either, alice).error, Error::invalid);
  EXPECT_EQ(space.setxattr(f, acl_default_name, acl(7, 6, 1), XattrFlag::either, alice).error, Error::access);
  ASSERT_TRUE(space.setxattr(f, acl_access_name, acl(7, 6, 1), XattrFlag::either, alice).ok());
  EXPECT_EQ(space.getattr(f).value.mode, 0761u);
  EXPECT_TRUE(space.setattr(f, touch, named).ok());
  chmod.mode = 0640;
  ASSERT_TRUE(space.setattr(f, chmod, alice).ok());
  EXPECT_EQ(space.getxattr(f, acl_access_name, alice).value, acl(6, 4, 0));
  EXPECT_EQ(space.setattr(f, touch, named).error, Error::access);

  EXPECT_EQ(space.removexattr(f, acl_access_name, named).error, Error::not_permitted);
  EXPECT_TRUE(space.removexattr(f, acl_access_name, alice).ok());
  EXPECT_TRUE(space.removexattr(f, acl_access_name, alice).ok());
  EXPECT_EQ(space.getxattr(f, acl_access_name, alice).error, Error::no_data);
  EXPECT_EQ(space.getattr(f).value.mode, 0640u);
  // One that says no more than a mode is kept as the mode.
  const auto plain = test::acl_value({{Acl::Tag::owner, 6}, {Acl::Tag::group, 0}, {Acl::Tag::other, 4}});
  ASSERT_TRUE(space.setxattr(f, acl_access_name, plain, XattrFlag::either, alice).ok());
  EXPECT_EQ(space.getattr(f).value.mode, 0604u);
  EXPECT_TRUE(space.listxattr(f, alice).value.empty());
}

TEST_F(NamespaceTest, ADefaultAclIsInheritedAndElseTheUmaskIsTaken) {  // K.3
  const NewNode asked{Type::regular, 0666, 0, {}, 027};
  const NewNode asked_dir{Type::directory, 0777, 0, {}, 027};
  const Ino d = make(root_ino, "d", asked_dir);
  EXPECT_EQ(space.getattr(d).value.mode, 0750u);
  EXPECT_EQ(space.getattr(make(d, "before", asked)).value.mode, 0640u);

  const auto acl = [](uint16_t owner, uint16_t mask, uint16_t other) {
    return test::acl_value({{Acl::Tag::owner, owner}, {Acl::Tag::user, 6, 4242}, {Acl::Tag::group, 5}, {Acl::Tag::mask, mask}, {Acl::Tag::other, other}});
  };
  ASSERT_TRUE(space.setxattr(d, acl_default_name, acl(7, 7, 5), XattrFlag::either, alice).ok());
  EXPECT_EQ(space.getattr(d).value.mode, 0750u);
  const Ino f = make(d, "f", asked);
  EXPECT_EQ(space.getattr(f).value.mode, 0664u);
  EXPECT_EQ(space.getxattr(f, acl_access_name, alice).value, acl(6, 6, 4));
  EXPECT_EQ(space.getxattr(f, acl_default_name, alice).error, Error::no_data);
  const Ino sub = make(d, "sub", asked_dir);
  EXPECT_EQ(space.getattr(sub).value.mode, 0775u);
  EXPECT_EQ(space.getxattr(sub, acl_access_name, alice).value, acl(7, 7, 5));
  EXPECT_EQ(space.getxattr(sub, acl_default_name, alice).value, acl(7, 7, 5));
  const Ino l = make(d, "l", symlink("x"));
  EXPECT_TRUE(space.listxattr(l, alice).value.empty());
}

TEST_F(NamespaceTest, ExtendedAttributesAreHeldByTheirNamespaces) {  // X.1, X.2
  const Ino f = make(root_ino, "f", file());
  const Ino l = make(root_ino, "l", symlink("x"));
  EXPECT_TRUE(space.setxattr(f, "user.a", data::Bytes{1}, XattrFlag::either, alice).ok());
  EXPECT_TRUE(space.setxattr(f, "security.selinux", data::Bytes{2}, XattrFlag::either, alice).ok());
  const auto acl = test::acl_value({{Acl::Tag::owner, 6}, {Acl::Tag::group, 4}, {Acl::Tag::mask, 4}, {Acl::Tag::other, 0}});
  EXPECT_TRUE(space.setxattr(f, "system.posix_acl_access", acl, XattrFlag::either, alice).ok());
  EXPECT_EQ(space.setxattr(l, "system.posix_acl_access", acl, XattrFlag::either, alice).error, Error::not_supported);
  EXPECT_EQ(space.setxattr(f, "trusted.t", data::Bytes{4}, XattrFlag::either, alice).error, Error::not_permitted);
  EXPECT_TRUE(space.setxattr(f, "trusted.t", data::Bytes{4}, XattrFlag::either, root).ok());
  EXPECT_EQ(space.setxattr(f, "other.x", data::Bytes{5}, XattrFlag::either, alice).error, Error::not_supported);
  EXPECT_EQ(space.setxattr(l, "user.a", data::Bytes{6}, XattrFlag::either, alice).error, Error::not_permitted);
  EXPECT_EQ(space.setxattr(f, "user." + std::string(251, 'n'), data::Bytes{}, XattrFlag::either, alice).error, Error::range);
  EXPECT_EQ(space.setxattr(f, "user.big", data::Bytes(65537, 0), XattrFlag::either, alice).error, Error::too_big);
  EXPECT_TRUE(space.setxattr(f, "user.max", data::Bytes(65536, 0), XattrFlag::either, alice).ok());

  const auto unprivileged = space.listxattr(f, alice).value;
  EXPECT_EQ(std::set<std::string>(unprivileged.begin(), unprivileged.end()),
            (std::set<std::string>{"user.a", "user.max", "security.selinux", "system.posix_acl_access"}));
  EXPECT_EQ(space.listxattr(f, root).value.size(), 5u);
  EXPECT_EQ(space.getxattr(f, "trusted.t", alice).error, Error::no_data);
  EXPECT_EQ(space.getxattr(f, "trusted.t", root).value, (data::Bytes{4}));
}

// Part 1: a listing returns at most xattr_list_max bytes of names, each with its NUL, counting only
// the names the caller may see; past it the listing is too big and every attribute still reads.
TEST_F(NamespaceTest, AListingPastTheKernelsBoundIsTooBig) {
  const Ino f = make(root_ino, "f", file());
  const auto long_name = [](size_t i) {
    std::string name = "user." + std::to_string(i) + ".";
    return name + std::string(ath::meta::xattr_name_max - name.size(), 'n');
  };
  for (size_t i = 0; i < 256; ++i) ASSERT_TRUE(space.setxattr(f, long_name(i), data::Bytes{1}, XattrFlag::create, alice).ok()) << i;
  ASSERT_TRUE(space.setxattr(f, "trusted.t", data::Bytes{1}, XattrFlag::create, root).ok());
  const auto listed = space.listxattr(f, alice);
  ASSERT_TRUE(listed.ok());
  EXPECT_EQ(listed.value.size(), 256u);
  EXPECT_EQ(space.listxattr(f, root).error, Error::too_big);
  ASSERT_TRUE(space.setxattr(f, "user.x", data::Bytes{2}, XattrFlag::create, alice).ok());
  EXPECT_EQ(space.listxattr(f, alice).error, Error::too_big);
  EXPECT_EQ(space.getxattr(f, "user.x", alice).value, (data::Bytes{2}));
}

TEST_F(NamespaceTest, CreateAndReplaceFlagsAndCtime) {  // X.3, X.5
  const Ino f = make(root_ino, "f", file());
  EXPECT_EQ(space.getxattr(f, "user.a", alice).error, Error::no_data);
  EXPECT_EQ(space.setxattr(f, "user.a", data::Bytes{1}, XattrFlag::replace, alice).error, Error::no_data);
  const int64_t t = tick();
  ASSERT_TRUE(space.setxattr(f, "user.a", data::Bytes{1}, XattrFlag::create, alice).ok());
  EXPECT_EQ(attr(f).ctime, t);
  EXPECT_EQ(space.setxattr(f, "user.a", data::Bytes{2}, XattrFlag::create, alice).error, Error::exists);
  ASSERT_TRUE(space.setxattr(f, "user.a", data::Bytes{3}, XattrFlag::replace, alice).ok());
  EXPECT_EQ(space.getxattr(f, "user.a", alice).value, (data::Bytes{3}));
  const int64_t later = tick();
  ASSERT_TRUE(space.removexattr(f, "user.a", alice).ok());
  EXPECT_EQ(attr(f).ctime, later);
  EXPECT_EQ(space.removexattr(f, "user.a", alice).error, Error::no_data);
}

TEST_F(NamespaceTest, AWriteExtendsAndClearsTheSetIdBits) {  // D.5, D.6
  const Ino f = make(root_ino, "f", file(06755));
  const int64_t t = tick();
  const auto written = space.write(f, 100, piece(50), 10, 20, alice);
  ASSERT_TRUE(written.ok());
  EXPECT_EQ(written.value.size, 120u);
  EXPECT_EQ(written.value.mtime, t);
  EXPECT_EQ(written.value.ctime, t);
  EXPECT_EQ(written.value.mode, 0755u);
  const auto segments = space.extents(f, 0, 120).value.read(0, 120);
  ASSERT_EQ(segments.size(), 2u);
  EXPECT_TRUE(segments[0].hole());
  EXPECT_EQ(segments[1].piece_offset, 10u);

  EXPECT_EQ(space.write(f, 0, piece(5), 3, 3, alice).error, Error::invalid);
  EXPECT_EQ(space.write(f, 0, piece(5), 0, 0, alice).error, Error::invalid);
  EXPECT_EQ(space.write(f, data::max_file_size, piece(5), 0, 1, alice).error, Error::file_too_big);
  EXPECT_EQ(space.write(make(root_ino, "d", dir()), 0, piece(5), 0, 5, alice).error, Error::is_directory);
  ASSERT_TRUE(space.setattr(f, SetAttr{06755u, std::nullopt, std::nullopt, std::nullopt, {}, {}}, alice).ok());
  EXPECT_EQ(space.write(f, 0, piece(5), 0, 5, root).value.mode, 06755u);
}

TEST_F(NamespaceTest, APunchLeavesZerosAndKeepsTheSize) {  // D.9
  const Ino f = make(root_ino, "f", file());
  ASSERT_TRUE(space.write(f, 0, piece(100), 0, 100, alice).ok());
  const auto punched = space.punch(f, 10, 20, alice);
  ASSERT_TRUE(punched.ok());
  EXPECT_EQ(punched.value.size, 100u);
  const auto segments = space.extents(f, 0, 100).value.read(0, 100);
  ASSERT_EQ(segments.size(), 3u);
  EXPECT_TRUE(segments[1].hole());
  EXPECT_EQ(space.punch(f, 0, 0, alice).error, Error::invalid);
}

TEST_F(NamespaceTest, ExtentsAnswerTheRangeAskedCutToTheLongestAnswer) {
  const Ino f = make(root_ino, "f", file());
  ASSERT_TRUE(space.write(f, 0, piece(100), 0, 100, alice).ok());
  ASSERT_TRUE(space.write(f, 200, piece(100, 2), 0, 100, alice).ok());
  ASSERT_TRUE(space.write(f, extents_range_max + 50, piece(10, 3), 0, 10, alice).ok());
  // Mid-extent at each end: both whole.
  const auto both = space.extents(f, 50, 200);
  ASSERT_TRUE(both.ok());
  EXPECT_EQ(both.value.size, extents_range_max + 60);
  ASSERT_EQ(both.value.extents.size(), 2u);
  EXPECT_EQ(both.value.extents[0].offset, 0u);
  EXPECT_EQ(both.value.extents[1].offset, 200u);
  // A hole alone holds none.
  EXPECT_TRUE(space.extents(f, 100, 100).value.extents.empty());
  // A range past the longest answer is cut: the far extent is not in it.
  EXPECT_EQ(space.extents(f, 0, uint64_t{1} << 40).value.extents.size(), 2u);
  EXPECT_EQ(space.extents(f, extents_range_max, 100).value.extents.size(), 1u);
  EXPECT_EQ(space.extents(root_ino, 0, 1).error, Error::is_directory);
}

TEST_F(NamespaceTest, DataAndHolesAreSought) {  // D.10
  const Ino f = make(root_ino, "f", file());
  EXPECT_EQ(space.seek(f, 0, Seek::hole).error, Error::no_address);
  ASSERT_TRUE(space.write(f, 10, piece(100), 0, 10, alice).ok());
  ASSERT_TRUE(space.write(f, 20, piece(100, 2), 0, 10, alice).ok());
  EXPECT_EQ(space.seek(f, 0, Seek::data).value, (Sought{10, true}));
  EXPECT_EQ(space.seek(f, 15, Seek::data).value, (Sought{15, true}));
  EXPECT_EQ(space.seek(f, 0, Seek::hole).value, (Sought{0, true}));
  EXPECT_EQ(space.seek(f, 10, Seek::hole).value, (Sought{30, true}));
  EXPECT_EQ(space.seek(f, 30, Seek::data).error, Error::no_address);
  EXPECT_EQ(space.seek(f, 30, Seek::hole).error, Error::no_address);
  SetAttr longer;
  longer.size = 40;
  ASSERT_TRUE(space.setattr(f, longer, alice).ok());
  EXPECT_EQ(space.seek(f, 30, Seek::data).error, Error::no_address);
  EXPECT_EQ(space.seek(f, 35, Seek::hole).value, (Sought{35, true}));
  EXPECT_EQ(space.seek(root_ino, 0, Seek::data).error, Error::is_directory);
  EXPECT_EQ(space.seek(999, 0, Seek::data).error, Error::stale);
}

TEST_F(NamespaceTest, StatfsCountsInodesAndStoredBytes) {  // F.1
  const Ino f = make(root_ino, "f", file());
  make(root_ino, "d", dir());
  ASSERT_TRUE(space.write(f, 0, piece(300), 0, 300, alice).ok());
  ASSERT_TRUE(space.write(f, 1000, piece(200, 2), 0, 200, alice).ok());
  const auto usage = space.statfs();
  EXPECT_EQ(usage.inodes, 3u);
  EXPECT_EQ(usage.bytes, 500u);
  EXPECT_EQ(usage.max_name, 255u);
}

TEST(NamespaceLimits, ASettableLimitTakesPosixsLeastToItsMost) {  // M.26, Part 1
  EXPECT_FALSE(meta::limits_fault(meta::Limits{}).has_value());
  EXPECT_FALSE(meta::limits_fault(meta::Limits{14, 255, 1, 8}).has_value());
  EXPECT_FALSE(meta::limits_fault(meta::Limits{255, 4095, 65536, 0xffffffff}).has_value());
  EXPECT_TRUE(meta::limits_fault(meta::Limits{13, 4095, 65536, 65000}).has_value());
  EXPECT_TRUE(meta::limits_fault(meta::Limits{256, 4095, 65536, 65000}).has_value());
  EXPECT_TRUE(meta::limits_fault(meta::Limits{255, 254, 65536, 65000}).has_value());
  EXPECT_TRUE(meta::limits_fault(meta::Limits{255, 4096, 65536, 65000}).has_value());
  EXPECT_TRUE(meta::limits_fault(meta::Limits{255, 4095, 0, 65000}).has_value());
  EXPECT_TRUE(meta::limits_fault(meta::Limits{255, 4095, 65537, 65000}).has_value());
  EXPECT_TRUE(meta::limits_fault(meta::Limits{255, 4095, 65536, 7}).has_value());
}

// A filesystem at every settable limit's least.
class NamespaceLeastLimitsTest : public ::testing::Test {
 protected:
  NamespaceLeastLimitsTest() : space(wall, meta::Namespace::Root{0, 0, 0777}, meta::Limits{14, 255, 1, 8}) {}

  WallFake wall;
  meta::Namespace space;
};

TEST_F(NamespaceLeastLimitsTest, ANamePastTheFilesystemsLimitIsTooLong) {  // C.1, M.26, F.1
  EXPECT_TRUE(space.make(root_ino, std::string(14, 'n'), file(), alice).ok());
  EXPECT_EQ(space.make(root_ino, std::string(15, 'n'), file(), alice).error, Error::name_too_long);
  EXPECT_EQ(space.lookup(root_ino, std::string(15, 'n')).error, Error::name_too_long);
  EXPECT_EQ(space.statfs().max_name, 14u);
}

TEST_F(NamespaceLeastLimitsTest, ATargetPastTheFilesystemsLimitIsTooLong) {  // K.6, M.26
  EXPECT_TRUE(space.make(root_ino, "a", symlink(std::string(255, 't')), alice).ok());
  EXPECT_EQ(space.make(root_ino, "b", symlink(std::string(256, 't')), alice).error, Error::name_too_long);
}

TEST_F(NamespaceLeastLimitsTest, AValuePastTheFilesystemsLimitIsTooBig) {  // X.3, M.26
  const auto f = space.make(root_ino, "f", file(), alice);
  ASSERT_TRUE(f.ok());
  EXPECT_TRUE(space.setxattr(f.value.ino, "user.a", data::Bytes{1}, XattrFlag::either, alice).ok());
  EXPECT_EQ(space.setxattr(f.value.ino, "user.b", data::Bytes{1, 2}, XattrFlag::either, alice).error, Error::too_big);
}

TEST_F(NamespaceLeastLimitsTest, ALinkPastTheFilesystemsLimitIsRefused) {  // K.7, M.26
  const auto f = space.make(root_ino, "f", file(), alice);
  ASSERT_TRUE(f.ok());
  for (int i = 1; i < 8; ++i) ASSERT_TRUE(space.link(f.value.ino, root_ino, "l" + std::to_string(i), alice).ok()) << i;
  EXPECT_EQ(space.link(f.value.ino, root_ino, "l8", alice).error, Error::too_many_links);
  // A directory's links are its two and one per subdirectory.
  const auto d = space.make(root_ino, "d", dir(), alice);
  ASSERT_TRUE(d.ok());
  for (int i = 0; i < 6; ++i) ASSERT_TRUE(space.make(d.value.ino, "s" + std::to_string(i), dir(), alice).ok()) << i;
  EXPECT_EQ(space.make(d.value.ino, "s6", dir(), alice).error, Error::too_many_links);
}

TEST(NamespaceRaisedLimits, ALinkCountPastTheDefaultIsHonoured) {  // K.7, M.26
  WallFake wall;
  meta::Namespace space(wall, meta::Namespace::Root{0, 0, 0777}, meta::Limits{255, 4095, 65536, meta::link_max + 1});
  const auto f = space.make(root_ino, "f", file(), alice);
  ASSERT_TRUE(f.ok());
  for (uint32_t i = 1; i <= meta::link_max; ++i) ASSERT_TRUE(space.link(f.value.ino, root_ino, "l" + std::to_string(i), alice).ok()) << i;
  EXPECT_EQ(space.getattr(f.value.ino).value.nlink, meta::link_max + 1);
  EXPECT_EQ(space.link(f.value.ino, root_ino, "past", alice).error, Error::too_many_links);
}

}  // namespace
}  // namespace ath::test
