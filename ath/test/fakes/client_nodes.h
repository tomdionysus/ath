//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//
#pragma once

// What the tests of a client's side share: two store nodes of one filesystem, each serving the client
// with a real session, and the client's own session over a connection that a test may cut or move.

#include <gtest/gtest.h>

#include <boost/asio/io_context.hpp>
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "ath/client/remote_session.h"
#include "ath/client/session.h"
#include "ath/test/fakes/client_fakes.h"
#include "ath/test/fakes/data_fakes.h"
#include "ath/test/fakes/fs_fakes.h"
#include "ath/test/fakes/lock_fakes.h"
#include "ath/test/fakes/meta_fakes.h"
#include "dannan/crypto/openssl/adapters.h"

namespace ath::test {

inline meta::InodeRef ref_of(const meta::Attr& attr) { return {attr.ino, attr.generation}; }

class ClientNodes : public ::testing::Test {
 protected:
  // One client's session on a store node, with the locks that node runs for it.
  struct Served {
    std::unique_ptr<MountLocks> locks;
    std::unique_ptr<client::Session> session;
  };
  // A store node. It forgets the client when it restarts, and a Begin starts anew; what it served
  // before is kept aside, its locks not given up.
  struct StoreNode {
    std::vector<Served> served;
    bool knows = false;
    FenceFake fence;
    StagePinsFake pins;

    MountLocks& locks() { return *served.back().locks; }
  };

  ClientNodes() {
    using namespace std::chrono_literals;
    file = made("f", meta::Type::regular);
    capability.id.fill(9);
    metadata.getattr(meta::root_ino, 1s, io.get_executor(), [&](auto got) { capability.root = ref_of(got.value.value); });
    tasks.drain();
    capability.expires_ms = wall.unix_ms() + 3'600'000;
    token.fill(4);
    for (StoreNode* node : {&first, &second}) {
      connection.nodes.push_back({[this, node](const client::Request& request, client::Requests::Send send) { serve(*node, request, std::move(send)); }});
    }
    timing.longest_wait = 1s;
  }

  // Made on the filesystem itself, as another client's would be.
  meta::InodeRef made(const std::string& name, meta::Type type, meta::InodeRef parent = meta::root_ino) {
    meta::InodeRef out;
    metadata.make(parent, name, {type, 0755, 0, ""}, {}, std::chrono::seconds(1), io.get_executor(), [&](auto got) {
      ASSERT_TRUE(got.ok() && got.value.ok()) << name;
      out = ref_of(got.value.value);
    });
    tasks.drain();
    return out;
  }
  bool exists(const std::string& name) {
    bool out = false;
    metadata.lookup(meta::root_ino, name, std::chrono::seconds(1), io.get_executor(), [&](auto got) { out = got.ok() && got.value.ok(); });
    tasks.drain();
    return out;
  }

  void serve(StoreNode& node, const client::Request& request, client::Requests::Send send) {
    if (std::holds_alternative<client::Begin>(request.operation)) {
      Served next;
      next.locks = std::make_unique<MountLocks>(cluster, tasks, time, io.get_executor(), ++tag, lock::Renewal::when_asked);
      lock::RegisterLocks& locks = next.locks->locks;
      next.session = std::make_unique<client::Session>(
          tag, capability,
          client::Session::Services{metadata, usage, pieces, hash, node.pins, locks,
                                    [&locks](auto deadline, auto executor, auto done) { locks.keep(deadline, executor, std::move(done)); },
                                    [&locks](auto executor, auto done) { locks.lease(executor, std::move(done)); },
                                    [&locks](const client::TakeOver& over, auto deadline, auto executor, auto done) {
                                      locks.take_over(over.place, over.holder, over.pid, over.under.lease, deadline, executor, std::move(done));
                                    },
                                    node.fence, [&node] { return node.fence.head(); }, handles, wall, time},
          io.get_executor());
      node.served.push_back(std::move(next));
      node.knows = true;
    }
    if (!node.knows) return send(client::Response{request.number, client::Fault::refused, meta::Error::none, {}, {}, {}});
    node.served.back().session->ask(request, std::move(send));
  }

  void open() {
    remote = std::make_unique<client::RemoteSession>(connection, token, time, tasks.schedule(), [] { return uint64_t{0}; }, limits, timing, io.get_executor());
  }
  // Begins on the first store node.
  void start() {
    open();
    remote->start(std::chrono::seconds(5), io.get_executor(), [this](client::Response response) { beginning = std::move(response); });
    tasks.drain();
    ASSERT_TRUE(beginning);
    ASSERT_EQ(beginning->fault, client::Fault::none);
  }
  // The store nodes are both gone, and the client knows.
  void cut() {
    for (auto& node : connection.nodes) node.up = false;
    connection.drop();
    tasks.drain();
  }
  // Only the second is back, and the client has found it.
  void move() {
    connection.nodes[1].up = true;
    tasks.pass(std::chrono::seconds(1));
    ASSERT_EQ(connection.server(), 1u);
  }
  // The cluster is founded again: no store node knows the client, and each welcomes it into `founding`.
  void found_again(const std::string& founding) {
    for (StoreNode* node : {&first, &second}) node->knows = false;
    for (auto& node : connection.nodes) node.founding = founding;
  }

  boost::asio::io_context io;
  TimeFake time;
  WallFake wall;
  MetadataFake metadata{wall, {}};
  UsageFake usage;
  PieceStoreFake pieces;
  HashFake hash;
  TasksFake tasks{io, time};
  LockCluster cluster;
  dannan::crypto::openssl::EvpHmac mac{dannan::crypto::algorithm::sha384};
  client::Handles handles{mac, dannan::crypto::Secret(std::vector<uint8_t>(32, 1))};
  client::Capability capability;
  client::SessionToken token{};
  meta::InodeRef file;
  uint8_t tag = 10;
  MountLocks others{cluster, tasks, time, io.get_executor(), 2};
  StoreNode first, second;
  ConnectionFake connection{time};
  client::RemoteSession::Limits limits;
  client::RemoteSession::Timing timing;
  // What start() was answered.
  std::optional<client::Response> beginning;
  std::unique_ptr<client::RemoteSession> remote;
};

}  // namespace ath::test
