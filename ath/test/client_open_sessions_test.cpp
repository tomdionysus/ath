//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// Which open sessions a store node ends (design 4.3): those of a capability revoked, wherever and
// whenever it was, those of one that has ended, and at a new founding of the cluster (decision 109) those
// of the last, whenever they are opened, and no others. A store that cannot answer ends
// nobody and is asked again; a session closed, or a node stopping, is left alone.

#include <gtest/gtest.h>

#include <boost/asio/io_context.hpp>
#include <chrono>
#include <memory>
#include <string>
#include <vector>

#include "ath/client/capabilities.h"
#include "ath/client/open_sessions.h"
#include "ath/test/fakes/client_fakes.h"
#include "ath/test/fakes/fs_fakes.h"
#include "ath/test/fakes/lock_fakes.h"
#include "ath/test/fakes/meta_fakes.h"
#include "dannan/crypto/openssl/adapters.h"
#include "dannan/test/fixtures/crypto_fakes.h"

namespace ath::client {
namespace {

using namespace std::chrono_literals;

class OpenSessionsTest : public ::testing::Test {
 protected:
  static constexpr Thumbprint alice{1};
  static constexpr Thumbprint bob{2};
  using Ended = std::vector<meta::SessionId>;

  void SetUp() override { sessions.founded("one"); }

  Capability issued(const Thumbprint& to, std::chrono::milliseconds lasts = 1h) {
    Capability terms;
    terms.root = {5, 6};
    terms.uids = {501};
    terms.expires_ms = wall.unix_ms() + static_cast<uint64_t>(lasts.count());
    Capability out;
    capabilities.issue(terms, to, 1s, io.get_executor(), [&out](auto got) {
      ASSERT_TRUE(got.ok() && got.value.ok());
      out = got.value.value;
    });
    tasks.drain();
    return out;
  }
  void open(meta::SessionId id, const Capability& capability, const Thumbprint& certificate, const std::string& founding = "one") {
    sessions.open(id, capability, certificate, founding, [this, id] { ended.push_back(id); });
    tasks.drain();
  }
  void head_moves() {
    sessions.head_moved();
    tasks.drain();
  }
  void pass(std::chrono::milliseconds by) {
    wall.advance_us(static_cast<uint64_t>(std::chrono::microseconds(by).count()));
    tasks.pass(by);
  }

