//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// The merged engine's change (ath/merged/edit.h, ath/merged/mutation.h), against
// docs/operations.md and decisions 21, 29 and 30:
// - K.1 to K.10, R.1 to R.9, T.1 to T.5, X.1 to X.7, D.5, D.9, L.1 to L.3 as the merged engine
//   decides them: a directory has one name and link to one gives not_permitted; a file's further
//   name is an entry under a number drawn as a file's is, listed and paged under it, and its
//   nlink counts its names; unlink and rename take one name, the first leaving the record
//   unnamed while others stand, and the file goes with its last (M.14, M.18, decision 66);
//   atime is mtime (M.19); a directory's nlink is 2 and its subdirectories, its size its entries;
// - a refused operation changes nothing;
// - a file is numbered by the node's prefix and a drawn counter, drawn again past a number held, 0
//   or the top kept clear, and bounded; a node without a prefix makes no file (decisions 29, 50);
// - a made file's birth is its make's stamp and never moves (decision 51);
// - decision 52: a file's generation is its birth, mixed, never 0, and kept across its changes; a
//   ref naming another generation is refused stale by every operation and changes nothing, and one
//   naming 0 or the file's own generation is decided as a bare number is;
// - a listing's cookie is the inode number and 2, so it survives changes to the directory (L.1);
// - the name stamp moves on make and rename, the content stamp on make and on the file's own
//   changes, and a directory's entries leave its stamps alone (decision 21);
// - a removed file leaves no name, listing or conflict, and is handed over whole (K.9);
// - decision 40: a file holding more than held_extents_max extents keys them, one entry under
//   (inode, end) each; a keyed write, punch or truncate reads and changes only its range's entries
//   and its neighbours', and answers as the same change to one whole map would; growing a keyed
//   file changes its record alone; unlink leaves its entries for collection (decision 41);
// - M.7b: an append goes at the end and answers its group; a keyed one changes one entry, and a change
//   inside a keyed file's appends answers as the same to its ranges whole;
// - decision 88: a keyed write sent again answers as the same to its ranges whole; one with nothing
//   left to lay is done and changes nothing, and one whose fate cannot be told is io and changes nothing;
// - decision 45: the volume's record is written once, never over another, and read back;
// - decision 82 (M.28): the volume's placement is written with it, whole, as no change's;
// - M.26: every operation is judged by the limits in the volume's record, the defaults before it;
// - a mutation's delta, applied to its parent, gives the head the mutation made; its claims name
//   the pieces its writes lay.
// - M.22: a change past what a delta carries commits whole, with no delta, never refused.
// - M.27: a file holds attributes without a count or total bound, each an entry of its own that a
//   change alone rewrites; a listing past XATTR_LIST_MAX bytes is too_big; a number holding an
//   unlinked file's content entries is drawn again (M.18, M.25).

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

#include "ath/merged/edit.h"
#include "ath/merged/mutation.h"
#include "ath/meta/acl.h"
#include "ath/test/acl_values.h"
#include "ath/test/fakes/merged_fakes.h"

namespace ath::merged {
namespace {

using dagda::heads::MemoryTreeNodeStore;
using meta::Attr;
using meta::Caller;
using meta::Error;
using meta::NewNode;
using meta::RenameFlag;
using meta::root_ino;
using meta::Type;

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

meta::SetAttr set_mode(uint32_t mode) {
  meta::SetAttr out;
  out.mode = mode;
  return out;
}
meta::SetAttr set_uid(uint32_t uid) {
  meta::SetAttr out;
  out.uid = uid;
  return out;
}
meta::SetAttr set_gid(uint32_t gid) {
  meta::SetAttr out;
  out.gid = gid;
  return out;
}
meta::SetAttr set_size(uint64_t size) {
  meta::SetAttr out;
  out.size = size;
  return out;
}

NewNode regular(uint32_t mode = 0644) { return NewNode{Type::regular, mode, 0, {}}; }
NewNode directory(uint32_t mode = 0755) { return NewNode{Type::directory, mode, 0, {}}; }

const Caller owner{501, 20, {}};
const Caller stranger{502, 30, {}};
const Caller superuser{0, 0, {}};

class MergedEditTest : public ::testing::Test {
 protected:
  MergedEditTest() {
    Edit first = edit();
    EXPECT_TRUE(first.found(Edit::Root{0, 0, 0777}).ok());
    keep(first);
  }

  // A change on the tree as it stands, by node 1 with prefix 1 unless said.
  Edit edit(Prefix prefix = 1) {
    ++_time;
    ++_sequence;
    return Edit(tree, root, store, last_stamp(), prefix, draws.draw());
  }
  // The stamp of the change last made.
  Stamp last_stamp() const { return stamp(_time, 1, _sequence); }

  // Commits a change: its set on the tree.
  void keep(const Edit& change) {
    if (!change.changes().empty()) root = tree.update(root ? *root : tree.build({}, store), store, change.changes());
    for (const auto& gone : change.removed()) removed.push_back(gone);
  }

  template <class Operation>
  auto run(Operation operation) {
    Edit change = edit();
    auto reply = operation(change);
    keep(change);
    return reply;
  }

  Attr make(Ino parent, const std::string& name, const NewNode& made, const Caller& caller = owner) {
    const auto reply = run([&](Edit& e) { return e.make(parent, name, made, caller); });
    EXPECT_TRUE(reply.ok()) << meta::error_name(reply.error);
    return reply.value;
  }

  Attr attr(Ino ino) {
    const auto reply = edit().getattr(ino);
    EXPECT_TRUE(reply.ok()) << meta::error_name(reply.error);
    return reply.value;
  }

  FileRecord record(Ino ino) {
    const auto found = tree.lookup(*root, file_key(ino), store);
    EXPECT_TRUE(found.has_value());
    return found ? std::get<FileRecord>(*found) : FileRecord{};
  }

  bool has(const std::string& key) { return tree.lookup(*root, key, store, false).has_value(); }

  std::vector<std::string> names(Ino dir) {
    std::vector<std::string> out;
    uint64_t after = 0;
    for (;;) {
      const auto page = edit().readdir(dir, after, 2);
      EXPECT_TRUE(page.ok());
      for (const auto& entry : page.value.entries) {
        out.push_back(entry.name);
        after = entry.cookie;
      }
      if (page.value.end) return out;
    }
  }

  const Values values;
  const Tree tree{values, tree_form()};
  MemoryTreeNodeStore store;
  std::optional<ObjectId> root;
  test::DrawFake draws{7};
  std::vector<FileRecord> removed;

