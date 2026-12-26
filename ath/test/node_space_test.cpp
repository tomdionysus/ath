//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// A volume's Dagda heads space (ath/node/space.h). What it proves:
//
//   Decision 28   the space is the volume's own, named by its identity, with the merged engine's codec,
//                 merge, magics and tree; every node holds it, and a commit is acknowledged once
//                 this node holds it (M.1).
//   Decision 109  the node that makes the volume founds it and holds its first prefix, alone; a node
//                 that did not make it founds nothing.
//   Decision 45   the founded head carries the volume's extent size and limits (M.26), which the
//                 engine reads back, and the root's owner, mode and times are those it was made with.

#include <gtest/gtest.h>

#include <boost/asio/io_context.hpp>
#include <chrono>
#include <optional>
#include <vector>

#include "ath/merged/engine.h"
#include "ath/node/space.h"
#include "ath/test/fakes/merged_fakes.h"
#include "ath/test/fakes/meta_fakes.h"
#include "ath/volume/catalogue.h"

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

volume::VolumeId an_id() { return volume::VolumeId::parse("00112233445566778899aabbccddeeff").value(); }

// What node(1), the volume's maker, writes.
Founding a_founding() {
  Founding out;
  out.maker = node(1);
  out.root = merged::Edit::Root{990, 991, 0750};
  out.record.extent_size = uint64_t{1} << 20;
  out.record.limits = meta::Limits{200, 1000, 4096, 100000};
  out.time_ns = int64_t{1765000000} * 1'000'000'000;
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
  const auto spec = space_spec(parts, an_id(), a_founding(), joined.joining);
  EXPECT_EQ(spec.name, "ath/volume/00112233445566778899aabbccddeeff");
  EXPECT_EQ(space_name(an_id()), spec.name);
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

// Decision 48: the spec's reconfigure is the node's Joining. The maker's head is left as it is; a
// node that founded nothing and has claimed its prefix stands on the head with that prefix added.
TEST(NodeSpace, TheSpecsReconfigureAddsAJoinersClaimedPrefix) {
  const auto parts = std::make_shared<const MergedParts>();
  MemoryTreeNodeStore store;
  Joined maker(node(1));
  const auto founded = space_spec(parts, an_id(), a_founding(), maker.joining).founding(store);
  EXPECT_FALSE(space_spec(parts, an_id(), a_founding(), maker.joining).reconfigure(founded).has_value());

  Joined joiner(node(9));
  const auto spec = space_spec(parts, an_id(), std::nullopt, joiner.joining);
  EXPECT_FALSE(spec.reconfigure(founded).has_value());
  joiner.joining.take(Codec::head_of(founded));
  const auto joined = spec.reconfigure(founded);
  ASSERT_TRUE(joined.has_value());
  EXPECT_EQ(Codec::head_of(*joined).prefixes.at(2), node(9));
  EXPECT_EQ(maker.claim.claims(), 0u);
}

// Dagda founds nothing in a space whose spec has no founding.
TEST(NodeSpace, ANodeThatDidNotMakeTheVolumeFoundsNothing) {
  const auto parts = std::make_shared<const MergedParts>();
  Joined joiner(node(9));
  const auto spec = space_spec(parts, an_id(), std::nullopt, joiner.joining);
  EXPECT_FALSE(spec.founding);
  EXPECT_EQ(spec.name, space_name(an_id()));
  EXPECT_TRUE(spec.reconfigure);
}

TEST(NodeSpace, TheSpecHoldsItsPartsAlive) {
  auto parts = std::make_shared<const MergedParts>();
  const auto* tree = &parts->tree;
  Joined joined(node(1));
  const auto spec = space_spec(std::move(parts), an_id(), a_founding(), joined.joining);
  // Nothing else holds them now: the spec's codec still reads through the tree.
  EXPECT_EQ(spec.tree.get(), tree);
  EXPECT_FALSE(spec.codec->genesis().empty());
}

TEST(NodeSpace, TheMakerAloneHoldsTheFirstPrefix) {
  const auto parts = std::make_shared<const MergedParts>();
  MemoryTreeNodeStore store;
  Joined joined(node(1));
  const auto founded = space_spec(parts, an_id(), a_founding(), joined.joining).founding(store);
  const Head& head = Codec::head_of(founded);
  ASSERT_EQ(head.prefixes.size(), 1u);
  EXPECT_EQ(head.prefixes.at(1), node(1));
}

TEST(NodeSpace, TheFoundedHeadCarriesTheVolumeAndTheRootAsSet) {
  const auto parts = std::make_shared<const MergedParts>();
  MemoryTreeNodeStore store;
  Joined joined(node(1));
  auto founded = space_spec(parts, an_id(), a_founding(), joined.joining).founding(store);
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
  EXPECT_EQ(root->value.value.mtime, a_founding().time_ns);
}

}  // namespace
}  // namespace ath::node
