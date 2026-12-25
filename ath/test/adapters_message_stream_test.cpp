//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// Messages over a stream (decision 99), both ends of a connection in memory:
// - a short message is received while a long one is still being sent;
// - a peer's messages wait, unread, while what is held for it is at the window: the messages whose Holds
//   live, what was added to them, and what it has not read. None is lost, and its stream stays open;
// - a message past the limit ends the connection, and the limit may be changed as a message is received;
// - what was sent before a close is received, and what comes after one is not;
// - the end is told once, at both ends, and nothing is received after it.

#include <gtest/gtest.h>

#include <algorithm>
#include <boost/asio/io_context.hpp>
#include <boost/asio/post.hpp>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "ath/adapters/message_stream.h"
#include "dannan/listen/connector.h"
#include "dannan/listen/listener.h"
#include "dannan/test/fixtures/stepped_time.h"

namespace ath::adapters {
namespace {

using dannan::listen::Stream;
using data::Bytes;
using Bounds = MessageStream::Bounds;
using Holds = std::vector<std::shared_ptr<MessageStream::Hold>>;

constexpr size_t mebibyte = size_t{1} << 20;
constexpr Bounds wide{64 * mebibyte, std::numeric_limits<size_t>::max()};

dannan::listen::ListenerConfig listener_config() {
  dannan::listen::ListenerConfig out;
  out.name = "store node";
  return out;
}

dannan::listen::ConnectorConfig connector_config() {
  dannan::listen::ConnectorConfig out;
  out.name = "client";
  return out;
}

// One end: what it received, by size, and what it was told of its end.
struct End {
  std::shared_ptr<MessageStream> messages;
  std::vector<size_t> sizes;
  std::vector<std::string> ends;
  // Kept while `keeps`: what this end holds for the other.
  Holds holds;
  bool keeps = false;
  std::function<void(size_t size, MessageStream::Hold& hold)> on_message = [](size_t, MessageStream::Hold&) {};

  void begin(std::shared_ptr<Stream> stream, Bounds bounds) {
    messages = std::make_shared<MessageStream>(std::move(stream), bounds);
    messages->start(
        [this](Bytes message, std::shared_ptr<MessageStream::Hold> hold) {
          EXPECT_TRUE(ends.empty()) << "a message after the end";
          sizes.push_back(message.size());
          on_message(message.size(), *hold);
          if (keeps) holds.push_back(std::move(hold));
        },
        [this](const std::string& why) { ends.push_back(why); });
  }
};

class MessageStreamTest : public ::testing::Test {
 protected:
  void connect(Bounds client_bounds, Bounds server_bounds) {
    _listener.start(_io.get_executor(), [this, server_bounds](std::shared_ptr<Stream> stream) { server.begin(std::move(stream), server_bounds); });
    auto injected = _listener.inject(_io.get_executor());
    link = injected.link;
    _connector.adopt(_io.get_executor(), std::move(injected.client), std::nullopt, std::chrono::seconds(5),
                     [this, client_bounds](std::shared_ptr<Stream> stream, const std::string& why) {
                       ASSERT_TRUE(stream) << why;
                       client.begin(std::move(stream), client_bounds);
                     });
    settle();
    ASSERT_TRUE(client.messages);
    ASSERT_TRUE(server.messages);
  }

  // Runs what there is to run, and waits for nothing.
  void settle() {
    _io.restart();
    _io.poll();
  }

  void TearDown() override {
    if (client.messages) client.messages->abort();
    if (server.messages) server.messages->abort();
    // From within the io context: from outside, stop() waits for a thread to run it, and there is none.
    boost::asio::post(_io, [this] { _listener.stop(); });
    settle();
  }

  dannan::test::SteppedTime _time;
  boost::asio::io_context _io;
  dannan::listen::StreamListener _listener{_io, listener_config(), &_time};
  dannan::listen::StreamConnector _connector{_io.get_executor(), connector_config(), &_time};

