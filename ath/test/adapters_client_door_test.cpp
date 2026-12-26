//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// A store node's door to its clients (decision 99), over real TLS in memory, with a client that sends
// what it likes:
// - a client is handed on only under a capability that stands, with its own certificate, and is welcomed
//   when it is served;
// - a store that cannot answer, or a volume not served here, refuses nobody;
// - one message no longer than a hello is read before that, all of it by one deadline;
// - what is no request ends the connection, and its end is told once;
// - what is held for a client is bounded, and a short answer does not wait for a long one.

#include <gtest/gtest.h>

#include <boost/asio/io_context.hpp>
#include <boost/asio/post.hpp>
#include <chrono>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "ath/adapters/client_door.h"
#include "ath/adapters/client_tls.h"
#include "ath/adapters/message_stream.h"
#include "ath/client/hello.h"
#include "ath/test/fakes/client_fakes.h"
#include "ath/test/fakes/fs_fakes.h"
#include "ath/test/fakes/lock_fakes.h"
#include "ath/test/fakes/meta_fakes.h"
#include "ath/test/fakes/tls_fakes.h"
#include "dannan/crypto/openssl/adapters.h"
#include "dannan/listen/connector.h"
#include "dannan/listen/listener.h"
#include "dannan/test/fixtures/crypto_fakes.h"
#include "dannan/test/fixtures/stepped_time.h"

namespace ath::adapters {
namespace {

using namespace std::chrono_literals;

using client::Request;
using client::Response;
using client::Welcome;
using dannan::listen::Stream;
using data::Bytes;

constexpr client::SessionToken token{7, 7, 7};
constexpr size_t window = 1000;
constexpr volume::VolumeId media{{1}};
constexpr volume::VolumeId photos{{2}};

// The client's end: it keeps what it is told, in order.
struct Guest {
  std::shared_ptr<MessageStream> messages;
  std::vector<Bytes> heard;
  size_t ended = 0;

  std::vector<uint64_t> answers() const {
    std::vector<uint64_t> out;
    for (size_t i = 1; i < heard.size(); ++i) {
      const auto response = client::decode_response(heard[i]);
      out.push_back(response ? response->number : 0);
    }
    return out;
  }
};

class ClientDoorTest : public ::testing::Test {
 protected:
  ClientDoorTest() {
    volumes[media].volume = volume();
    const auto find = [this](const volume::VolumeId& id) {
      const auto found = volumes.find(id);
      return found == volumes.end() ? ClientDoor::Found{} : found->second;
    };
    _door = std::make_unique<ClientDoor>(find, ClientDoor::Limits{10s, 30s, window}, _tasks.schedule(), _log);
    _listener.start(_io.get_executor(), [this](std::shared_ptr<Stream> stream) { _door->accept(std::move(stream)); });

    client::Capability terms;
    terms.root = {5, 6};
    terms.uids = {501};
    terms.gids = {20};
    terms.expires_ms = _wall.unix_ms() + 3'600'000;
    _capabilities.issue(terms, _own.thumbprint, 5s, _io.get_executor(),
                        [this](const dannan::contract::Outcome<meta::Reply<client::Capability>>& got) { issued = got.value.value; });
    _tasks.drain();
  }

  void TearDown() override {
    for (const auto& guest : _guests) {
      if (guest->messages) guest->messages->abort();
    }
    boost::asio::post(_io, [this] { _listener.stop(); });
    _tasks.drain();
  }

  std::shared_ptr<const ClientDoor::Volume> volume() {
    return std::make_shared<const ClientDoor::Volume>(ClientDoor::Volume{_capabilities, [this](std::shared_ptr<ClientDoor::Client> client) {
                                                                           let_in.push_back(client);
                                                                           if (serves) serve(client);
                                                                         }});
  }

  void serve(const std::shared_ptr<ClientDoor::Client>& client) {
    client->serve(
        founding,
        [this](Request request, client::Requests::Send send) {
          asked.push_back(request.number);
          sends.push_back(std::move(send));
        },
        [this] { ++gone; });
  }