 private:
  int64_t _time = 1000;
  uint64_t _sequence = 0;
};

TEST_F(MergedEditTest, FoundingMakesTheRootOnce) {
  const Attr r = attr(root_ino);
  EXPECT_EQ(r.type, Type::directory);
  EXPECT_EQ(r.mode, 0777u);
  EXPECT_EQ(r.nlink, 2u);
  EXPECT_EQ(r.size, 0u);
  EXPECT_EQ(edit().found(Edit::Root{}).error, Error::exists);
}

TEST_F(MergedEditTest, TheVolumeRecordIsWrittenOnceAndReadBack) {
  // Decision 45: none before founding writes it; one, once; nothing out of its bounds.
  EXPECT_EQ(edit().volume().error, Error::no_entry);
  EXPECT_EQ(run([](Edit& e) { return e.found_volume(Volume{3}); }).error, Error::invalid);
  EXPECT_FALSE(has(volume_key()));
  EXPECT_TRUE(run([](Edit& e) { return e.found_volume(Volume{1 << 20}); }).ok());
  EXPECT_EQ(run([](Edit& e) { return e.found_volume(Volume{64 << 10}); }).error, Error::exists);
  const auto volume = edit().volume();
  ASSERT_TRUE(volume.ok());
  EXPECT_EQ(volume.value.extent_size, uint64_t{1} << 20);
}

TEST_F(MergedEditTest, FoundingAVolumePlacesItsMetadataWhole) {  // Decision 82, M.28
  EXPECT_EQ(run([](Edit& e) { return e.found_volume(Volume{3}); }).error, Error::invalid);
  EXPECT_FALSE(has(placement_key()));
  Edit founding = edit();
  ASSERT_TRUE(founding.found_volume(Volume{1 << 20}).ok());
  // Whole on every node, three copies were it spread, and no change stood on.
  const auto written = founding.changes().find(placement_key());
  ASSERT_NE(written, founding.changes().end());
  EXPECT_EQ(written->second, std::optional<Item>(Placement{Placement::State::whole, 3, {}}));
}

// A capability for `root`, which nobody has issued.
CapabilityEntry capability_for(const meta::InodeRef& root) {
  CapabilityEntry entry;
  entry.certificate.fill(7);
  entry.root = root;
  entry.expires_ms = 5000;
  return entry;
}

TEST_F(MergedEditTest, ACapabilityIsIssuedOnceAsTheChangesOwn) {  // M.41
  const CapabilityKey id{1};
  EXPECT_EQ(edit().capability(id).error, Error::no_entry);
  const Attr dir = make(root_ino, "d", directory());
  auto entry = capability_for({dir.ino, dir.generation});
  // Neither is the asker's to say.
  entry.issued = stamp(1, 9, 9);
  entry.revoked = true;
  EXPECT_TRUE(run([&](Edit& e) { return e.issue_capability(id, entry); }).ok());
  entry.issued = last_stamp();
  entry.revoked = false;
  const auto held = edit().capability(id);
  ASSERT_TRUE(held.ok()) << meta::error_name(held.error);
  EXPECT_EQ(held.value, entry);
  // Other terms are another capability.
  auto wider = entry;
  wider.expires_ms = 9000;
  EXPECT_EQ(run([&](Edit& e) { return e.issue_capability(id, wider); }).error, Error::exists);
  EXPECT_EQ(edit().capability(id).value, entry);
  EXPECT_EQ(edit().capability(CapabilityKey{2}).error, Error::no_entry);
}

TEST_F(MergedEditTest, ACapabilityIsIssuedOnlyForADirectoryThereIs) {  // M.41
  const CapabilityKey id{1};
  const Attr dir = make(root_ino, "d", directory());
  const Attr file = make(root_ino, "f", regular());
  const auto issue = [&](const CapabilityEntry& entry) { return run([&](Edit& e) { return e.issue_capability(id, entry); }).error; };
  EXPECT_EQ(issue(capability_for({file.ino, file.generation})), Error::not_directory);
  EXPECT_EQ(issue(capability_for({dir.ino, dir.generation + 1})), Error::stale);
  EXPECT_EQ(issue(capability_for({make_ino(1, 999), 5})), Error::stale);
  EXPECT_EQ(issue(capability_for({dir.ino, 0})), Error::invalid);
  auto endless = capability_for({dir.ino, dir.generation});
  endless.expires_ms = 0;
  EXPECT_EQ(issue(endless), Error::invalid);
  EXPECT_FALSE(has(capability_key(id)));
}

TEST_F(MergedEditTest, ACapabilityIsRevokedForGood) {  // M.41
  const CapabilityKey id{1};
  EXPECT_EQ(run([&](Edit& e) { return e.revoke_capability(id); }).error, Error::no_entry);
  const Attr dir = make(root_ino, "d", directory());
  const auto entry = capability_for({dir.ino, dir.generation});
  ASSERT_TRUE(run([&](Edit& e) { return e.issue_capability(id, entry); }).ok());
  auto expected = edit().capability(id).value;
  expected.revoked = true;
  EXPECT_TRUE(run([&](Edit& e) { return e.revoke_capability(id); }).ok());
  // Still the change's that issued it, by which a merge knows it.
  EXPECT_EQ(edit().capability(id).value, expected);
  Edit again = edit();
  EXPECT_TRUE(again.revoke_capability(id).ok());
  EXPECT_TRUE(again.changes().empty());
  // Its id is not free to be issued again.
  EXPECT_EQ(run([&](Edit& e) { return e.issue_capability(id, entry); }).error, Error::exists);
}

TEST_F(MergedEditTest, IssuingACapabilityRemovesThoseEndedADayAgoAFewAtATime) {  // M.41, decision 98
  const Attr dir = make(root_ino, "d", directory());
  constexpr uint64_t now_ms = 1'800'000'000'000;
  const auto ends = [&](uint64_t at_ms) {
    auto entry = capability_for({dir.ino, dir.generation});
    entry.expires_ms = at_ms;
    return entry;
  };
  // Those that stay: one ended for a moment less than a day, that one's like revoked, and one not ended.
  const CapabilityKey recent{1}, revoked{2}, standing{3};
  ASSERT_TRUE(run([&](Edit& e) { return e.issue_capability(recent, ends(now_ms - capability_kept_ms + 1)); }).ok());
  ASSERT_TRUE(run([&](Edit& e) { return e.issue_capability(revoked, ends(now_ms - capability_kept_ms + 1)); }).ok());
  ASSERT_TRUE(run([&](Edit& e) { return e.revoke_capability(revoked); }).ok());
  ASSERT_TRUE(run([&](Edit& e) { return e.issue_capability(standing, ends(now_ms + 1)); }).ok());
  std::vector<CapabilityKey> old;
  for (uint8_t i = 0; i < capabilities_removed_max + 4; ++i) {
    old.push_back(CapabilityKey{9, i});
    ASSERT_TRUE(run([&](Edit& e) { return e.issue_capability(old.back(), ends(now_ms - capability_kept_ms)); }).ok());
  }
  const auto left = [&] { return std::count_if(old.begin(), old.end(), [&](const CapabilityKey& id) { return has(capability_key(id)); }); };
  const auto issue_at_now = [&](const CapabilityKey& id, uint64_t sequence) {
    Edit change(tree, root, store, stamp(static_cast<int64_t>(now_ms) * 1'000'000, 1, sequence), 1, draws.draw());
    const auto got = change.issue_capability(id, ends(now_ms + 5));
    keep(change);
    return got.error;
  };

  // One refused changes nothing.
  EXPECT_EQ(issue_at_now(standing, 1000), Error::exists);
  EXPECT_EQ(left(), 20);
  EXPECT_EQ(issue_at_now(CapabilityKey{4}, 1001), Error::none);
  EXPECT_EQ(left(), 4);
  EXPECT_EQ(issue_at_now(CapabilityKey{5}, 1002), Error::none);
  EXPECT_EQ(left(), 0);
  for (const CapabilityKey& id : {recent, revoked, standing, CapabilityKey{4}, CapabilityKey{5}}) EXPECT_TRUE(has(capability_key(id))) << int{id[0]};
}

// What a file's metadata costs a node that holds the whole tree: the bytes of the tree's nodes, over
// its files. In proportion to the files, whatever each one holds, so a volume's metadata can be
// foretold from its count of files and pieces. The figures are kept as the test's properties.
TEST_F(MergedEditTest, MetadataGrowsInProportionToTheFiles) {
  constexpr size_t in_directory = 100;
  uint32_t piece_number = 0;
  // Makes `count` files of `pieces` pieces each, a directory's worth to a change; the bytes each cost.
  const auto cost = [&](const std::string& under, size_t count, size_t pieces) {
    const uint64_t before = tree.stats(*root, store).bytes;
    for (size_t made = 0; made < count; made += in_directory) {
      const Attr dir = make(root_ino, under + std::to_string(made), directory());
      const auto filled = run([&](Edit& e) {
        for (size_t i = 0; i < in_directory; ++i) {
          const auto file = e.make(dir.ino, "a-name-of-24-bytes-" + std::to_string(10000 + i), regular(), owner);
          if (!file.ok()) return meta::Reply<>::refusal(file.error);
          for (size_t n = 0; n < pieces; ++n) {
            data::PieceRef laid = piece(0, 1 << 20);
            ++piece_number;
            for (size_t byte = 0; byte < 4; ++byte) laid.name[byte] = laid.object[byte] = static_cast<uint8_t>(piece_number >> (8 * byte));
            const auto wrote = e.write(file.value.ino, uint64_t{n} << 20, laid, 0, 1 << 20, owner);
            if (!wrote.ok()) return meta::Reply<>::refusal(wrote.error);
          }
        }
        return meta::Reply<>::success();
      });
      EXPECT_TRUE(filled.ok()) << meta::error_name(filled.error);
    }
    return static_cast<double>(tree.stats(*root, store).bytes - before) / static_cast<double>(count);
  };
  for (const size_t pieces : {size_t{0}, size_t{1}, size_t{64}}) {
    SCOPED_TRACE(std::to_string(pieces) + " pieces a file");
    const std::string under = "d" + std::to_string(pieces) + "-";
    const double few = cost(under + "few-", 500, pieces);
    const double many = cost(under + "many-", 2000, pieces);
    RecordProperty("bytes_a_file_of_" + std::to_string(pieces) + "_pieces", std::to_string(many));
    EXPECT_NEAR(many / few, 1.0, 0.1) << few << " bytes a file, then " << many;
  }
}

TEST_F(MergedEditTest, TheVolumesLimitsJudgeEveryOperation) {  // M.26, C.1, K.6, X.3, T.1, F.1
  // Before the record, the defaults.
  EXPECT_EQ(edit().make(root_ino, std::string(256, 'n'), regular(), owner).error, Error::name_too_long);
  EXPECT_EQ(edit().statfs().max_name, 255u);
  ASSERT_TRUE(run([](Edit& e) { return e.found_volume(Volume{1 << 20, meta::Limits{14, 255, 1, 8}}); }).ok());

  make(root_ino, std::string(14, 'n'), regular());
  EXPECT_EQ(edit().make(root_ino, std::string(15, 'n'), regular(), owner).error, Error::name_too_long);
  EXPECT_EQ(edit().lookup(root_ino, std::string(15, 'n')).error, Error::name_too_long);
  EXPECT_EQ(edit().statfs().max_name, 14u);

  make(root_ino, "l", NewNode{Type::symlink, 0, 0, std::string(255, 't')});
  EXPECT_EQ(edit().make(root_ino, "m", NewNode{Type::symlink, 0, 0, std::string(256, 't')}, owner).error, Error::name_too_long);

  const Attr f = make(root_ino, "f", regular());
  EXPECT_TRUE(run([&](Edit& e) { return e.setxattr(f.ino, "user.a", Bytes{1}, meta::XattrFlag::either, owner); }).ok());
  EXPECT_EQ(edit().setxattr(f.ino, "user.b", Bytes{1, 2}, meta::XattrFlag::either, owner).error, Error::too_big);

  // A directory's links are its two and one per subdirectory.
  const Attr d = make(root_ino, "d", directory());
  for (int i = 0; i < 6; ++i) make(d.ino, "s" + std::to_string(i), directory());
  EXPECT_EQ(edit().make(d.ino, "s6", directory(), owner).error, Error::too_many_links);
  EXPECT_EQ(edit().rename(d.ino, "s0", d.ino, std::string(15, 'r'), RenameFlag::none, owner).error, Error::name_too_long);
}

TEST_F(MergedEditTest, MakeNumbersByPrefixAndCounter) {
  draws.line_up({1, 2, 3});
  const Attr a = make(root_ino, "a", regular());
  const Attr b = make(root_ino, "b", regular());
  EXPECT_EQ(a.ino, make_ino(1, 1));
  EXPECT_EQ(b.ino, make_ino(1, 2));
  EXPECT_EQ(edit(7).make(root_ino, "c", regular(), owner).value.ino, make_ino(7, 3));
  // Decision 29: prefix 0 is no node's, and it draws nothing.
  const uint64_t before = draws.draws();
  EXPECT_EQ(edit(0).make(root_ino, "c", regular(), owner).error, Error::read_only);
  // Without a draw nothing is numbered.
  EXPECT_EQ(Edit(tree, root, store, stamp(5000, 1, 900), 1, nullptr).make(root_ino, "c", regular(), owner).error, Error::read_only);
  EXPECT_EQ(draws.draws(), before);
}

// Decision 50: a draw that names a held number, 0, or the top kept clear for cookies is drawn
// again; the draws are bounded, and a make that exhausts them answers no_space and changes nothing.
TEST_F(MergedEditTest, MakeDrawsAgainAndIsBounded) {
  draws.line_up({5});
  const Attr a = make(root_ino, "a", regular());
  ASSERT_EQ(a.ino, make_ino(1, 5));
  draws.line_up({5, 0, ino_counter_max, ino_counter_max - 1, 6});
  EXPECT_EQ(make(root_ino, "b", regular()).ino, make_ino(1, 6));
  for (int i = 0; i < 40; ++i) draws.line_up({5});
  Edit change = edit();
  EXPECT_EQ(change.make(root_ino, "c", regular(), owner).error, Error::no_space);
  EXPECT_TRUE(change.changes().empty());
}

// Decision 51: a made file's birth is its make's stamp, and neither a rename nor a change to the
// file moves it.
TEST_F(MergedEditTest, MakeStampsTheFilesBirthAndNothingMovesIt) {
  const Attr f = make(root_ino, "f", regular());
  const FileRecord made = record(f.ino);
  EXPECT_EQ(made.born, made.name_stamp);
  EXPECT_EQ(made.born, made.content_stamp);
  EXPECT_EQ(made.born, made.attr_stamp);
  const Attr d = make(root_ino, "d", directory());
  EXPECT_GT(record(d.ino).born, made.born);
  EXPECT_TRUE(run([&](Edit& e) { return e.rename(root_ino, "f", d.ino, "g", RenameFlag::none, owner); }).ok());
  EXPECT_TRUE(run([&](Edit& e) { return e.setattr(f.ino, set_mode(0600), owner); }).ok());
  const FileRecord after = record(f.ino);
  EXPECT_GT(after.name_stamp, made.name_stamp);
  EXPECT_GT(after.attr_stamp, made.attr_stamp);
  EXPECT_EQ(after.born, made.born);
  // The root's birth is founding's.
  EXPECT_EQ(record(root_ino).born, record(root_ino).name_stamp);
}

TEST_F(MergedEditTest, MakeGivesTheAttributesOfK2) {
  const Attr f = make(root_ino, "f", regular(04755), owner);
  EXPECT_EQ(f.type, Type::regular);
  EXPECT_EQ(f.mode, 04755u);
  EXPECT_EQ(f.uid, 501u);
  EXPECT_EQ(f.gid, 20u);
  EXPECT_EQ(f.nlink, 1u);
  EXPECT_EQ(f.atime, f.mtime);
  EXPECT_EQ(f.mtime, f.ctime);
  // A set-group-ID directory gives its group, and a new directory its S_ISGID.
  // mkdir takes S_ISGID from its parent only: it is set here by a chmod.
  const Attr g = make(root_ino, "g", directory(02775), superuser);
  EXPECT_EQ(g.mode, 0775u);
  run([&](Edit& e) { return e.setattr(g.ino, set_gid(77), superuser); });
  run([&](Edit& e) { return e.setattr(g.ino, set_mode(02775), superuser); });
  const Attr inner = make(g.ino, "inner", directory(0755), owner);
  EXPECT_EQ(inner.gid, 77u);
  EXPECT_EQ(inner.mode & meta::mode_sgid, meta::mode_sgid);
  const Attr s = make(root_ino, "s", NewNode{Type::symlink, 0600, 0, "target"});
  EXPECT_EQ(s.mode, 0777u);
  EXPECT_EQ(s.size, 6u);
  EXPECT_EQ(edit().readlink(s.ino).value, "target");
  EXPECT_EQ(edit().readlink(f.ino).error, Error::invalid);
  const Attr dev = make(root_ino, "dev", NewNode{Type::char_device, 0600, 0x0102, {}});
  EXPECT_EQ(dev.rdev, 0x0102u);
}

TEST_F(MergedEditTest, MakeRefusesAndChangesNothing) {
  const Attr f = make(root_ino, "f", regular());
  const auto refused = [&](Error expected, auto operation) {
    Edit change = edit();
    EXPECT_EQ(operation(change).error, expected);
    EXPECT_TRUE(change.changes().empty());
  };
  refused(Error::exists, [&](Edit& e) { return e.make(root_ino, "f", regular(), owner); });
  refused(Error::not_directory, [&](Edit& e) { return e.make(f.ino, "x", regular(), owner); });
  refused(Error::stale, [&](Edit& e) { return e.make(make_ino(1, 99), "x", regular(), owner); });
  refused(Error::invalid, [&](Edit& e) { return e.make(root_ino, "..", regular(), owner); });
  refused(Error::invalid, [&](Edit& e) { return e.make(root_ino, "a/b", regular(), owner); });
  refused(Error::name_too_long, [&](Edit& e) { return e.make(root_ino, std::string(meta::name_max + 1, 'n'), regular(), owner); });
  refused(Error::no_entry, [&](Edit& e) { return e.make(root_ino, "s", NewNode{Type::symlink, 0, 0, ""}, owner); });
  refused(Error::name_too_long, [&](Edit& e) { return e.make(root_ino, "s", NewNode{Type::symlink, 0, 0, std::string(meta::symlink_max + 1, 't')}, owner); });
}

TEST_F(MergedEditTest, ADirectoryCountsItsEntries) {
  make(root_ino, "d1", directory());
  make(root_ino, "d2", directory());
  make(root_ino, "f", regular());
  const Attr r = attr(root_ino);
  // T.1: 2 and its subdirectories; its size, its entries.
  EXPECT_EQ(r.nlink, 4u);
  EXPECT_EQ(r.size, 3u);
  EXPECT_EQ(record(root_ino).subdirs, 2u);
  EXPECT_EQ(record(root_ino).entries, 3u);
}

TEST_F(MergedEditTest, LookupFindsByName) {
  const Attr f = make(root_ino, "f", regular());
  EXPECT_EQ(edit().lookup(root_ino, "f").value, f);
  EXPECT_EQ(edit().lookup(root_ino, "g").error, Error::no_entry);
  EXPECT_EQ(edit().lookup(f.ino, "g").error, Error::not_directory);
  EXPECT_EQ(edit().lookup(make_ino(1, 50), "g").error, Error::stale);
  EXPECT_EQ(edit().getattr(make_ino(1, 50)).error, Error::stale);
}

TEST_F(MergedEditTest, LinkRefusesWhatK7Refuses) {
  const Attr f = make(root_ino, "f", regular());
  const Attr d = make(root_ino, "d", directory());
  const auto refused = [&](Error expected, Ino ino, Ino parent, const std::string& name) {
    Edit change = edit();
    EXPECT_EQ(change.link(ino, parent, name, owner).error, expected) << name;
    EXPECT_TRUE(change.changes().empty()) << name;
  };
  // M.14: a directory has one name.
  refused(Error::not_permitted, d.ino, root_ino, "g");
  refused(Error::stale, make_ino(1, 50), root_ino, "g");
  refused(Error::not_directory, f.ino, f.ino, "g");
  refused(Error::exists, f.ino, root_ino, "d");
  refused(Error::exists, f.ino, root_ino, "f");
  refused(Error::invalid, f.ino, root_ino, "..");
  EXPECT_EQ(Edit(tree, root, store, stamp(5000, 1, 900), 1, nullptr).link(f.ino, root_ino, "g", owner).error, Error::read_only);
  EXPECT_EQ(attr(f.ino).nlink, 1u);
  // K.7: no more names than the volume's link limit.
  ASSERT_TRUE(run([](Edit& e) { return e.found_volume(Volume{1 << 20, meta::Limits{255, 4095, 65536, 8}}); }).ok());
  for (int i = 1; i < 8; ++i) ASSERT_TRUE(run([&](Edit& e) { return e.link(f.ino, d.ino, "l" + std::to_string(i), owner); }).ok()) << i;
  EXPECT_EQ(attr(f.ino).nlink, 8u);
  refused(Error::too_many_links, f.ino, d.ino, "l8");
}

TEST_F(MergedEditTest, LinkGivesAFurtherNameUnderANumberOfItsOwn) {  // K.7, M.14, M.18, decision 66
  draws.line_up({10, 20, 30});
  const Attr f = make(root_ino, "f", regular());
  const Attr d = make(root_ino, "d", directory());
  const FileRecord before = record(f.ino);
  const auto linked = run([&](Edit& e) { return e.link(f.ino, d.ino, "g", owner); });
  ASSERT_TRUE(linked.ok()) << meta::error_name(linked.error);
  EXPECT_EQ(linked.value.ino, f.ino);
  EXPECT_EQ(linked.value.nlink, 2u);
  EXPECT_EQ(attr(f.ino).nlink, 2u);
  EXPECT_EQ(edit().lookup(d.ino, "g").value.ino, f.ino);
  EXPECT_EQ(edit().lookup(root_ino, "f").value.ino, f.ino);
  // The name holds the number drawn for it, and is listed under it.
  const Ino number = make_ino(1, 30);
  const auto held = tree.lookup(*root, name_key(d.ino, "g"), store);
  ASSERT_TRUE(held.has_value());
  EXPECT_EQ(std::get<NameLink>(*held), (NameLink{f.ino, number}));
  const auto entry = tree.lookup(*root, link_key(number), store);
  ASSERT_TRUE(entry.has_value());
  const auto& link = std::get<LinkEntry>(*entry);
  EXPECT_EQ(link.ino, f.ino);
  EXPECT_EQ(link.file_born, before.born);
  EXPECT_EQ(link.parent, d.ino);
  EXPECT_EQ(link.name, "g");
  EXPECT_GT(link.born, before.born);
  EXPECT_EQ(link.name_stamp, link.born);
  EXPECT_TRUE(has(listing_key(d.ino, number)));
  EXPECT_FALSE(has(listing_key(d.ino, f.ino)));
  // The record keeps its first name and counts the further one; only its ctime moves.
  const FileRecord after = record(f.ino);
  EXPECT_EQ(after.links, 1u);
  EXPECT_EQ(after.parent, root_ino);
  EXPECT_EQ(after.name, "f");
  EXPECT_EQ(after.name_stamp, before.name_stamp);
  EXPECT_EQ(after.content_stamp, before.content_stamp);
  EXPECT_EQ(after.attr_stamp, before.attr_stamp);
  EXPECT_GT(after.ctime, before.ctime);
  EXPECT_EQ(attr(d.ino).size, 1u);
  EXPECT_EQ(attr(d.ino).nlink, 2u);
  // Readdir gives the name, the file's attributes and the name's number as its cookie (L.1).
  const auto page = edit().readdir(d.ino, 2, 10);
  ASSERT_EQ(page.value.entries.size(), 1u);
  EXPECT_EQ(page.value.entries[0].name, "g");
  EXPECT_EQ(page.value.entries[0].attr.ino, f.ino);
  EXPECT_EQ(page.value.entries[0].attr.nlink, 2u);
  EXPECT_EQ(page.value.entries[0].cookie, number + 2);
  // M.18: a make draws past a number a name holds.
  draws.line_up({30, 40});
  EXPECT_EQ(make(root_ino, "h", regular()).ino, make_ino(1, 40));
  // A symlink takes further names as a file does.
  const Attr s = make(root_ino, "s", NewNode{Type::symlink, 0, 0, "t"});
  EXPECT_TRUE(run([&](Edit& e) { return e.link(s.ino, d.ino, "s", owner); }).ok());
  EXPECT_EQ(attr(s.ino).nlink, 2u);
}

TEST_F(MergedEditTest, UnlinkTakesOneNameAndTheFileWithItsLast) {  // K.8, K.9, decision 66
  const Attr f = make(root_ino, "f", regular());
  const Attr d = make(root_ino, "d", directory());
  ASSERT_TRUE(run([&](Edit& e) { return e.link(f.ino, root_ino, "g", owner); }).ok());
  ASSERT_TRUE(run([&](Edit& e) { return e.link(f.ino, d.ino, "h", owner); }).ok());
  const Ino g_number = std::get<NameLink>(*tree.lookup(*root, name_key(root_ino, "g"), store)).link;
  ASSERT_EQ(attr(f.ino).nlink, 3u);

  // A further name goes alone.
  ASSERT_TRUE(run([&](Edit& e) { return e.unlink(root_ino, "g", owner); }).ok());
  EXPECT_FALSE(has(name_key(root_ino, "g")));
  EXPECT_FALSE(has(link_key(g_number)));
  EXPECT_FALSE(has(listing_key(root_ino, g_number)));
  EXPECT_EQ(attr(f.ino).nlink, 2u);
  EXPECT_EQ(record(f.ino).links, 1u);
  EXPECT_TRUE(removed.empty());

  // The first name goes while another stands: the record is left unnamed.
  const Stamp named = record(f.ino).name_stamp;
  ASSERT_TRUE(run([&](Edit& e) { return e.unlink(root_ino, "f", owner); }).ok());
  const FileRecord unnamed = record(f.ino);
  EXPECT_EQ(unnamed.parent, 0u);
  EXPECT_TRUE(unnamed.name.empty());
  EXPECT_GT(unnamed.name_stamp, named);
  EXPECT_FALSE(has(name_key(root_ino, "f")));
  EXPECT_FALSE(has(listing_key(root_ino, f.ino)));
  EXPECT_EQ(attr(f.ino).nlink, 1u);
  EXPECT_EQ(edit().lookup(d.ino, "h").value.ino, f.ino);
  EXPECT_EQ(names(root_ino), (std::vector<std::string>{".", "..", "d"}));
  EXPECT_EQ(attr(root_ino).size, 1u);
  EXPECT_TRUE(removed.empty());

  // The last name takes the file.
  ASSERT_TRUE(run([&](Edit& e) { return e.unlink(d.ino, "h", owner); }).ok());
  EXPECT_FALSE(has(file_key(f.ino)));
  EXPECT_FALSE(has(name_key(d.ino, "h")));
  EXPECT_EQ(edit().getattr(f.ino).error, Error::stale);
  EXPECT_EQ(names(d.ino), (std::vector<std::string>{".", ".."}));
  ASSERT_EQ(removed.size(), 1u);
  EXPECT_EQ(removed[0].ino, f.ino);
}

TEST_F(MergedEditTest, RenameMovesOneNameAndReplacesOneName) {  // R.1, R.2, decision 66
  const Attr f = make(root_ino, "f", regular());
  const Attr d = make(root_ino, "d", directory());
  ASSERT_TRUE(run([&](Edit& e) { return e.link(f.ino, root_ino, "g", owner); }).ok());
  const Ino number = std::get<NameLink>(*tree.lookup(*root, name_key(root_ino, "g"), store)).link;
  const FileRecord before = record(f.ino);

  // A further name moves under its own number; the record's name and stamp stay.
  ASSERT_TRUE(run([&](Edit& e) { return e.rename(root_ino, "g", d.ino, "k", RenameFlag::none, owner); }).ok());
  EXPECT_EQ(edit().lookup(d.ino, "k").value.ino, f.ino);
  EXPECT_EQ(edit().lookup(root_ino, "g").error, Error::no_entry);
  const auto link = std::get<LinkEntry>(*tree.lookup(*root, link_key(number), store));
  EXPECT_EQ(link.parent, d.ino);
  EXPECT_EQ(link.name, "k");
  EXPECT_GT(link.name_stamp, link.born);
  EXPECT_TRUE(has(listing_key(d.ino, number)));
  EXPECT_FALSE(has(listing_key(root_ino, number)));
  EXPECT_EQ(record(f.ino).name, "f");
  EXPECT_EQ(record(f.ino).name_stamp, before.name_stamp);
  EXPECT_EQ(attr(f.ino).nlink, 2u);

  // R.2: two names of one file: nothing is done, and both stay.
  Edit same = edit();
  EXPECT_TRUE(same.rename(root_ino, "f", d.ino, "k", RenameFlag::none, owner).ok());
  EXPECT_TRUE(same.changes().empty());

  // Replacing a name of a file that has others takes that name alone.
  const Attr x = make(root_ino, "x", regular());
  ASSERT_TRUE(run([&](Edit& e) { return e.rename(root_ino, "x", root_ino, "f", RenameFlag::none, owner); }).ok());
  EXPECT_EQ(edit().lookup(root_ino, "f").value.ino, x.ino);
  EXPECT_TRUE(removed.empty());
  EXPECT_EQ(record(f.ino).parent, 0u);
  EXPECT_EQ(attr(f.ino).nlink, 1u);
  EXPECT_EQ(edit().lookup(d.ino, "k").value.ino, f.ino);
  EXPECT_EQ(attr(root_ino).size, 2u);

  // And replacing its last name takes the file.
  ASSERT_TRUE(run([&](Edit& e) { return e.rename(root_ino, "f", d.ino, "k", RenameFlag::none, owner); }).ok());
  EXPECT_FALSE(has(file_key(f.ino)));
  EXPECT_FALSE(has(link_key(number)));
  EXPECT_FALSE(has(listing_key(d.ino, number)));
  EXPECT_TRUE(has(listing_key(d.ino, x.ino)));
  ASSERT_EQ(removed.size(), 1u);
  EXPECT_EQ(removed[0].ino, f.ino);
  EXPECT_EQ(attr(x.ino).nlink, 1u);
}

TEST_F(MergedEditTest, ExchangeSwapsAFurtherNameWithAnother) {  // R.1, decision 66
  const Attr f = make(root_ino, "f", regular());
  const Attr a = make(root_ino, "a", directory());
  const Attr e_file = make(a.ino, "e", regular());
  ASSERT_TRUE(run([&](Edit& e) { return e.link(f.ino, root_ino, "g", owner); }).ok());
  const Ino number = std::get<NameLink>(*tree.lookup(*root, name_key(root_ino, "g"), store)).link;
  ASSERT_TRUE(run([&](Edit& e) { return e.rename(root_ino, "g", a.ino, "e", RenameFlag::exchange, owner); }).ok());
  EXPECT_EQ(edit().lookup(root_ino, "g").value.ino, e_file.ino);
  EXPECT_EQ(edit().lookup(a.ino, "e").value.ino, f.ino);
  const auto link = std::get<LinkEntry>(*tree.lookup(*root, link_key(number), store));
  EXPECT_EQ(link.parent, a.ino);
  EXPECT_EQ(link.name, "e");
  EXPECT_EQ(record(e_file.ino).parent, root_ino);
  EXPECT_EQ(record(e_file.ino).name, "g");
  EXPECT_EQ(record(f.ino).name, "f");
  EXPECT_TRUE(has(listing_key(a.ino, number)));
  EXPECT_TRUE(has(listing_key(root_ino, e_file.ino)));
  EXPECT_FALSE(has(listing_key(root_ino, number)));
  EXPECT_FALSE(has(listing_key(a.ino, e_file.ino)));
  EXPECT_EQ(attr(root_ino).size, 3u);
  EXPECT_EQ(attr(a.ino).size, 1u);
}

TEST_F(MergedEditTest, UnlinkTakesEverythingOfTheFile) {
  const Attr f = make(root_ino, "f", regular());
  // A conflict kept on the file goes with it.
  Conflict conflict;
  conflict.kind = Conflict::Kind::content;
  conflict.installed = stamp(5, 2, 1);
  conflict.alternative = record(f.ino);
  conflict.yielded = conflict.alternative.content_stamp = stamp(4, 2, 9);
  root = tree.update(*root, store, Tree::Changes{{conflict_key(conflict), Item{conflict}}});
  ASSERT_TRUE(has(conflict_key(conflict)));

  EXPECT_TRUE(run([&](Edit& e) { return e.unlink(root_ino, "f", owner); }).ok());
  EXPECT_FALSE(has(file_key(f.ino)));
  EXPECT_FALSE(has(name_key(root_ino, "f")));
  EXPECT_FALSE(has(listing_key(root_ino, f.ino)));
  EXPECT_FALSE(has(conflict_key(conflict)));
  EXPECT_EQ(edit().getattr(f.ino).error, Error::stale);
  EXPECT_EQ(attr(root_ino).size, 0u);
  // K.9: handed over whole for the engine to keep while it is held.
  ASSERT_EQ(removed.size(), 1u);
  EXPECT_EQ(removed[0].ino, f.ino);
  EXPECT_EQ(removed[0].name, "f");
}

TEST_F(MergedEditTest, UnlinkRefuses) {
  const Attr d = make(root_ino, "d", directory());
  EXPECT_EQ(edit().unlink(root_ino, "d", owner).error, Error::is_directory);
  EXPECT_EQ(edit().unlink(root_ino, "none", owner).error, Error::no_entry);
  EXPECT_EQ(edit().unlink(make_ino(1, 50), "x", owner).error, Error::stale);
  // K.8: in a sticky directory, only the file's owner, the directory's or the superuser.
  run([&](Edit& e) { return e.setattr(d.ino, set_mode(01777), superuser); });
  make(d.ino, "mine", regular(), owner);
  Edit change = edit();
  EXPECT_EQ(change.unlink(d.ino, "mine", stranger).error, Error::not_permitted);
  EXPECT_TRUE(change.changes().empty());
  EXPECT_TRUE(edit().unlink(d.ino, "mine", owner).ok());
}

TEST_F(MergedEditTest, RmdirRemovesOnlyAnEmptyDirectory) {
  const Attr d = make(root_ino, "d", directory());
  make(d.ino, "f", regular());
  EXPECT_EQ(edit().rmdir(root_ino, "d", owner).error, Error::not_empty);
  run([&](Edit& e) { return e.unlink(d.ino, "f", owner); });
  make(root_ino, "f", regular());
  EXPECT_EQ(edit().rmdir(root_ino, "f", owner).error, Error::not_directory);
  EXPECT_TRUE(run([&](Edit& e) { return e.rmdir(root_ino, "d", owner); }).ok());
  EXPECT_EQ(attr(root_ino).nlink, 2u);
  EXPECT_EQ(attr(root_ino).size, 1u);
  EXPECT_FALSE(has(file_key(d.ino)));
}

TEST_F(MergedEditTest, RenameWithinADirectory) {
  const Attr f = make(root_ino, "f", regular());
  const Stamp made = record(f.ino).content_stamp;
  EXPECT_TRUE(run([&](Edit& e) { return e.rename(root_ino, "f", root_ino, "g", RenameFlag::none, owner); }).ok());
  EXPECT_EQ(edit().lookup(root_ino, "g").value.ino, f.ino);
  EXPECT_EQ(edit().lookup(root_ino, "f").error, Error::no_entry);
  EXPECT_EQ(attr(root_ino).size, 1u);
  const FileRecord moved = record(f.ino);
  EXPECT_EQ(moved.name, "g");
  // Decision 21: a rename moves the name stamp, not the content's.
  EXPECT_EQ(moved.content_stamp, made);
  EXPECT_EQ(moved.attr_stamp, made);
  EXPECT_GT(moved.name_stamp, made);
  // L.1: the listing entry, and so the cookie, stays.
  EXPECT_TRUE(has(listing_key(root_ino, f.ino)));
}

TEST_F(MergedEditTest, RenameAcrossDirectoriesMovesTheCounts) {
  const Attr a = make(root_ino, "a", directory());
  const Attr b = make(root_ino, "b", directory());
  const Attr d = make(a.ino, "d", directory());
  const Stamp a_stamp = record(a.ino).content_stamp;
  EXPECT_TRUE(run([&](Edit& e) { return e.rename(a.ino, "d", b.ino, "d", RenameFlag::none, owner); }).ok());
  EXPECT_EQ(attr(a.ino).nlink, 2u);
  EXPECT_EQ(attr(b.ino).nlink, 3u);
  EXPECT_EQ(attr(a.ino).size, 0u);
  EXPECT_EQ(attr(b.ino).size, 1u);
  EXPECT_EQ(record(d.ino).parent, b.ino);
  EXPECT_FALSE(has(listing_key(a.ino, d.ino)));
  EXPECT_TRUE(has(listing_key(b.ino, d.ino)));
  // A directory's entries are derived: its stamps stay.
  EXPECT_EQ(record(a.ino).content_stamp, a_stamp);
  EXPECT_EQ(record(a.ino).name_stamp, a_stamp);
  const auto parent = edit().readdir(d.ino, 1, 1);
  EXPECT_EQ(parent.value.entries.at(0).attr.ino, b.ino);
}

TEST_F(MergedEditTest, RenameReplacesAndHandsTheOldOneOver) {
  const Attr f = make(root_ino, "f", regular());
  const Attr g = make(root_ino, "g", regular());
  EXPECT_EQ(edit().rename(root_ino, "f", root_ino, "g", RenameFlag::noreplace, owner).error, Error::exists);
  EXPECT_TRUE(run([&](Edit& e) { return e.rename(root_ino, "f", root_ino, "g", RenameFlag::none, owner); }).ok());
  EXPECT_EQ(edit().lookup(root_ino, "g").value.ino, f.ino);
  EXPECT_FALSE(has(file_key(g.ino)));
  EXPECT_FALSE(has(listing_key(root_ino, g.ino)));
  EXPECT_EQ(attr(root_ino).size, 1u);
  ASSERT_EQ(removed.size(), 1u);
  EXPECT_EQ(removed[0].ino, g.ino);
}

TEST_F(MergedEditTest, RenameRefusesWhatR3ToR9Refuse) {
  const Attr d = make(root_ino, "d", directory());
  const Attr sub = make(d.ino, "sub", directory());
  make(sub.ino, "f", regular());
  make(root_ino, "f", regular());
  make(root_ino, "e", directory());
  const auto refused = [&](Error expected, Ino p, const std::string& n, Ino np, const std::string& nn, RenameFlag flag) {
    Edit change = edit();
    EXPECT_EQ(change.rename(p, n, np, nn, flag, owner).error, expected) << n << " to " << nn;
    EXPECT_TRUE(change.changes().empty());
  };
  refused(Error::invalid, root_ino, "d", sub.ino, "d", RenameFlag::none);
  refused(Error::invalid, root_ino, "d", d.ino, "x", RenameFlag::none);
  refused(Error::not_directory, root_ino, "d", root_ino, "f", RenameFlag::none);
  refused(Error::is_directory, root_ino, "f", root_ino, "e", RenameFlag::none);
  refused(Error::not_empty, root_ino, "e", d.ino, "sub", RenameFlag::none);
  refused(Error::no_entry, root_ino, "none", root_ino, "x", RenameFlag::none);
  refused(Error::no_entry, root_ino, "f", root_ino, "x", RenameFlag::exchange);
  refused(Error::invalid, root_ino, "f", root_ino, "x", RenameFlag::whiteout);
  refused(Error::invalid, root_ino, "d", sub.ino, "f", RenameFlag::exchange);
  // R.2: one file under both names; nothing to do.
  Edit same = edit();
  EXPECT_TRUE(same.rename(root_ino, "f", root_ino, "f", RenameFlag::none, owner).ok());
  EXPECT_TRUE(same.changes().empty());
}

TEST_F(MergedEditTest, ExchangeSwapsTheNames) {
  const Attr a = make(root_ino, "a", directory());
  const Attr f = make(root_ino, "f", regular());
  const Attr d = make(a.ino, "d", directory());
  EXPECT_TRUE(run([&](Edit& e) { return e.rename(root_ino, "f", a.ino, "d", RenameFlag::exchange, owner); }).ok());
  EXPECT_EQ(edit().lookup(root_ino, "f").value.ino, d.ino);
  EXPECT_EQ(edit().lookup(a.ino, "d").value.ino, f.ino);
  EXPECT_EQ(record(d.ino).parent, root_ino);
  EXPECT_EQ(record(f.ino).parent, a.ino);
  // The directory moved up: the root gains a subdirectory, a loses one.
  EXPECT_EQ(attr(root_ino).nlink, 4u);
  EXPECT_EQ(attr(a.ino).nlink, 2u);
  EXPECT_EQ(attr(root_ino).size, 2u);
  EXPECT_EQ(attr(a.ino).size, 1u);
  EXPECT_TRUE(has(listing_key(root_ino, d.ino)));
  EXPECT_TRUE(has(listing_key(a.ino, f.ino)));
  EXPECT_FALSE(has(listing_key(root_ino, f.ino)));
}

TEST_F(MergedEditTest, ReaddirPagesByCookie) {
  std::vector<Ino> made;
  // Rising draws, so the inode order is the order made, which is not the names' order.
  draws.line_up({10, 20, 30, 40, 50, 60});
  for (const char* name : {"c", "a", "b", "d", "e"}) made.push_back(make(root_ino, name, regular()).ino);
  // In inode order, after "." and "..", whatever the names.
  EXPECT_EQ(names(root_ino), (std::vector<std::string>{".", "..", "c", "a", "b", "d", "e"}));
  const auto page = edit().readdir(root_ino, 2, 2);
  ASSERT_EQ(page.value.entries.size(), 2u);
  EXPECT_EQ(page.value.entries[0].cookie, made[0] + 2);
  EXPECT_FALSE(page.value.end);
  // L.1: a cookie survives the removal of entries before it and the arrival of others.
  const uint64_t cookie = page.value.entries[1].cookie;
  run([&](Edit& e) { return e.unlink(root_ino, "c", owner); });
  make(root_ino, "f", regular());
  const auto next = edit().readdir(root_ino, cookie, 10);
  std::vector<std::string> after;
  for (const auto& entry : next.value.entries) after.push_back(entry.name);
  EXPECT_EQ(after, (std::vector<std::string>{"b", "d", "e", "f"}));
  EXPECT_TRUE(next.value.end);
  EXPECT_EQ(edit().readdir(root_ino, 0, 0).error, Error::invalid);
  EXPECT_EQ(edit().readdir(made[1], 0, 1).error, Error::not_directory);
}

TEST_F(MergedEditTest, AnEditReadsItsOwnChanges) {
  make(root_ino, "a", regular());
  make(root_ino, "b", regular());
  Edit change = edit();
  ASSERT_TRUE(change.make(root_ino, "c", regular(), owner).ok());
  ASSERT_TRUE(change.unlink(root_ino, "a", owner).ok());
  std::vector<std::string> listed;
  const auto page = change.readdir(root_ino, 2, 10);
  for (const auto& entry : page.value.entries) listed.push_back(entry.name);
  // The listing is in inode order, which the draws decide: what is listed is the point here.
  std::sort(listed.begin(), listed.end());
  EXPECT_EQ(listed, (std::vector<std::string>{"b", "c"}));
  EXPECT_TRUE(page.value.end);
  EXPECT_EQ(change.lookup(root_ino, "a").error, Error::no_entry);
  EXPECT_EQ(change.getattr(root_ino).value.size, 2u);
  EXPECT_EQ(change.statfs().inodes, 3u);
}

TEST_F(MergedEditTest, SetattrDecidesByT2ToT5) {
  const Attr f = make(root_ino, "f", regular(0644), owner);
  const Stamp name = record(f.ino).name_stamp;
  EXPECT_EQ(edit().setattr(f.ino, set_mode(0600), stranger).error, Error::not_permitted);
  EXPECT_EQ(edit().setattr(f.ino, set_uid(9), owner).error, Error::not_permitted);
  const auto chmod = run([&](Edit& e) { return e.setattr(f.ino, set_mode(0600), owner); });
  EXPECT_EQ(chmod.value.mode, 0600u);
  // A change to the attributes moves their stamp, and neither the data's nor the name's (M.24).
  EXPECT_GT(record(f.ino).attr_stamp, name);
  EXPECT_EQ(record(f.ino).content_stamp, name);
  EXPECT_EQ(record(f.ino).name_stamp, name);
  meta::SetAttr times;
  times.mtime = meta::TimeSet{meta::TimeSet::Kind::given, 42};
  const auto touched = run([&](Edit& e) { return e.setattr(f.ino, times, owner); });
  EXPECT_EQ(touched.value.mtime, 42);
  // T.5: the atime not asked for stays as it was shown.
  EXPECT_EQ(touched.value.atime, f.atime);
  const auto grown = run([&](Edit& e) { return e.setattr(f.ino, set_size(4096), owner); });
  EXPECT_EQ(grown.value.size, 4096u);
  EXPECT_EQ(grown.value.blocks, 0u);
  const Attr d = make(root_ino, "d", directory());
  EXPECT_EQ(edit().setattr(d.ino, set_size(0), owner).error, Error::is_directory);
  // Nothing asked, nothing changed.
  Edit nothing = edit();
  EXPECT_TRUE(nothing.setattr(f.ino, meta::SetAttr{}, owner).ok());
  EXPECT_TRUE(nothing.changes().empty());
}

TEST_F(MergedEditTest, TheAtimeIsTheMtimeUntilACallerSetsATime) {  // M.19, T.5
  using Kind = meta::TimeSet::Kind;
  const Attr f = make(root_ino, "f", regular(), owner);
  const auto grown = run([&](Edit& e) { return e.setattr(f.ino, set_size(10), owner); });
  EXPECT_GT(grown.value.mtime, f.mtime);
  EXPECT_EQ(grown.value.atime, grown.value.mtime);

  meta::SetAttr read_at;
  read_at.atime = meta::TimeSet{Kind::given, 42};
  ASSERT_TRUE(run([&](Edit& e) { return e.setattr(f.ino, read_at, owner); }).ok());
  const Stamp set_at = last_stamp();
  EXPECT_EQ(attr(f.ino).atime, 42);
  EXPECT_EQ(attr(f.ino).mtime, grown.value.mtime);
  EXPECT_EQ(attr(f.ino).ctime, set_at.time);
  EXPECT_EQ(record(f.ino).attr_stamp, set_at);

  // Set, it no longer follows a change to the data or to the mode.
  ASSERT_TRUE(run([&](Edit& e) { return e.setattr(f.ino, set_size(20), owner); }).ok());
  ASSERT_TRUE(run([&](Edit& e) { return e.setattr(f.ino, set_mode(0600), owner); }).ok());
  EXPECT_EQ(attr(f.ino).atime, 42);
  EXPECT_GT(attr(f.ino).mtime, grown.value.mtime);

  meta::SetAttr both;
  both.atime.kind = both.mtime.kind = Kind::now;
  ASSERT_TRUE(run([&](Edit& e) { return e.setattr(f.ino, both, owner); }).ok());
  EXPECT_EQ(attr(f.ino).atime, attr(f.ino).ctime);
  EXPECT_EQ(attr(f.ino).mtime, attr(f.ino).ctime);
}

TEST_F(MergedEditTest, AReadNotedStoresTheAtimeAndNoStamp) {  // M.19, T.6
  const Attr f = make(root_ino, "f", regular(), owner);
  const FileRecord before = record(f.ino);
  ASSERT_TRUE(run([&](Edit& e) { return e.note_read({f.ino, f.generation}); }).ok());
  const int64_t read_at = last_stamp().time;
  Attr moved = f;
  moved.atime = read_at;
  EXPECT_EQ(attr(f.ino), moved);
  EXPECT_EQ(record(f.ino).attr_stamp, before.attr_stamp);
  EXPECT_EQ(record(f.ino).content_stamp, before.content_stamp);
  EXPECT_EQ(record(f.ino).name_stamp, before.name_stamp);

  // One that moves nothing is refused, so that nothing is committed for it.
  Edit second = edit();
  EXPECT_EQ(second.note_read({f.ino, f.generation}).error, Error::again);
  EXPECT_TRUE(second.changes().empty());
  EXPECT_EQ(edit().note_read({f.ino, f.generation + 1}).error, Error::stale);
  EXPECT_EQ(edit().note_read({f.ino + 1000}).error, Error::stale);
}

TEST_F(MergedEditTest, AFilesGenerationIsItsBirthAndStays) {  // decision 52
  const Attr f = make(root_ino, "f", regular(), owner);
  const Attr g = make(root_ino, "g", regular(), owner);
  EXPECT_NE(f.generation, 0u);
  EXPECT_EQ(f.generation, generation_of(record(f.ino).born));
  EXPECT_NE(f.generation, g.generation);
  EXPECT_EQ(edit().lookup(root_ino, "f").value.generation, f.generation);
  const auto chmod = run([&](Edit& e) { return e.setattr(f.ino, set_mode(0600), owner); });
  EXPECT_EQ(chmod.value.generation, f.generation);
  EXPECT_TRUE(run([&](Edit& e) { return e.write(f.ino, 0, piece(1, 10), 0, 10, owner); }).ok());
  EXPECT_EQ(attr(f.ino).generation, f.generation);
  // 0 names any file; the file's own generation names it.
  EXPECT_TRUE(edit().getattr(meta::InodeRef{f.ino, 0}).ok());
  EXPECT_TRUE(edit().getattr(meta::InodeRef{f.ino, f.generation}).ok());
  EXPECT_EQ(edit().getattr(root_ino).value.generation, generation_of(record(root_ino).born));
}

TEST_F(MergedEditTest, ARefOfAnotherGenerationIsStaleAndChangesNothing) {  // decision 52
  const Attr d = make(root_ino, "d", directory(), owner);
  const Attr f = make(d.ino, "f", regular(), owner);
  const Attr l = make(d.ino, "l", NewNode{Type::symlink, 0777, 0, "f"}, owner);
  ASSERT_TRUE(run([&](Edit& e) { return e.setxattr(f.ino, "user.a", Bytes{1}, meta::XattrFlag::create, owner); }).ok());
  const meta::InodeRef old_d{d.ino, d.generation ^ (uint64_t{1} << 63)};
  const meta::InodeRef old_f{f.ino, f.generation ^ (uint64_t{1} << 63)};
  const meta::InodeRef old_l{l.ino, l.generation ^ (uint64_t{1} << 63)};
  const auto before = root;
  auto refused = [&](auto operation) {
    Edit change = edit();
    const Error error = operation(change).error;
    EXPECT_TRUE(change.changes().empty()) << "a refused change changed something";
    return error;
  };
  EXPECT_EQ(refused([&](Edit& e) { return e.getattr(old_f); }), Error::stale);
  EXPECT_EQ(refused([&](Edit& e) { return e.readlink(old_l); }), Error::stale);
  EXPECT_EQ(refused([&](Edit& e) { return e.setattr(old_f, set_mode(0600), owner); }), Error::stale);
  EXPECT_EQ(refused([&](Edit& e) { return e.setattr(old_f, set_size(0), owner); }), Error::stale);
  EXPECT_EQ(refused([&](Edit& e) { return e.getxattr(old_f, "user.a", owner); }), Error::stale);
  EXPECT_EQ(refused([&](Edit& e) { return e.listxattr(old_f, owner); }), Error::stale);
  EXPECT_EQ(refused([&](Edit& e) { return e.setxattr(old_f, "user.b", Bytes{1}, meta::XattrFlag::either, owner); }), Error::stale);
  EXPECT_EQ(refused([&](Edit& e) { return e.removexattr(old_f, "user.a", owner); }), Error::stale);
  EXPECT_EQ(refused([&](Edit& e) { return e.extents(old_f, 0, 0); }), Error::stale);
  EXPECT_EQ(refused([&](Edit& e) { return e.write(old_f, 0, piece(1, 10), 0, 10, owner); }), Error::stale);
  EXPECT_EQ(refused([&](Edit& e) { return e.punch(old_f, 0, 10, owner); }), Error::stale);
  EXPECT_EQ(refused([&](Edit& e) { return e.lookup(old_d, "f"); }), Error::stale);
  EXPECT_EQ(refused([&](Edit& e) { return e.readdir(old_d, 2, 10); }), Error::stale);
  EXPECT_EQ(refused([&](Edit& e) { return e.make(old_d, "g", regular(), owner); }), Error::stale);
  EXPECT_EQ(refused([&](Edit& e) { return e.unlink(old_d, "f", owner); }), Error::stale);
  EXPECT_EQ(refused([&](Edit& e) { return e.rmdir(old_d, "f", owner); }), Error::stale);
  EXPECT_EQ(refused([&](Edit& e) { return e.rename(old_d, "f", root_ino, "f2", RenameFlag::none, owner); }), Error::stale);
  EXPECT_EQ(refused([&](Edit& e) { return e.rename(d.ino, "f", old_d, "f2", RenameFlag::none, owner); }), Error::stale);
  EXPECT_EQ(root, before);
  EXPECT_EQ(attr(f.ino).mode, 0644u);
  EXPECT_EQ(edit().lookup(d.ino, "f").value.ino, f.ino);
  // The right generation is decided as the bare number is.
  EXPECT_TRUE(run([&](Edit& e) { return e.setattr(meta::InodeRef{f.ino, f.generation}, set_mode(0600), owner); }).ok());
  EXPECT_EQ(attr(f.ino).mode, 0600u);
}

TEST_F(MergedEditTest, ExtendedAttributesByX1ToX5) {
  const Attr f = make(root_ino, "f", regular());
  const Bytes value{1, 2, 3};
  EXPECT_EQ(edit().setxattr(f.ino, "user.a", value, meta::XattrFlag::replace, owner).error, Error::no_data);
  EXPECT_TRUE(run([&](Edit& e) { return e.setxattr(f.ino, "user.a", value, meta::XattrFlag::create, owner); }).ok());
  EXPECT_EQ(edit().setxattr(f.ino, "user.a", value, meta::XattrFlag::create, owner).error, Error::exists);
  EXPECT_EQ(edit().getxattr(f.ino, "user.a", owner).value, value);
  EXPECT_EQ(edit().getxattr(f.ino, "user.b", owner).error, Error::no_data);
  EXPECT_EQ(edit().setxattr(f.ino, "trusted.a", value, meta::XattrFlag::either, owner).error, Error::not_permitted);
  EXPECT_EQ(edit().setxattr(f.ino, "other.a", value, meta::XattrFlag::either, owner).error, Error::not_supported);
  EXPECT_TRUE(run([&](Edit& e) { return e.setxattr(f.ino, "trusted.a", value, meta::XattrFlag::either, superuser); }).ok());
  EXPECT_EQ(edit().listxattr(f.ino, owner).value, (std::vector<std::string>{"user.a"}));
  EXPECT_EQ(edit().listxattr(f.ino, superuser).value, (std::vector<std::string>{"trusted.a", "user.a"}));
  EXPECT_TRUE(run([&](Edit& e) { return e.removexattr(f.ino, "user.a", owner); }).ok());
  EXPECT_EQ(edit().removexattr(f.ino, "user.a", owner).error, Error::no_data);
  // A name holding a NUL could not be listed.
  EXPECT_EQ(edit().setxattr(f.ino, std::string("user.\0a", 7), value, meta::XattrFlag::either, owner).error, Error::invalid);
  // A value past the volume's limit is too big.
  EXPECT_EQ(edit().setxattr(f.ino, "user.big", Bytes(meta::xattr_value_max + 1), meta::XattrFlag::either, owner).error, Error::too_big);
}

meta::Bytes acl_of(uint16_t owner_may, uint16_t mask, uint16_t other) {
  using Tag = meta::Acl::Tag;
  return test::acl_value({{Tag::owner, owner_may}, {Tag::user, 6, stranger.uid}, {Tag::group, 5}, {Tag::mask, mask}, {Tag::other, other}});
}

TEST_F(MergedEditTest, AnAclAndTheModeAreOneChange) {  // X.6, X.7, T.5
  const Attr f = make(root_ino, "f", regular(0600));
  const auto set = [&](const char* name, const Bytes& value, const Caller& by) {
    return run([&](Edit& e) { return e.setxattr(f.ino, name, value, meta::XattrFlag::either, by); }).error;
  };
  const auto stored = [&] { return edit().getxattr(f.ino, meta::acl_access_name, owner); };
  meta::SetAttr touch;
  touch.atime.kind = touch.mtime.kind = meta::TimeSet::Kind::now;
  EXPECT_EQ(edit().setattr(f.ino, touch, stranger).error, Error::access);
  EXPECT_EQ(set(meta::acl_access_name, acl_of(7, 6, 1), stranger), Error::not_permitted);
  EXPECT_EQ(set(meta::acl_access_name, Bytes{3}, owner), Error::invalid);
  EXPECT_EQ(set(meta::acl_default_name, acl_of(7, 6, 1), owner), Error::access);
  ASSERT_EQ(set(meta::acl_access_name, acl_of(7, 6, 1), owner), Error::none);
  // M.24: the mode and the ACL move under one stamp, so a merge takes both from one side.
  const Stamp set_at = last_stamp();
  EXPECT_EQ(attr(f.ino).mode, 0761u);
  EXPECT_EQ(record(f.ino).attr_stamp, set_at);
  EXPECT_TRUE(edit().setattr(f.ino, touch, stranger).ok());
  ASSERT_TRUE(run([&](Edit& e) { return e.setattr(f.ino, set_mode(0640), owner); }).ok());
  const Stamp changed_at = last_stamp();
  EXPECT_EQ(stored().value, acl_of(6, 4, 0));
  EXPECT_EQ(record(f.ino).attr_stamp, changed_at);
  EXPECT_EQ(edit().setattr(f.ino, touch, stranger).error, Error::access);

  // One that says no more than a mode takes the place of the one stored, as the mode.
  const Bytes plain = test::acl_value({{meta::Acl::Tag::owner, 6}, {meta::Acl::Tag::group, 0}, {meta::Acl::Tag::other, 4}});
  ASSERT_EQ(set(meta::acl_access_name, plain, owner), Error::none);
  EXPECT_EQ(attr(f.ino).mode, 0604u);
  EXPECT_FALSE(has(xattr_key(f.ino, meta::acl_access_name)));

  ASSERT_EQ(set(meta::acl_access_name, acl_of(7, 6, 1), owner), Error::none);
  EXPECT_EQ(edit().removexattr(f.ino, meta::acl_access_name, stranger).error, Error::not_permitted);
  EXPECT_TRUE(run([&](Edit& e) { return e.removexattr(f.ino, meta::acl_access_name, owner); }).ok());
  EXPECT_EQ(stored().error, Error::no_data);
  EXPECT_EQ(attr(f.ino).mode, 0761u);
  // Removing one that is not there succeeds and changes nothing.
  Edit again = edit();
  EXPECT_TRUE(again.removexattr(f.ino, meta::acl_access_name, owner).ok());
  EXPECT_TRUE(again.changes().empty());
}

TEST_F(MergedEditTest, ADefaultAclIsInheritedAndElseTheUmaskIsTaken) {  // K.3
  const NewNode asked{Type::regular, 0666, 0, {}, 027};
  const NewNode asked_dir{Type::directory, 0777, 0, {}, 027};
  const Attr d = make(root_ino, "d", asked_dir);
  EXPECT_EQ(d.mode, 0750u);
  EXPECT_EQ(make(d.ino, "before", asked).mode, 0640u);
  ASSERT_TRUE(run([&](Edit& e) { return e.setxattr(d.ino, meta::acl_default_name, acl_of(7, 7, 5), meta::XattrFlag::either, owner); }).ok());
  EXPECT_EQ(attr(d.ino).mode, 0750u);

  const Attr f = make(d.ino, "f", asked);
  EXPECT_EQ(f.mode, 0664u);
  EXPECT_EQ(edit().getxattr(f.ino, meta::acl_access_name, owner).value, acl_of(6, 6, 4));
  EXPECT_EQ(edit().getxattr(f.ino, meta::acl_default_name, owner).error, Error::no_data);
  const Attr sub = make(d.ino, "sub", asked_dir);
  EXPECT_EQ(sub.mode, 0775u);
  EXPECT_EQ(edit().getxattr(sub.ino, meta::acl_access_name, owner).value, acl_of(7, 7, 5));
  EXPECT_EQ(edit().getxattr(sub.ino, meta::acl_default_name, owner).value, acl_of(7, 7, 5));
  EXPECT_TRUE(edit().listxattr(make(d.ino, "l", NewNode{Type::symlink, 0777, 0, "f"}).ino, owner).value.empty());
}

TEST_F(MergedEditTest, AFileHoldsAttributesWithoutACountOrTotalBound) {
  // M.27: each attribute an entry of its own, however many, XFS's rule. A thousand of 300 bytes
  // each is past any per-file block.
  const Attr f = make(root_ino, "f", regular());
  Edit change = edit();
  for (size_t i = 0; i < 1000; ++i) {
    ASSERT_TRUE(change.setxattr(f.ino, "user." + std::to_string(i), Bytes(300, static_cast<uint8_t>(i)), meta::XattrFlag::create, owner).ok()) << i;
  }
  keep(change);
  // Each is an entry, and the record holds none.
  EXPECT_TRUE(has(xattr_key(f.ino, "user.999")));
  EXPECT_EQ(edit().getxattr(f.ino, "user.517", owner).value, Bytes(300, static_cast<uint8_t>(517)));
  EXPECT_EQ(edit().listxattr(f.ino, owner).value.size(), 1000u);
  // A change rewrites only the attribute it names, and the record's stamps.
  Edit one = edit();
  ASSERT_TRUE(one.setxattr(f.ino, "user.1", Bytes{9}, meta::XattrFlag::replace, owner).ok());
  std::set<std::string> changed;
  for (const auto& [key, value] : one.changes()) changed.insert(key);
  EXPECT_EQ(changed, (std::set<std::string>{file_key(f.ino), xattr_key(f.ino, "user.1")}));
  keep(one);
  EXPECT_EQ(edit().getxattr(f.ino, "user.1", owner).value, Bytes{9});
  EXPECT_TRUE(run([&](Edit& e) { return e.removexattr(f.ino, "user.1", owner); }).ok());
  EXPECT_FALSE(has(xattr_key(f.ino, "user.1")));
  EXPECT_EQ(edit().listxattr(f.ino, owner).value.size(), 999u);
}

TEST_F(MergedEditTest, AListingPastTheKernelsBoundIsTooBig) {
  // XATTR_LIST_MAX: 65,536 bytes of names, each with its NUL. 256 names of 255 bytes fill it.
  const Attr f = make(root_ino, "f", regular());
  const auto long_name = [](size_t i) {
    std::string name = "user." + std::to_string(i) + ".";
    return name + std::string(meta::xattr_name_max - name.size(), 'n');
  };
  Edit change = edit();
  for (size_t i = 0; i < 256; ++i) ASSERT_TRUE(change.setxattr(f.ino, long_name(i), Bytes{1}, meta::XattrFlag::create, owner).ok()) << i;
  // One the owner may not see counts only for the superuser.
  ASSERT_TRUE(change.setxattr(f.ino, "trusted.t", Bytes{1}, meta::XattrFlag::create, superuser).ok());
  keep(change);
  const auto listed = edit().listxattr(f.ino, owner);
  ASSERT_TRUE(listed.ok());
  EXPECT_EQ(listed.value.size(), 256u);
  EXPECT_EQ(edit().listxattr(f.ino, superuser).error, Error::too_big);
  // One more is held, and the owner's listing too is past the bound; the attributes still read.
  EXPECT_TRUE(run([&](Edit& e) { return e.setxattr(f.ino, "user.x", Bytes{2}, meta::XattrFlag::create, owner); }).ok());
  EXPECT_EQ(edit().listxattr(f.ino, owner).error, Error::too_big);
  EXPECT_EQ(edit().getxattr(f.ino, "user.x", owner).value, Bytes{2});
  // The bound counts the change set's own names too.
  Edit pending = edit();
  ASSERT_TRUE(pending.removexattr(f.ino, "user.x", owner).ok());
  EXPECT_TRUE(pending.listxattr(f.ino, owner).ok());
}

TEST_F(MergedEditTest, ANumberHoldingAnUnlinkedFilesEntriesIsDrawnAgain) {
  // M.18 and M.25: an unlinked file's content entries stay for collection, so a number holding
  // them is drawn again; a file made there would read the dead file's attributes.
  draws.line_up({10, 10, 20});
  const Attr dead = make(root_ino, "dead", regular());
  ASSERT_EQ(dead.ino, make_ino(1, 10));
  ASSERT_TRUE(run([&](Edit& e) { return e.setxattr(dead.ino, "user.secret", Bytes{7}, meta::XattrFlag::create, owner); }).ok());
  ASSERT_TRUE(run([&](Edit& e) { return e.unlink(root_ino, "dead", owner); }).ok());
  ASSERT_TRUE(has(xattr_key(dead.ino, "user.secret")));
  const Attr born = make(root_ino, "born", regular());
  EXPECT_EQ(born.ino, make_ino(1, 20));
  EXPECT_EQ(edit().getxattr(born.ino, "user.secret", owner).error, Error::no_data);
  EXPECT_TRUE(edit().listxattr(born.ino, owner).value.empty());
}

TEST_F(MergedEditTest, WriteLaysPiecesAndClaimsThem) {
  const Attr f = make(root_ino, "f", regular(06755), owner);
  Edit change = edit();
  const auto written = change.write(f.ino, 0, piece(1, 1000), 0, 1000, owner);
  ASSERT_TRUE(written.ok());
  EXPECT_TRUE(change.write(f.ino, 4096, piece(1, 1000), 0, 10, owner).ok());
  EXPECT_EQ(change.introduced(), (std::vector<Bytes>{piece(1, 1000).object}));
  keep(change);
  const Attr a = attr(f.ino);
  EXPECT_EQ(a.size, 4106u);
  // The bytes held, 1010, in 512-byte units.
  EXPECT_EQ(a.blocks, 2u);
  // D.5: an unprivileged write clears the set-ID bits.
  EXPECT_EQ(a.mode, 0755u);
  EXPECT_EQ(edit().extents(f.ino, 0, 0).value.size, 4106u);
  EXPECT_EQ(edit().statfs().bytes, 1010u);

  data::PieceRef odd = piece(2, 10);
  odd.object = Bytes(5, 2);
  EXPECT_EQ(edit().write(f.ino, 0, odd, 0, 10, owner).error, Error::invalid);
  EXPECT_EQ(edit().write(f.ino, 0, piece(2, 10), 5, 10, owner).error, Error::invalid);
  EXPECT_EQ(edit().write(f.ino, 0, piece(2, 10), 0, 0, owner).error, Error::invalid);
  EXPECT_EQ(edit().write(root_ino, 0, piece(2, 10), 0, 10, owner).error, Error::is_directory);

  const auto punched = run([&](Edit& e) { return e.punch(f.ino, 0, 1000, owner); });
  EXPECT_EQ(punched.value.size, 4106u);
  EXPECT_EQ(punched.value.blocks, 1u);
}

// ---- Keyed extents (decision 40) ---------------------------------------------

class MergedEditKeyedTest : public MergedEditTest {
 protected:
  // The file's extent entries in the committed tree, by key.
  std::map<std::string, ExtentEntry> entries(Ino ino) {
    std::map<std::string, ExtentEntry> out;
    tree.for_each_with_prefix(*root, store, extent_prefix(ino),
                              [&](const std::string& key, const Item& value) { out.emplace(key, std::get<ExtentEntry>(value)); });
    return out;
  }