  End client, server;
  std::shared_ptr<dannan::listen::MemoryLink> link;
};

TEST_F(MessageStreamTest, AShortMessageIsReceivedWhileALongOneIsBeingSent) {
  connect(wide, wide);
  link->stall();
  server.messages->send(Bytes(4 * mebibyte, 1));
  settle();
  server.messages->send(Bytes(20, 2));
  settle();
  EXPECT_TRUE(client.sizes.empty());
  link->resume();
  settle();
  EXPECT_EQ(client.sizes, (std::vector<size_t>{20, 4 * mebibyte}));
}

TEST_F(MessageStreamTest, NothingMoreIsReadWhileTheWindowIsHeld) {
  connect(wide, Bounds{1000, 100});
  server.keeps = true;
  for (int i = 0; i < 4; ++i) client.messages->send(Bytes(60, 1));
  settle();
  ASSERT_EQ(server.sizes.size(), 2U);
  server.holds.erase(server.holds.begin());
  settle();
  EXPECT_EQ(server.sizes.size(), 3U);
  // What a receiver adds counts too, and is given back with the rest.
  server.on_message = [](size_t, MessageStream::Hold& hold) { hold.add(1000); };
  server.holds.clear();
  settle();
  EXPECT_EQ(server.sizes.size(), 4U);
  client.messages->send(Bytes(1, 1));
  settle();
  EXPECT_EQ(server.sizes.size(), 4U);
  server.holds.clear();
  settle();
  EXPECT_EQ(server.sizes.size(), 5U);
  EXPECT_TRUE(server.ends.empty());
}

TEST_F(MessageStreamTest, AMessageLongerThanTheWindowIsTakenWhenLessIsHeld) {
  connect(wide, Bounds{mebibyte, 100});
  client.messages->send(Bytes(mebibyte, 1));
  settle();
  EXPECT_EQ(server.sizes, std::vector<size_t>{mebibyte});
}

TEST_F(MessageStreamTest, AClientThatReadsNothingIsReadFromNoMoreAndLosesNothing) {
  // The client reads one answer and then no more while it keeps it.
  connect(Bounds{64 * mebibyte, 1}, Bounds{1000, 3 * mebibyte});
  client.keeps = true;
  server.on_message = [this](size_t, MessageStream::Hold&) { server.messages->send(Bytes(mebibyte, 1)); };
  for (int i = 0; i < 20; ++i) client.messages->send(Bytes(10, 1));
  settle();
  EXPECT_EQ(client.sizes.size(), 1U);
  EXPECT_GE(server.sizes.size(), 3U);
  EXPECT_LT(server.sizes.size(), 8U);
  client.keeps = false;
  client.holds.clear();
  settle();
  EXPECT_EQ(server.sizes.size(), 20U);
  EXPECT_EQ(client.sizes, std::vector<size_t>(20, mebibyte));
  EXPECT_TRUE(server.ends.empty());
  EXPECT_TRUE(client.ends.empty());
}

TEST_F(MessageStreamTest, AMessagePastTheLimitEndsTheConnection) {
  connect(wide, Bounds{100, 1000});
  client.messages->send(Bytes(100, 1));
  client.messages->send(Bytes(101, 1));
  client.messages->send(Bytes(5, 1));
  settle();
  EXPECT_EQ(server.sizes, std::vector<size_t>{100});
  ASSERT_EQ(server.ends.size(), 1U);
  EXPECT_FALSE(server.ends.at(0).empty());
  EXPECT_EQ(client.ends.size(), 1U);
}

TEST_F(MessageStreamTest, TheLimitIsChangedAsAMessageIsReceived) {
  connect(wide, Bounds{10, 1000});
  server.on_message = [this](size_t, MessageStream::Hold&) { server.messages->allow(500); };
  client.messages->send(Bytes(10, 1));
  client.messages->send(Bytes(500, 1));
  settle();
  EXPECT_EQ(server.sizes, (std::vector<size_t>{10, 500}));
  EXPECT_TRUE(server.ends.empty());
}

TEST_F(MessageStreamTest, WhatWasSentBeforeACloseIsReceived) {
  connect(wide, wide);
  server.messages->send(Bytes(2 * mebibyte, 1));
  server.messages->close();
  server.messages->send(Bytes(7, 1));
  client.messages->send(Bytes(9, 1));
  settle();
  EXPECT_EQ(client.sizes, std::vector<size_t>{2 * mebibyte});
  EXPECT_TRUE(server.sizes.empty());
  EXPECT_EQ(server.ends.size(), 1U);
  EXPECT_EQ(client.ends.size(), 1U);
}

TEST_F(MessageStreamTest, ALostConnectionIsToldOnceAtEachEndAndLetsGoOfEverything) {
  connect(wide, wide);
  server.keeps = true;
  client.messages->send(Bytes(9, 1));
  settle();
  EXPECT_EQ(server.sizes.size(), 1U);
  link->sever();
  settle();
  server.messages->send(Bytes(5, 1));
  server.messages->close();
  server.messages->abort();
  settle();
  EXPECT_EQ(server.ends.size(), 1U);
  EXPECT_EQ(client.ends.size(), 1U);
  const std::weak_ptr<MessageStream> gone = server.messages;
  server.messages.reset();
  settle();
  EXPECT_TRUE(gone.expired());
  // A Hold may outlive its stream.
  server.holds.clear();
}

}  // namespace
}  // namespace ath::adapters