  // Connects as `as`, or with no certificate, and sends `first` if it is not empty.
  Guest& connect(const Bytes& first, const test::TlsIdentity* as) {
    auto tls = tls_to_store_node(_algorithms, _own.certificates, {_node.thumbprint});
    tls.certificate = as ? as->certificates : nullptr;
    auto& guest = *_guests.emplace_back(std::make_unique<Guest>());
    _connector.connect(_io.get_executor(), "node", 1, tls, 5s, [&guest, first](const std::shared_ptr<Stream>& stream, const std::string& why) {
      ASSERT_TRUE(stream) << why;
      guest.messages = std::make_shared<MessageStream>(stream, MessageStream::Bounds{client::response_max, std::numeric_limits<size_t>::max()});
      guest.messages->start([&guest](Bytes message, const std::shared_ptr<MessageStream::Hold>&) { guest.heard.push_back(std::move(message)); },
                            [&guest](const std::string&) { ++guest.ended; });
      if (!first.empty()) guest.messages->send(first);
    });
    _tasks.drain();
    return guest;
  }
  Guest& connect(const Bytes& first) { return connect(first, &_own); }
  Bytes hello() const { return client::encode(client::Hello{media, issued.id, token}); }

  void ask(Guest& guest, uint64_t number, client::Operation operation = client::Renew{}) {
    std::vector<client::Proof> proofs(client::inodes_of(operation).size());
    guest.messages->send(client::encode(Request{number, static_cast<uint32_t>(number), 1000, std::move(operation), std::move(proofs)}));
    _tasks.drain();
  }
  void answer(size_t which, uint64_t number, size_t bytes = 0) {
    ASSERT_LT(which, sends.size()) << "that request never came";
    Response response;
    response.number = number;
    if (bytes) response.result = Bytes(bytes, 1);
    sends[which](response);
  }

  std::vector<Bytes> told(Welcome answer) const { return {client::encode(client::Welcomed{answer, answer == Welcome::welcome ? founding : ""})}; }

  using Numbers = std::vector<uint64_t>;

  dannan::test::TempDir _dir;
  const dannan::crypto::TlsAlgorithms _algorithms = test::suite_algorithms();
  const test::TlsIdentity _node = test::self_signed(_dir, "node");
  const test::TlsIdentity _own = test::self_signed(_dir, "own");
  boost::asio::io_context _io;
  dannan::test::SteppedTime _listen_time;
  test::TimeFake _time;
  test::TasksFake _tasks{_io, _time};
  const dannan::status::ScopedLogger _log{std::make_shared<dannan::status::NullSink>(), "clients"};

  test::CapabilityStoreFake _store;
  test::WallFake _wall;
  dannan::crypto::openssl::EvpHmac _mac{dannan::crypto::algorithm::sha384};
  dannan::test::SeededEntropy _entropy{7};
  client::Capabilities _capabilities{{_store, _mac, _entropy, _wall}, dannan::crypto::Secret(std::vector<uint8_t>(32, 1)), media, false, _log};
  client::Capability issued;

  // What this node knows of each volume.
  std::map<volume::VolumeId, ClientDoor::Found> volumes;
  bool serves = true;
  // What this node serves its clients in.
  std::string founding = "a1";
  std::vector<std::shared_ptr<ClientDoor::Client>> let_in;
  Numbers asked;
  std::vector<client::Requests::Send> sends;
  int gone = 0;

  std::unique_ptr<ClientDoor> _door;
  dannan::listen::StreamListener _listener{_io, listening(), &_listen_time};
  dannan::listen::StreamConnector _connector{_io.get_executor(), dialling(), &_listen_time};
  std::vector<std::unique_ptr<Guest>> _guests;