  // Lays `count` one-byte extents, each a gap apart and from its own place in one piece, so none
  // joins; the model takes each too.
  void scatter(Ino ino, size_t count, data::ExtentMap& model) {
    for (size_t i = 0; i < count; ++i) {
      const uint64_t at = 10 * i;
      ASSERT_TRUE(run([&](Edit& e) { return e.write(ino, at, piece(1, 1 << 20), 2 * i, 1, owner); }).ok()) << i;
      ASSERT_TRUE(model.write(at, piece(1, 1 << 20), 2 * i, 1));
    }
  }

  // The file reads as the model, range by range over everything it holds.
  void expect_as(Ino ino, const data::ExtentMap& model) {
    uint64_t at = 0;
    for (;;) {
      const auto got = edit().extents(ino, at, meta::extents_range_max);
      ASSERT_TRUE(got.ok()) << meta::error_name(got.error);
      EXPECT_EQ(got.value, model.range(at, meta::extents_range_max)) << at;
      // On to the next range holding an extent.
      const uint64_t next = at + meta::extents_range_max;
      const auto& held = model.extents();
      const auto beyond = std::find_if(held.begin(), held.end(), [&](const data::Extent& e) { return e.offset + e.length > next; });
      if (beyond == held.end()) break;
      at = std::max(next, beyond->offset);
    }
    uint64_t stored = 0;
    for (const auto& extent : model.extents()) stored += extent.length;
    const Attr a = attr(ino);
    EXPECT_EQ(a.size, model.size());
    EXPECT_EQ(a.blocks, (stored + 511) / 512);
    const FileRecord r = record(ino);
    if (r.keyed) {
      EXPECT_EQ(r.stored, stored);
      EXPECT_EQ(r.extents.count(), 0u);
      // A punched range is an entry too, which the model does not hold (decision 68).
      size_t pieces = 0;
      for (const auto& [key, entry] : entries(ino)) pieces += entry.piece ? 1 : 0;
      EXPECT_EQ(pieces, model.extent_count());
    }
  }
};

TEST_F(MergedEditKeyedTest, AFileKeysItsExtentsPastTheHeldBound) {
  const Attr f = make(root_ino, "f", regular());
  data::ExtentMap model;
  scatter(f.ino, held_extents_max, model);
  EXPECT_FALSE(record(f.ino).keyed);
  EXPECT_TRUE(entries(f.ino).empty());
  scatter(f.ino, held_extents_max + 1, model);
  const FileRecord r = record(f.ino);
  EXPECT_TRUE(r.keyed);
  expect_as(f.ino, model);
  // Each extent under its end.
  for (const auto& extent : model.extents()) EXPECT_TRUE(has(extent_key(f.ino, extent.offset + extent.length))) << extent.offset;
  EXPECT_EQ(edit().statfs().bytes, held_extents_max + 1);
}

// D.10, from its rule: a byte is data when a piece holds it, and the file's end is a hole.
class MergedEditSeekTest : public MergedEditKeyedTest {
 protected:
  // The answer, asked on from where each step had looked to; nothing for no_address.
  static std::optional<uint64_t> sought(const Edit& in, Ino ino, uint64_t from, meta::Seek what) {
    for (uint64_t at = from;;) {
      const auto step = in.seek(ino, at, what);
      if (!step.ok()) {
        EXPECT_EQ(step.error, Error::no_address) << from;
        return std::nullopt;
      }
      if (step.value.found) return step.value.offset;
      if (step.value.offset <= at) {
        ADD_FAILURE() << "a step that did not move on, from " << at;
        return std::nullopt;
      }
      at = step.value.offset;
    }
  }

