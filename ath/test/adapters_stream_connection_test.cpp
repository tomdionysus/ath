//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// A client's connection to its store nodes (ath/client/connection.h, decision 99), through Dannan's
// connector and real TLS to listeners in memory:
// - connect succeeds on a welcome and on nothing else, by its deadline, and is answered once, with the
//   founding the store node serves;
// - an answer reaches every unanswered request of its number, and only those;
// - a connection that is lost answers what is unanswered, then says so, once; one dropped for another
//   connect says nothing, and nothing that comes late from it is heard;
// - what is no answer ends the connection;
// - destroying it leaves nobody unanswered.

#include <gtest/gtest.h>

#include <boost/asio/io_context.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/strand.hpp>
#include <chrono>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "ath/adapters/client_tls.h"
#include "ath/adapters/message_stream.h"
#include "ath/adapters/stream_connection.h"
#include "ath/client/hello.h"
#include "ath/test/fakes/fs_fakes.h"
#include "ath/test/fakes/lock_fakes.h"
#include "ath/test/fakes/tls_fakes.h"
#include "dannan/listen/connector.h"
#include "dannan/listen/listener.h"
#include "dannan/test/fixtures/stepped_time.h"

namespace ath::adapters {
namespace {

using namespace std::chrono_literals;

using client::Request;
using client::Response;
using client::Welcome;
using dannan::contract::Fault;
using dannan::listen::Stream;
using data::Bytes;

constexpr client::SessionToken token{7, 7, 7};
constexpr client::CapabilityId capability{1, 2, 3};

// A store node as far as the wire: it answers the first message with `says`, and keeps the rest.
class Node {
 public:
  Node(boost::asio::io_context& io, const dannan::contract::TimeSource& time, const test::TlsIdentity& identity,
       const dannan::crypto::TlsAlgorithms& algorithms)
      : _io(io), _listener(io, config(identity, algorithms), &time) {
    _listener.start(io.get_executor(), [this](std::shared_ptr<Stream> stream) { serve(std::move(stream)); });
  }

  std::unique_ptr<dannan::listen::Carrier> reached(const boost::asio::any_io_executor& executor) {
    auto injected = _listener.inject(executor);
    link = injected.link;
    return std::move(injected.client);
  }
  void answer(uint64_t number) {
    ASSERT_TRUE(messages) << "nobody connected";
    Response response;
    response.number = number;
    messages->send(encode(response));
  }
  void stop() {
    if (messages) messages->abort();
    boost::asio::post(_io, [this] { _listener.stop(); });
  }

  // None: it says nothing.
  std::optional<Bytes> says = client::encode(client::Welcomed{Welcome::welcome, "a5"});
  std::shared_ptr<MessageStream> messages;
  std::shared_ptr<dannan::listen::MemoryLink> link;
  std::vector<client::Hello> hellos;
  std::vector<uint64_t> requests;
  size_t ended = 0;

 private:
  static dannan::listen::ListenerConfig config(const test::TlsIdentity& identity, const dannan::crypto::TlsAlgorithms& algorithms) {
    dannan::listen::ListenerConfig out;
    out.name = "store node";
    out.certificates = identity.certificates;
    out.tls = tls_for_clients(algorithms);
    return out;
  }
  void serve(std::shared_ptr<Stream> stream) {
    messages = std::make_shared<MessageStream>(std::move(stream), MessageStream::Bounds{client::request_max, std::numeric_limits<size_t>::max()});
    messages->start(
        [this, first = true](const Bytes& message, const std::shared_ptr<MessageStream::Hold>&) mutable {
          if (std::exchange(first, false)) {
            const auto hello = client::decode_hello(message);
            ASSERT_TRUE(hello);
            hellos.push_back(*hello);
            if (says) messages->send(*says);
            return;
          }
          const auto request = client::decode_request(message);
          ASSERT_TRUE(request.has_value());
          requests.push_back(request->number);
        },
        [this](const std::string&) { ++ended; });
  }

  boost::asio::io_context& _io;
  dannan::listen::StreamListener _listener;
};

class StreamConnectionTest : public ::testing::Test {
 protected:
  StreamConnectionTest() {
    std::vector<StreamConnection::Server> servers;
    for (const Node* node : {&near, &far}) {
      const auto& identity = node == &near ? _near_identity : _far_identity;
      servers.push_back({"node", static_cast<uint16_t>(servers.size()), tls_to_store_node(_algorithms, _own.certificates, {identity.thumbprint})});
    }
    connection = std::make_unique<StreamConnection>(_connector, std::move(servers), StreamConnection::Access{volume::VolumeId{{1}}, capability},
                                                    boost::asio::make_strand(_io), _tasks.schedule(), _log);
  }

