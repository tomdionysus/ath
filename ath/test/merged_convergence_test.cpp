//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// The merged engine across nodes, splits and heals (4b's gate; docs/operations.md Part 3), judged
// by Dannan's convergence checker (dannan/test/fixtures/sim/convergence.h). Three nodes, each an
// Engine over its own head, run a seeded schedule of makes, removals, renames and extended
// attribute sets while the cluster splits and heals; between steps, nodes that can reach each other
// reconcile as Dagda's reconciler does (a head that covers the other is taken, else the merge of the
// two, minted alike on both sides). What it proves, once the last split has healed and the nodes
// have reconciled:
//
//   M.3, M.8     every node holds the same namespace, clock and counters.
//   M.1, M.7     no acknowledged change is lost: a made file is there, in the namespace or kept as a
//                conflict, unless a removal of it was acknowledged; an attribute set is on its file
//                or on a conflict kept of it, unless a later change to that file saw it (M.8, M.12).
//   M.10, M.11   every merged head is whole: each file but the root has one name, in a directory
//                that holds it and lists it, and reaches the root without a cycle; each directory's
//                counts agree with its listing.
//
// The nodes share one node store, standing for the reads a node makes of its peers' trees. Each
// node's wall clock is skewed from the others'.

#include <gtest/gtest.h>

#include <boost/asio/io_context.hpp>
#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <set>
#include <string>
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
        heads(store, founded, node(tag), author, wall),
        engine(tree, heads, joining, work.get_executor(), schedule, wall, Engine::Limits{}) {}

  test::WallFake wall;
  const NodeId author;
  boost::asio::io_context work;
  boost::asio::io_context caller;
  // A founder: it never claims.
  test::PrefixRegister prefixes;
  test::PrefixClaimFake claim;
  Joining joining;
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

// A namespace as the checker compares it: every tree entry, the clock and the counters.
struct Snapshot {
  std::map<std::string, Item> items;
};

