//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// The merged engine on three real Dagda nodes (decision 47): each a dagda::Node on one of Dannan's
// simulated nodes (Dagda's SimStore over Dannan's SimNodes), holding the volume's space as athd
// opens it (ath/node/space.h), an Engine over it through SpaceHeads. Metadata only (decision 33).
// Macha's multi-node cases, as they land in Ath. What it proves:
//
//   Decision 29   founders configured alike found one volume: every node answers its record and
//                 its root as the settings say.
//   M.1, M.3      a change acknowledged on one node is seen on every node, and the nodes come to
//                 one head.
//   M.7, M.8      changes made on both sides of a split are all there once it heals, and a name
//                 made on both sides names one file everywhere.
//   M.1           a peer that stops answering holds no commit, and a node cut off catches up with
//                 what it missed once it is back.
//
// The world moves only when the test's thread steps it (dagda::test::run_paced): each engine runs
// its blocking work on a pool of its own and answers on the world's io.

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <boost/asio/thread_pool.hpp>
#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "ath/merged/engine.h"
#include "ath/merged/space_heads.h"
#include "ath/node/space.h"
#include "dagda/context.h"
#include "dagda/node.h"
#include "dagda/test/fixtures/sim_nodes.h"

namespace ath::merged {
namespace {

using namespace std::chrono_literals;
using dagda::test::run_paced;
using dannan::contract::Nothing;
using dannan::contract::Outcome;
using dannan::test::sim::NetworkFaults;
using dannan::test::sim::SimNodes;
using dannan::test::sim::World;
using meta::Attr;
using meta::Bytes;
using meta::Caller;
using meta::Ino;
using meta::Reply;
using meta::root_ino;
using meta::Type;

constexpr size_t node_count = 3;
constexpr std::chrono::milliseconds deadline{10000};
const Caller root_caller{0, 0, {}};

// A node's wall time, as its Dannan node keeps it.
class NodeWall final : public dannan::contract::WallClock {
 public:
  explicit NodeWall(dannan::Time& time) : _time(time) {}
  uint64_t unix_ms() const noexcept override { return _time.unix_ms(); }

 private:
  dannan::Time& _time;
};

// One node's engine on its space: the pool its blocking work runs on, its clock and its schedule.
struct Rig {
  Rig(const Tree& tree, dagda::heads::Space& space, dannan::Time& time)
      : wall(time),
        heads(space),
        schedule([&time](std::chrono::milliseconds after, std::function<void()> task) { time.after(after, std::move(task)); }),
        engine(tree, heads, pool.get_executor(), schedule, wall, Engine::Limits{}) {}

  boost::asio::thread_pool pool{2};
  NodeWall wall;
  SpaceHeads heads;
  const dannan::contract::Schedule schedule;
  Engine engine;
};

class MergedNodesTest : public ::testing::Test {
 protected:
  MergedNodesTest() : world(47), nodes(world, node_count, faults_of(), 0, 0, false), stores(nodes, options_of(*this)) {}

  ~MergedNodesTest() override {
    // Healed first: a stop under a split waits on calls to the peers cut off.
    nodes.network().heal();
    // Each pool's work may wait on the network, which moves only while the world is stepped.
    for (auto& rig : rigs) {
      std::atomic<bool> joined{false};
      std::thread joiner([&] {
        rig->pool.join();
        joined = true;
      });
      (void)run_paced(world, [&] { return joined.load(); }, std::chrono::minutes(2));
      joiner.join();
    }
    rigs.clear();
  }

  static NetworkFaults faults_of() {
    NetworkFaults out;
    out.max_delay_ms = 10;
    return out;
  }

  static dagda::test::SimStoreOptions options_of(MergedNodesTest& test) {
    dagda::test::SimStoreOptions out;
    // The space's tree nodes are objects: each store keeps DATA.
    out.keeps_backend = true;
    // Maintenance founds the space and merges the heads.
    out.maintenance = true;
    out.configure = [&test](size_t, dagda::NodeOptions& options) { options.spaces = {node::space_spec(test.parts, test.volume())}; };
    return out;
  }

  // The volume every node is configured with: its founders the three nodes.
  node::VolumeSettings volume() const {
    node::VolumeSettings out;
    out.name = "shared";
    out.extent_size = uint64_t{1} << 20;
    out.founders.assign(nodes.ids().begin(), nodes.ids().end());
    out.founded_ns = int64_t{1790000000} * 1'000'000'000;
    out.root = Edit::Root{990, 991, 0750};
    return out;
  }