  static void expect_sought(const Edit& in, Ino ino, const data::ExtentMap& model) {
    std::vector<bool> held(model.size(), false);
    for (const auto& extent : model.extents()) std::fill_n(held.begin() + static_cast<std::ptrdiff_t>(extent.offset), extent.length, true);
    for (uint64_t from = 0; from <= held.size() + 1; ++from) {
      std::optional<uint64_t> data_at;
      std::optional<uint64_t> hole_at;
      if (from < held.size()) hole_at = held.size();
      for (uint64_t at = held.size(); at-- > from;) (held.at(at) ? data_at : hole_at) = at;
      EXPECT_EQ(sought(in, ino, from, meta::Seek::data), data_at) << from;
      EXPECT_EQ(sought(in, ino, from, meta::Seek::hole), hole_at) << from;
    }
  }
};

TEST_F(MergedEditSeekTest, AHeldFilesDataAndHolesAreFound) {
  const Attr f = make(root_ino, "f", regular());
  data::ExtentMap model;
  expect_sought(edit(), f.ino, model);
  Edit change = edit();
  for (const uint64_t at : {10u, 20u, 50u}) {
    const auto tag = static_cast<uint8_t>(at);
    ASSERT_TRUE(change.write(f.ino, at, piece(tag, 10), 0, 10, owner).ok());
    ASSERT_TRUE(model.write(at, piece(tag, 10), 0, 10));
  }
  ASSERT_TRUE(change.punch(f.ino, 52, 3, owner).ok());
  ASSERT_TRUE(model.punch(52, 3));
  // Data reaches the size here, and a hole does once it has grown.
  expect_sought(change, f.ino, model);
  ASSERT_TRUE(change.setattr(f.ino, set_size(100), owner).ok());
  ASSERT_TRUE(model.truncate(100));
  keep(change);
  expect_sought(edit(), f.ino, model);
}

TEST_F(MergedEditSeekTest, AKeyedFilesDataAndHolesAreFound) {
  const Attr f = make(root_ino, "f", regular());
  data::ExtentMap model;
  scatter(f.ino, held_extents_max + 5, model);
  ASSERT_TRUE(record(f.ino).keyed);
  expect_sought(edit(), f.ino, model);

  // Over the tree: an entry replaced, some gone, one between, one past the last, and a punched range.
  Edit change = edit();
  const auto lay = [&](uint64_t at, uint8_t tag, uint64_t length) {
    ASSERT_TRUE(change.write(f.ino, at, piece(tag, 1000), 0, length, owner).ok());
    ASSERT_TRUE(model.write(at, piece(tag, 1000), 0, length));
  };
  lay(100, 2, 25);
  lay(200, 3, 1);
  lay(205, 4, 2);
  lay(10 * (held_extents_max + 6), 5, 7);
  ASSERT_TRUE(change.punch(f.ino, 300, 35, owner).ok());
  ASSERT_TRUE(model.punch(300, 35));
  expect_sought(change, f.ino, model);
  keep(change);
  expect_sought(edit(), f.ino, model);
  ASSERT_TRUE(run([&](Edit& e) { return e.setattr(f.ino, set_size(1005), owner); }).ok());
  ASSERT_TRUE(model.truncate(1005));
  expect_sought(edit(), f.ino, model);
}

TEST_F(MergedEditSeekTest, ALongSearchSaysHowFarItLooked) {
  const Attr f = make(root_ino, "f", regular());
  Edit change = edit();
  // Side by side and none joined: one more than a step looks at.
  for (uint64_t i = 0; i <= meta::seek_extents_max; ++i) ASSERT_TRUE(change.write(f.ino, i, piece(1, 1 << 20), 2 * i, 1, owner).ok()) << i;
  keep(change);
  EXPECT_EQ(edit().seek(f.ino, 0, meta::Seek::hole).value, (meta::Sought{meta::seek_extents_max, false}));
  EXPECT_EQ(edit().seek(f.ino, meta::seek_extents_max, meta::Seek::hole).value, (meta::Sought{meta::seek_extents_max + 1, true}));
  // The last one looked at ends at the size, which is a hole.
  EXPECT_EQ(edit().seek(f.ino, 1, meta::Seek::hole).value, (meta::Sought{meta::seek_extents_max + 1, true}));
  EXPECT_EQ(edit().seek(f.ino, 1, meta::Seek::data).value, (meta::Sought{1, true}));

  // Punched ranges are entries looked at too. The gaps between the writes are holes the shrink laid, so the
  // punches are another change's: one change's holes side by side are one entry.
  Edit writes = edit();
  ASSERT_TRUE(writes.setattr(f.ino, set_size(0), owner).ok());
  const uint64_t last = 10 * (meta::seek_extents_max + 1);
  for (uint64_t i = 0; i <= meta::seek_extents_max + 1; ++i) ASSERT_TRUE(writes.write(f.ino, 10 * i, piece(1, 1 << 20), 2 * i, 1, owner).ok()) << i;
  keep(writes);
  Edit punches = edit();
  for (uint64_t i = 0; i <= meta::seek_extents_max; ++i) ASSERT_TRUE(punches.punch(f.ino, 10 * i, 1, owner).ok()) << i;
  keep(punches);
  EXPECT_EQ(edit().seek(f.ino, 0, meta::Seek::data).value, (meta::Sought{10 * (meta::seek_extents_max / 2), false}));
  EXPECT_EQ(sought(edit(), f.ino, 0, meta::Seek::data), last);
  EXPECT_EQ(edit().seek(f.ino, 0, meta::Seek::hole).value, (meta::Sought{0, true}));
}

TEST_F(MergedEditSeekTest, OnlyAFileIsSought) {
  EXPECT_EQ(edit().seek(root_ino, 0, meta::Seek::data).error, Error::is_directory);
  EXPECT_EQ(edit().seek(make_ino(1, 99), 0, meta::Seek::data).error, Error::stale);
  const Attr pipe = make(root_ino, "p", {Type::fifo, 0644, 0, ""});
  EXPECT_EQ(edit().seek(pipe.ino, 0, meta::Seek::hole).error, Error::invalid);
}

TEST_F(MergedEditKeyedTest, AKeyedChangeTouchesOnlyItsRange) {
  const Attr f = make(root_ino, "f", regular());
  data::ExtentMap model;
  scatter(f.ino, 4 * held_extents_max, model);
  ASSERT_TRUE(record(f.ino).keyed);

  // Over extents 100 to 102 (at 1000, 1010, 1020) and joining none: the three go, one comes, and no
  // other entry is in the change set.
  Edit change = edit();
  ASSERT_TRUE(change.write(f.ino, 1000, piece(2, 100), 0, 25, owner).ok());
  ASSERT_TRUE(model.write(1000, piece(2, 100), 0, 25));
  size_t touched = 0;
  for (const auto& [key, value] : change.changes()) {
    if (const auto at = extent_of_key(key)) {
      ++touched;
      EXPECT_GE(at->second, 1000u) << key.size();
      EXPECT_LE(at->second, 1031u);
    }
  }
  EXPECT_EQ(touched, 4u);
  keep(change);
  expect_as(f.ino, model);

  // A punch cutting an extent's end and the next's start keeps the two parts.
  ASSERT_TRUE(run([&](Edit& e) { return e.punch(f.ino, 1010, 30, owner); }).ok());
  ASSERT_TRUE(model.punch(1010, 30));
  expect_as(f.ino, model);

  // Growing is the size alone.
  Edit grow = edit();
  ASSERT_TRUE(grow.setattr(f.ino, set_size(uint64_t{1} << 40), owner).ok());
  ASSERT_TRUE(model.truncate(uint64_t{1} << 40));
  EXPECT_EQ(grow.changes().size(), 1u);
  EXPECT_TRUE(grow.changes().count(file_key(f.ino)));
  keep(grow);
  expect_as(f.ino, model);

  // Shrinking drops the entries past the size and cuts the one across it.
  ASSERT_TRUE(run([&](Edit& e) { return e.setattr(f.ino, set_size(1005), owner); }).ok());
  ASSERT_TRUE(model.truncate(1005));
  expect_as(f.ino, model);
}

// A keyed file of appends, each change beside the same one to its ranges whole.
class MergedEditAppendTest : public MergedEditKeyedTest {
 protected:
  static constexpr uint64_t each = 10;