class MergedConvergenceTest : public ::testing::TestWithParam<uint64_t> {
 protected:
  MergedConvergenceTest() : founded(founding(tree, store, {node(1), node(2), node(3)}, Edit::Root{0, 0, 0755}, Volume{1 << 20}, 1'000'000'000)) {
    // Up to 4 ms of skew between the nodes' clocks.
    const uint64_t start_us = 1'800'000'000'000'000;
    const int64_t skew_us[node_count] = {0, 3000, -2000};
    for (size_t n = 0; n < node_count; ++n)
      nodes.push_back(std::make_unique<SimNode>(tree, store, founded, static_cast<uint8_t>(n + 1), start_us + skew_us[n], schedule));
    group.assign(node_count, 0);
    directories.push_back(root_ino);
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

  // Moves every node's clock and the history's on by a millisecond.
  void tick() {
    ++now_ms;
    for (auto& n : nodes) n->wall.advance_us(1000);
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

  // A random entry of a random known directory, as node `n` lists it.
  std::optional<meta::DirEntry> pick_entry(size_t n, Ino& dir) {
    dir = directories[rng() % directories.size()];
    const Ino from = dir;
    const auto page = ask<meta::DirPage>(n, [&](Engine& e, auto executor, auto done) { e.readdir(from, 0, meta::readdir_page_max, deadline, executor, done); });
    if (!page.ok()) return std::nullopt;
    std::vector<meta::DirEntry> named;
    for (const auto& entry : page.value.entries) {
      if (entry.name != "." && entry.name != "..") named.push_back(entry);
    }
    if (named.empty()) return std::nullopt;
    return named[rng() % named.size()];
  }

  // One random operation on node `n`.
  void operate(size_t n) {
    SimNode& at = *nodes[n];
    const uint64_t invoked = now_ms;
    const uint64_t before = at.heads.commits();
    const unsigned roll = static_cast<unsigned>(rng() % 100);
    if (roll < 35) {
      const Ino parent = directories[rng() % directories.size()];
      const bool is_dir = rng() % 4 == 0;
      // Few names, so names collide across nodes.
      const std::string name = "n" + std::to_string(rng() % 6);
      const meta::NewNode made{is_dir ? Type::directory : Type::regular, is_dir ? 0755u : 0644u, 0, {}};
      const auto reply = ask<Attr>(n, [&](Engine& e, auto executor, auto done) { e.make(parent, name, made, root_caller, deadline, executor, done); });
      if (!reply.ok()) return;
      if (is_dir) directories.push_back(reply.value.ino);
      files.push_back(reply.value.ino);
      acknowledge(n, Change{Change::Kind::make, 0, reply.value.ino, name, {}, {}, {}}, invoked, before);
    } else if (roll < 55) {
      Ino dir = 0;
      const auto entry = pick_entry(n, dir);
      if (!entry) return;
      const bool is_dir = entry->attr.type == Type::directory;
      const auto reply = ask<Nothing>(n, [&](Engine& e, auto executor, auto done) {
        if (is_dir) {
          e.rmdir(dir, entry->name, root_caller, deadline, executor, done);
        } else {
          e.unlink(dir, entry->name, root_caller, deadline, executor, done);
        }
      });
      if (!reply.ok()) return;
      acknowledge(n, Change{Change::Kind::remove, 0, entry->attr.ino, {}, {}, {}, {}}, invoked, before);
    } else if (roll < 75) {
      Ino dir = 0;
      const auto entry = pick_entry(n, dir);
      if (!entry) return;
      const Ino to = directories[rng() % directories.size()];
      const std::string new_name = "n" + std::to_string(rng() % 6);
      // A rename over a name removes the file it named.
      const auto replaced = ask<Attr>(n, [&](Engine& e, auto executor, auto done) { e.lookup(to, new_name, deadline, executor, done); });
      const auto reply = ask<Nothing>(n, [&](Engine& e, auto executor, auto done) {
        e.rename(dir, entry->name, to, new_name, meta::RenameFlag::none, root_caller, deadline, executor, done);
      });
      if (!reply.ok() || !replaced.ok() || replaced.value.ino == entry->attr.ino) return;
      acknowledge(n, Change{Change::Kind::remove, 0, replaced.value.ino, {}, {}, {}, {}}, invoked, before);
    } else {
      if (files.empty()) return;
      const Ino ino = files[rng() % files.size()];
      // Each set names its own attribute, so a later set never overwrites it.
      const std::string name = "user.w" + std::to_string(changes.size());
      const Bytes value = encode_index(changes.size());
      const auto reply = ask<Nothing>(
          n, [&](Engine& e, auto executor, auto done) { e.setxattr(ino, name, value, meta::XattrFlag::either, root_caller, deadline, executor, done); });
      if (!reply.ok()) return;
      acknowledge(n, Change{Change::Kind::set, 0, ino, name, value, {}, {}}, invoked, before);
    }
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

  // Nodes `a` and `b` reconcile, as Dagda's reconciler: the head that covers the other is taken,
  // else both take the merge of the two, the lower hash its primary.
  void reconcile(size_t a, size_t b) {
    const auto sa = nodes[a]->heads.head();
    const auto sb = nodes[b]->heads.head();
    const Head& ha = Codec::head_of(sa);
    const Head& hb = Codec::head_of(sb);
    if (ha == hb) return;
    // Equal clocks over different heads is a divergence, left for the checker to see.
    if (ha.clock == hb.clock) return;
    if (covers(ha.clock, hb.clock)) {
      nodes[b]->heads.adopt(sa);
      return;
    }
    if (covers(hb.clock, ha.clock)) {
      nodes[a]->heads.adopt(sb);
      return;
    }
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
    ASSERT_TRUE(result.why.empty()) << result.why;
    ASSERT_TRUE(result.state);
    whole(Codec::head_of(result.state));
    nodes[a]->heads.adopt(result.state);
    nodes[b]->heads.adopt(result.state);
    ++merges;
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
    size_t name_links = 0;
    size_t listed = 0;
    for (const auto& [key, item] : items) {
      if (const auto* file = std::get_if<FileRecord>(&item)) records.emplace(file->ino, file);
      if (std::holds_alternative<NameLink>(item)) ++name_links;
      if (std::holds_alternative<Listed>(item)) ++listed;
    }
    ASSERT_TRUE(records.contains(root_ino));
    EXPECT_EQ(name_links, records.size() - 1);
    EXPECT_EQ(listed, records.size() - 1);
    for (const auto& [ino, file] : records) {
      if (file->type == Type::directory) {
        uint64_t entries = 0;
        uint32_t subdirs = 0;
        for (auto at = items.lower_bound(listing_prefix(ino)); at != items.end() && at->first.starts_with(listing_prefix(ino)); ++at) {
          ++entries;
          const auto child = records.find(listed_ino(at->first).value_or(0));
          ASSERT_NE(child, records.end()) << "directory " << ino << " lists a file not there";
          if (child->second->type == Type::directory) ++subdirs;
        }
        EXPECT_EQ(file->entries, entries) << "directory " << ino;
        EXPECT_EQ(file->subdirs, subdirs) << "directory " << ino;
      }
      if (ino == root_ino) continue;
      const auto parent = records.find(file->parent);
      ASSERT_NE(parent, records.end()) << "file " << ino << " in a directory not there";
      EXPECT_EQ(parent->second->type, Type::directory);
      const auto name = items.find(name_key(file->parent, file->name));
      ASSERT_NE(name, items.end()) << "file " << ino << " has no name";
      EXPECT_EQ(std::get<NameLink>(name->second).ino, ino);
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

  // The bytes the checker compares: every entry, the clock and the counters.
  Bytes value_of(const Head& head) {
    dannan::net::Writer out;
    out.u32(static_cast<uint32_t>(head.clock.size()));
    for (const auto& [author, sequence] : head.clock) {
      out.fixed(author.bytes);
      out.u64(sequence);
    }
    out.u32(static_cast<uint32_t>(head.counters.size()));
    for (const auto& [prefix, counter] : head.counters) {
      out.u16(prefix);
      out.u64(counter);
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
    // The file, and the copies of it kept as conflicts.
    std::vector<const FileRecord*> copies;
    if (const auto found = snapshot.items.find(file_key(change.ino)); found != snapshot.items.end()) copies.push_back(&std::get<FileRecord>(found->second));
    for (auto at = snapshot.items.lower_bound(conflict_prefix(change.ino)); at != snapshot.items.end() && at->first.starts_with(conflict_prefix(change.ino));
         ++at) {
      if (const auto* conflict = std::get_if<Conflict>(&at->second)) copies.push_back(&conflict->alternative);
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
        for (const auto* copy : copies) {
          const auto found = copy->xattrs.find(change.name);
          if (found != copy->xattrs.end() && found->second == change.value) return true;
        }
        // A later change to the file that saw it (M.8, M.12).
        return acknowledged([&](const Change& other) { return other.kind != Change::Kind::make && dagda::heads::clock_covers(other.clock, change.dot); });
      case Change::Kind::remove:
        // A removal may be undone by a change it did not see (M.8): it holds nothing to check.
        return true;
    }
    return false;
  }

  // The partition changes: each node is put on one side or the other.
  void split() {
    std::vector<uint64_t> minority;
    for (size_t n = 0; n < node_count; ++n) group[n] = rng() % 2;
    for (size_t n = 0; n < node_count; ++n) {
      if (group[n] != group[0]) minority.push_back(n);
    }
    faults.push_back(sim::Fault{now_ms, minority.empty() ? "heal" : "partition", minority, {}});
  }

  void heal() {
    group.assign(node_count, 0);
    faults.push_back(sim::Fault{now_ms, "heal", {}, {}});
  }

  void reconcile_all(unsigned percent) {
    for (size_t a = 0; a < node_count; ++a) {
      for (size_t b = a + 1; b < node_count; ++b) {
        if (group[a] == group[b] && rng() % 100 < percent) reconcile(a, b);
      }
    }
  }

  const Values values;
  const Tree tree{values, tree_form()};
  const Merge merger{tree};
  MemoryTreeNodeStore store;
  const dagda::heads::State founded;
  std::vector<std::function<void()>> timers;
  const dannan::contract::Schedule schedule = [this](std::chrono::milliseconds, std::function<void()> task) { timers.push_back(std::move(task)); };
  std::vector<std::unique_ptr<SimNode>> nodes;

  std::mt19937_64 rng{GetParam()};
  uint64_t now_ms = 0;
  std::vector<size_t> group;
  std::vector<Ino> directories;
  std::vector<Ino> files;
  std::vector<Change> changes;
  std::vector<sim::MergeWrite> writes;
  std::vector<sim::Fault> faults;
  // Keyed by the value's bytes as a string.
  std::map<std::string, Snapshot> snapshots;
  size_t merges = 0;
};

TEST_P(MergedConvergenceTest, ConvergesWithNoAcknowledgedChangeLost) {
  constexpr int rounds = 300;
  for (int round = 0; round < rounds; ++round) {
    tick();
    if (rng() % 100 < 8) split();
    operate(rng() % node_count);
    reconcile_all(30);
    if (HasFatalFailure()) return;
  }
  heal();
  // Quiet: every pair reconciles until nothing moves, a bounded number of times.
  for (int pass = 0; pass < 8; ++pass) {
    tick();
    reconcile_all(100);
    if (HasFatalFailure()) return;
  }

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
    // The file's history and what the first replica holds of it.
    for (size_t other = 0; other < changes.size(); ++other) {
      const Change& c = changes[other];
      if (c.ino != change.ino) continue;
      std::string seen;
      for (const auto& [author, sequence] : c.clock) seen += " " + std::to_string(author.bytes[0]) + ":" + std::to_string(sequence);
      lost += "\n    " + std::to_string(other) + " " +
              (c.kind == Change::Kind::make  ? "make"
               : c.kind == Change::Kind::set ? "set"
                                             : "remove") +
              " " + c.name + " node " + std::to_string(c.node) + " dot " + std::to_string(c.dot.sequence) + " clock" + seen;
    }
    const auto& items = snapshots.at(std::string(replicas[0].value->begin(), replicas[0].value->end())).items;
    if (const auto found = items.find(file_key(change.ino)); found != items.end()) {
      const auto& file = std::get<FileRecord>(found->second);
      lost += "\n    record: parent " + std::to_string(file.parent) + " " + file.name + ", xattrs";
      for (const auto& [name, value] : file.xattrs) lost += " " + name;
    }
    for (auto at = items.lower_bound(conflict_prefix(change.ino)); at != items.end() && at->first.starts_with(conflict_prefix(change.ino)); ++at) {
      if (const auto* conflict = std::get_if<Conflict>(&at->second)) {
        lost += "\n    conflict kind " + std::to_string(static_cast<int>(conflict->kind)) + ", xattrs";
        for (const auto& [name, value] : conflict->alternative.xattrs) lost += " " + name;
      }
    }
  }
  EXPECT_TRUE(verdict.lost.empty()) << verdict.lost.size() << " acknowledged changes lost: " << verdict.why << lost;
  EXPECT_TRUE(verdict.ok) << verdict.why;
  // The schedule did what it is for: changes acknowledged, and merges of heads that saw each other
  // only in part.
  EXPECT_GT(changes.size(), 50u);
  EXPECT_GT(merges, 5u);
}

// Five schedules, each its own seed.
INSTANTIATE_TEST_SUITE_P(Seeds, MergedConvergenceTest, ::testing::Values(1u, 2u, 3u, 4u, 5u));

}  // namespace
}  // namespace ath::merged