  // Starts the nodes, waits for each to know the others, and builds each node's engine.
  void start() {
    nodes.start_all();
    ASSERT_TRUE(run_paced(world, [&] { return everyone_knows_everyone(); })) << "the nodes never formed";
    for (size_t i = 0; i < node_count; ++i) {
      auto* space = stores.node(i).spaces()->find(stores.api(i).heads().id_of(node::space_name("shared")));
      ASSERT_NE(space, nullptr) << "node " << i << " has no space";
      rigs.push_back(std::make_unique<Rig>(parts->tree, *space, nodes.node(i).context().time()));
    }
  }

  bool everyone_knows_everyone() {
    for (size_t i = 0; i < node_count; ++i) {
      if (!nodes.up(i)) return false;
      const auto roster = nodes.node(i).context().nodes().active();
      for (size_t j = 0; j < node_count; ++j)
        if (i != j && std::none_of(roster.begin(), roster.end(), [&](const auto& record) { return record.id == nodes.id(j); })) return false;
    }
    return true;
  }

  // Calls `call` on node `n`'s engine and paces the world to its answer; nothing if it never
  // answered or the engine failed it.
  template <typename T, typename Call>
  std::optional<Reply<T>> ask(size_t n, Call call) {
    auto got = std::make_shared<std::optional<Outcome<Reply<T>>>>();
    call(rigs.at(n)->engine, world.io.get_executor(), [got](Outcome<Reply<T>> answer) { *got = std::move(answer); });
    if (!run_paced(world, [&] { return got->has_value(); })) return std::nullopt;
    if (!(*got)->ok()) return std::nullopt;
    return (*got)->value;
  }

  // Whether `holds` comes true within `within` of the world, looked at each tenth of a second.
  bool eventually(const std::function<bool()>& holds, std::chrono::milliseconds within = 30s) {
    for (auto waited = 0ms; waited < within; waited += 100ms) {
      if (holds()) return true;
      (void)run_paced(world, [] { return false; }, 100ms);
    }
    return holds();
  }

  // Makes `name` in `parent` on node `n`, asking again while the node is still forming.
  std::optional<Attr> make(size_t n, Ino parent, const std::string& name, Type type = Type::regular) {
    const meta::NewNode made{type, type == Type::directory ? 0755u : 0644u, 0, {}};
    std::optional<Attr> out;
    (void)eventually([&] {
      const auto reply = ask<Attr>(n, [&](Engine& e, auto executor, auto done) { e.make(parent, name, made, root_caller, deadline, executor, done); });
      if (reply && reply->ok()) out = reply->value;
      return out.has_value();
    });
    return out;
  }

  std::optional<Attr> lookup(size_t n, Ino parent, const std::string& name) {
    const auto reply = ask<Attr>(n, [&](Engine& e, auto executor, auto done) { e.lookup(parent, name, deadline, executor, done); });
    if (!reply || !reply->ok()) return std::nullopt;
    return reply->value;
  }

  // Whether node `n` names `ino` as `name` in `parent`.
  bool names(size_t n, Ino parent, const std::string& name, Ino ino) {
    const auto found = lookup(n, parent, name);
    return found && found->ino == ino;
  }

  // Every node holds one accepted head, the same one.
  bool one_head() {
    std::optional<dagda::heads::Hash256> first;
    for (size_t i = 0; i < node_count; ++i) {
      auto* space = stores.node(i).spaces()->find(stores.api(i).heads().id_of(node::space_name("shared")));
      const auto accepted = space->replica().accepted_heads();
      if (accepted.size() != 1) return false;
      if (first && accepted.front().hash != *first) return false;
      first = accepted.front().hash;
    }
    return true;
  }