  MergedEditAppendTest() {
    f = make(root_ino, "f", regular()).ino;
    for (size_t i = 0; i < held_extents_max + 8; ++i) append({});
    EXPECT_TRUE(record(f).keyed);
  }

  // Appends ten bytes and answers the group.
  Stamp append(const Stamp& group) {
    const auto laid = run([&](Edit& e) { return e.append(f, group, piece(3, each), 0, each, owner); });
    EXPECT_TRUE(laid.ok()) << meta::error_name(laid.error);
    const Stamp made = last_stamp();
    EXPECT_EQ(laid.value.group, group == Stamp{} ? made : group);
    EXPECT_TRUE(whole.append(piece(3, each), 0, each, laid.value.group, made));
    EXPECT_EQ(laid.value.attr.size, whole.size());
    return laid.value.group;
  }

  // Makes a change to the file, and the same to the ranges with its stamp.
  void both(const std::function<bool(Edit&)>& change, const std::function<void(const Stamp&)>& model) {
    EXPECT_TRUE(run(change));
    model(last_stamp());
    expect_whole();
  }

  void expect_whole() {
    std::vector<Range> held;
    for (const auto& [key, entry] : entries(f)) {
      held.push_back(Range{extent_of_key(key)->second - entry.length, entry.length, entry.piece, entry.piece_offset, entry.stamp, entry.group, entry.laid});
    }
    EXPECT_EQ(held, whole.ranges());
    const FileRecord r = record(f);
    EXPECT_EQ(r.extents.bounds(), whole.bounds());
    EXPECT_EQ(r.size(), whole.size());
    uint64_t stored = 0;
    for (const auto& range : held) stored += range.piece ? range.length : 0;
    EXPECT_EQ(r.stored, stored);
  }

