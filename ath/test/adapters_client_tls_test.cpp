//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// The TLS a client and a store node speak (decisions 96 and 99), by real handshakes in memory:
// - it is the Suite's hybrid group, and each end learns the other's certificate;
// - the client goes on only with a server whose certificate it was told of;
// - neither end goes on with a peer of classical algorithms, or of TLS 1.2;
// - a client with no certificate is handed up as one with none;
// - the client's end cannot be made without its own certificate, or without its servers'.

#include <gtest/gtest.h>

#include <boost/asio/io_context.hpp>
#include <boost/asio/post.hpp>
#include <chrono>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "ath/adapters/client_tls.h"
#include "ath/test/fakes/tls_fakes.h"
#include "dannan/listen/connector.h"
#include "dannan/listen/listener.h"
#include "dannan/test/fixtures/stepped_time.h"
#include "dannan/test/fixtures/tls_tuning.h"

namespace ath::adapters {
namespace {

using dannan::listen::ClientTls;
using dannan::listen::Stream;
using dannan::listen::TlsPolicy;
using dannan::listen::TlsVersion;

class ClientTlsTest : public ::testing::Test {
 protected:
  // The ends of one connection, none where the handshake failed.
  struct Ends {
    std::shared_ptr<Stream> client;
    std::shared_ptr<Stream> server;
  };

  Ends handshake(const test::TlsIdentity& server, TlsPolicy policy, ClientTls tls) {
    Ends out;
    dannan::listen::ListenerConfig listening;
    listening.name = "store node";
    listening.certificates = server.certificates;
    listening.tls = std::move(policy);
    dannan::listen::StreamListener listener(_io, listening, &_time);
    listener.start(_io.get_executor(), [&](std::shared_ptr<Stream> stream) { out.server = std::move(stream); });
    dannan::listen::ConnectorConfig connecting;
    connecting.name = "client";
    dannan::listen::StreamConnector connector(_io.get_executor(), connecting, &_time);
    bool answered = false;
    connector.adopt(_io.get_executor(), listener.inject(_io.get_executor()).client, std::move(tls), std::chrono::seconds(5),
                    [&](std::shared_ptr<Stream> stream, const std::string&) {
                      answered = true;
                      out.client = std::move(stream);
                    });
    settle();
    EXPECT_TRUE(answered);
    // From within the io context: from outside, stop() waits for a thread to run it, and there is none.
    boost::asio::post(_io, [&] { listener.stop(); });
    settle();
    return out;
  }

  void settle() {
    _io.restart();
    _io.poll();
  }

  dannan::test::TempDir _dir;
  dannan::test::SteppedTime _time;
  boost::asio::io_context _io;
  const dannan::crypto::TlsAlgorithms algorithms = test::suite_algorithms();
  const test::TlsIdentity node = test::self_signed(_dir, "node");
  const test::TlsIdentity mount = test::self_signed(_dir, "mount");
};

TEST_F(ClientTlsTest, EachEndLearnsTheOthersCertificateOverTheSuitesGroup) {
  const Ends ends = handshake(node, tls_for_clients(algorithms), tls_to_store_node(algorithms, mount.certificates, {node.thumbprint}));
  ASSERT_TRUE(ends.client);
  ASSERT_TRUE(ends.server);
  EXPECT_EQ(ends.client->group(), "X25519MLKEM768");
  ASSERT_TRUE(ends.server->client_certificate());
  EXPECT_EQ(ends.server->client_certificate()->thumbprint, mount.thumbprint);
}

TEST_F(ClientTlsTest, AServerOfAnotherCertificateIsRefused) {
  const auto other = test::self_signed(_dir, "other");
  EXPECT_FALSE(handshake(other, tls_for_clients(algorithms), tls_to_store_node(algorithms, mount.certificates, {node.thumbprint})).client);
  // One of several is enough: a store node's certificate is replaced while both are named.
  EXPECT_TRUE(handshake(other, tls_for_clients(algorithms), tls_to_store_node(algorithms, mount.certificates, {node.thumbprint, other.thumbprint})).client);
}

TEST_F(ClientTlsTest, AClassicalServerIsRefusedThoughItsCertificateIsNamed) {
  const auto classical = test::self_signed(_dir, "classical", dannan::crypto::algorithm::es256);
  TlsPolicy policy;
  policy.minimum = TlsVersion::tls13;
  policy.tuning = dannan::test::classical_tuning();
  EXPECT_FALSE(handshake(classical, policy, tls_to_store_node(algorithms, mount.certificates, {classical.thumbprint})).client);
}

TEST_F(ClientTlsTest, AClassicalClientAndAnOlderTlsAreRefused) {
  ClientTls classical = tls_to_store_node(algorithms, mount.certificates, {node.thumbprint});
  classical.tuning = dannan::test::classical_tuning();
  classical.tuning.groups = "X25519";
  EXPECT_FALSE(handshake(node, tls_for_clients(algorithms), classical).server);
  ClientTls older = tls_to_store_node(algorithms, mount.certificates, {node.thumbprint});
  older.tuning = dannan::test::classical_tuning();
  older.minimum = TlsVersion::tls12;
  older.tuning.maximum = TlsVersion::tls12;
  EXPECT_FALSE(handshake(node, tls_for_clients(algorithms), older).server);
}

TEST_F(ClientTlsTest, AClientWithNoCertificateIsHandedUpWithNone) {
  ClientTls bare = tls_to_store_node(algorithms, mount.certificates, {node.thumbprint});
  bare.certificate = nullptr;
  const Ends ends = handshake(node, tls_for_clients(algorithms), bare);
  ASSERT_TRUE(ends.server);
  EXPECT_FALSE(ends.server->client_certificate());
}

TEST_F(ClientTlsTest, AnEndThatWouldTakeAnyoneIsNotMade) {
  EXPECT_THROW(tls_to_store_node(algorithms, mount.certificates, {}), std::invalid_argument);
  EXPECT_THROW(tls_to_store_node(algorithms, nullptr, {node.thumbprint}), std::invalid_argument);
}

}  // namespace
}  // namespace ath::adapters