  boost::asio::io_context io;
  test::TimeFake time;
  test::WallFake wall;
  test::TasksFake tasks{io, time};
  test::CapabilityStoreFake store;
  dannan::crypto::openssl::EvpHmac mac{dannan::crypto::algorithm::sha384};
  dannan::test::SeededEntropy entropy{7};
  dannan::status::ScopedLogger log{std::make_shared<dannan::status::NullSink>(), "clients"};
  Capabilities capabilities{{store, mac, entropy, wall}, dannan::crypto::Secret(std::vector<uint8_t>(32, 1)), volume::VolumeId{{1}}, false, log};
  const dannan::contract::Schedule schedule = tasks.schedule();
  OpenSessions sessions{capabilities, wall, schedule, io.get_executor(), {}, log};
  Ended ended;
};

TEST_F(OpenSessionsTest, ARevocationEndsThatClientsSessionsAndNoOthers) {
  const Capability first = issued(alice), second = issued(bob);
  open(1, first, alice);
  open(2, second, bob);
  open(3, first, alice);
  head_moves();
  EXPECT_EQ(ended, Ended{});
  store.held.at(first.id).revoked = true;
  head_moves();
  EXPECT_EQ(ended, (Ended{1, 3}));
  // Each once.
  head_moves();
  EXPECT_EQ(ended, (Ended{1, 3}));
}

TEST_F(OpenSessionsTest, ARevocationThatCameBeforeTheOpeningIsFoundWithNoHeadMoving) {
  const Capability capability = issued(alice);
  store.held.at(capability.id).revoked = true;
  open(1, capability, alice);
  EXPECT_EQ(ended, Ended{1});
}

TEST_F(OpenSessionsTest, ACapabilitysOwnEndEndsItsSessionsAlthoughTheStoreCannotAnswer) {
  open(1, issued(alice, 60s), alice);
  open(2, issued(bob, 90min), bob);
  store.down = true;
  pass(59s);
  EXPECT_EQ(ended, Ended{});
  pass(1s);
  EXPECT_EQ(ended, Ended{1});
  // Longer than the clock is trusted for at once.
  store.down = false;
  pass(1h);
  EXPECT_EQ(ended, Ended{1});
  pass(30min);
  EXPECT_EQ(ended, (Ended{1, 2}));
}

TEST_F(OpenSessionsTest, AStoreThatCannotAnswerEndsNobodyAndIsAskedAgainEverMoreSlowly) {
  const Capability capability = issued(alice);
  open(1, capability, alice);
  store.down = true;
  store.held.at(capability.id).revoked = true;
  store.finds = 0;
  head_moves();
  EXPECT_EQ(store.finds, 1u);
  pass(100ms);
  EXPECT_EQ(store.finds, 2u);
  pass(100ms);
  EXPECT_EQ(store.finds, 2u);
  pass(100ms);
  EXPECT_EQ(store.finds, 3u);
  // A head that moves meanwhile is looked at, and books no second wait: 400 ms from the third.
  head_moves();
  EXPECT_EQ(store.finds, 4u);
  pass(400ms);
  EXPECT_EQ(store.finds, 5u);
  EXPECT_EQ(ended, Ended{});

  store.down = false;
  pass(10s);
  EXPECT_EQ(ended, Ended{1});
  store.finds = 0;
  pass(1min);
  EXPECT_EQ(store.finds, 0u);
}

TEST_F(OpenSessionsTest, HeadsThatMoveDuringALookAreOneMoreLook) {
  const Capability capability = issued(alice);
  open(1, capability, alice);
  open(2, capability, alice);
  store.finds = 0;
  for (int moved = 0; moved < 5; ++moved) sessions.head_moved();
  tasks.drain();
  // One read for the two sessions under it, each time.
  EXPECT_EQ(store.finds, 2u);
  EXPECT_EQ(ended, Ended{});
}

TEST_F(OpenSessionsTest, ASessionClosedIsNotEnded) {
  const Capability capability = issued(alice);
  open(1, capability, alice);
  open(2, capability, alice);
  store.held.at(capability.id).revoked = true;
  bool closed = false;
  // The look is under way when the session closes.
  sessions.head_moved();
  sessions.close(1, io.get_executor(), [&closed](auto got) { closed = got.ok(); });
  EXPECT_FALSE(closed) << "answered inline";
  tasks.drain();
  EXPECT_TRUE(closed);
  EXPECT_EQ(ended, Ended{2});
}

TEST_F(OpenSessionsTest, ANewFoundingEndsTheSessionsOfTheLast) {  // decision 109
  const Capability capability = issued(alice);
  open(1, capability, alice);
  open(2, issued(bob), bob);
  // Told again of the one it is in.
  sessions.founded("one");
  tasks.drain();
  EXPECT_EQ(ended, Ended{});
  sessions.founded("two");
  tasks.drain();
  EXPECT_EQ(ended, (Ended{1, 2}));
  open(3, capability, alice, "two");
  EXPECT_EQ(ended, (Ended{1, 2}));
  // Welcomed before the change, and opened after it.
  open(4, capability, alice, "one");
  EXPECT_EQ(ended, (Ended{1, 2, 4}));
  head_moves();
  EXPECT_EQ(ended, (Ended{1, 2, 4}));
}

TEST_F(OpenSessionsTest, NothingIsEndedOrReadOnceStopped) {
  const Capability capability = issued(alice, 60s);
  open(1, capability, alice);
  store.held.at(capability.id).revoked = true;
  int stopped = 0;
  // The look is under way when it stops.
  sessions.head_moved();
  sessions.stop(io.get_executor(), [&stopped](auto got) { stopped += got.ok() ? 1 : 0; });
  EXPECT_EQ(stopped, 0) << "answered inline";
  tasks.drain();
  EXPECT_EQ(stopped, 1);
  store.finds = 0;
  head_moves();
  pass(2h);
  EXPECT_EQ(store.finds, 0u);
  EXPECT_EQ(ended, Ended{});
}

}  // namespace
}  // namespace ath::client
