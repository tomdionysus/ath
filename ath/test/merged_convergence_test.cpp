//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// The merged engine across nodes, splits and heals (4b's gate; docs/operations.md Part 3), judged
// by Dannan's convergence checker (dannan/test/fixtures/sim/convergence.h). Three nodes, each an
// Engine over its own head, are split into sides; each scenario makes the changes that force one
// path of the merge (ath/merged/merge.cpp), and between changes nodes on one side reconcile as
// Dagda's reconciler does (a head that covers the other is taken, else the merge of the two, minted
// alike on both sides). Once the last split has healed and the nodes have reconciled, every scenario
// proves:
//
//   M.3, M.8     every node holds the same namespace and clock.
//   M.1, M.7     no acknowledged change is lost: a made file is there, in the namespace or kept as a
//                conflict, unless a removal of it was acknowledged; an attribute set is on its file
//                or on a conflict kept of it, unless a later change to that file saw it (M.8, M.12).
//   M.10, M.11   every merged head is whole: each file but the root has its first name, in a
//                directory that holds it and lists it, and reaches the root without a cycle, or is
//                unnamed and holds further names; each further name is of its file, listed in its
//                directory under its number; each file's count of further names and each
//                directory's counts agree with what is there (M.14, decision 66).
//
// and each proves the outcome its path owes:
//
//   settle, one side         a file made on one side stays; one removed where its last change was
//                            seen goes (M.8).
//   settle, unseen change    a removal yields to a change it did not see (M.8).
//   settle, content          two unseen changes to one file: the later stands, the other is a
//                            content conflict (M.7).
//   settle, name             a renamed file keeps a change made on the other side (M.9).
//   restore_parents          a removed directory comes back holding what was made in it (M.10).
//   undo_cycles              crossed directory moves: the later stands, the other is a cycle
//                            conflict (M.11a).
//   resolve_clashes          two files for one name: the later stands, the other a name conflict
//                            (M.7); a directory holding entries keeps its name over a file (M.11);
//                            of two such directories the other is renamed beside it; a file a
//                            rename replaced, changed unseen, comes back and gives way; a further
//                            name gives way alone, or stands over a file made earlier; a first name
//                            of a file holding others gives way alone; two names of one file at one
//                            place are one (decision 66).
//   settle_names             further names given on both sides both stand; one given beside a
//                            removal brings its file back under it alone (M.8, decision 66).
//   settle, unnamed          a record left unnamed yields to a rename it did not see (decision 66).
//   settle_conflicts         a conflict goes with its removed file; a file that gave way and came
//                            back with an unseen change gives way again, the conflict holding that
//                            change (M.11).
//   merge order              three heads merged in either order give one namespace (M.3).
//
// Each scenario runs once; each is red with its path's handling taken out. The nodes share one node
// store, standing for the reads a node makes of its peers' trees. Each node's wall clock is skewed
// from the others' by less than the gap between two changes, so "later" follows the scenario.

#include <gtest/gtest.h>

#include <array>
#include <boost/asio/io_context.hpp>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <vector>

#include "ath/merged/engine.h"
#include "ath/merged/merge.h"
#include "ath/test/fakes/merged_fakes.h"
#include "ath/test/fakes/meta_fakes.h"
#include "dannan/net/codec.h"
#include "dannan/test/fixtures/sim/convergence.h"

namespace ath::merged {
namespace {

namespace sim = dannan::test::sim;
using dagda::heads::MemoryTreeNodeStore;
using dannan::contract::Fault;
using dannan::contract::Nothing;
using dannan::contract::Outcome;
using meta::Attr;
using meta::Caller;
using meta::Reply;
using meta::root_ino;
using meta::Type;

constexpr size_t node_count = 3;
constexpr std::chrono::milliseconds deadline{1000};
const Caller root_caller{0, 0, {}};

NodeId node(uint8_t tag) {
  NodeId out;
  out.bytes.fill(tag);
  return out;
}

// One node: its wall clock, its head, its engine, and the executors its calls run on.
struct SimNode {
  SimNode(const Tree& tree, MemoryTreeNodeStore& store, const dagda::heads::State& founded, uint8_t tag, uint64_t wall_us,
          const dannan::contract::Schedule& schedule)
      : wall(wall_us),
        author(node(static_cast<uint8_t>(100 + tag))),
        claim(prefixes, node(tag)),
        joining(node(tag), claim),
        draws(tag),
        heads(store, founded, node(tag), author, wall),
        engine(tree, heads, joining, draws.draw(), work.get_executor(), schedule, wall, Engine::Limits{}) {}