  const std::shared_ptr<const node::MergedParts> parts = std::make_shared<const node::MergedParts>();
  World world;
  SimNodes nodes;
  dagda::test::SimStore stores;
  std::vector<std::unique_ptr<Rig>> rigs;
};

TEST_F(MergedNodesTest, FoundersConfiguredAlikeFoundOneVolume) {
  start();
  for (size_t n = 0; n < node_count; ++n) {
    SCOPED_TRACE("node " + std::to_string(n));
    std::optional<Reply<Volume>> record;
    ASSERT_TRUE(eventually([&] {
      record = ask<Volume>(n, [&](Engine& e, auto executor, auto done) { e.volume(deadline, executor, done); });
      return record && record->ok();
    })) << "the volume was never founded here";
    EXPECT_EQ(record->value.extent_size, uint64_t{1} << 20);
    const auto root = ask<Attr>(n, [&](Engine& e, auto executor, auto done) { e.getattr(root_ino, deadline, executor, done); });
    ASSERT_TRUE(root && root->ok());
    EXPECT_EQ(root->value.uid, 990u);
    EXPECT_EQ(root->value.gid, 991u);
    EXPECT_EQ(root->value.mode & 07777, 0750u);
  }
  EXPECT_TRUE(eventually([&] { return one_head(); })) << "the nodes never came to one head";
}

TEST_F(MergedNodesTest, AChangeOnOneNodeIsSeenOnEveryNode) {
  start();
  const auto file = make(0, root_ino, "file");
  ASSERT_TRUE(file) << "node 0 never made the file";
  const auto dir = make(1, root_ino, "dir", Type::directory);
  ASSERT_TRUE(dir) << "node 1 never made the directory";
  ASSERT_TRUE(eventually([&] { return names(2, root_ino, "file", file->ino); })) << "node 2 never saw the file";
  const Bytes value{'v'};
  const auto set = ask<Nothing>(2, [&](Engine& e, auto executor, auto done) {
    e.setxattr(file->ino, "user.seen", value, meta::XattrFlag::either, root_caller, deadline, executor, done);
  });
  ASSERT_TRUE(set && set->ok()) << "node 2 could not set the attribute";

  for (size_t n = 0; n < node_count; ++n) {
    SCOPED_TRACE("node " + std::to_string(n));
    EXPECT_TRUE(eventually([&] { return names(n, root_ino, "file", file->ino) && names(n, root_ino, "dir", dir->ino); }));
    EXPECT_TRUE(eventually([&] {
      const auto got = ask<Bytes>(n, [&](Engine& e, auto executor, auto done) { e.getxattr(file->ino, "user.seen", root_caller, deadline, executor, done); });
      return got && got->ok() && got->value == value;
    }));
  }
  EXPECT_TRUE(eventually([&] { return one_head(); })) << "the nodes never came to one head";
}

TEST_F(MergedNodesTest, ChangesOnBothSidesOfASplitAreAllThereOnceItHeals) {
  start();
  const auto before = make(0, root_ino, "before");
  ASSERT_TRUE(before);
  ASSERT_TRUE(eventually([&] { return names(1, root_ino, "before", before->ino) && names(2, root_ino, "before", before->ino); }));

  nodes.network().partition({{0}, {1, 2}});
  const auto left = make(0, root_ino, "left");
  const auto right = make(1, root_ino, "right");
  const auto same_left = make(0, root_ino, "same");
  const auto same_right = make(2, root_ino, "same");
  ASSERT_TRUE(left && right && same_left && same_right) << "a side of the split could not commit";
  EXPECT_FALSE(names(0, root_ino, "right", right->ino));
  EXPECT_FALSE(names(1, root_ino, "left", left->ino));

  nodes.network().heal();
  for (size_t n = 0; n < node_count; ++n) {
    SCOPED_TRACE("node " + std::to_string(n));
    EXPECT_TRUE(eventually([&] { return names(n, root_ino, "left", left->ino) && names(n, root_ino, "right", right->ino); }));
    EXPECT_TRUE(names(n, root_ino, "before", before->ino));
  }
  // The name made on both sides names one of the two files, the same on every node.
  ASSERT_TRUE(eventually([&] { return one_head(); })) << "the nodes never came to one head";
  const auto same = lookup(0, root_ino, "same");
  ASSERT_TRUE(same);
  EXPECT_TRUE(same->ino == same_left->ino || same->ino == same_right->ino);
  for (size_t n = 1; n < node_count; ++n) EXPECT_TRUE(names(n, root_ino, "same", same->ino)) << "node " << n;
}

TEST_F(MergedNodesTest, ASilentPeerHoldsNoCommitAndCatchesUpWhenBack) {
  start();
  const auto first = make(0, root_ino, "first");
  ASSERT_TRUE(first);
  ASSERT_TRUE(eventually([&] { return names(2, root_ino, "first", first->ino); }));

  // Node 2 hears nothing and answers nothing, and the others have not yet given it up.
  for (size_t other : {size_t{0}, size_t{1}}) {
    nodes.network().block(other, 2);
    nodes.network().block(2, other);
  }
  const auto began = std::chrono::steady_clock::now();
  const auto missed = make(0, root_ino, "missed");
  EXPECT_LT(std::chrono::steady_clock::now() - began, 15s) << "the commit waited on the silent peer";
  ASSERT_TRUE(missed);
  EXPECT_TRUE(eventually([&] { return names(1, root_ino, "missed", missed->ino); }));
  EXPECT_FALSE(names(2, root_ino, "missed", missed->ino));

  nodes.network().heal();
  EXPECT_TRUE(eventually([&] { return names(2, root_ino, "missed", missed->ino); })) << "node 2 never caught up";
  EXPECT_TRUE(eventually([&] { return one_head(); })) << "the nodes never came to one head";
}

}  // namespace
}  // namespace ath::merged
