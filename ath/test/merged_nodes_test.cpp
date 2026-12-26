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
//   Decision 45   every node answers the volume's record and its root as they were made.
//   M.1, M.3      a change acknowledged on one node is seen on every node, and the nodes come to
//                 one head.
//   M.7, M.8      changes made on both sides of a split are all there once it heals, and a name
//                 made on both sides names one file everywhere.
//   M.1           a peer that stops answering holds no commit, and a node cut off catches up with
//                 what it missed once it is back, a burst of changes within a bound.
//   M.1           the volume commits with whichever nodes remain, one alone included.
//   K.9           a file held on a node that goes away is still changed on the others.
//   R.3           a file renamed onto a directory made on another node is EISDIR, a directory onto
//                 a file ENOTDIR.
//   M.3           a node whose store was lost recovers the namespace from its peers.
//   M.8           two sides that diverged are reconciled by one merge while every node reads.
//   M.1           a peer that hears and never answers costs no commit after the first its wait.
//   M.7, M.8      three nodes each cut off from the others reconcile to one namespace.
//   M.3           a new node that founded nothing takes a gone node's place: it adopts the
//                 volume's head unmoved, recovers the namespace, makes nothing while it holds no
//                 prefix, and commits once it has claimed one.
//   Decision 48   that node claims the next prefix once, a policy commit puts it in the head, and
//                 no node that holds one claims.
//   Decision 109  one node makes the volume and every other joins it, each claiming the next prefix as
//                 it first makes something; a node up before the maker founds nothing alone, and does
//                 not keep the maker from founding.
//   M.16          the locks' fence on the real heads (HeadFence): a clock published on one node
//                 covers what was committed there before the call, a node that reached it reads all
//                 of that at once, and one that cannot is told so at the deadline.
//   Decision 75   a node cut off alone publishes nothing.
//   Decision 78   the majority is of the cluster's members at the publish: a node that joined and one
//                 that is down count, a retired one does not.
//   Decision 88   a write sent again where another node's append now stands is EIO, and every node
//                 still reads the append whole.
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
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "ath/adapters/head_fence.h"
#include "ath/adapters/object_piece_store.h"
#include "ath/merged/engine.h"
#include "ath/merged/space_heads.h"
#include "ath/node/space.h"
#include "ath/test/fakes/merged_fakes.h"
#include "ath/volume/catalogue.h"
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
using dannan::test::sim::Wipe;
using dannan::test::sim::World;
using meta::Attr;
using meta::Bytes;
using meta::Caller;
using meta::Error;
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

// One node's claim on the volume's prefixes, and its Joining: its space's reconfigure and its
// engine's, kept for as long as the node's store runs.
struct Joined {
  Joined(test::PrefixRegister& prefixes, NodeId self) : claim(prefixes, self), joining(self, claim) {}
  test::PrefixClaimFake claim;
  Joining joining;
};

// One node's engine on its space: the pool its blocking work runs on, its clock and its schedule.
struct Rig {
  Rig(const Tree& tree, dagda::heads::Space& space, Joining& joining, dannan::Time& time, uint64_t seed)
      : wall(time),
        heads(space),
        schedule([&time](std::chrono::milliseconds after, std::function<void()> task) { time.after(after, std::move(task)); }),
        draws(seed),
        engine(tree, heads, joining, draws.draw(), pool.get_executor(), schedule, wall, Engine::Limits{}) {}

  boost::asio::thread_pool pool{2};
  NodeWall wall;
  SpaceHeads heads;
  const dannan::contract::Schedule schedule;
  test::DrawFake draws;
  Engine engine;
};

class MergedNodesTest : public ::testing::Test {
 protected:
  // `total` simulated nodes, the first `node_count` holding a prefix from the start; the rest start
  // only when a test starts them.
  explicit MergedNodesTest(size_t total = node_count)
      : world(47), nodes(world, total, faults_of(), 0, 0, false), joined(joined_of(prefixes, nodes)), stores(nodes, options_of(*this)) {}

  ~MergedNodesTest() override {
    // Healed first: a stop under a split waits on calls to the peers cut off.
    nodes.network().heal();
    for (size_t i = 0; i < rigs.size(); ++i) drop(i);
  }

  static NetworkFaults faults_of() {
    NetworkFaults out;
    out.max_delay_ms = 10;
    return out;
  }

  // Each node's claim and Joining, in the nodes' order.
  static std::vector<std::unique_ptr<Joined>> joined_of(test::PrefixRegister& prefixes, const SimNodes& nodes) {
    std::vector<std::unique_ptr<Joined>> out;
    for (const auto& id : nodes.ids()) out.push_back(std::make_unique<Joined>(prefixes, id));
    return out;
  }

  static dagda::test::SimStoreOptions options_of(MergedNodesTest& test) {
    dagda::test::SimStoreOptions out;
    // The space's tree nodes are objects: each store keeps DATA.
    out.keeps_backend = true;
    // Maintenance founds the space and merges the heads.
    out.maintenance = true;
    out.configure = [&test](size_t i, dagda::NodeOptions& options) { options.spaces = {test.spec_of(i)}; };
    return out;
  }

  // The volume's space as node `i` opens it. Here the first three nodes start from the head as it
  // stands once each of them has joined; how a volume comes to that head is MergedJoinerTest's.
  virtual dagda::heads::SpaceSpec spec_of(size_t i) {
    auto spec = node::space_spec(parts, volume_id, std::nullopt, joined.at(i)->joining);
    if (i < node_count) {
      const std::vector<NodeId> holders(nodes.ids().begin(), nodes.ids().begin() + node_count);
      spec.founding = [held = parts, holders, made = founding_by(holders.front())](dagda::heads::TreeNodeStore& store) {
        return test::joined_head(held->tree, store, holders, made.root, made.record, made.time_ns);
      };
    }
    return spec;
  }

