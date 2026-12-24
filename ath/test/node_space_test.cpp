//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// A volume's Dagda heads space (ath/node/space.h). What it proves:
//
//   Decision 28   the space is the volume's own, named for it, with the merged engine's codec,
//                 merge, magics and tree; every node holds it, and a commit is acknowledged once
//                 this node holds it (M.1).
//   Decision 29   founding is a function of the settings alone: founders named in any order found
//                 one head, their prefixes in node id order.
//   Decision 81   a volume with no founders, a joiner's, founds nothing.
//   Decision 45  the founded head carries the volume's extent size and limits (M.26), which the
//                 engine reads back, and the root's owner, mode and times are the settings'.

#include <gtest/gtest.h>

#include <boost/asio/io_context.hpp>
#include <chrono>
#include <optional>
#include <vector>

#include "ath/merged/engine.h"
#include "ath/node/space.h"
#include "ath/test/fakes/merged_fakes.h"
#include "ath/test/fakes/meta_fakes.h"

namespace ath::node {
namespace {

using dagda::heads::MemoryTreeNodeStore;
using merged::Codec;
using merged::Head;
using merged::NodeId;

NodeId node(uint8_t tag) {
  NodeId out;
  out.bytes.fill(tag);
  return out;
}

VolumeSettings a_volume() {
  VolumeSettings out;
  out.name = "shared";
  out.extent_size = uint64_t{1} << 20;
  out.founders = {node(3), node(1), node(2)};
  out.founded_ns = int64_t{1765000000} * 1'000'000'000;
  out.root = merged::Edit::Root{990, 991, 0750};
  out.limits = meta::Limits{200, 1000, 4096, 100000};
  return out;
}

// A node's claim on the volume's prefixes, and its Joining.
struct Joined {
  explicit Joined(NodeId self) : claim(prefixes, self), joining(self, claim) {}
  test::PrefixRegister prefixes;
  test::PrefixClaimFake claim;
  merged::Joining joining;
};

TEST(NodeSpace, TheSpaceIsTheVolumesOwnWithTheMergedEnginesParts) {
  const auto parts = std::make_shared<const MergedParts>();
  Joined joined(node(1));
  const auto spec = space_spec(parts, a_volume(), joined.joining);
  EXPECT_EQ(spec.name, "ath/volume/shared");
  EXPECT_EQ(space_name("apt"), "ath/volume/apt");
  EXPECT_EQ(spec.codec.get(), &parts->codec);
  EXPECT_EQ(spec.merge.get(), &parts->merge);
  EXPECT_EQ(spec.tree.get(), &parts->tree);
  const auto magics = merged::replica_magics();
  EXPECT_EQ(spec.magics.checkpoint, magics.checkpoint);
  EXPECT_EQ(spec.magics.journal, magics.journal);
  EXPECT_EQ(spec.magics.history, magics.history);
  EXPECT_EQ(spec.magics.heads, magics.heads);
  EXPECT_EQ(spec.magics.author, magics.author);
  EXPECT_EQ(spec.magics.set_aside, magics.set_aside);
  EXPECT_EQ(spec.policy.kind, dagda::heads::Policy::Kind::every_node);
  EXPECT_FALSE(spec.majority);
  EXPECT_FALSE(spec.unaddressed);
  ASSERT_TRUE(spec.founding);
  ASSERT_TRUE(spec.reconfigure);
}

// Decision 48: the spec's reconfigure is the node's Joining. A founder's head is left as it is; a
// node that founded nothing and has claimed its prefix stands on the head with that prefix added.
TEST(NodeSpace, TheSpecsReconfigureAddsAJoinersClaimedPrefix) {
  const auto parts = std::make_shared<const MergedParts>();
  MemoryTreeNodeStore store;
  Joined founder(node(1));
  const auto founded = space_spec(parts, a_volume(), founder.joining).founding(store);
  EXPECT_FALSE(space_spec(parts, a_volume(), founder.joining).reconfigure(founded).has_value());

  Joined joiner(node(9));
  const auto spec = space_spec(parts, a_volume(), joiner.joining);
  EXPECT_FALSE(spec.reconfigure(founded).has_value());
  joiner.joining.take(Codec::head_of(founded));
  const auto joined = spec.reconfigure(founded);
  ASSERT_TRUE(joined.has_value());
  EXPECT_EQ(Codec::head_of(*joined).prefixes.at(4), node(9));
  EXPECT_EQ(founder.claim.claims(), 0u);
}

// Dagda founds nothing in a space whose spec has no founding.
TEST(NodeSpace, AVolumeWithNoFoundersFoundsNothing) {
  const auto parts = std::make_shared<const MergedParts>();
  auto volume = a_volume();
  volume.founders.clear();
  Joined joiner(node(9));
  const auto spec = space_spec(parts, volume, joiner.joining);
  EXPECT_FALSE(spec.founding);
  EXPECT_EQ(spec.name, "ath/volume/shared");
  EXPECT_TRUE(spec.reconfigure);
}

TEST(NodeSpace, TheSpecHoldsItsPartsAlive) {
  auto parts = std::make_shared<const MergedParts>();
  const auto* tree = &parts->tree;
  Joined joined(node(1));
  const auto spec = space_spec(std::move(parts), a_volume(), joined.joining);
  // Nothing else holds them now: the spec's codec still reads through the tree.
  EXPECT_EQ(spec.tree.get(), tree);
  EXPECT_FALSE(spec.codec->genesis().empty());
}

TEST(NodeSpace, FoundersInAnyOrderFoundOneHead) {
  const auto parts = std::make_shared<const MergedParts>();
  auto reordered = a_volume();
  reordered.founders = {node(2), node(3), node(1)};
  MemoryTreeNodeStore one;
  MemoryTreeNodeStore two;
  Joined joined(node(1));
  const auto a = space_spec(parts, a_volume(), joined.joining).founding(one);
  const auto b = space_spec(parts, reordered, joined.joining).founding(two);
  const Head& head = Codec::head_of(a);
  EXPECT_EQ(head, Codec::head_of(b));
  EXPECT_EQ(head.prefixes.size(), 3u);
  EXPECT_EQ(head.prefixes.at(1), node(1));
  EXPECT_EQ(head.prefixes.at(3), node(3));
}

TEST(NodeSpace, TheFoundedHeadCarriesTheVolumeAndTheRootAsSet) {
  const auto parts = std::make_shared<const MergedParts>();
  MemoryTreeNodeStore store;
  Joined joined(node(1));
  auto founded = space_spec(parts, a_volume(), joined.joining).founding(store);
  test::WallFake wall;
  test::HeadsFake heads(store, std::move(founded), node(1), node(101), wall);
  boost::asio::io_context work;
  boost::asio::io_context caller;
  const dannan::contract::Schedule schedule = [](std::chrono::milliseconds, std::function<void()>) {};
  test::DrawFake draws(1);
  merged::Engine engine(parts->tree, heads, joined.joining, draws.draw(), work.get_executor(), schedule, wall, merged::Engine::Limits{});

  std::optional<dannan::contract::Outcome<meta::Reply<merged::Volume>>> volume;
  engine.volume(std::chrono::milliseconds(1000), caller.get_executor(), [&](auto answer) { volume = std::move(answer); });
  std::optional<dannan::contract::Outcome<meta::Reply<meta::Attr>>> root;
  engine.getattr(meta::root_ino, std::chrono::milliseconds(1000), caller.get_executor(), [&](auto answer) { root = std::move(answer); });
  work.run();
  caller.run();

  ASSERT_TRUE(volume && volume->ok() && volume->value.ok());
  EXPECT_EQ(volume->value.value.extent_size, uint64_t{1} << 20);
  EXPECT_EQ(volume->value.value.limits, (meta::Limits{200, 1000, 4096, 100000}));
  ASSERT_TRUE(root && root->ok() && root->value.ok());
  EXPECT_EQ(root->value.value.uid, 990u);
  EXPECT_EQ(root->value.value.gid, 991u);
  EXPECT_EQ(root->value.value.mode & 07777, 0750u);
  EXPECT_EQ(root->value.value.mtime, a_volume().founded_ns);
}

}  // namespace
}  // namespace ath::node
