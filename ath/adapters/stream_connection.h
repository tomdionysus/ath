//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// A client's connection to a store node over Dannan's connector: TLS, the hello and its answer, then
// requests and their answers (ath/client/connection.h, decision 99).
//
// Each connect makes a Link of its own, and a Link that was dropped is never heard from again. All of it
// runs on one strand. When this is destroyed, what is unanswered is answered on the strand: a connect
// cancelled, a request unavailable.

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "ath/client/capability.h"
#include "ath/client/connection.h"
#include "ath/volume/catalogue.h"
#include "dannan/listen/connector.h"
#include "dannan/status/log.h"

namespace ath::adapters {

class StreamConnection final : public client::Connection {
 public:
  struct Server {
    std::string host;
    uint16_t port = 0;
    // As tls_to_store_node makes it, with this server's certificates.
    dannan::listen::ClientTls tls;
  };
  // What the client asks to be let in to, and under what.
  struct Access {
    volume::VolumeId volume{};
    client::CapabilityId capability{};
  };

  // `strand` runs one task at a time. `connector` makes its streams on the executor it is passed, or on
  // strands of it; it outlives this and whatever this left on `strand`. Throws std::invalid_argument for
  // no servers, or the identity of all zeros, which no hello carries.
  StreamConnection(dannan::listen::StreamConnector& connector, std::vector<Server> servers, Access access, Executor strand, dannan::contract::Schedule schedule,
                   dannan::status::ScopedLogger log);
  ~StreamConnection() override;
  StreamConnection(const StreamConnection&) = delete;
  StreamConnection& operator=(const StreamConnection&) = delete;

  size_t servers() const override { return _servers.size(); }
  void connect(size_t server, const client::SessionToken& token, Deadline deadline, Executor executor, Done<Outcome<dannan::contract::Nothing>> done,
               std::function<void()> lost) override;
  void send(const client::Request& request, Executor executor, Done<Outcome<client::Response>> done) override;

 private:
  class Link;
  // The Link there is, or none: the strand's.
  struct Current {
    std::shared_ptr<Link> link;
  };

  dannan::listen::StreamConnector& _connector;
  const std::vector<Server> _servers;
  const Access _access;
  const Executor _strand;
  const dannan::contract::Schedule _schedule;
  const dannan::status::ScopedLogger _log;
  const std::shared_ptr<Current> _current = std::make_shared<Current>();
};

}  // namespace ath::adapters