 private:
  dannan::listen::ListenerConfig listening() const {
    dannan::listen::ListenerConfig out;
    out.name = "clients";
    out.certificates = _node.certificates;
    out.tls = tls_for_clients(_algorithms);
    return out;
  }
  dannan::listen::ConnectorConfig dialling() {
    dannan::listen::ConnectorConfig out;
    out.name = "client";
    out.dial = [this](const std::string&, uint16_t, const boost::asio::any_io_executor& executor,
                      std::function<void(std::unique_ptr<dannan::listen::Carrier>, std::string)> done) {
      boost::asio::post(executor, [this, executor, done = std::move(done)] { done(std::move(_listener.inject(executor).client), ""); });
    };
    return out;
  }
};

TEST_F(ClientDoorTest, AClientIsHandedOnWithWhatItMayDoAndWelcomedWhenServed) {
  serves = false;
  Guest& guest = connect(hello());
  ASSERT_EQ(let_in.size(), 1U);
  EXPECT_EQ(let_in[0]->capability().id, issued.id);
  EXPECT_EQ(let_in[0]->capability().root.ino, 5U);
  EXPECT_EQ(let_in[0]->capability().uids, issued.uids);
  EXPECT_EQ(let_in[0]->certificate(), _own.thumbprint);
  EXPECT_EQ(let_in[0]->session(), token);
  // What it asks before that waits.
  ask(guest, 1);
  EXPECT_TRUE(guest.heard.empty());
  EXPECT_TRUE(asked.empty());

  serve(let_in[0]);
  _tasks.drain();
  EXPECT_EQ(guest.heard, told(Welcome::welcome));
  EXPECT_EQ(asked, Numbers{1});
  answer(0, 1);
  _tasks.drain();
  EXPECT_EQ(guest.answers(), Numbers{1});
  // The hello's deadline was the hello's alone.
  _tasks.pass(1min);
  ask(guest, 2);
  EXPECT_EQ(asked, (Numbers{1, 2}));
  EXPECT_EQ(gone, 0);
}

TEST_F(ClientDoorTest, AClientIsToldTheFoundingItIsServedInAndNotTheOneItWasLetInTo) {  // decision 109, 2c
  serves = false;
  const Guest& guest = connect(hello());
  ASSERT_EQ(let_in.size(), 1U);
  founding = "b2";
  serve(let_in[0]);
  _tasks.drain();
  ASSERT_EQ(guest.heard.size(), 1U);
  EXPECT_EQ(client::decode_welcome(guest.heard[0]), (client::Welcomed{Welcome::welcome, "b2"}));
}

TEST_F(ClientDoorTest, NoClientIsWelcomedToNoFounding) {
  serves = false;
  const Guest& guest = connect(hello());
  ASSERT_EQ(let_in.size(), 1U);
  founding.clear();
  EXPECT_THROW(serve(let_in[0]), std::invalid_argument);
  let_in[0]->turn_away();
  _tasks.drain();
  EXPECT_EQ(guest.heard, told(Welcome::unavailable));
  EXPECT_EQ(gone, 0);
}

TEST_F(ClientDoorTest, OnlyTheClientOfACapabilityThatStandsIsLetIn) {
  const auto other = test::self_signed(_dir, "other");
  auto unknown = issued.id;
  unknown[0] ^= 1;
  const std::vector<Guest*> guests{&connect(hello(), &other), &connect(hello(), nullptr), &connect(client::encode(client::Hello{media, unknown, token}))};
  for (const Guest* guest : guests) {
    EXPECT_EQ(guest->heard, told(Welcome::refused));
    EXPECT_EQ(guest->ended, 1U);
  }
  EXPECT_TRUE(let_in.empty());
}

TEST_F(ClientDoorTest, ANodeThatCannotTellRefusesNobody) {
  const Guest& elsewhere = connect(client::encode(client::Hello{photos, issued.id, token}));
  _store.down = true;
  const Guest& unread = connect(hello());
  for (const Guest* guest : {&elsewhere, &unread}) {
    EXPECT_EQ(guest->heard, told(Welcome::unavailable));
    EXPECT_EQ(guest->ended, 1U);
  }
  EXPECT_TRUE(let_in.empty());
}

TEST_F(ClientDoorTest, AVolumeIsServedFromItsMakingToItsEndAndOneThatEndedIsRefused) {
  const auto told_of_media = [this] { return connect(hello()).heard; };
  const auto held = volumes.at(media);
  volumes.erase(media);
  EXPECT_EQ(told_of_media(), told(Welcome::unavailable));
  volumes[media] = held;
  EXPECT_EQ(told_of_media(), told(Welcome::welcome));
  volumes[media] = {nullptr, true};
  EXPECT_EQ(told_of_media(), told(Welcome::refused));
  EXPECT_EQ(let_in.size(), 1U);
}

TEST_F(ClientDoorTest, TheDoorKeepsNoVolumeOnceItsClientIsHandedOn) {
  serves = false;
  const std::weak_ptr<const ClientDoor::Volume> held = volumes.at(media).volume;
  connect(hello());
  ASSERT_EQ(let_in.size(), 1U);
  volumes.erase(media);
  EXPECT_TRUE(held.expired());
}

TEST_F(ClientDoorTest, WhatIsNoHelloEndsTheConnection) {
  auto longer = hello();
  longer.resize(client::hello_size + 1);
  for (const Bytes& first : {Bytes{9, 9}, longer}) {
    const Guest& guest = connect(first);
    EXPECT_TRUE(guest.heard.empty());
    EXPECT_EQ(guest.ended, 1U);
  }
  EXPECT_EQ(_store.finds, 0U);
  EXPECT_TRUE(let_in.empty());
}

TEST_F(ClientDoorTest, OneDeadlineIsOnAllThatComesBeforeItIsServed) {
  serves = false;
  const Guest& silent = connect({});
  const Guest& unserved = connect(hello());
  _tasks.pass(9'999ms);
  EXPECT_EQ(silent.ended + unserved.ended, 0U);
  _tasks.pass(1ms);
  EXPECT_TRUE(silent.heard.empty());
  EXPECT_EQ(silent.ended, 1U);
  EXPECT_EQ(unserved.heard, told(Welcome::unavailable));
  EXPECT_EQ(unserved.ended, 1U);
  // Served too late, it has gone.
  ASSERT_EQ(let_in.size(), 1U);
  serve(let_in[0]);
  _tasks.drain();
  EXPECT_EQ(gone, 1);
  EXPECT_TRUE(asked.empty());
}

TEST_F(ClientDoorTest, OneTurnedAwayIsToldThisNodeCannotServeIt) {
  serves = false;
  const Guest& guest = connect(hello());
  ASSERT_EQ(let_in.size(), 1U);
  let_in[0]->turn_away();
  _tasks.drain();
  EXPECT_EQ(guest.heard, told(Welcome::unavailable));
  EXPECT_EQ(guest.ended, 1U);
}

TEST_F(ClientDoorTest, WhatIsNoRequestEndsTheConnectionAndItsEndIsToldOnce) {
  Guest& guest = connect(hello());
  ask(guest, 1);
  guest.messages->send(Bytes{200, 1, 2});
  ask(guest, 2);
  EXPECT_EQ(guest.ended, 1U);
  EXPECT_EQ(gone, 1);
  EXPECT_EQ(asked, Numbers{1});
  // An answer to nobody.
  answer(0, 1);
  _tasks.pass(1min);
  EXPECT_EQ(guest.heard, told(Welcome::welcome));
  EXPECT_EQ(gone, 1);
}

TEST_F(ClientDoorTest, AClientOwedAWindowIsNotReadFromUntilItIsAnswered) {
  Guest& guest = connect(hello());
  ask(guest, 1, client::Get{{5, 6}, 0, Bytes{1}, 0, window});
  ask(guest, 2);
  EXPECT_EQ(asked, Numbers{1});
  ASSERT_EQ(sends.size(), 1U);
  answer(0, 1);
  sends[0] = nullptr;
  _tasks.drain();
  EXPECT_EQ(asked, (Numbers{1, 2}));
  // Nor is one whose request is dropped unanswered kept waiting for ever.
  ask(guest, 3, client::Get{{5, 6}, 0, Bytes{1}, 0, window});
  ask(guest, 4);
  EXPECT_EQ(asked, (Numbers{1, 2, 3}));
  ASSERT_EQ(sends.size(), 3U);
  sends[2] = nullptr;
  _tasks.drain();
  EXPECT_EQ(asked, (Numbers{1, 2, 3, 4}));
}

TEST_F(ClientDoorTest, AShortAnswerOvertakesALongOne) {
  Guest& guest = connect(hello());
  ask(guest, 1);
  ask(guest, 2);
  answer(0, 1, size_t{4} << 20);
  answer(1, 2);
  _tasks.drain();
  EXPECT_EQ(guest.answers(), (Numbers{2, 1}));
}

TEST_F(ClientDoorTest, AClosedConnectionWritesWhatWasAnsweredFirst) {
  Guest& guest = connect(hello());
  ask(guest, 1);
  answer(0, 1, size_t{4} << 20);
  ASSERT_EQ(let_in.size(), 1U);
  let_in[0]->close();
  _tasks.drain();
  EXPECT_EQ(guest.answers(), Numbers{1});
  EXPECT_EQ(guest.ended, 1U);
  EXPECT_EQ(gone, 1);
}

TEST_F(ClientDoorTest, AClientThatSendsNothingIsLetGo) {
  connect(hello());
  ASSERT_EQ(let_in.size(), 1U);
  _listen_time.advance(30s);
  // The stream looks at the clock by a timer of its own, every few milliseconds.
  _io.restart();
  const auto until = std::chrono::steady_clock::now() + 5s;
  while (gone == 0 && _io.run_one_until(until) > 0) {
  }
  EXPECT_EQ(gone, 1);
}

TEST_F(ClientDoorTest, ItsClientsOutliveTheDoor) {
  Guest& guest = connect(hello());
  _door.reset();
  ask(guest, 1);
  EXPECT_EQ(asked, Numbers{1});
}

}  // namespace
}  // namespace ath::adapters