  void connect(size_t server) {
    connection->connect(
        server, token, 5s, _io.get_executor(),
        [this](const dannan::contract::Outcome<std::string>& got) {
          connected.push_back(got.fault);
          foundings.push_back(got.value);
        },
        [this] { ++lost; });
    _tasks.drain();
  }
  void send(uint64_t number) {
    connection->send(Request{number, 0, 1000, client::Renew{}, {}}, _io.get_executor(), [this, number](const dannan::contract::Outcome<Response>& got) {
      EXPECT_EQ(got.value.number, got.ok() ? number : 0);
      answered.emplace_back(number, got.fault);
      lost_before_answer = lost_before_answer || lost > 0;
    });
    _tasks.drain();
  }

  void TearDown() override {
    connection.reset();
    near.stop();
    far.stop();
    _tasks.drain();
  }

  dannan::listen::ConnectorConfig dialling() {
    dannan::listen::ConnectorConfig out;
    out.name = "client";
    out.dial = [this](const std::string&, uint16_t port, const boost::asio::any_io_executor& executor,
                      std::function<void(std::unique_ptr<dannan::listen::Carrier>, std::string)> done) {
      auto reach = [this, port, executor, done = std::move(done)] { done((port == 0 ? near : far).reached(executor), ""); };
      if (holds_dial) {
        held.push_back(std::move(reach));
      } else {
        boost::asio::post(executor, std::move(reach));
      }
    };
    return out;
  }

  using Faults = std::vector<Fault>;
  using Answers = std::vector<std::pair<uint64_t, Fault>>;

  dannan::test::TempDir _dir;
  const dannan::crypto::TlsAlgorithms _algorithms = test::suite_algorithms();
  const test::TlsIdentity _near_identity = test::self_signed(_dir, "near");
  const test::TlsIdentity _far_identity = test::self_signed(_dir, "far");
  const test::TlsIdentity _own = test::self_signed(_dir, "own");
  boost::asio::io_context _io;
  dannan::test::SteppedTime _listen_time;
  test::TimeFake _time;
  test::TasksFake _tasks{_io, _time};
  const dannan::status::ScopedLogger _log{std::make_shared<dannan::status::NullSink>(), "connection"};
  dannan::listen::StreamConnector _connector{_io.get_executor(), dialling(), &_listen_time};

  Node near{_io, _listen_time, _near_identity, _algorithms};
  Node far{_io, _listen_time, _far_identity, _algorithms};
  // While set, a server is reached only when what is `held` is called.
  bool holds_dial = false;
  std::vector<std::function<void()>> held;