  // What `maker` writes as it makes the volume.
  static node::Founding founding_by(NodeId maker) {
    return {maker, Edit::Root{990, 991, 0750}, Volume{uint64_t{1} << 20}, int64_t{1790000000} * 1'000'000'000};
  }

  // Starts the first three nodes, waits for each to know the others, and builds each one's engine.
  void start() {
    for (size_t i = 0; i < node_count; ++i) nodes.start(i);
    ASSERT_TRUE(run_paced(world, [&] { return everyone_knows_everyone(); })) << "the nodes never formed";
    rigs.resize(nodes.size());
    for (size_t i = 0; i < node_count; ++i) build(i);
  }

  dagda::heads::Space* space_of(size_t i) { return stores.node(i).spaces()->find(stores.api(i).heads().id_of(node::space_name(volume_id))); }

  // Builds node `i`'s engine on its space, as athd does once the node is up.
  void build(size_t i) {
    auto* space = space_of(i);
    ASSERT_NE(space, nullptr) << "node " << i << " has no space";
    rigs.at(i) = std::make_unique<Rig>(parts->tree, *space, joined.at(i)->joining, nodes.node(i).context().time(), 1000 + i);
  }

  // Drops node `i`'s engine before its node stops, as athd does. Its pool's work may wait on the
  // network, which moves only while the world is stepped.
  void drop(size_t i) {
    if (!rigs.at(i)) return;
    std::atomic<bool> finished{false};
    std::thread joiner([&] {
      rigs.at(i)->pool.join();
      finished = true;
    });
    (void)run_paced(world, [&] { return finished.load(); }, std::chrono::minutes(2));
    joiner.join();
    rigs.at(i).reset();
  }

  void stop(size_t i) {
    drop(i);
    nodes.stop(i);
  }

  // Brings node `i` back, its store kept or wiped, and builds its engine again.
  void bring_back(size_t i, Wipe wipe) {
    if (wipe == Wipe::nothing)
      nodes.start(i);
    else
      nodes.restart(i, wipe);
    ASSERT_TRUE(stores.up(i));
    ASSERT_TRUE(run_paced(world, [&] { return everyone_knows_everyone(); })) << "node " << i << " never rejoined";
    build(i);
  }

  // Whether node `i` sees none of the others as present.
  bool alone(size_t i) {
    const auto roster = nodes.node(i).context().nodes().active();
    return std::none_of(roster.begin(), roster.end(), [&](const auto& record) { return record.id != nodes.id(i); });
  }

  // The generation of node `i`'s one accepted head; 0 while it holds more than one.
  uint64_t generation(size_t i) {
    const auto accepted = space_of(i)->replica().accepted_heads();
    return accepted.size() == 1 ? accepted.front().generation : 0;
  }

  // Whether nodes `a` and `b` each hold one accepted head, the same one.
  bool same_head(size_t a, size_t b) {
    const auto first = space_of(a)->replica().accepted_heads();
    const auto second = space_of(b)->replica().accepted_heads();
    return first.size() == 1 && second.size() == 1 && first.front().hash == second.front().hash;
  }

  // Whether every node that is up has every other one up in its roster.
  bool everyone_knows_everyone() {
    for (size_t i = 0; i < nodes.size(); ++i) {
      if (!nodes.up(i)) continue;
      const auto roster = nodes.node(i).context().nodes().active();
      for (size_t j = 0; j < nodes.size(); ++j)
        if (i != j && nodes.up(j) && std::none_of(roster.begin(), roster.end(), [&](const auto& record) { return record.id == nodes.id(j); })) return false;
    }
    return true;
  }

  // Calls `call` on node `n`'s engine and paces the world to its answer; nothing if it never
  // answered or the engine failed it.
  template <typename T, typename Call>
  std::optional<Reply<T>> ask(size_t n, Call call) {
    auto got = std::make_shared<std::optional<Outcome<Reply<T>>>>();
    if (!rigs.at(n)) {
      ADD_FAILURE() << "node " << n << " has no engine";
      return std::nullopt;
    }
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

  // What node `n`'s engine answers one make of `name` in `parent`, for a failure's message.
  std::string why_not_made(size_t n, Ino parent, const std::string& name) {
    auto got = std::make_shared<std::optional<Outcome<Reply<Attr>>>>();
    const meta::NewNode made{Type::regular, 0644u, 0, {}};
    rigs.at(n)->engine.make(parent, name, made, root_caller, deadline, world.io.get_executor(),
                            [got](Outcome<Reply<Attr>> answer) { *got = std::move(answer); });
    if (!run_paced(world, [&] { return got->has_value(); })) return "no answer";
    if (!(*got)->ok()) return "fault " + std::to_string(static_cast<int>((*got)->fault)) + ": " + (*got)->message;
    return "error " + std::to_string(static_cast<int>((*got)->value.error));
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

  // Every node that is up holds one accepted head, the same one.
  bool one_head() {
    std::optional<dagda::heads::Hash256> first;
    for (size_t i = 0; i < nodes.size(); ++i) {
      if (!stores.up(i)) continue;
      const auto accepted = space_of(i)->replica().accepted_heads();
      if (accepted.size() != 1) return false;
      if (first && accepted.front().hash != *first) return false;
      first = accepted.front().hash;
    }
    return true;
  }

  const std::shared_ptr<const node::MergedParts> parts = std::make_shared<const node::MergedParts>();
  const volume::VolumeId volume_id = volume::VolumeId::parse("00112233445566778899aabbccddeeff").value();
  World world;
  SimNodes nodes;
  // The agreement's register of the volume's prefixes (decision 48), and each node's claim on it.
  test::PrefixRegister prefixes;
  std::vector<std::unique_ptr<Joined>> joined;
  dagda::test::SimStore stores;
  std::vector<std::unique_ptr<Rig>> rigs;
};

TEST_F(MergedNodesTest, EveryNodeAnswersTheVolumeAsItWasMade) {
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

TEST_F(MergedNodesTest, AWriteSentAgainLeavesAnotherNodesAppendWhole) {
  start();
  // A hundred bytes of `tag`, stored through node `n`: a commit names only pieces the nodes hold.
  const auto stored = [&](size_t n, uint8_t tag) {
    adapters::ObjectPieceStore pieces(stores.api(n).objects());
    std::optional<Outcome<Bytes>> put;
    pieces.put(Bytes(100, tag), dannan::sched::WorkClass::foreground, deadline, world.io.get_executor(),
               [&put](Outcome<Bytes> answer) { put = std::move(answer); });
    EXPECT_TRUE(run_paced(world, [&] { return put.has_value(); }) && put->ok()) << "the piece was not stored";
    return data::PieceRef{.name = Bytes(data::piece_name_size, tag), .object = put && put->ok() ? put->value : Bytes{}, .size = 100};
  };
  const auto file = make(0, root_ino, "file");
  ASSERT_TRUE(file);
  ASSERT_TRUE(eventually([&] { return names(1, root_ino, "file", file->ino); }));
  // Node 0's client sends its first bytes and they are lost; node 1's append lands where they were aimed.
  auto* space = space_of(0);
  const meta::Seen first_sent = space->fields(space->local()).clock;
  const auto theirs = stored(1, 5);
  const auto appended = ask<meta::Appended>(
      1, [&](Engine& e, auto executor, auto done) { e.append(file->ino, meta::AppendId{7, 1}, {}, theirs, 0, 100, root_caller, deadline, executor, done); });
  ASSERT_TRUE(appended && appended->ok());
  const auto size = [&](size_t n) {
    const auto found = lookup(n, root_ino, "file");
    return found ? found->size : 0;
  };
  ASSERT_TRUE(eventually([&] { return size(0) == 100; })) << "node 0 never saw the append";

  const auto ours = stored(0, 6);
  const auto again =
      ask<Attr>(0, [&](Engine& e, auto executor, auto done) { e.write(file->ino, 0, ours, 0, 100, root_caller, first_sent, deadline, executor, done); });
  ASSERT_TRUE(again);
  EXPECT_EQ(again->error, Error::io);
  ASSERT_TRUE(eventually([&] { return one_head() && size(2) == 100; })) << "the nodes never came to one head";
  for (size_t n = 0; n < node_count; ++n) {
    SCOPED_TRACE("node " + std::to_string(n));
    const auto map = ask<data::ExtentRange>(n, [&](Engine& e, auto executor, auto done) { e.extents(file->ino, 0, 200, deadline, executor, done); });
    ASSERT_TRUE(map && map->ok());
    ASSERT_EQ(map->value.extents.size(), 1u);
    EXPECT_EQ(map->value.extents[0].offset, 0u);
    EXPECT_EQ(map->value.extents[0].length, 100u);
    EXPECT_EQ(map->value.extents[0].piece, theirs);
    EXPECT_EQ(map->value.extents[0].piece_offset, 0u);
    adapters::ObjectPieceStore pieces(stores.api(n).objects());
    std::optional<Outcome<Bytes>> got;
    pieces.get({file->ino, file->generation, 0}, map->value.extents[0].piece.object, 0, 100, dannan::sched::WorkClass::foreground, deadline,
               world.io.get_executor(), [&got](Outcome<Bytes> answer) { got = std::move(answer); });
    ASSERT_TRUE(run_paced(world, [&] { return got.has_value(); }));
    ASSERT_TRUE(got->ok()) << got->message;
    EXPECT_EQ(got->value, Bytes(100, 5));
  }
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

// rpc_cluster's degraded commit: the volume commits with whichever nodes remain, down to one alone,
// and the nodes that were away find every change when they come back.
TEST_F(MergedNodesTest, CommitsLandWithWhicheverNodesRemain) {
  start();
  const auto first = make(0, root_ino, "first");
  ASSERT_TRUE(first);
  ASSERT_TRUE(eventually([&] { return names(2, root_ino, "first", first->ino); }));

  stop(2);
  const auto two_left = make(1, root_ino, "two-left");
  ASSERT_TRUE(two_left) << "two nodes could not commit with the third away";
  EXPECT_TRUE(eventually([&] { return names(0, root_ino, "two-left", two_left->ino); }));

  stop(1);
  ASSERT_TRUE(run_paced(world, [&] { return alone(0); })) << "node 0 never saw its peers go";
  const auto one_left = make(0, root_ino, "one-left");
  ASSERT_TRUE(one_left) << "a node alone could not commit";

  ASSERT_NO_FATAL_FAILURE(bring_back(1, Wipe::nothing));
  ASSERT_NO_FATAL_FAILURE(bring_back(2, Wipe::nothing));
  for (size_t n = 1; n < node_count; ++n) {
    SCOPED_TRACE("node " + std::to_string(n));
    EXPECT_TRUE(eventually([&] { return names(n, root_ino, "two-left", two_left->ino) && names(n, root_ino, "one-left", one_left->ino); }));
  }
  EXPECT_TRUE(eventually([&] { return one_head(); })) << "the nodes never came to one head";
}

// rpc_cluster's absent holder: a file held open on a node that then goes away is still changed on
// the others, and the holder's node sees the change when it is back (holds are the node's own, K.9).
TEST_F(MergedNodesTest, AFileIsTouchedWhileItsHolderIsAway) {
  start();
  const auto file = make(0, root_ino, "held");
  ASSERT_TRUE(file);
  ASSERT_TRUE(eventually([&] { return names(2, root_ino, "held", file->ino); }));
  const auto held = ask<Nothing>(2, [&](Engine& e, auto executor, auto done) { e.hold(file->ino, 7, deadline, executor, done); });
  ASSERT_TRUE(held && held->ok());

  stop(2);
  meta::SetAttr touch;
  touch.mtime = meta::TimeSet{meta::TimeSet::Kind::given, int64_t{1800000000} * 1'000'000'000};
  const auto touched = ask<Attr>(0, [&](Engine& e, auto executor, auto done) { e.setattr(file->ino, touch, root_caller, deadline, executor, done); });
  ASSERT_TRUE(touched && touched->ok()) << "the touch did not commit with the holder away";

  ASSERT_NO_FATAL_FAILURE(bring_back(2, Wipe::nothing));
  EXPECT_TRUE(eventually([&] {
    const auto seen = lookup(2, root_ino, "held");
    return seen && seen->mtime == touch.mtime.ns;
  })) << "the holder's node never saw the touch";
}

// rpc_cluster's POSIX rename rule, across nodes: a file renamed onto a directory made on another
// node is refused with EISDIR (R.3), and a directory onto a file with ENOTDIR, both left in place.
TEST_F(MergedNodesTest, RenameOfAFileOntoADirectoryMadeElsewhereIsEisdir) {
  start();
  const auto file = make(0, root_ino, "file");
  const auto dir = make(2, root_ino, "dir", Type::directory);
  ASSERT_TRUE(file && dir);
  ASSERT_TRUE(eventually([&] { return names(1, root_ino, "file", file->ino) && names(1, root_ino, "dir", dir->ino); }));

  const auto rename = [&](const std::string& from, const std::string& to) {
    return ask<Nothing>(
        1, [&](Engine& e, auto executor, auto done) { e.rename(root_ino, from, root_ino, to, meta::RenameFlag::none, root_caller, deadline, executor, done); });
  };
  const auto onto_dir = rename("file", "dir");
  ASSERT_TRUE(onto_dir);
  EXPECT_EQ(onto_dir->error, Error::is_directory);
  const auto onto_file = rename("dir", "file");
  ASSERT_TRUE(onto_file);
  EXPECT_EQ(onto_file->error, Error::not_directory);
  for (size_t n = 0; n < node_count; ++n) {
    SCOPED_TRACE("node " + std::to_string(n));
    EXPECT_TRUE(names(n, root_ino, "file", file->ino));
    EXPECT_TRUE(names(n, root_ino, "dir", dir->ino));
  }
}

// rpc_cluster's replacement node: a node whose store is lost comes back empty and recovers the
// whole namespace from its peers, then commits as before.
TEST_F(MergedNodesTest, ANodeWhoseStoreWasLostRecoversTheNamespace) {
  start();
  const auto dir = make(0, root_ino, "dir", Type::directory);
  ASSERT_TRUE(dir);
  const auto inner = make(1, dir->ino, "inner");
  ASSERT_TRUE(inner);
  ASSERT_TRUE(eventually([&] { return names(2, dir->ino, "inner", inner->ino); }));

  drop(2);
  ASSERT_NO_FATAL_FAILURE(bring_back(2, Wipe::store));
  EXPECT_TRUE(eventually([&] { return names(2, root_ino, "dir", dir->ino) && names(2, dir->ino, "inner", inner->ino); }))
      << "the emptied node never recovered the namespace";
  const auto after = make(2, root_ino, "after");
  ASSERT_TRUE(after) << "the recovered node could not commit";
  EXPECT_TRUE(eventually([&] { return names(0, root_ino, "after", after->ino); }));
  EXPECT_TRUE(eventually([&] { return one_head(); })) << "the nodes never came to one head";
}

// rpc_cluster's lagging third replica: a burst of changes made while a node was cut off reaches it
// once it is back, within a bound of the world's time.
TEST_F(MergedNodesTest, ALaggingReplicaCatchesUpABurst) {
  start();
  ASSERT_TRUE(eventually([&] { return one_head(); }));
  nodes.network().partition({{0, 1}, {2}});
  constexpr int burst = 40;
  std::vector<Attr> made;
  for (int k = 0; k < burst; ++k) {
    const auto one = make(k % 2, root_ino, "burst-" + std::to_string(k));
    ASSERT_TRUE(one) << "change " << k;
    made.push_back(*one);
  }
  nodes.network().heal();
  EXPECT_TRUE(eventually(
      [&] {
        for (int k = 0; k < burst; ++k)
          if (!names(2, root_ino, "burst-" + std::to_string(k), made[k].ino)) return false;
        return true;
      },
      20s))
      << "node 2 did not catch up within 20 s of the world";
  EXPECT_TRUE(eventually([&] { return one_head(); })) << "the nodes never came to one head";
}

// rpc_cluster's reconciliation under reads: two sides that diverged are reconciled by one merge,
// a generation past the higher side's, while every node keeps answering reads.
TEST_F(MergedNodesTest, ReadsDuringADivergenceSeeOneReconciliation) {
  start();
  ASSERT_TRUE(eventually([&] { return one_head(); }));
  nodes.network().partition({{0}, {1, 2}});
  ASSERT_TRUE(make(0, root_ino, "left"));
  ASSERT_TRUE(make(1, root_ino, "right"));
  ASSERT_TRUE(make(2, root_ino, "right-again"));
  // The two nodes of the larger side settle on one head of their own before the heal, so the heal
  // has exactly two sides to reconcile.
  ASSERT_TRUE(eventually([&] { return same_head(1, 2); })) << "the larger side never settled";
  const uint64_t higher = std::max(generation(0), generation(1));
  ASSERT_NE(higher, 0u);

  nodes.network().heal();
  auto answered = std::make_shared<std::atomic<int>>(0);
  int asked = 0;
  // Every head each node held on the way, to say which reconciliations there were.
  std::set<std::string> seen;
  const auto note_heads = [&] {
    for (size_t n = 0; n < node_count; ++n) {
      for (const auto& head : space_of(n)->replica().accepted_heads()) {
        std::string line = "node " + std::to_string(n) + " gen " + std::to_string(head.generation) + " ";
        const auto hex = [&line](const auto& hash) {
          for (size_t b = 0; b < 4; ++b) line += "0123456789abcdef"[hash.bytes[b] >> 4], line += "0123456789abcdef"[hash.bytes[b] & 15];
        };
        hex(head.hash);
        line += " after ";
        hex(head.previous);
        seen.insert(line);
      }
    }
  };
  note_heads();
  const bool one = eventually([&] {
    note_heads();
    for (size_t n = 0; n < node_count; ++n) {
      for (const char* name : {"left", "right", "right-again"}) {
        rigs.at(n)->engine.lookup(root_ino, name, deadline, world.io.get_executor(), [answered](Outcome<Reply<Attr>>) { ++*answered; });
        ++asked;
      }
    }
    return one_head();
  });
  ASSERT_TRUE(one) << "the nodes never came to one head";
  note_heads();
  std::string held;
  for (const auto& line : seen) held += "\n  " + line;
  EXPECT_EQ(generation(0), higher + 1) << "more than one reconciliation; the heads held:" << held;
  EXPECT_TRUE(run_paced(world, [&] { return answered->load() == asked; })) << "a read went unanswered";
  for (size_t n = 0; n < node_count; ++n) EXPECT_TRUE(lookup(n, root_ino, "left") && lookup(n, root_ino, "right-again")) << "node " << n;
}

// rpc_cluster's stalled peer and local-always-fast: a peer that hears every call and answers none
// may cost the first commit its wait, but no later one: each commits within a second of the world,
// and the peer has all of them once it answers again.
TEST_F(MergedNodesTest, APeerThatStallsIsNotWaitedForAgain) {
  start();
  ASSERT_TRUE(eventually([&] { return one_head(); }));
  nodes.network().block(2, 0);
  nodes.network().block(2, 1);

  auto& time = nodes.node(0).context().time();
  const auto first = make(0, root_ino, "stalled-0");
  ASSERT_TRUE(first) << "no commit with a peer that never answers";
  std::vector<Attr> made{*first};
  for (int k = 1; k < 10; ++k) {
    const uint64_t began = time.unix_ms();
    const auto one = make(0, root_ino, "stalled-" + std::to_string(k));
    ASSERT_TRUE(one) << "change " << k;
    EXPECT_LT(time.unix_ms() - began, 1000u) << "change " << k << " waited on the stalled peer again";
    made.push_back(*one);
  }
  EXPECT_TRUE(eventually([&] { return names(1, root_ino, "stalled-9", made.back().ino); }));

  nodes.network().heal();
  EXPECT_TRUE(eventually([&] {
    for (size_t k = 0; k < made.size(); ++k)
      if (!names(2, root_ino, "stalled-" + std::to_string(k), made[k].ino)) return false;
    return true;
  })) << "the stalled peer never caught up";
  EXPECT_TRUE(eventually([&] { return one_head(); })) << "the nodes never came to one head";
}

// rpc_cluster's disjoint branches: every node cut off from every other commits on its own, and once
// they meet again each node names every change, and a name made on all three names one file
// everywhere.
TEST_F(MergedNodesTest, ThreeSidesApartReconcileToOneNamespace) {
  start();
  ASSERT_TRUE(eventually([&] { return one_head(); }));
  nodes.network().partition({{0}, {1}, {2}});
  std::vector<Attr> own;
  std::vector<Attr> same;
  for (size_t n = 0; n < node_count; ++n) {
    const auto mine = make(n, root_ino, "own-" + std::to_string(n));
    const auto shared = make(n, root_ino, "same");
    ASSERT_TRUE(mine && shared) << "node " << n << " could not commit alone";
    own.push_back(*mine);
    same.push_back(*shared);
  }

  nodes.network().heal();
  for (size_t n = 0; n < node_count; ++n) {
    SCOPED_TRACE("node " + std::to_string(n));
    EXPECT_TRUE(eventually([&] {
      for (size_t k = 0; k < node_count; ++k)
        if (!names(n, root_ino, "own-" + std::to_string(k), own[k].ino)) return false;
      return true;
    }));
  }
  ASSERT_TRUE(eventually([&] { return one_head(); })) << "the nodes never came to one head";
  const auto chosen = lookup(0, root_ino, "same");
  ASSERT_TRUE(chosen);
  EXPECT_TRUE(std::any_of(same.begin(), same.end(), [&](const Attr& made) { return made.ino == chosen->ino; }));
  for (size_t n = 1; n < node_count; ++n) EXPECT_TRUE(names(n, root_ino, "same", chosen->ino)) << "node " << n;
}

// Three nodes that hold a prefix and a fourth that founded nothing.
class MergedReplacementTest : public MergedNodesTest {
 protected:
  MergedReplacementTest() : MergedNodesTest(node_count + 1) {}

  // A node goes for good and the new one starts in its place. It takes the volume's head as it
  // is (a volume founded of its own would have to be merged, and the head would move), and recovers
  // the whole namespace.
  void replace_a_node() {
    start();
    dir = make(0, root_ino, "dir", Type::directory);
    ASSERT_TRUE(dir);
    inner = make(1, dir->ino, "inner");
    ASSERT_TRUE(inner);
    ASSERT_TRUE(eventually([&] { return names(2, dir->ino, "inner", inner->ino); }));
    ASSERT_TRUE(eventually([&] { return one_head(); }));
    const auto founded = ask<Volume>(0, [&](Engine& e, auto executor, auto done) { e.volume(deadline, executor, done); });
    ASSERT_TRUE(founded && founded->ok());
    const auto before = space_of(0)->replica().accepted_heads().front().hash;

    stop(2);
    ASSERT_NO_FATAL_FAILURE(bring_back(fresh, Wipe::nothing));
    EXPECT_TRUE(eventually([&] {
      const auto held = space_of(fresh)->replica().accepted_heads();
      return held.size() == 1 && held.front().hash == before;
    })) << "the new node never held the volume's head";
    EXPECT_TRUE(same_head(0, fresh) && space_of(0)->replica().accepted_heads().front().hash == before) << "joining moved the head";
    EXPECT_TRUE(eventually([&] { return names(fresh, root_ino, "dir", dir->ino) && names(fresh, dir->ino, "inner", inner->ino); }))
        << "the new node never recovered the namespace";
    const auto adopted = ask<Volume>(fresh, [&](Engine& e, auto executor, auto done) { e.volume(deadline, executor, done); });
    ASSERT_TRUE(adopted && adopted->ok());
    EXPECT_EQ(adopted->value, founded->value);
  }

  const size_t fresh = node_count;
  std::optional<Attr> dir;
  std::optional<Attr> inner;
};

// One node makes the volume and every other joins it, as athd opens the space (decision 109).
class MergedJoinerTest : public MergedReplacementTest {
 protected:
  size_t maker = 0;

  dagda::heads::SpaceSpec spec_of(size_t i) override {
    std::optional<node::Founding> founding;
    if (i == maker) founding = founding_by(nodes.id(i));
    return node::space_spec(parts, volume_id, founding, joined.at(i)->joining);
  }

  // Founds the volume on its maker, as the act of making it does. The call waits on the network, which
  // moves only while the world is stepped. Whether it returned with no error.
  bool found() {
    std::atomic<bool> finished{false};
    std::string why;
    std::thread caller([&] {
      try {
        node::found(*space_of(maker));
      } catch (const std::exception& error) {
        why = error.what();
      }
      finished = true;
    });
    (void)run_paced(world, [&] { return finished.load(); }, std::chrono::minutes(2));
    caller.join();
    if (!why.empty()) ADD_FAILURE() << "the maker could not found the volume: " << why;
    return why.empty();
  }
};

// The locks' fence on each node's space, its work on a pool of its own, as athd gives it.
class HeadFenceTest : public MergedNodesTest {
 protected:
  using Clock = dagda::heads::HeadClock;

  struct Fenced {
    Fenced(dagda::heads::Space& space, dannan::Time& time)
        : fence(space, pool.get_executor(), [&time](std::chrono::milliseconds after, std::function<void()> task) { time.after(after, std::move(task)); }) {}
    boost::asio::thread_pool pool{2};
    adapters::HeadFence fence;
  };

  explicit HeadFenceTest(size_t total = node_count) : MergedNodesTest(total) {}

  ~HeadFenceTest() override {
    nodes.network().heal();
    for (size_t i = 0; i < fenced.size(); ++i) drop_fence(i);
  }

  void start_fenced() {
    start();
    for (size_t i = 0; i < node_count; ++i) fenced.push_back(std::make_unique<Fenced>(*space_of(i), nodes.node(i).context().time()));
  }

  // Drops node `i`'s fence, which its space outlives. The pool's work may wait on the network, which
  // moves only while the world is stepped.
  void drop_fence(size_t i) {
    if (!fenced.at(i)) return;
    std::atomic<bool> finished{false};
    std::thread joiner([&] {
      fenced.at(i)->pool.join();
      finished = true;
    });
    (void)run_paced(world, [&] { return finished.load(); }, std::chrono::minutes(2));
    joiner.join();
    fenced.at(i).reset();
  }

  template <typename T>
  using Got = std::shared_ptr<std::optional<Outcome<T>>>;

  Got<Clock> publish(size_t n, std::chrono::milliseconds within = 10s) {
    auto got = std::make_shared<std::optional<Outcome<Clock>>>();
    fenced.at(n)->fence.publish(within, world.io.get_executor(), [got](Outcome<Clock> answer) { *got = std::move(answer); });
    return got;
  }
  Got<Nothing> reach(size_t n, const Clock& clock, std::chrono::milliseconds within = 10s) {
    auto got = std::make_shared<std::optional<Outcome<Nothing>>>();
    fenced.at(n)->fence.reach(clock, within, world.io.get_executor(), [got](Outcome<Nothing> answer) { *got = std::move(answer); });
    return got;
  }
  template <typename T>
  Outcome<T> answer(const Got<T>& got) {
    if (!run_paced(world, [&] { return got->has_value(); })) return Outcome<T>::failure(dannan::contract::Fault::cancelled, "never answered");
    return **got;
  }

  // The clock of the head node `n` holds, empty when it holds none. Space::local() would not do: a
  // node with no commit yet asks its peers there, and waits on a world this thread is to step.
  Clock own_clock(size_t n) {
    const auto heads = space_of(n)->usable_heads();
    if (heads.empty()) return {};
    const auto own = space_of(n)->own_head(heads);
    return space_of(n)->fields(space_of(n)->view_of({own.generation, own.hash})).clock;
  }
  static bool covers(const Clock& clock, const Clock& asked) {
    return std::all_of(asked.begin(), asked.end(), [&](const auto& entry) { return dagda::heads::clock_covers(clock, {entry.first, entry.second}); });
  }

  std::vector<std::unique_ptr<Fenced>> fenced;
};

TEST_F(HeadFenceTest, ANodeThatReachedThePublishedClockReadsWhatWasCommittedBeforeIt) {
  start_fenced();
  const auto made = make(0, root_ino, "made");
  ASSERT_TRUE(made);
  const auto before = own_clock(0);
  const auto published = answer(publish(0));
  ASSERT_TRUE(published.ok()) << published.message;
  EXPECT_FALSE(published.value.empty());
  EXPECT_TRUE(covers(published.value, before));
  size_t holding = 0;
  for (size_t n = 0; n < node_count; ++n) holding += covers(own_clock(n), before) ? 1 : 0;
  EXPECT_GE(holding, 2u) << "no majority held what was published";
  for (size_t n = 1; n < node_count; ++n) {
    const auto reached = answer(reach(n, published.value));
    ASSERT_TRUE(reached.ok()) << reached.message;
    EXPECT_TRUE(names(n, root_ino, "made", made->ino)) << "node " << n << " reached the clock and reads without the change";
  }
}

// A node that never heard the first commit has no head to read it from, and is not counted. Its clock
// is read while its peers are there to ask, which own_clock must not do: nothing steps the world.
TEST_F(HeadFenceTest, AMajorityPublishesWhatTheThirdNodeNeverHeard) {
  start_fenced();
  ASSERT_LE(generation(2), 1u) << "node 2 already holds a commit";
  EXPECT_TRUE(own_clock(2).empty());
  nodes.network().partition({{0, 1}, {2}});
  ASSERT_TRUE(make(0, root_ino, "made"));
  const auto before = own_clock(0);
  const auto published = answer(publish(0));
  ASSERT_TRUE(published.ok()) << published.message;
  EXPECT_TRUE(covers(published.value, before));
  EXPECT_TRUE(covers(own_clock(1), before));
  EXPECT_FALSE(covers(own_clock(2), before));
}

TEST_F(HeadFenceTest, AReachWaitsForTheHeadAndIsToldWhenItComes) {
  start_fenced();
  ASSERT_TRUE(make(0, root_ino, "first"));
  ASSERT_TRUE(eventually([&] { return one_head(); }));
  nodes.network().partition({{0, 1}, {2}});
  const auto missed = make(0, root_ino, "missed");
  ASSERT_TRUE(missed);
  const auto published = answer(publish(0));
  ASSERT_TRUE(published.ok()) << published.message;

  const auto late = answer(reach(2, published.value, 1s));
  EXPECT_EQ(late.fault, dannan::contract::Fault::timed_out);
  const auto waiting = reach(2, published.value, 60s);
  (void)run_paced(world, [] { return false; }, 1000ms);
  ASSERT_FALSE(waiting->has_value()) << "answered while the node was cut off";

  nodes.network().heal();
  const auto reached = answer(waiting);
  ASSERT_TRUE(reached.ok()) << reached.message;
  EXPECT_TRUE(names(2, root_ino, "missed", missed->ino));
}

TEST_F(HeadFenceTest, ANodeCutOffAlonePublishesNothing) {
  start_fenced();
  ASSERT_TRUE(make(0, root_ino, "first"));
  nodes.network().partition({{0}, {1, 2}});
  ASSERT_TRUE(run_paced(world, [&] { return alone(0); })) << "node 0 never saw its peers go";
  ASSERT_TRUE(make(0, root_ino, "unheard"));
  const auto refused = answer(publish(0));
  EXPECT_EQ(refused.fault, dannan::contract::Fault::unavailable) << refused.message;

  nodes.network().heal();
  EXPECT_TRUE(eventually([&] { return answer(publish(0)).ok(); })) << "it never published once back";
}

// A publish asked while an earlier one is still confirming is answered by a later look at the head.
TEST_F(HeadFenceTest, APublishAskedDuringAnotherCoversWhatWasCommittedBetween) {
  start_fenced();
  ASSERT_TRUE(make(0, root_ino, "first"));
  ASSERT_TRUE(eventually([&] { return one_head(); }));
  ASSERT_TRUE(answer(publish(0)).ok());

  // Nobody hears node 0, so the first one's confirming waits.
  for (size_t other : {size_t{1}, size_t{2}}) nodes.network().block(0, other);
  const auto unheard = make(0, root_ino, "unheard");
  ASSERT_TRUE(unheard);
  const auto earlier = publish(0);
  (void)run_paced(world, [] { return false; }, 100ms);
  ASSERT_FALSE(earlier->has_value()) << "the first was not waiting";
  ASSERT_TRUE(make(0, root_ino, "between"));
  const auto between = own_clock(0);
  const auto later = publish(0);
  nodes.network().heal();
  const auto published = answer(later);
  ASSERT_TRUE(published.ok()) << published.message;
  EXPECT_TRUE(covers(published.value, between));
}

// Three nodes with their fences, as running nodes hold them, and two nodes that join after.
class GrownFenceTest : public HeadFenceTest {
 protected:
  GrownFenceTest() : HeadFenceTest(node_count + 2) {}

  void grow() {
    ASSERT_NO_FATAL_FAILURE(start_fenced());
    ASSERT_TRUE(make(0, root_ino, "first"));
    for (size_t n = node_count; n < nodes.size(); ++n) ASSERT_NO_FATAL_FAILURE(bring_back(n, Wipe::nothing));
    ASSERT_TRUE(eventually([&] { return one_head() && !own_clock(nodes.size() - 1).empty(); })) << "the joiners never held the head";
  }

  // Whether the nodes node `n` sees as present are `others` and itself. Asserted before a publish on
  // a minority: while it still counts the rest as present, it is refused for that alone.
  bool sees_only(size_t n, const std::set<size_t>& others) {
    std::set<NodeId> seen;
    for (const auto& record : nodes.node(n).context().nodes().active())
      if (record.id != nodes.id(n)) seen.insert(record.id);
    std::set<NodeId> wanted;
    for (const size_t other : others) wanted.insert(nodes.id(other));
    return seen == wanted;
  }

  size_t holders(const Clock& clock) {
    size_t out = 0;
    for (size_t n = 0; n < nodes.size(); ++n) out += stores.up(n) && covers(own_clock(n), clock) ? 1 : 0;
    return out;
  }
};

TEST_F(GrownFenceTest, AGrownClusterPublishesOnlyOnAMajorityOfItsMembers) {
  ASSERT_NO_FATAL_FAILURE(grow());
  nodes.network().partition({{0, 1}, {2, 3, 4}});
  ASSERT_TRUE(run_paced(world, [&] { return sees_only(0, {1}) && sees_only(2, {3, 4}); })) << "the sides never saw each other go";
  ASSERT_TRUE(make(0, root_ino, "minority"));
  const auto refused = answer(publish(0));
  EXPECT_EQ(refused.fault, dannan::contract::Fault::unavailable) << "published with " << holders(own_clock(0)) << " of five holding it";

  ASSERT_TRUE(make(2, root_ino, "majority"));
  const auto published = answer(publish(2));
  ASSERT_TRUE(published.ok()) << published.message;
  EXPECT_GE(holders(published.value), 3u);

  nodes.network().heal();
  EXPECT_TRUE(eventually([&] { return answer(publish(0)).ok(); })) << "it never published once back";
}

TEST_F(GrownFenceTest, AShrunkClusterPublishesOnAMajorityOfThoseLeft) {
  ASSERT_NO_FATAL_FAILURE(grow());
  for (size_t n : {size_t{3}, size_t{4}}) stop(n);
  ASSERT_TRUE(run_paced(world, [&] { return sees_only(0, {1, 2}) && sees_only(1, {0, 2}) && sees_only(2, {0, 1}); }));
  for (size_t n = 0; n < node_count; ++n)
    for (size_t gone : {size_t{3}, size_t{4}}) EXPECT_TRUE(nodes.node(n).context().nodes().retire(nodes.id(gone)));
  nodes.network().partition({{0, 1}, {2, 3, 4}});
  ASSERT_TRUE(run_paced(world, [&] { return sees_only(0, {1}); }));
  ASSERT_TRUE(make(0, root_ino, "made"));
  const auto published = answer(publish(0));
  ASSERT_TRUE(published.ok()) << published.message;
  EXPECT_EQ(holders(published.value), 2u);
}

TEST_F(GrownFenceTest, AMemberThatIsDownStillCounts) {
  ASSERT_NO_FATAL_FAILURE(grow());
  for (size_t n : {size_t{3}, size_t{4}}) stop(n);
  ASSERT_TRUE(run_paced(world, [&] { return sees_only(0, {1, 2}); }));
  ASSERT_TRUE(make(0, root_ino, "three"));
  const auto published = answer(publish(0));
  ASSERT_TRUE(published.ok()) << published.message;
  EXPECT_EQ(holders(published.value), 3u);

  drop_fence(2);
  stop(2);
  ASSERT_TRUE(run_paced(world, [&] { return sees_only(0, {1}); }));
  ASSERT_TRUE(make(0, root_ino, "two"));
  const auto refused = answer(publish(0));
  EXPECT_EQ(refused.fault, dannan::contract::Fault::unavailable) << "published with two of five holding it";
}

// rpc_cluster's replacement node, its first half: a new node adopts the volume as the
// others hold it and recovers the namespace, and until it holds a prefix of its own (here its claim
// cannot be had) it makes nothing: read_only (decision 29).
TEST_F(MergedReplacementTest, ANewNodeAdoptsTheVolumeAndMakesNothingWithoutAPrefix) {
  ASSERT_NO_FATAL_FAILURE(replace_a_node());
  prefixes.fail_next();
  const meta::NewNode made{Type::regular, 0644u, 0, {}};
  const auto refused = ask<Attr>(fresh, [&](Engine& e, auto executor, auto done) { e.make(dir->ino, "after", made, root_caller, deadline, executor, done); });
  ASSERT_TRUE(refused);
  EXPECT_EQ(refused->error, Error::read_only);
}

// rpc_cluster's replacement node, whole: the new node takes the next prefix once, adds it to the
// head by a policy commit, and commits with the nodes that remain (decision 48; the
// claim here is the fake register, the agreement's adapter being step 7b).
TEST_F(MergedReplacementTest, ANewNodeTakesAGoneNodesPlace) {
  ASSERT_NO_FATAL_FAILURE(replace_a_node());
  const auto after = make(fresh, dir->ino, "after");
  ASSERT_TRUE(after) << "the new node could not commit: " << why_not_made(fresh, dir->ino, "after");
  EXPECT_EQ(ino_prefix(after->ino), node_count + 1);
  EXPECT_EQ(joined.at(fresh)->claim.claims(), 1u);
  for (size_t n = 0; n < node_count; ++n) EXPECT_EQ(joined.at(n)->claim.claims(), 0u) << "node " << n << " claimed";
  EXPECT_TRUE(eventually([&] { return names(0, dir->ino, "after", after->ino) && names(1, dir->ino, "after", after->ino); }));
  EXPECT_TRUE(eventually([&] { return one_head(); })) << "the nodes never came to one head";
}

// Node 0 makes the volume and holds prefix 1, node 1 claims the next as it makes "inner", node 2 makes
// nothing and claims none, so the new node's is 3.
TEST_F(MergedJoinerTest, EveryNodeButTheMakerJoinsAndClaimsTheNextPrefixAsItFirstMakesSomething) {
  ASSERT_NO_FATAL_FAILURE(replace_a_node());
  EXPECT_EQ(ino_prefix(dir->ino), 1u);
  EXPECT_EQ(ino_prefix(inner->ino), 2u);
  const auto after = make(fresh, dir->ino, "after");
  ASSERT_TRUE(after) << "the new node could not commit: " << why_not_made(fresh, dir->ino, "after");
  EXPECT_EQ(ino_prefix(after->ino), 3u);
  EXPECT_EQ(joined.at(maker)->claim.claims(), 0u) << "the maker claimed";
  EXPECT_TRUE(eventually([&] { return names(0, dir->ino, "after", after->ino) && names(1, dir->ino, "after", after->ino); }));
  EXPECT_TRUE(eventually([&] { return one_head(); })) << "the nodes never came to one head";
}

// The first node up has the lowest node id, the one Dagda's maintenance has form a space, and did not
// make the volume: it founds nothing alone, and neither its presence nor its id keeps the maker's act
// from founding.
TEST_F(MergedJoinerTest, ANodeUpBeforeTheMakerFoundsNothingAndHoldsNoFoundingUp) {
  size_t first = 0;
  for (size_t n = 1; n < nodes.size(); ++n)
    if (nodes.id(n) < nodes.id(first)) first = n;
  maker = (first + 1) % nodes.size();
  rigs.resize(nodes.size());
  nodes.start(first);
  ASSERT_TRUE(run_paced(world, [&] { return stores.up(first); }));
  ASSERT_NO_FATAL_FAILURE(build(first));
  const auto volume_at = [&](size_t n) {
    const auto got = ask<Volume>(n, [&](Engine& e, auto executor, auto done) { e.volume(deadline, executor, done); });
    return got && got->ok();
  };
  EXPECT_FALSE(eventually([&] { return volume_at(first) || generation(first) > 1; })) << "it founded a volume";

  for (size_t n = 0; n < nodes.size(); ++n)
    if (n != first) nodes.start(n);
  ASSERT_TRUE(run_paced(world, [&] { return everyone_knows_everyone(); })) << "the nodes never formed";
  ASSERT_TRUE(found());
  EXPECT_GT(generation(maker), 1u) << "the act returned before the maker held the head";
  EXPECT_TRUE(eventually([&] {
    for (size_t n = 0; n < nodes.size(); ++n)
      if (generation(n) <= 1) return false;
    return one_head();
  })) << "the maker never founded the volume, or another node never held it";
  EXPECT_TRUE(volume_at(first));
}

}  // namespace
}  // namespace ath::merged
