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
//   Decision 45   the founded head carries the volume's extent size, which the engine reads back,
//                 and the root's owner, mode and times are the settings'.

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
  return out;
}

TEST(NodeSpace, TheSpaceIsTheVolumesOwnWithTheMergedEnginesParts) {
  const auto parts = std::make_shared<const MergedParts>();
  const auto spec = space_spec(parts, a_volume());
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
}

TEST(NodeSpace, TheSpecHoldsItsPartsAlive) {
  auto parts = std::make_shared<const MergedParts>();
  const auto* tree = &parts->tree;
  const auto spec = space_spec(std::move(parts), a_volume());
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
  const auto a = space_spec(parts, a_volume()).founding(one);
  const auto b = space_spec(parts, reordered).founding(two);
  const Head& head = Codec::head_of(a);
  EXPECT_EQ(head, Codec::head_of(b));
  EXPECT_EQ(head.prefixes.size(), 3u);
  EXPECT_EQ(head.prefixes.at(node(1)), 1u);
  EXPECT_EQ(head.prefixes.at(node(3)), 3u);
}

TEST(NodeSpace, TheFoundedHeadCarriesTheVolumeAndTheRootAsSet) {
  const auto parts = std::make_shared<const MergedParts>();
  MemoryTreeNodeStore store;
  auto founded = space_spec(parts, a_volume()).founding(store);
  test::WallFake wall;
  test::HeadsFake heads(store, std::move(founded), node(1), node(101), wall);
  boost::asio::io_context work;
  boost::asio::io_context caller;
  const dannan::contract::Schedule schedule = [](std::chrono::milliseconds, std::function<void()>) {};
  merged::Engine engine(parts->tree, heads, work.get_executor(), schedule, wall, merged::Engine::Limits{});

  std::optional<dannan::contract::Outcome<meta::Reply<merged::Volume>>> volume;
  engine.volume(std::chrono::milliseconds(1000), caller.get_executor(), [&](auto answer) { volume = std::move(answer); });
  std::optional<dannan::contract::Outcome<meta::Reply<meta::Attr>>> root;
  engine.getattr(meta::root_ino, std::chrono::milliseconds(1000), caller.get_executor(), [&](auto answer) { root = std::move(answer); });
  work.run();
  caller.run();

  ASSERT_TRUE(volume && volume->ok() && volume->value.ok());
  EXPECT_EQ(volume->value.value.extent_size, uint64_t{1} << 20);
  ASSERT_TRUE(root && root->ok() && root->value.ok());
  EXPECT_EQ(root->value.value.uid, 990u);
  EXPECT_EQ(root->value.value.gid, 991u);
  EXPECT_EQ(root->value.value.mode & 07777, 0750u);
  EXPECT_EQ(root->value.value.mtime, a_volume().founded_ns);
}

}  // namespace
}  // namespace ath::node
