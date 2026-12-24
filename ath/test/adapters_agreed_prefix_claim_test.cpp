//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// A node's prefix claims on Dannan's real agreement, three nodes in its simulated world (M.18, decisions
// 29, 48 and 64; the port's contract, PrefixClaim in ath/merged/joining.h):
//
//   - a claim is given a prefix above the ones its head holds, and the same one each time it is asked,
//     through a restart of every node too;
//   - no prefix is given to two nodes, or to two indexes of one node;
//   - with no majority the claim throws, and asking again settles one that was cut short;
//   - of two calls for one claim, the first to be written is the answer of both;
//   - when every prefix is spent there is no answer, and those given still stand;
//   - bytes that do not read back fail the claim and are never written over.
//
// A claim blocks its caller, so each runs on a thread of its own while the test steps the world.

#include <gtest/gtest.h>

#include <chrono>
#include <future>
#include <memory>
#include <optional>
#include <stdexcept>
#include <thread>
#include <vector>

#include "ath/adapters/agreed_prefix_claim.h"
#include "ath/merged/claim_form.h"
#include "dannan/test/fixtures/sim/agreement.h"

namespace ath::adapters {
namespace {

using namespace std::chrono_literals;
using dannan::test::sim::Cluster;
using dannan::test::sim::NetworkFaults;
using dannan::test::sim::World;
using merged::Prefix;
using merged::prefix_max;

constexpr dannan::contract::Deadline deadline = 2s;
constexpr uint64_t many_steps = 100000;
// The highest prefix a head of three founders holds.
constexpr Prefix founders = 3;

class AgreedPrefixClaimTest : public ::testing::Test {
 protected:
  using Claimed = std::future<std::optional<Prefix>>;

  AgreedPrefixClaimTest() : cluster(world, 3, NetworkFaults{}) { build(); }

  struct Node {
    Node(World& world, Cluster& cluster, size_t i)
        : registers(cluster.agreement(i), Cluster::space, cluster.time()), claims(registers, cluster.id(i), deadline, world.io.get_executor()) {}
    dannan::agree::Registers registers;
    AgreedPrefixClaim claims;
  };

  void build() {
    nodes.clear();
    for (size_t i = 0; i < cluster.size(); ++i) nodes.push_back(std::make_unique<Node>(world, cluster, i));
  }

  Claimed start(size_t node, uint32_t index, Prefix above) {
    return std::async(std::launch::async, [&claims = nodes.at(node)->claims, index, above] { return claims.claim(index, above); });
  }
  // Steps the world until the claim is answered, and gives its answer or throws what it threw.
  std::optional<Prefix> finish(Claimed claimed) {
    while (claimed.wait_for(0s) != std::future_status::ready) {
      if (!world.step()) std::this_thread::yield();
    }
    return claimed.get();
  }
  std::optional<Prefix> claim(size_t node, uint32_t index, Prefix above) { return finish(start(node, index, above)); }

  // Writes `bytes` as `name`'s value through node 1, beneath the adapter.
  void put_raw(const data::Bytes& name, const data::Bytes& bytes) {
    std::optional<bool> made;
    nodes.at(1)->registers.change(
        name,
        [bytes](const auto&) {
          dannan::agree::Changed out;
          out.values = {bytes};
          return out;
        },
        deadline, world.io.get_executor(), [&](const dannan::agree::Outcome& outcome) { made = outcome.committed; });
    ASSERT_TRUE(world.run_until([&] { return made.has_value(); }, many_steps));
    ASSERT_TRUE(*made);
  }
  std::optional<data::Bytes> raw(const data::Bytes& name) {
    std::optional<dannan::agree::Outcome> got;
    nodes.at(1)->registers.read(name, deadline, world.io.get_executor(), [&](const dannan::agree::Outcome& outcome) { got = outcome; });
    if (!world.run_until([&] { return got.has_value(); }, many_steps) || !got->committed) {
      ADD_FAILURE() << "the register was not read";
      return std::nullopt;
    }
    return got->values.at(0);
  }
  // Steps the world until node 1 keeps a highest prefix: a claim of node 0's then has its number, or is
  // about to, and has not written its own register. False when the claim ended without one.
  bool run_until_numbered(const Claimed& claimed) {
    const auto name = merged::highest_prefix_name();
    const auto slot = dannan::agree::slot_of(name, Cluster::slots);
    while (!cluster.store(1).state(slot, name)) {
      if (claimed.wait_for(0s) == std::future_status::ready) return false;
      if (!world.step()) std::this_thread::yield();
    }
    return true;
  }