  test::WallFake wall;
  const NodeId author;
  boost::asio::io_context work;
  boost::asio::io_context caller;
  // The head it starts from gives it a prefix: it claims only when its prefix is full, which these runs never fill.
  test::PrefixRegister prefixes;
  test::PrefixClaimFake claim;
  Joining joining;
  test::DrawFake draws;
  test::HeadsFake heads;
  Engine engine;
};

// One acknowledged change, as the checker and its judge of what a value holds see it.
struct Change {
  enum class Kind : uint8_t { make, set, remove };
  Kind kind = Kind::make;
  size_t node = 0;
  Ino ino = 0;
  std::string name;
  Bytes value;
  // The change's dot, and the clock of the head it made.
  Dot dot;
  HeadClock clock;
};

// A namespace as the checker compares it: every tree entry and the clock.
struct Snapshot {
  std::map<std::string, Item> items;
};

class MergedConvergenceTest : public ::testing::Test {
 protected:
  MergedConvergenceTest() : founded(test::joined_head(tree, store, {node(1), node(2), node(3)}, Edit::Root{0, 0, 0755}, Volume{1 << 20}, 1'000'000'000)) {
    // Up to 5 ms of skew between the nodes' clocks; changes are 10 ms apart.
    const uint64_t start_us = 1'800'000'000'000'000;
    const int64_t skew_us[node_count] = {0, 3000, -2000};
    for (size_t n = 0; n < node_count; ++n)
      nodes.push_back(std::make_unique<SimNode>(tree, store, founded, static_cast<uint8_t>(n + 1), start_us + skew_us[n], schedule));
    side.assign(node_count, 0);
  }

  // Calls `call` on node `n` and runs it to its answer.
  template <typename T, typename Call>
  Reply<T> ask(size_t n, Call call) {
    SimNode& at = *nodes[n];
    std::optional<Outcome<Reply<T>>> got;
    call(at.engine, at.caller.get_executor(), [&](Outcome<Reply<T>> answer) { got = std::move(answer); });
    at.work.run();
    at.work.restart();
    at.caller.run();
    at.caller.restart();
    // The engine failed the call: no change, as a refusal.
    if (!got || !got->ok()) return Reply<T>{meta::Error::busy, {}};
    return got->value;
  }

  // Moves every node's clock and the history's on by 10 ms, more than the nodes' skew.
  void tick() {
    now_ms += 10;
    for (auto& n : nodes) n->wall.advance_us(10'000);
  }

  // Records `change`, made on node `n` if its head moved, as acknowledged now.
  void acknowledge(size_t n, Change change, uint64_t invoked_ms, uint64_t commits_before) {
    SimNode& at = *nodes[n];
    if (at.heads.commits() == commits_before) return;
    const auto state = at.heads.head();
    const Head& head = Codec::head_of(state);
    change.node = n;
    change.dot = Dot{at.author, head.clock.at(at.author)};
    change.clock = head.clock;
    sim::MergeWrite write;
    write.write = encode_index(changes.size());
    write.level = sim::AckLevel::persisted;
    write.node = n;
    write.invoked_ms = invoked_ms;
    write.answered_ms = now_ms;
    writes.push_back(std::move(write));
    changes.push_back(std::move(change));
  }

  static Bytes encode_index(size_t index) {
    dannan::net::Writer out;
    out.u64(index);
    return out.take();
  }
  static size_t decode_index(const Bytes& bytes) {
    dannan::net::Reader in(bytes);
    return static_cast<size_t>(in.u64());
  }

  // The changes, each made on node `n`, acknowledged when it commits, then shared with the nodes on
  // its side. Each expects to succeed: a scenario that cannot make its change proves nothing.
  Ino make(size_t n, Ino parent, const std::string& name, Type type = Type::regular) {
    tick();
    const uint64_t invoked = now_ms;
    const uint64_t before = nodes[n]->heads.commits();
    const meta::NewNode made{type, type == Type::directory ? 0755u : 0644u, 0, {}};
    const auto reply = ask<Attr>(n, [&](Engine& e, auto executor, auto done) { e.make(parent, name, made, root_caller, deadline, executor, done); });
    EXPECT_TRUE(reply.ok()) << "make " << name << " on node " << n;
    if (!reply.ok()) return 0;
    acknowledge(n, Change{Change::Kind::make, 0, reply.value.ino, name, {}, {}, {}}, invoked, before);
    sync();
    return reply.value.ino;
  }

  Ino mkdir(size_t n, Ino parent, const std::string& name) { return make(n, parent, name, Type::directory); }

  // A further name for `ino` (decision 66). It keeps its file as a make does: the file stays, as
  // itself or as a conflict kept of it, unless a removal of it was acknowledged.
  void link(size_t n, Ino ino, Ino parent, const std::string& name) {
    tick();
    const uint64_t invoked = now_ms;
    const uint64_t before = nodes[n]->heads.commits();
    const auto reply = ask<Attr>(n, [&](Engine& e, auto executor, auto done) { e.link(ino, parent, name, root_caller, deadline, executor, done); });
    ASSERT_TRUE(reply.ok()) << "link " << name << " on node " << n;
    acknowledge(n, Change{Change::Kind::make, 0, ino, name, {}, {}, {}}, invoked, before);
    sync();
  }

  void remove(size_t n, Ino parent, const std::string& name) {
    const auto found = lookup(n, parent, name);
    ASSERT_TRUE(found) << "remove " << name << " on node " << n << ": not there";
    tick();
    const uint64_t invoked = now_ms;
    const uint64_t before = nodes[n]->heads.commits();
    const auto reply = ask<Nothing>(n, [&](Engine& e, auto executor, auto done) {
      if (found->type == Type::directory) {
        e.rmdir(parent, name, root_caller, deadline, executor, done);
      } else {
        e.unlink(parent, name, root_caller, deadline, executor, done);
      }
    });
    ASSERT_TRUE(reply.ok()) << "remove " << name << " on node " << n;
    acknowledge(n, Change{Change::Kind::remove, 0, found->ino, {}, {}, {}, {}}, invoked, before);
    sync();
  }

  // A rename over a name removes the file it named.
  void rename(size_t n, Ino from, const std::string& name, Ino to, const std::string& new_name) {
    const auto replaced = lookup(n, to, new_name);
    tick();
    const uint64_t invoked = now_ms;
    const uint64_t before = nodes[n]->heads.commits();
    const auto reply = ask<Nothing>(
        n, [&](Engine& e, auto executor, auto done) { e.rename(from, name, to, new_name, meta::RenameFlag::none, root_caller, deadline, executor, done); });
    ASSERT_TRUE(reply.ok()) << "rename " << name << " to " << new_name << " on node " << n;
    if (replaced) acknowledge(n, Change{Change::Kind::remove, 0, replaced->ino, {}, {}, {}, {}}, invoked, before);
    sync();
  }

  // Sets attribute `name` of `ino` to a value naming the change; returns it.
  Bytes set(size_t n, Ino ino, const std::string& name) {
    tick();
    const uint64_t invoked = now_ms;
    const uint64_t before = nodes[n]->heads.commits();
    const Bytes value = encode_index(changes.size());
    const auto reply = ask<Nothing>(
        n, [&](Engine& e, auto executor, auto done) { e.setxattr(ino, name, value, meta::XattrFlag::either, root_caller, deadline, executor, done); });
    EXPECT_TRUE(reply.ok()) << "set " << name << " on node " << n;
    if (reply.ok()) acknowledge(n, Change{Change::Kind::set, 0, ino, name, value, {}, {}}, invoked, before);
    sync();
    return value;
  }

  std::optional<Attr> lookup(size_t n, Ino parent, const std::string& name) {
    const auto reply = ask<Attr>(n, [&](Engine& e, auto executor, auto done) { e.lookup(parent, name, deadline, executor, done); });
    if (!reply.ok()) return std::nullopt;
    return reply.value;
  }

  // What node `n`'s head holds of a file, and the conflicts kept of it.
  std::optional<FileRecord> record(size_t n, Ino ino) {
    const auto items = items_of(Codec::head_of(nodes[n]->heads.head()));
    const auto found = items.find(file_key(ino));
    if (found == items.end()) return std::nullopt;
    return std::get<FileRecord>(found->second);
  }
  std::vector<Conflict> conflicts(size_t n, Ino ino) {
    std::vector<Conflict> out;
    const auto items = items_of(Codec::head_of(nodes[n]->heads.head()));
    for (auto at = items.lower_bound(conflict_prefix(ino)); at != items.end() && at->first.starts_with(conflict_prefix(ino)); ++at) {
      if (const auto* conflict = std::get_if<Conflict>(&at->second)) out.push_back(*conflict);
    }
    return out;
  }
  // A file's attribute in node `n`'s head, and a conflict's alternative's, by its value (M.27);
  // nothing when it holds none.
  std::optional<Bytes> attribute(size_t n, Ino ino, const std::string& name) { return attribute_at(n, xattr_key(ino, name)); }
  std::optional<Bytes> attribute(size_t n, const Conflict& conflict, const std::string& name) {
    return attribute_at(n, conflict_xattr_key(conflict_key(conflict), name));
  }
  std::optional<Bytes> attribute_at(size_t n, const std::string& key) {
    const auto items = items_of(Codec::head_of(nodes[n]->heads.head()));
    const auto found = items.find(key);
    if (found == items.end()) return std::nullopt;
    return std::get<XattrEntry>(found->second).value;
  }

  static Hash256 hash_of(const Head& head) {
    const Bytes bytes = encode_head(head);
    Hash256 out;
    for (size_t lane = 0; lane < out.bytes.size() / 8; ++lane) {
      uint64_t h = 0xcbf29ce484222325ull ^ lane;
      for (const uint8_t b : bytes) h = (h ^ b) * 0x100000001b3ull;
      for (size_t i = 0; i < 8; ++i) out.bytes[lane * 8 + i] = static_cast<uint8_t>(h >> (8 * i));
    }
    return out;
  }

  static bool covers(const HeadClock& a, const HeadClock& b) {
    for (const auto& [author, sequence] : b) {
      const auto found = a.find(author);
      if (found == a.end() || found->second < sequence) return false;
    }
    return true;
  }

  // The merge of two heads, as Dagda mints it: the lower hash its primary.
  dagda::heads::State merge_of(const dagda::heads::State& sa, const dagda::heads::State& sb) {
    const Head& ha = Codec::head_of(sa);
    const Head& hb = Codec::head_of(sb);
    dagda::heads::Record ra;
    ra.generation = 2;
    ra.hash = hash_of(ha);
    dagda::heads::Record rb;
    rb.generation = 2;
    rb.hash = hash_of(hb);
    const bool a_first = ra.hash.bytes < rb.hash.bytes;
    const dagda::heads::TreePause pause;
    const dagda::heads::MergeHeads heads{a_first ? ra : rb, a_first ? rb : ra, a_first ? sa : sb, a_first ? sb : sa, store, store, pause};
    const auto result = merger.merge(std::nullopt, heads);
    EXPECT_TRUE(result.why.empty()) << result.why;
    EXPECT_TRUE(result.state);
    return result.state;
  }

  // Nodes `a` and `b` reconcile, as Dagda's reconciler: the head that covers the other is taken,
  // else both take the merge of the two. Says whether either head moved.
  bool reconcile(size_t a, size_t b) {
    const auto sa = nodes[a]->heads.head();
    const auto sb = nodes[b]->heads.head();
    const Head& ha = Codec::head_of(sa);
    const Head& hb = Codec::head_of(sb);
    if (ha == hb) return false;
    // Equal clocks over different heads is a divergence, left for the checker to see.
    if (ha.clock == hb.clock) return false;
    if (covers(ha.clock, hb.clock)) {
      nodes[b]->heads.adopt(sa);
      return true;
    }
    if (covers(hb.clock, ha.clock)) {
      nodes[a]->heads.adopt(sb);
      return true;
    }
    const auto merged = merge_of(sa, sb);
    if (!merged) return false;
    whole(Codec::head_of(merged));
    nodes[a]->heads.adopt(merged);
    nodes[b]->heads.adopt(merged);
    ++merges;
    return true;
  }

  std::map<std::string, Item> items_of(const Head& head) {
    std::map<std::string, Item> out;
    if (head.root) tree.for_each_with_prefix(*head.root, store, "", [&](const std::string& key, const Item& item) { out.emplace(key, item); });
    return out;
  }

  // M.10, M.11: the head's namespace is whole.
  void whole(const Head& head) {
    const auto items = items_of(head);
    std::map<Ino, const FileRecord*> records;
    std::map<Ino, const LinkEntry*> links;
    size_t name_links = 0;
    size_t listed = 0;
    for (const auto& [key, item] : items) {
      if (const auto* file = std::get_if<FileRecord>(&item)) records.emplace(file->ino, file);
      if (const auto* link = std::get_if<LinkEntry>(&item)) links.emplace(link_of_key(key).value_or(0), link);
      if (std::holds_alternative<NameLink>(item)) ++name_links;
      if (std::holds_alternative<Listed>(item)) ++listed;
    }
    ASSERT_TRUE(records.contains(root_ino));
    size_t named = 0;
    for (const auto& [ino, file] : records) {
      if (file->parent != 0) ++named;
    }
    // Every name is a first name of a named record or a further name (decision 66).
    EXPECT_EQ(name_links, named + links.size());
    EXPECT_EQ(listed, named + links.size());
    std::map<Ino, uint32_t> further;
    for (const auto& [number, link] : links) {
      ++further[link->ino];
      const auto file = records.find(link->ino);
      ASSERT_NE(file, records.end()) << "name " << number << " of a file not there";
      EXPECT_EQ(file->second->born, link->file_born) << "name " << number << " of another file";
      EXPECT_NE(file->second->type, Type::directory) << "a directory with a further name";
      const auto parent = records.find(link->parent);
      ASSERT_NE(parent, records.end()) << "name " << number << " in a directory not there";
      EXPECT_EQ(parent->second->type, Type::directory);
      const auto name = items.find(name_key(link->parent, link->name));
      ASSERT_NE(name, items.end()) << "name " << number << " is not in its directory";
      EXPECT_EQ(std::get<NameLink>(name->second), (NameLink{link->ino, number}));
      EXPECT_TRUE(items.contains(listing_key(link->parent, number))) << "name " << number << " not listed";
    }
    for (const auto& [ino, file] : records) {
      EXPECT_EQ(file->links, further[ino]) << "file " << ino << "'s count of further names";
      if (file->type == Type::directory) {
        uint64_t entries = 0;
        uint32_t subdirs = 0;
        for (auto at = items.lower_bound(listing_prefix(ino)); at != items.end() && at->first.starts_with(listing_prefix(ino)); ++at) {
          ++entries;
          const Ino number = listed_ino(at->first).value_or(0);
          if (links.contains(number)) continue;
          const auto child = records.find(number);
          ASSERT_NE(child, records.end()) << "directory " << ino << " lists a file not there";
          if (child->second->type == Type::directory) ++subdirs;
        }
        EXPECT_EQ(file->entries, entries) << "directory " << ino;
        EXPECT_EQ(file->subdirs, subdirs) << "directory " << ino;
      }
      if (ino == root_ino) continue;
      if (file->parent == 0) {
        EXPECT_GT(file->links, 0u) << "file " << ino << " has no name";
        continue;
      }
      const auto parent = records.find(file->parent);
      ASSERT_NE(parent, records.end()) << "file " << ino << " in a directory not there";
      EXPECT_EQ(parent->second->type, Type::directory);
      const auto name = items.find(name_key(file->parent, file->name));
      ASSERT_NE(name, items.end()) << "file " << ino << " has no name";
      EXPECT_EQ(std::get<NameLink>(name->second), (NameLink{ino, 0}));
      EXPECT_TRUE(items.contains(listing_key(file->parent, ino))) << "file " << ino << " not listed";
      // Reaches the root without a cycle.
      Ino up = file->parent;
      size_t steps = 0;
      while (up != root_ino && steps <= records.size()) {
        up = records.at(up)->parent;
        ++steps;
      }
      EXPECT_EQ(up, root_ino) << "file " << ino << " is in a cycle";
    }
  }

  // A tree entry, for a failure's message.
  static std::string describe(const std::string& key, const Item& item) {
    std::string out = std::string(1, key.empty() ? '?' : key[0]) + " key of " + std::to_string(key.size()) + " bytes: ";
    if (const auto* file = std::get_if<FileRecord>(&item)) {
      out += "file " + std::to_string(file->ino) + " " + file->name + " in " + std::to_string(file->parent) + ", entries " + std::to_string(file->entries) +
             ", content " + std::to_string(file->content_stamp.time) + ", name " + std::to_string(file->name_stamp.time);
    } else if (const auto* xattr = std::get_if<XattrEntry>(&item)) {
      out += "attribute of " + std::to_string(xattr->value.size()) + " bytes";
    } else if (const auto* link = std::get_if<NameLink>(&item)) {
      out += "name of " + std::to_string(link->ino);
    } else if (const auto* conflict = std::get_if<Conflict>(&item)) {
      out += "conflict kind " + std::to_string(static_cast<int>(conflict->kind)) + " of " + std::to_string(conflict->alternative.ino) + ", installed " +
             std::to_string(conflict->installed.time) + ", alternative content " + std::to_string(conflict->alternative.content_stamp.time);
    } else {
      out += "other";
    }
    return out;
  }

  // The bytes the checker compares: every entry and the clock.
  Bytes value_of(const Head& head) {
    dannan::net::Writer out;
    out.u32(static_cast<uint32_t>(head.clock.size()));
    for (const auto& [author, sequence] : head.clock) {
      out.fixed(author.bytes);
      out.u64(sequence);
    }
    const auto items = items_of(head);
    out.u32(static_cast<uint32_t>(items.size()));
    for (const auto& [key, item] : items) {
      out.string(key);
      write_flat_item(out, item);
    }
    Bytes bytes = out.take();
    snapshots.emplace(std::string(bytes.begin(), bytes.end()), Snapshot{items});
    return bytes;
  }

  // Whether `value` holds the change `write` names.
  bool holds(const Bytes& value, const Bytes& write) const {
    const Change& change = changes.at(decode_index(write));
    const Snapshot& snapshot = snapshots.at(std::string(value.begin(), value.end()));
    // The file, and the copies of it kept as conflicts; and where each keeps the attribute (M.27).
    std::vector<const FileRecord*> copies;
    std::vector<std::string> attributes;
    if (const auto found = snapshot.items.find(file_key(change.ino)); found != snapshot.items.end()) {
      copies.push_back(&std::get<FileRecord>(found->second));
      attributes.push_back(xattr_key(change.ino, change.name));
    }
    for (auto at = snapshot.items.lower_bound(conflict_prefix(change.ino)); at != snapshot.items.end() && at->first.starts_with(conflict_prefix(change.ino));
         ++at) {
      if (const auto* conflict = std::get_if<Conflict>(&at->second)) {
        copies.push_back(&conflict->alternative);
        attributes.push_back(conflict_xattr_key(at->first, change.name));
      }
    }
    const auto acknowledged = [&](const std::function<bool(const Change&)>& excuse) {
      for (const auto& other : changes) {
        if (&other != &change && other.ino == change.ino && excuse(other)) return true;
      }
      return false;
    };
    switch (change.kind) {
      case Change::Kind::make:
        return !copies.empty() || acknowledged([](const Change& other) { return other.kind == Change::Kind::remove; });
      case Change::Kind::set:
        for (const auto& key : attributes) {
          const auto found = snapshot.items.find(key);
          if (found != snapshot.items.end() && std::get<XattrEntry>(found->second).value == change.value) return true;
        }
        // A later change to the file that saw it (M.8, M.12).
        return acknowledged([&](const Change& other) { return other.kind != Change::Kind::make && dagda::heads::clock_covers(other.clock, change.dot); });
      case Change::Kind::remove:
        // A removal may be undone by a change it did not see (M.8): it holds nothing to check.
        return true;
    }
    return false;
  }

  // The partition changes: node `n` is put on side `sides[n]`, and each side reconciles.
  void split(std::vector<size_t> sides) {
    side = std::move(sides);
    std::vector<uint64_t> minority;
    for (size_t n = 0; n < node_count; ++n) {
      if (side[n] != side[0]) minority.push_back(n);
    }
    faults.push_back(sim::Fault{now_ms, minority.empty() ? "heal" : "partition", minority, {}});
    sync();
  }

  // Every pair on one side reconciles until nothing moves: at most a pass per node.
  void sync() {
    for (size_t pass = 0; pass <= node_count; ++pass) {
      bool moved = false;
      for (size_t a = 0; a < node_count; ++a) {
        for (size_t b = a + 1; b < node_count; ++b) {
          if (side[a] == side[b] && reconcile(a, b)) moved = true;
        }
      }
      if (!moved) return;
    }
    ADD_FAILURE() << "the nodes on one side did not settle";
  }

  // The split heals and the nodes reconcile; then the checks every scenario makes.
  void converge() {
    split(std::vector<size_t>(node_count, 0));
    ASSERT_FALSE(HasFatalFailure());
    std::vector<sim::Replica> replicas;
    for (size_t n = 0; n < node_count; ++n) {
      const auto state = nodes[n]->heads.head();
      const Head& head = Codec::head_of(state);
      whole(head);
      replicas.push_back(sim::Replica{n, value_of(head)});
    }
    const auto verdict =
        sim::check_convergence(replicas, writes, faults, node_count, [this](const Bytes& value, const Bytes& write) { return holds(value, write); });
    EXPECT_TRUE(verdict.converged) << verdict.why;
    std::string lost;
    for (const size_t index : verdict.lost) {
      const Change& change = changes.at(index);
      lost += "\n  change " + std::to_string(index) + ": " +
              (change.kind == Change::Kind::make  ? "make"
               : change.kind == Change::Kind::set ? "set"
                                                  : "remove") +
              " of " + std::to_string(change.ino) + " " + change.name + " on node " + std::to_string(change.node);
    }
    EXPECT_TRUE(verdict.lost.empty()) << verdict.lost.size() << " acknowledged changes lost: " << verdict.why << lost;
    EXPECT_TRUE(verdict.ok) << verdict.why;
    // The sides saw each other's changes only in part: the heal merged.
    EXPECT_GT(merges, 0u);
  }

  const Values values;
  const Tree tree{values, tree_form()};
  const Merge merger{tree};
  MemoryTreeNodeStore store;
  const dagda::heads::State founded;
  std::vector<std::function<void()>> timers;
  const dannan::contract::Schedule schedule = [this](std::chrono::milliseconds, std::function<void()> task) { timers.push_back(std::move(task)); };
  std::vector<std::unique_ptr<SimNode>> nodes;

  uint64_t now_ms = 0;
  std::vector<size_t> side;
  std::vector<Change> changes;
  std::vector<sim::MergeWrite> writes;
  std::vector<sim::Fault> faults;
  // Keyed by the value's bytes as a string.
  std::map<std::string, Snapshot> snapshots;
  size_t merges = 0;
};

// settle, one side: a file made on one side stays; a file removed on the other, where its last
// change had been seen, goes (M.8).
TEST_F(MergedConvergenceTest, AFileMadeOnOneSideStaysAndOneRemovedWhereSeenGoes) {
  const Ino kept = make(0, root_ino, "kept");
  make(0, root_ino, "gone");
  split({0, 0, 1});
  remove(2, root_ino, "gone");
  const Ino fresh = make(0, root_ino, "fresh");
  converge();
  ASSERT_TRUE(lookup(1, root_ino, "kept"));
  EXPECT_EQ(lookup(1, root_ino, "kept")->ino, kept);
  ASSERT_TRUE(lookup(2, root_ino, "fresh")) << "a file made on one side did not stay";
  EXPECT_EQ(lookup(2, root_ino, "fresh")->ino, fresh);
  EXPECT_FALSE(lookup(0, root_ino, "gone")) << "a file removed where its last change was seen came back";
}

// settle, unseen change: a removal yields to a change it did not see, and the file comes back
// (M.8).
TEST_F(MergedConvergenceTest, ARemovalYieldsToAChangeItDidNotSee) {
  const Ino file = make(0, root_ino, "f");
  split({0, 0, 1});
  remove(2, root_ino, "f");
  const Bytes value = set(0, file, "user.a");
  converge();
  const auto found = lookup(2, root_ino, "f");
  ASSERT_TRUE(found) << "the removal undid a change it had not seen";
  EXPECT_EQ(found->ino, file);
  EXPECT_EQ(attribute(2, file, "user.a"), value);
}

// settle, content: two changes to one file that did not see each other; the later stands, the
// other is kept as a content conflict (M.7). One file's later change is on each side, so whichever
// head a merge takes as its primary, one file's later change is the other head's.
TEST_F(MergedConvergenceTest, TwoUnseenChangesToAFileKeepTheLaterAndAContentConflict) {
  const Ino f = make(0, root_ino, "f");
  const Ino g = make(0, root_ino, "g");
  split({0, 0, 1});
  const Bytes f_earlier = set(2, f, "user.v");
  const Bytes g_earlier = set(0, g, "user.v");
  const Bytes f_later = set(0, f, "user.v");
  const Bytes g_later = set(2, g, "user.v");
  converge();
  for (const auto& [file, earlier, later] : {std::tuple{f, f_earlier, f_later}, std::tuple{g, g_earlier, g_later}}) {
    ASSERT_TRUE(record(1, file));
    EXPECT_EQ(attribute(1, file, "user.v"), later) << "of " << file << " the later change did not stand";
    const auto kept = conflicts(1, file);
    ASSERT_EQ(kept.size(), 1u);
    EXPECT_EQ(kept[0].kind, Conflict::Kind::content);
    EXPECT_EQ(attribute(1, kept[0], "user.v"), earlier);
  }
}

// settle, name: a file renamed twice on one side and changed on the other ends under its new name
// with its new content (M.9).
TEST_F(MergedConvergenceTest, ARenamedFileKeepsAChangeFromTheOtherSide) {
  const Ino file = make(0, root_ino, "f");
  const Ino dir = mkdir(0, root_ino, "d");
  split({0, 0, 1});
  rename(0, root_ino, "f", dir, "g");
  rename(0, dir, "g", root_ino, "h");
  const Bytes value = set(2, file, "user.a");
  converge();
  const auto found = lookup(2, root_ino, "h");
  ASSERT_TRUE(found) << "the file lost its new name";
  EXPECT_EQ(found->ino, file);
  EXPECT_FALSE(lookup(2, root_ino, "f"));
  EXPECT_EQ(attribute(0, file, "user.a"), value);
}

// restore_parents: a directory removed on one side while a file was made in it on the other comes
// back, holding that file (M.10).
TEST_F(MergedConvergenceTest, ARemovedDirectoryComesBackHoldingWhatWasMadeInIt) {
  const Ino dir = mkdir(0, root_ino, "d");
  split({0, 0, 1});
  remove(0, root_ino, "d");
  const Ino inside = make(2, dir, "x");
  converge();
  const auto found = lookup(1, root_ino, "d");
  ASSERT_TRUE(found) << "the directory did not come back";
  EXPECT_EQ(found->ino, dir);
  ASSERT_TRUE(lookup(1, dir, "x"));
  EXPECT_EQ(lookup(1, dir, "x")->ino, inside);
}

// undo_cycles: one side moves a under b, the other b under a; the later move stands and the other
// is undone and kept as a cycle conflict (M.11a).
TEST_F(MergedConvergenceTest, CrossedDirectoryMovesKeepTheLaterAndACycleConflict) {
  const Ino a = mkdir(0, root_ino, "a");
  const Ino b = mkdir(0, root_ino, "b");
  split({0, 0, 1});
  rename(0, root_ino, "a", b, "a");
  rename(2, root_ino, "b", a, "b");
  converge();
  ASSERT_TRUE(lookup(1, root_ino, "a"));
  EXPECT_EQ(lookup(1, root_ino, "a")->ino, a);
  ASSERT_TRUE(lookup(1, a, "b"));
  EXPECT_EQ(lookup(1, a, "b")->ino, b);
  const auto kept = conflicts(1, a);
  ASSERT_EQ(kept.size(), 1u);
  EXPECT_EQ(kept[0].kind, Conflict::Kind::cycle);
  EXPECT_EQ(kept[0].alternative.parent, b);
}

// resolve_clashes: two files made under one name; the later stands, the other leaves the namespace
// whole as a name conflict (M.7).
TEST_F(MergedConvergenceTest, TwoFilesForOneNameKeepTheLaterAndANameConflict) {
  split({0, 0, 1});
  const Ino earlier = make(2, root_ino, "a");
  set(2, earlier, "user.a");
  const Ino later = make(0, root_ino, "a");
  converge();
  ASSERT_TRUE(lookup(2, root_ino, "a"));
  EXPECT_EQ(lookup(2, root_ino, "a")->ino, later);
  EXPECT_FALSE(record(2, earlier));
  const auto kept = conflicts(2, earlier);
  ASSERT_EQ(kept.size(), 1u);
  EXPECT_EQ(kept[0].kind, Conflict::Kind::name);
  EXPECT_TRUE(attribute(2, kept[0], "user.a"));
}

// resolve_clashes: a directory holding entries keeps its name over a file made later under it on
// the other side; the file is the name conflict's alternative (M.11).
TEST_F(MergedConvergenceTest, ADirectoryHoldingEntriesKeepsItsNameOverALaterFile) {
  split({0, 0, 1});
  const Ino dir = mkdir(0, root_ino, "d");
  const Ino inside = make(0, dir, "x");
  const Ino file = make(2, root_ino, "d");
  converge();
  ASSERT_TRUE(lookup(2, root_ino, "d"));
  EXPECT_EQ(lookup(2, root_ino, "d")->ino, dir);
  ASSERT_TRUE(lookup(2, dir, "x"));
  EXPECT_EQ(lookup(2, dir, "x")->ino, inside);
  const auto kept = conflicts(2, file);
  ASSERT_EQ(kept.size(), 1u);
  EXPECT_EQ(kept[0].kind, Conflict::Kind::name);
}

// resolve_clashes: of two directories holding entries under one name, the later keeps it and the
// other is renamed beside it, its entries with it; neither is a conflict.
TEST_F(MergedConvergenceTest, OfTwoDirectoriesHoldingEntriesTheOtherIsRenamedBesideIt) {
  split({0, 0, 1});
  const Ino earlier = mkdir(0, root_ino, "d");
  const Ino x = make(0, earlier, "x");
  const Ino later = mkdir(2, root_ino, "d");
  const Ino y = make(2, later, "y");
  converge();
  ASSERT_TRUE(lookup(1, root_ino, "d"));
  EXPECT_EQ(lookup(1, root_ino, "d")->ino, later);
  ASSERT_TRUE(lookup(1, later, "y"));
  EXPECT_EQ(lookup(1, later, "y")->ino, y);
  std::array<char, 32> beside{};
  std::snprintf(beside.data(), beside.size(), "d.conflict-%016llx", static_cast<unsigned long long>(earlier));
  const auto moved = lookup(1, root_ino, beside.data());
  ASSERT_TRUE(moved) << "the directory that gave way has no name beside it";
  EXPECT_EQ(moved->ino, earlier);
  ASSERT_TRUE(lookup(1, earlier, "x"));
  EXPECT_EQ(lookup(1, earlier, "x")->ino, x);
  EXPECT_TRUE(conflicts(1, earlier).empty());
}

// settle and resolve_clashes together: one side renames g over f, the other changes f. f comes back
// with its change (M.8), finds its name held by g, renamed later, and gives way as a name conflict
// holding that change (M.7).
TEST_F(MergedConvergenceTest, AFileARenameReplacedComesBackWithItsChangeAndGivesWay) {
  const Ino f = make(0, root_ino, "f");
  const Ino g = make(0, root_ino, "g");
  split({0, 0, 1});
  rename(0, root_ino, "g", root_ino, "f");
  const Bytes value = set(2, f, "user.a");
  converge();
  ASSERT_TRUE(lookup(1, root_ino, "f"));
  EXPECT_EQ(lookup(1, root_ino, "f")->ino, g);
  const auto kept = conflicts(1, f);
  ASSERT_EQ(kept.size(), 1u);
  EXPECT_EQ(kept[0].kind, Conflict::Kind::name);
  EXPECT_EQ(attribute(1, kept[0], "user.a"), value);
}

// settle_conflicts: a file with a content conflict, removed on one side where the other made no
// change to it, takes the conflict with it (M.12).
TEST_F(MergedConvergenceTest, AConflictGoesWithItsRemovedFile) {
  const Ino file = make(0, root_ino, "f");
  split({0, 0, 1});
  set(2, file, "user.v");
  set(0, file, "user.v");
  converge();
  ASSERT_EQ(conflicts(0, file).size(), 1u);
  split({0, 0, 1});
  remove(0, root_ino, "f");
  make(2, root_ino, "other");
  converge();
  EXPECT_FALSE(record(2, file));
  EXPECT_TRUE(conflicts(2, file).empty()) << "a conflict outlived its file";
}

// settle_conflicts: a file gives way to a later one for its name, and a node that had not yet seen
// the conflict changes it. At the heal it comes back with that change and gives way again; its one
// conflict holds the change (M.11).
TEST_F(MergedConvergenceTest, AFileThatGaveWayAndCameBackWithAChangeGivesWayHoldingIt) {
  split({0, 1, 1});
  const Ino loser = make(1, root_ino, "a");
  const Ino winner = make(0, root_ino, "a");
  split({0, 0, 1});
  ASSERT_EQ(conflicts(0, loser).size(), 1u);
  const Bytes value = set(2, loser, "user.late");
  converge();
  ASSERT_TRUE(lookup(2, root_ino, "a"));
  EXPECT_EQ(lookup(2, root_ino, "a")->ino, winner);
  const auto kept = conflicts(2, loser);
  ASSERT_EQ(kept.size(), 1u) << "one pair is one conflict";
  EXPECT_EQ(kept[0].kind, Conflict::Kind::name);
  EXPECT_EQ(attribute(2, kept[0], "user.late"), value) << "the conflict lost the change made where it was not seen";
}

// settle_names: two further names given to one file on two sides both stand; the file counts both
// (decision 66).
TEST_F(MergedConvergenceTest, FurtherNamesGivenOnBothSidesBothStand) {
  const Ino file = make(0, root_ino, "f");
  split({0, 0, 1});
  link(0, file, root_ino, "a");
  link(2, file, root_ino, "b");
  converge();
  for (const char* name : {"f", "a", "b"}) {
    const auto found = lookup(1, root_ino, name);
    ASSERT_TRUE(found) << name << " did not stand";
    EXPECT_EQ(found->ino, file);
    EXPECT_EQ(found->nlink, 3u);
  }
}

// settle_names: a further name given where the file was removed unseen brings the file back under
// that name alone; the first name, whose removal saw it, stays gone (M.8, decision 66).
TEST_F(MergedConvergenceTest, AFurtherNameGivenBesideARemovalBringsTheFileBackUnderIt) {
  const Ino file = make(0, root_ino, "f");
  split({0, 0, 1});
  remove(0, root_ino, "f");
  link(2, file, root_ino, "g");
  converge();
  const auto found = lookup(1, root_ino, "g");
  ASSERT_TRUE(found) << "the file did not come back";
  EXPECT_EQ(found->ino, file);
  EXPECT_EQ(found->nlink, 1u);
  EXPECT_FALSE(lookup(1, root_ino, "f")) << "a removed name came back";
  ASSERT_TRUE(record(1, file));
  EXPECT_EQ(record(1, file)->parent, 0u);
}

// settle: a record left unnamed yields to a rename of its first name it did not see, though the
// unnaming is the later change (decision 66).
TEST_F(MergedConvergenceTest, AnUnnamedRecordYieldsToARenameItDidNotSee) {
  const Ino file = make(0, root_ino, "f");
  link(0, file, root_ino, "g");
  split({0, 0, 1});
  rename(2, root_ino, "f", root_ino, "h");
  remove(0, root_ino, "f");
  converge();
  ASSERT_TRUE(lookup(1, root_ino, "h")) << "the rename was lost";
  EXPECT_EQ(lookup(1, root_ino, "h")->ino, file);
  ASSERT_TRUE(lookup(1, root_ino, "g"));
  EXPECT_EQ(lookup(1, root_ino, "g")->ino, file);
  EXPECT_FALSE(lookup(1, root_ino, "f"));
  EXPECT_EQ(lookup(1, root_ino, "g")->nlink, 2u);
}

// resolve_clashes: two names of one file at one place, given on two sides, are one name.
TEST_F(MergedConvergenceTest, TwoNamesOfOneFileAtOnePlaceAreOne) {
  const Ino file = make(0, root_ino, "f");
  split({0, 0, 1});
  link(0, file, root_ino, "a");
  link(2, file, root_ino, "a");
  converge();
  ASSERT_TRUE(lookup(1, root_ino, "a"));
  EXPECT_EQ(lookup(1, root_ino, "a")->ino, file);
  EXPECT_EQ(lookup(1, root_ino, "a")->nlink, 2u);
  EXPECT_TRUE(conflicts(1, file).empty()) << "one file's two names at one place made a conflict";
}

// resolve_clashes: a further name and a file made later under one name. The file stands; the name
// gives way alone, kept as a name conflict, and its file keeps its first name.
TEST_F(MergedConvergenceTest, AFurtherNameGivesWayAloneToALaterFile) {
  const Ino file = make(0, root_ino, "f");
  split({0, 0, 1});
  link(2, file, root_ino, "a");
  const Ino later = make(0, root_ino, "a");
  converge();
  ASSERT_TRUE(lookup(1, root_ino, "a"));
  EXPECT_EQ(lookup(1, root_ino, "a")->ino, later);
  ASSERT_TRUE(lookup(1, root_ino, "f")) << "the file lost the name it kept";
  EXPECT_EQ(lookup(1, root_ino, "f")->ino, file);
  EXPECT_EQ(lookup(1, root_ino, "f")->nlink, 1u);
  const auto kept = conflicts(1, file);
  ASSERT_EQ(kept.size(), 1u);
  EXPECT_EQ(kept[0].kind, Conflict::Kind::name);
  EXPECT_EQ(kept[0].alternative.name, "a");
}

// resolve_clashes: a file made and a further name given later under one name. The name stands, and
// the file made is the name conflict.
TEST_F(MergedConvergenceTest, ALaterFurtherNameStandsOverAFileMade) {
  const Ino file = make(0, root_ino, "f");
  split({0, 0, 1});
  const Ino earlier = make(2, root_ino, "a");
  link(0, file, root_ino, "a");
  converge();
  ASSERT_TRUE(lookup(1, root_ino, "a"));
  EXPECT_EQ(lookup(1, root_ino, "a")->ino, file);
  EXPECT_EQ(lookup(1, root_ino, "a")->nlink, 2u);
  EXPECT_FALSE(record(1, earlier));
  ASSERT_EQ(conflicts(1, earlier).size(), 1u);
}

// resolve_clashes: a first name gives way to a file made later under it. The file holds another
// name, so it gives way alone: left unnamed under that name, its first kept as a name conflict.
TEST_F(MergedConvergenceTest, AFirstNameGivesWayAloneWhenItsFileHasOthers) {
  const Ino file = make(0, root_ino, "f");
  link(0, file, root_ino, "g");
  split({0, 0, 1});
  rename(0, root_ino, "f", root_ino, "x");
  const Ino later = make(2, root_ino, "x");
  converge();
  ASSERT_TRUE(lookup(1, root_ino, "x"));
  EXPECT_EQ(lookup(1, root_ino, "x")->ino, later);
  ASSERT_TRUE(lookup(1, root_ino, "g"));
  EXPECT_EQ(lookup(1, root_ino, "g")->ino, file);
  EXPECT_EQ(lookup(1, root_ino, "g")->nlink, 1u);
  ASSERT_TRUE(record(1, file));
  EXPECT_EQ(record(1, file)->parent, 0u);
  const auto kept = conflicts(1, file);
  ASSERT_EQ(kept.size(), 1u);
  EXPECT_EQ(kept[0].alternative.name, "x");
}

// Merge order (M.3): three heads, each changed on its own side with changes that conflict, merged
// as (a + b) + c and as a + (b + c), hold one namespace and clock.
TEST_F(MergedConvergenceTest, ThreeHeadsMergedInEitherOrderHoldOneNamespace) {
  const Ino shared = make(0, root_ino, "s");
  split({0, 1, 2});
  for (size_t n = 0; n < node_count; ++n) {
    make(n, root_ino, "a");
    set(n, shared, "user.v");
  }
  const auto a = nodes[0]->heads.head();
  const auto b = nodes[1]->heads.head();
  const auto c = nodes[2]->heads.head();
  const auto left = merge_of(merge_of(a, b), c);
  const auto right = merge_of(a, merge_of(b, c));
  ASSERT_TRUE(left && right);
  whole(Codec::head_of(left));
  whole(Codec::head_of(right));
  EXPECT_EQ(Codec::head_of(left).clock, Codec::head_of(right).clock);
  const auto in_left = items_of(Codec::head_of(left));
  const auto in_right = items_of(Codec::head_of(right));
  std::string differ;
  for (const auto& [key, item] : in_left) {
    const auto found = in_right.find(key);
    if (found == in_right.end() || !(found->second == item))
      differ += "\n  " + describe(key, item) + (found == in_right.end() ? " (only left)" : " vs " + describe(key, found->second));
  }
  for (const auto& [key, item] : in_right) {
    if (!in_left.contains(key)) differ += "\n  " + describe(key, item) + " (only right)";
  }
  EXPECT_TRUE(differ.empty()) << "the namespace depends on the order of the merges:" << differ;
  converge();
  EXPECT_TRUE(items_of(Codec::head_of(nodes[0]->heads.head())) == items_of(Codec::head_of(left)));
}

}  // namespace
}  // namespace ath::merged