  std::unique_ptr<StreamConnection> connection;
  Faults connected;
  // What each connect was told its store node serves.
  std::vector<std::string> foundings;
  Answers answered;
  int lost = 0;
  bool lost_before_answer = false;
};

TEST_F(StreamConnectionTest, AWelcomeConnectsAndRequestsAreAnswered) {
  EXPECT_EQ(connection->servers(), 2U);
  connect(1);
  EXPECT_EQ(connected, Faults{Fault::none});
  EXPECT_EQ(far.hellos, (std::vector<client::Hello>{{volume::VolumeId{{1}}, capability, token}}));
  EXPECT_TRUE(near.hellos.empty());
  send(4);
  EXPECT_EQ(far.requests, std::vector<uint64_t>{4});
  EXPECT_TRUE(answered.empty());
  far.answer(4);
  _tasks.drain();
  EXPECT_EQ(answered, (Answers{{4, Fault::none}}));
  // Its deadline was connect's alone.
  _tasks.pass(1min);
  EXPECT_EQ(connected.size(), 1U);
  EXPECT_EQ(lost, 0);
}

TEST_F(StreamConnectionTest, AConnectIsToldTheFoundingItsStoreNodeServes) {
  const std::string longest(client::founding_max, 'c');
  far.says = client::encode(client::Welcomed{Welcome::welcome, longest});
  connect(0);
  connect(1);
  EXPECT_EQ(connected, (Faults{Fault::none, Fault::none}));
  EXPECT_EQ(foundings, (std::vector<std::string>{"a5", longest}));
}

TEST_F(StreamConnectionTest, NothingButAWelcomeConnects) {
  near.says = client::encode(client::Welcomed{Welcome::refused, {}});
  connect(0);
  near.says = client::encode(client::Welcomed{Welcome::unavailable, {}});
  connect(0);
  near.says = Bytes{9, 9};
  connect(0);
  EXPECT_EQ(connected, (Faults{Fault::refused, Fault::unavailable, Fault::invalid}));
  EXPECT_EQ(near.ended, 3U);
  send(1);
  EXPECT_EQ(answered, (Answers{{1, Fault::unavailable}}));
  EXPECT_EQ(lost, 0);
}

TEST_F(StreamConnectionTest, AServerThatIsNotTheOneNamedIsToldNothing) {
  std::vector<StreamConnection::Server> servers{{"node", 0, tls_to_store_node(_algorithms, _own.certificates, {_far_identity.thumbprint})}};
  connection = std::make_unique<StreamConnection>(_connector, std::move(servers), StreamConnection::Access{volume::VolumeId{{1}}, capability},
                                                  boost::asio::make_strand(_io), _tasks.schedule(), _log);
  connect(0);
  EXPECT_EQ(connected, Faults{Fault::unavailable});
  EXPECT_TRUE(near.hellos.empty());
}

TEST_F(StreamConnectionTest, ASilentServerIsGivenUpAtTheDeadline) {
  near.says = std::nullopt;
  connect(0);
  _tasks.pass(4999ms);
  EXPECT_TRUE(connected.empty());
  _tasks.pass(1ms);
  EXPECT_EQ(connected, Faults{Fault::timed_out});
  EXPECT_EQ(near.ended, 1U);
  send(1);
  EXPECT_EQ(answered, (Answers{{1, Fault::unavailable}}));
  EXPECT_EQ(lost, 0);
}

TEST_F(StreamConnectionTest, AServerReachedTooLateIsLetGo) {
  holds_dial = true;
  connect(0);
  holds_dial = false;
  connect(1);
  EXPECT_EQ(connected, (Faults{Fault::cancelled, Fault::none}));
  ASSERT_EQ(held.size(), 1U);
  held.front()();
  _tasks.drain();
  EXPECT_TRUE(near.hellos.empty());
  _tasks.pass(1min);
  send(1);
  far.answer(1);
  _tasks.drain();
  EXPECT_EQ(answered, (Answers{{1, Fault::none}}));
  EXPECT_EQ(connected.size(), 2U);
}

TEST_F(StreamConnectionTest, ALostConnectionAnswersWhatIsUnansweredThenSaysSoOnce) {
  connect(0);
  send(1);
  send(2);
  near.answer(1);
  _tasks.drain();
  ASSERT_TRUE(near.link);
  near.link->sever();
  _tasks.drain();
  EXPECT_EQ(answered, (Answers{{1, Fault::none}, {2, Fault::unavailable}}));
  EXPECT_EQ(lost, 1);
  EXPECT_FALSE(lost_before_answer);
  send(3);
  EXPECT_EQ(answered, (Answers{{1, Fault::none}, {2, Fault::unavailable}, {3, Fault::unavailable}}));
  EXPECT_EQ(lost, 1);
}

TEST_F(StreamConnectionTest, AnotherConnectDropsTheFormerWithoutCallingItLost) {
  connect(0);
  send(1);
  const auto former = near.messages;
  connect(1);
  EXPECT_EQ(answered, (Answers{{1, Fault::unavailable}}));
  EXPECT_EQ(connected, (Faults{Fault::none, Fault::none}));
  EXPECT_EQ(near.ended, 1U);
  EXPECT_EQ(lost, 0);
  send(1);
  far.answer(1);
  _tasks.drain();
  EXPECT_EQ(answered, (Answers{{1, Fault::unavailable}, {1, Fault::none}}));
}

TEST_F(StreamConnectionTest, AnAnswerIsForEveryRequestOfItsNumberAndNoOther) {
  connect(0);
  send(1);
  send(2);
  send(1);
  near.answer(9);
  near.answer(1);
  near.answer(1);
  _tasks.drain();
  EXPECT_EQ(answered, (Answers{{1, Fault::none}, {1, Fault::none}}));
  EXPECT_EQ(lost, 0);
}

TEST_F(StreamConnectionTest, WhatIsNoAnswerEndsTheConnection) {
  connect(0);
  send(1);
  ASSERT_TRUE(near.messages);
  near.messages->send(Bytes{200, 1, 2});
  _tasks.drain();
  EXPECT_EQ(answered, (Answers{{1, Fault::unavailable}}));
  EXPECT_EQ(lost, 1);
  EXPECT_EQ(near.ended, 1U);
}

TEST_F(StreamConnectionTest, DestroyingItLeavesNobodyUnanswered) {
  connect(0);
  send(1);
  connection.reset();
  _tasks.drain();
  EXPECT_EQ(answered, (Answers{{1, Fault::unavailable}}));
  EXPECT_EQ(near.ended, 1U);
  EXPECT_EQ(lost, 0);
}

TEST_F(StreamConnectionTest, DestroyingItCancelsAConnectUnderWay) {
  near.says = std::nullopt;
  connect(0);
  connection.reset();
  _tasks.drain();
  _tasks.pass(1min);
  EXPECT_EQ(connected, Faults{Fault::cancelled});
}

TEST_F(StreamConnectionTest, ItIsNotMadeWithoutServersOrForAVolumeWithNoIdentity) {
  const auto make = [this](std::vector<StreamConnection::Server> servers, const volume::VolumeId& volume) {
    StreamConnection(_connector, std::move(servers), StreamConnection::Access{volume, capability}, boost::asio::make_strand(_io), _tasks.schedule(), _log);
  };
  EXPECT_THROW(make({}, volume::VolumeId{{1}}), std::invalid_argument);
  EXPECT_THROW(make({{"node", 0, tls_to_store_node(_algorithms, _own.certificates, {_near_identity.thumbprint})}}, volume::VolumeId{}), std::invalid_argument);
}

}  // namespace
}  // namespace ath::adapters