  World world{67};
  Cluster cluster;
  std::vector<std::unique_ptr<Node>> nodes;
};

TEST_F(AgreedPrefixClaimTest, AClaimIsAboveTheHeadsPrefixesAndAlwaysTheSame) {
  EXPECT_EQ(claim(0, 0, founders), founders + 1);
  EXPECT_EQ(claim(0, 0, founders), founders + 1);
  // The head has moved on since.
  EXPECT_EQ(claim(0, 0, founders + 40), founders + 1);
}

TEST_F(AgreedPrefixClaimTest, AClaimIsTheSameAfterEveryNodeRestarted) {
  EXPECT_EQ(claim(0, 0, founders), founders + 1);
  nodes.clear();
  for (size_t i = 0; i < cluster.size(); ++i) cluster.crash(i);
  for (size_t i = 0; i < cluster.size(); ++i) cluster.restart(i);
  build();
  EXPECT_EQ(claim(1, 0, founders), founders + 2);
  EXPECT_EQ(claim(0, 0, founders), founders + 1);
}

TEST_F(AgreedPrefixClaimTest, NoTwoNodesAndNoTwoIndexesShareAPrefix) {
  // Each asks with the same head, which has none of the others' claims yet.
  EXPECT_EQ(claim(0, 0, founders), founders + 1);
  EXPECT_EQ(claim(1, 0, founders), founders + 2);
  EXPECT_EQ(claim(0, 1, founders), founders + 3);
  // A head that holds more than was ever claimed is still gone above.
  EXPECT_EQ(claim(2, 0, founders + 40), founders + 41);
  EXPECT_EQ(claim(1, 1, founders), founders + 42);
}

TEST_F(AgreedPrefixClaimTest, WithNoMajorityAClaimThrowsAndIsGivenNothing) {
  for (size_t other : {size_t{1}, size_t{2}}) cluster.block(0, other);
  EXPECT_THROW(claim(0, 0, founders), std::runtime_error);
  cluster.unblock_all();
  EXPECT_FALSE(raw(merged::highest_prefix_name()));
  EXPECT_FALSE(raw(merged::prefix_claim_name(cluster.id(0), 0)));
  EXPECT_EQ(claim(0, 0, founders), founders + 1);
}

TEST_F(AgreedPrefixClaimTest, AClaimCutShortIsSettledByAskingAgain) {
  auto cut = start(0, 0, founders);
  // The others hear node 0 and their answers are lost, from when its number was taken.
  if (run_until_numbered(cut)) {
    for (size_t other : {size_t{1}, size_t{2}}) cluster.block(other, 0);
  }
  EXPECT_THROW(finish(std::move(cut)), std::runtime_error);
  cluster.unblock_all();

  const auto other = claim(1, 0, founders);
  const auto settled = claim(0, 0, founders);
  ASSERT_TRUE(other);
  ASSERT_TRUE(settled);
  EXPECT_GT(*settled, founders);
  EXPECT_NE(*settled, *other);
  EXPECT_EQ(claim(0, 0, founders), settled);
}

TEST_F(AgreedPrefixClaimTest, TheFirstWrittenOfTwoCallsForOneClaimAnswersBoth) {
  auto slow = start(0, 0, founders);
  ASSERT_TRUE(run_until_numbered(slow));
  // Node 0 has its number, and what it sends next waits on the way.
  for (size_t other : {size_t{1}, size_t{2}}) cluster.hold(0, other);
  const Prefix first = founders + 7;
  put_raw(merged::prefix_claim_name(cluster.id(0), 0), merged::encode_claimed_prefix(first));
  for (size_t other : {size_t{1}, size_t{2}}) cluster.release(0, other);
  EXPECT_EQ(finish(std::move(slow)), first);
  EXPECT_EQ(claim(0, 0, founders), first);
}

TEST_F(AgreedPrefixClaimTest, WhenEveryPrefixIsSpentThereIsNoAnswerAndThoseGivenStand) {
  EXPECT_EQ(claim(0, 0, prefix_max - 1), prefix_max);
  EXPECT_EQ(claim(0, 1, founders), std::nullopt);
  EXPECT_EQ(claim(1, 0, prefix_max), std::nullopt);
  EXPECT_EQ(claim(0, 0, founders), prefix_max);
}

TEST_F(AgreedPrefixClaimTest, BytesThatDoNotReadBackFailTheClaimAndAreKept) {
  const data::Bytes strange{99, 1, 2};
  const auto own = merged::prefix_claim_name(cluster.id(0), 0);
  put_raw(own, strange);
  EXPECT_THROW(claim(0, 0, founders), std::runtime_error);
  EXPECT_EQ(raw(own), strange);
  EXPECT_FALSE(raw(merged::highest_prefix_name())) << "a number was taken for a claim that cannot be made";

  put_raw(merged::highest_prefix_name(), strange);
  EXPECT_THROW(claim(1, 0, founders), std::runtime_error);
  EXPECT_EQ(raw(merged::highest_prefix_name()), strange);
  EXPECT_FALSE(raw(merged::prefix_claim_name(cluster.id(1), 0)));
}

TEST(PrefixClaimForm, OnlyANodesPrefixInThisVersionReadsBack) {
  for (const Prefix prefix : {Prefix{1}, Prefix{0x010203}, prefix_max}) {
    EXPECT_EQ(merged::decode_claimed_prefix(merged::encode_claimed_prefix(prefix)), prefix);
  }
  EXPECT_FALSE(merged::decode_claimed_prefix(merged::encode_claimed_prefix(0)));
  EXPECT_FALSE(merged::decode_claimed_prefix(merged::encode_claimed_prefix(prefix_max + 1)));
  EXPECT_FALSE(merged::decode_claimed_prefix({}));

  const auto good = merged::encode_claimed_prefix(5);
  ASSERT_FALSE(good.empty());
  auto other_version = good;
  ++other_version.front();
  EXPECT_FALSE(merged::decode_claimed_prefix(other_version));
  auto longer = good;
  longer.push_back(0);
  EXPECT_FALSE(merged::decode_claimed_prefix(longer));
  auto shorter = good;
  shorter.pop_back();
  EXPECT_FALSE(merged::decode_claimed_prefix(shorter));
}

TEST(PrefixClaimForm, EveryRegisterHasANameOfItsOwn) {
  merged::NodeId a;
  merged::NodeId b;
  b.bytes[0] = 1;
  const std::vector<data::Bytes> names{merged::highest_prefix_name(), merged::prefix_claim_name(a, 0), merged::prefix_claim_name(a, 1),
                                       merged::prefix_claim_name(b, 0)};
  for (size_t i = 0; i < names.size(); ++i) {
    for (size_t j = i + 1; j < names.size(); ++j) EXPECT_NE(names[i], names[j]) << i << " and " << j;
  }
}

}  // namespace
}  // namespace ath::adapters