  Ino f = 0;
  Ranges whole;
};

// M.7b: an append to a long file is its own entry and the record, whatever the file's length.
TEST_F(MergedEditAppendTest, AKeyedAppendChangesOneEntry) {
  expect_whole();
  const uint64_t end = whole.size();
  Edit change = edit();
  ASSERT_TRUE(change.append(f, {}, piece(3, each), 0, each, owner).ok());
  EXPECT_EQ(change.changes().size(), 2u);
  EXPECT_TRUE(change.changes().count(file_key(f)));
  EXPECT_TRUE(change.changes().count(extent_key(f, end + each)));
  EXPECT_EQ(change.introduced().size(), 1u);
}

TEST_F(MergedEditAppendTest, AKeyedGroupsLaterPieceMovesALaterGroupAlong) {
  const Stamp first = append({});
  append({});
  append(first);
  expect_whole();
}

// M.7b: an append goes at the end the file has when it is committed, though the committing node's clock
// is behind the appends held, or stands still, or steps back within one flush.
TEST_F(MergedEditAppendTest, AnAppendByAClockBehindGoesAtTheEnd) {
  const Ino short_file = make(root_ino, "short", regular()).ino;
  ASSERT_TRUE(run([&](Edit& e) { return e.append(short_file, {}, piece(3, each), 0, each, owner); }).ok());
  uint8_t tag = 10;
  uint64_t sequence = 5000;
  for (const Ino ino : {short_file, f}) {
    // Each a change at one early time, its piece told by its tag.
    const auto late = [&](const Stamp& group) {
      const uint64_t end = attr(ino).size;
      Edit change(tree, root, store, stamp(1, 1, ++sequence), 1, draws.draw());
      const auto laid = change.append(ino, group, piece(++tag, each), 0, each, owner);
      EXPECT_TRUE(laid.ok()) << meta::error_name(laid.error);
      keep(change);
      const auto at_end = edit().extents(ino, end, each);
      EXPECT_TRUE(at_end.ok());
      EXPECT_EQ(at_end.value.size, end + each);
      EXPECT_EQ(at_end.value.extents, (std::vector<data::Extent>{{end, each, piece(tag, each), 0}}));
      return laid.value.group;
    };
    const Stamp group = late({});
    EXPECT_EQ(late(group), group);
    EXPECT_EQ(late(group), group);
    EXPECT_LT(group, late({}));
  }
}

// K.9's changes carry a time alone: two appends in one reading of the clock are two appends.
TEST_F(MergedEditAppendTest, AppendsUnderOneStampAreEachLaid) {
  for (int i = 0; i < 2; ++i) {
    const uint64_t end = attr(f).size;
    Stamp only_time;
    only_time.time = 1000000;
    Edit change(tree, root, store, only_time, 1, draws.draw());
    ASSERT_TRUE(change.append(f, {}, piece(3, each), 0, each, owner).ok());
    keep(change);
    EXPECT_EQ(attr(f).size, end + each);
  }
}

TEST_F(MergedEditAppendTest, KeyedChangesInsideTheAppendsAnswerAsTheWholeRangesDo) {
  both([&](Edit& e) { return e.write(f, 105, piece(5, 20), 0, 20, owner).ok(); },
       [&](const Stamp& at) { ASSERT_TRUE(whole.write(105, piece(5, 20), 0, 20, at)); });
  // Those past the change are appends still.
  EXPECT_TRUE(whole.ranges().back().appended());
  both([&](Edit& e) { return e.punch(f, 200, 15, owner).ok(); }, [&](const Stamp& at) { whole.punch(200, 15, at); });
  // Below the appends that are left, which stay as they are.
  both([&](Edit& e) { return e.write(f, 0, piece(6, 10), 0, 10, owner).ok(); }, [&](const Stamp& at) { ASSERT_TRUE(whole.write(0, piece(6, 10), 0, 10, at)); });
  append({});
  expect_whole();
  const uint64_t past = whole.size() + 100;
  both([&](Edit& e) { return e.write(f, past, piece(7, 10), 0, 10, owner).ok(); },
       [&](const Stamp& at) { ASSERT_TRUE(whole.write(past, piece(7, 10), 0, 10, at)); });
  append({});
  both([&](Edit& e) { return e.setattr(f, set_size(305), owner).ok(); }, [&](const Stamp& at) { ASSERT_TRUE(whole.truncate(305, at)); });
  append({});
  expect_whole();
}

// Decision 88: a keyed write sent again is decided as the whole ranges decide it.
TEST_F(MergedEditAppendTest, AKeyedWriteSentAgainIsDecidedAsTheWholeRangesDecideIt) {
  const auto clock = [&] { return meta::Seen{{last_stamp().dot.author, last_stamp().dot.sequence}}; };
  const auto saw = [](const meta::Seen& seen) { return [seen](const Stamp& stamp) { return dagda::heads::clock_covers(seen, stamp.dot); }; };
  // Lost over the first appends, another's write having fixed them since.
  const meta::Seen first = clock();
  both([&](Edit& e) { return e.write(f, 105, piece(5, 20), 0, 20, owner).ok(); },
       [&](const Stamp& at) { ASSERT_TRUE(whole.write(105, piece(5, 20), 0, 20, at)); });
  both([&](Edit& e) { return e.write(f, 95, piece(6, 40), 0, 40, owner, first).ok(); },
       [&](const Stamp& at) { ASSERT_EQ(whole.write_again(95, piece(6, 40), 0, 40, at, saw(first)), Rewrite::laid); });

  // Over an append it had not seen: refused, and nothing changes.
  const uint64_t end = whole.size();
  append({});
  const auto expect_refused = [&](uint8_t tag) {
    Edit unsure = edit();
    EXPECT_EQ(unsure.write(f, end, piece(tag, 5), 0, 5, owner, first).error, Error::io);
    EXPECT_TRUE(unsure.changes().empty());
    EXPECT_TRUE(unsure.introduced().empty());
    Ranges model = whole;
    EXPECT_EQ(model.write_again(end, piece(tag, 5), 0, 5, last_stamp(), saw(first)), Rewrite::unsure);
    EXPECT_EQ(model, whole);
  };
  expect_refused(7);

  // All of it newer: done, and nothing changes, not even a time.
  const Attr before = attr(f);
  Edit left = edit();
  const auto answered = left.write(f, 105, piece(8, 20), 0, 20, owner, first);
  ASSERT_TRUE(answered.ok());
  EXPECT_EQ(answered.value, before);
  EXPECT_TRUE(left.changes().empty());
  EXPECT_TRUE(left.introduced().empty());

  // The same with a shrink it had not seen as well.
  both([&](Edit& e) { return e.setattr(f, set_size(end), owner).ok(); }, [&](const Stamp& at) { ASSERT_TRUE(whole.truncate(end, at)); });
  append({});
  expect_refused(9);
}

TEST_F(MergedEditKeyedTest, KeyedChangesAnswerAsOneWholeMap) {
  const Attr f = make(root_ino, "f", regular());
  data::ExtentMap model;
  scatter(f.ino, held_extents_max + 1, model);
  // A fixed sequence from a fixed seed: writes of several pieces, punches and truncates over a
  // megabyte, each checked against the same change to one map.
  uint64_t seed = 0x9e3779b97f4a7c15;
  const auto next = [&](uint64_t bound) {
    seed = seed * 6364136223846793005u + 1442695040888963407u;
    return (seed >> 33) % bound;
  };
  for (int i = 0; i < 400; ++i) {
    const uint64_t offset = next(1 << 20);
    const uint64_t length = 1 + next(8192);
    switch (next(8)) {
      case 0: {
        ASSERT_TRUE(run([&](Edit& e) { return e.punch(f.ino, offset, length, owner); }).ok()) << i;
        ASSERT_TRUE(model.punch(offset, length));
        break;
      }
      case 1: {
        ASSERT_TRUE(run([&](Edit& e) { return e.setattr(f.ino, set_size(offset), owner); }).ok()) << i;
        ASSERT_TRUE(model.truncate(offset));
        break;
      }
      default: {
        const auto from = piece(static_cast<uint8_t>(1 + next(4)), 16384);
        const uint64_t piece_offset = next(16384 - length + 1);
        ASSERT_TRUE(run([&](Edit& e) { return e.write(f.ino, offset, from, piece_offset, length, owner); }).ok()) << i;
        ASSERT_TRUE(model.write(offset, from, piece_offset, length));
        break;
      }
    }
    expect_as(f.ino, model);
    if (HasFatalFailure() || HasFailure()) return;
  }
  EXPECT_TRUE(record(f.ino).keyed);
}

TEST_F(MergedEditKeyedTest, UnlinkLeavesTheEntriesForCollection) {
  const Attr f = make(root_ino, "f", regular());
  data::ExtentMap model;
  scatter(f.ino, held_extents_max + 1, model);
  ASSERT_TRUE(run([&](Edit& e) { return e.unlink(root_ino, "f", owner); }).ok());
  EXPECT_FALSE(has(file_key(f.ino)));
  EXPECT_EQ(entries(f.ino).size(), held_extents_max + 1);
}

TEST_F(MergedEditKeyedTest, ARangeAnswersEveryExtentInItHoweverMany) {
  const Attr f = make(root_ino, "f", regular());
  // Past data::max_extents, the bound a whole map once had and an ExtentMap model still has: one-byte
  // extents ten apart, each from its own place in one piece.
  const size_t count = data::max_extents + 10;
  const auto from = piece(1, 1 << 20);
  for (size_t i = 0; i < count; ++i) ASSERT_TRUE(run([&](Edit& e) { return e.write(f.ino, 10 * i, from, 2 * i, 1, owner); }).ok()) << i;
  ASSERT_TRUE(record(f.ino).keyed);
  const uint64_t size = 10 * (count - 1) + 1;
  const auto whole = edit().extents(f.ino, 0, size);
  ASSERT_TRUE(whole.ok()) << meta::error_name(whole.error);
  EXPECT_EQ(whole.value.size, size);
  ASSERT_EQ(whole.value.extents.size(), count);
  for (size_t i = 0; i < count; ++i) EXPECT_EQ(whole.value.extents[i], (data::Extent{10 * i, 1, from, 2 * i})) << i;
  const auto plan = whole.value.read(0, size);
  EXPECT_EQ(plan.size(), 2 * count - 1);

  // A range from hole to hole takes the extents inside it and none outside.
  const auto part = edit().extents(f.ino, 15, 20);
  ASSERT_TRUE(part.ok());
  ASSERT_EQ(part.value.extents.size(), 2u);
  EXPECT_EQ(part.value.extents[0].offset, 20u);
  EXPECT_EQ(part.value.extents[1].offset, 30u);
  // At or past the size: the size alone.
  const auto past = edit().extents(f.ino, size, 100);
  ASSERT_TRUE(past.ok());
  EXPECT_EQ(past.value.size, size);
  EXPECT_TRUE(past.value.extents.empty());
}

TEST_F(MergedEditKeyedTest, ARangeIsCutToTheLongestAnswer) {
  const Attr f = make(root_ino, "f", regular());
  data::ExtentMap model;
  scatter(f.ino, held_extents_max + 1, model);
  ASSERT_TRUE(model.write(meta::extents_range_max + 100, piece(3, 10), 0, 10));
  ASSERT_TRUE(run([&](Edit& e) { return e.write(f.ino, meta::extents_range_max + 100, piece(3, 10), 0, 10, owner); }).ok());
  const auto got = edit().extents(f.ino, 0, uint64_t{1} << 40);
  ASSERT_TRUE(got.ok());
  EXPECT_EQ(got.value.size, model.size());
  EXPECT_EQ(got.value.extents.size(), held_extents_max + 1);
  EXPECT_EQ(got.value, model.range(0, meta::extents_range_max));
}

TEST_F(MergedEditTest, AHeldFileAnswersARangeToo) {
  const Attr f = make(root_ino, "f", regular());
  ASSERT_TRUE(run([&](Edit& e) { return e.write(f.ino, 0, piece(1, 100), 0, 100, owner); }).ok());
  ASSERT_TRUE(run([&](Edit& e) { return e.write(f.ino, 1000, piece(2, 100), 0, 100, owner); }).ok());
  const auto got = edit().extents(f.ino, 500, 200);
  ASSERT_TRUE(got.ok());
  EXPECT_EQ(got.value.size, 1100u);
  EXPECT_TRUE(got.value.extents.empty());
  const auto read = got.value.read(500, 200);
  ASSERT_EQ(read.size(), 1u);
  EXPECT_FALSE(read[0].piece.has_value());
  EXPECT_EQ(edit().extents(root_ino, 0, 1).error, Error::is_directory);
}

TEST_F(MergedEditTest, StatfsCountsEveryFile) {
  make(root_ino, "a", regular());
  const Attr d = make(root_ino, "d", directory());
  make(d.ino, "b", regular());
  EXPECT_EQ(edit().statfs().inodes, 4u);
}

// ---- The mutation -------------------------------------------------------------

class MergedMutationTest : public MergedEditTest {
 protected:
  // A founded head on the tree the fixture built, node 1 holding prefix 1.
  dagda::heads::State parent() {
    Head head;
    head.floor = 1;
    head.clock[node(9)] = 3;
    head.root = root;
    head.prefixes[1] = node(1);
    head.prefixes[2] = node(2);
    return std::make_shared<const Head>(head);
  }

  struct Attempt {
    dagda::heads::Record record;
    dagda::heads::HeadFields fields;
    std::optional<dagda::heads::ExternalIdentity> identity;
    dagda::heads::TreePause pause;
  };

  dagda::heads::MutationContext context(Attempt& attempt, const dagda::heads::State& state, uint8_t at) {
    return dagda::heads::MutationContext{attempt.record, state, attempt.fields, Dot{node(200), 7}, attempt.identity,
                                         store,          store, 5000,           attempt.pause,     node(at)};
  }

  const Codec codec{tree};
};

TEST_F(MergedMutationTest, ADeltaGivesTheHeadTheMutationMade) {
  const auto state = parent();
  Attr made;
  draws.line_up({1});
  EditMutation mutation(tree, state, draws.draw(), [&](Edit& e) {
    const auto reply = e.make(root_ino, "f", regular(), owner);
    made = reply.value;
    return reply.error;
  });
  Attempt attempt;
  attempt.identity = dagda::heads::ExternalIdentity{node(50), 4};
  const auto ctx = context(attempt, state, 1);
  mutation.edit(ctx);
  mutation.stamp(ctx);
  mutation.advance_clock(ctx);
  mutation.apply(ctx);
  const auto made_state = mutation.state();
  const Head& after = Codec::head_of(made_state);
  EXPECT_EQ(made.ino, make_ino(1, 1));
  EXPECT_EQ(after.clock.at(node(200)), 7u);
  EXPECT_EQ(after.clock.at(node(50)), 4u);
  EXPECT_EQ(after.clock.at(node(9)), 3u);
  ASSERT_TRUE(after.root.has_value());
  const auto found = tree.lookup(*after.root, file_key(made.ino), store);
  ASSERT_TRUE(found.has_value());
  const auto& file = std::get<FileRecord>(*found);
  // The change's stamp: the attempt's time, node and dot.
  EXPECT_EQ(file.name_stamp, (Stamp{5000, node(1), Dot{node(200), 7}}));
  EXPECT_EQ(file.born, file.name_stamp);
  EXPECT_EQ(file.mtime, 5000);

  const Bytes delta = mutation.delta();
  codec.check_delta(delta);
  const auto applied = codec.apply_delta(state, delta, &store);
  EXPECT_EQ(Codec::head_of(applied), after);
}

TEST_F(MergedMutationTest, ARefusalEndsTheMutation) {
  make(root_ino, "f", regular());
  const auto state = parent();
  EditMutation mutation(tree, state, draws.draw(), [&](Edit& e) { return e.make(root_ino, "f", regular(), owner).error; });
  Attempt attempt;
  try {
    mutation.edit(context(attempt, state, 1));
    FAIL() << "not refused";
  } catch (const Refused& refused) {
    EXPECT_EQ(refused.error, Error::exists);
  }
}

TEST_F(MergedMutationTest, ANodeNumbersUnderItsOwnPrefix) {
  const auto state = parent();
  Attr made;
  draws.line_up({1});
  EditMutation mutation(tree, state, draws.draw(), [&](Edit& e) {
    const auto reply = e.make(root_ino, "g", regular(), owner);
    made = reply.value;
    return reply.error;
  });
  Attempt attempt;
  const auto ctx = context(attempt, state, 2);
  mutation.edit(ctx);
  mutation.advance_clock(ctx);
  mutation.apply(ctx);
  EXPECT_EQ(made.ino, make_ino(2, 1));

  // A node with no prefix makes no file.
  EditMutation none(tree, state, draws.draw(), [&](Edit& e) { return e.make(root_ino, "h", regular(), owner).error; });
  Attempt other;
  EXPECT_THROW(none.edit(context(other, state, 3)), Refused);
}

TEST_F(MergedMutationTest, AWriteClaimsItsPiece) {
  const Attr f = make(root_ino, "f", regular());
  const auto state = parent();
  EditMutation mutation(tree, state, draws.draw(), [&](Edit& e) { return e.write(f.ino, 0, piece(9, 100), 0, 100, owner).error; });
  Attempt attempt;
  const auto ctx = context(attempt, state, 1);
  mutation.edit(ctx);
  mutation.advance_clock(ctx);
  mutation.apply(ctx);
  const auto claims = mutation.introduced(ctx);
  ASSERT_EQ(claims.data.size(), 1u);
  EXPECT_EQ(Bytes(claims.data[0].bytes.begin(), claims.data[0].bytes.end()), piece(9, 100).object);
  EXPECT_EQ(claims.brought, claims.data);
}

// M.22: a truncate of any length is one commit, refused for nothing. Past delta_changes_max changes
// a delta cannot carry it, so the mutation gives no delta and Dagda sends the head whole (an empty
// delta is the whole record, H9).
TEST_F(MergedMutationTest, ATruncatePastWhatADeltaCarriesCommitsWhole) {
  const Attr f = make(root_ino, "f", regular());
  const size_t count = delta_changes_max + 1;
  const auto from = piece(1, 4 * count);
  Edit lay = edit();
  for (size_t i = 0; i < count; ++i) ASSERT_TRUE(lay.write(f.ino, 10 * i, from, 2 * i, 1, owner).ok()) << i;
  keep(lay);
  ASSERT_TRUE(record(f.ino).keyed);

  const auto state = parent();
  EditMutation mutation(tree, state, draws.draw(), [&](Edit& e) { return e.setattr(f.ino, set_size(0), owner).error; });
  Attempt attempt;
  const auto ctx = context(attempt, state, 1);
  mutation.edit(ctx);
  mutation.advance_clock(ctx);
  mutation.apply(ctx);
  Bytes delta;
  ASSERT_NO_THROW(delta = mutation.delta());
  EXPECT_TRUE(delta.empty());
  const auto made = mutation.state();
  const Head& after = Codec::head_of(made);
  ASSERT_TRUE(after.root.has_value());
  root = after.root;
  EXPECT_EQ(attr(f.ino).size, 0u);
  size_t left = 0;
  tree.for_each_with_prefix(*root, store, extent_prefix(f.ino), [&](const std::string&, const Item&) { ++left; });
  EXPECT_EQ(left, 0u);
}

// A change a delta can carry still gives one, and it applies to the head the mutation made.
TEST_F(MergedMutationTest, ATruncateADeltaCarriesGivesTheDelta) {
  const Attr f = make(root_ino, "f", regular());
  const auto from = piece(1, 1 << 20);
  Edit lay = edit();
  for (size_t i = 0; i < 2 * held_extents_max; ++i) ASSERT_TRUE(lay.write(f.ino, 10 * i, from, 2 * i, 1, owner).ok()) << i;
  keep(lay);
  const auto state = parent();
  EditMutation mutation(tree, state, draws.draw(), [&](Edit& e) { return e.setattr(f.ino, set_size(0), owner).error; });
  Attempt attempt;
  const auto ctx = context(attempt, state, 1);
  mutation.edit(ctx);
  mutation.advance_clock(ctx);
  mutation.apply(ctx);
  const Bytes delta = mutation.delta();
  ASSERT_FALSE(delta.empty());
  EXPECT_EQ(Codec::head_of(codec.apply_delta(state, delta, &store)), Codec::head_of(mutation.state()));
}

dagda::heads::State genesis_state() {
  Head head;
  head.floor = 0;
  return std::make_shared<const Head>(head);
}

TEST_F(MergedMutationTest, GenesisTakesNoChange) {
  const dagda::heads::State genesis = genesis_state();
  EditMutation mutation(tree, genesis, draws.draw(), [](Edit&) { return Error::none; });
  Attempt attempt;
  EXPECT_THROW(mutation.edit(context(attempt, genesis, 1)), std::logic_error);
}

}  // namespace
}  // namespace ath::merged
