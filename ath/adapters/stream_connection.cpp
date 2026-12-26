//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "ath/adapters/stream_connection.h"

#include <boost/asio/post.hpp>
#include <limits>
#include <map>
#include <optional>
#include <stdexcept>
#include <utility>

#include "ath/adapters/message_stream.h"
#include "ath/client/hello.h"

namespace ath::adapters {

namespace asio = boost::asio;

using client::Response;
using dannan::contract::Fault;
using Connected = dannan::contract::Outcome<dannan::contract::Nothing>;
using Answered = dannan::contract::Outcome<Response>;

// One connect and the connection it made, on the strand. Its callbacks hold it weakly: once it is let go
// of, nothing that comes for it is heard.
class StreamConnection::Link : public std::enable_shared_from_this<Link> {
 public:
  Link(std::string name, Executor executor, Done<Connected> done, std::function<void()> lost, dannan::status::ScopedLogger log)
      : _name(std::move(name)), _executor(std::move(executor)), _done(std::move(done)), _lost(std::move(lost)), _log(std::move(log)) {}

  // Whether it waits for the welcome.
  bool connecting() const { return _state == State::connecting; }

  void reached(std::shared_ptr<dannan::listen::Stream> stream, data::Bytes hello) {
    const MessageStream::Bounds bounds{client::encode(client::Welcome::welcome).size(), std::numeric_limits<size_t>::max()};
    _messages = std::make_shared<MessageStream>(std::move(stream), bounds);
    _messages->start(
        [weak = weak_from_this()](const data::Bytes& message, const std::shared_ptr<MessageStream::Hold>&) {
          if (const auto self = weak.lock()) self->received(message);
        },
        [weak = weak_from_this()](const std::string& why) {
          if (const auto self = weak.lock()) self->fail(Fault::unavailable, why.empty() ? "the store node closed the connection" : why);
        });
    _messages->send(std::move(hello));
  }

  void send(uint64_t number, data::Bytes request, Executor executor, Done<Answered> done) {
    if (_state != State::open) return unreached(executor, std::move(done));
    _waiting[number].push_back({std::move(executor), std::move(done)});
    _messages->send(std::move(request));
  }

  // The connection is not made, or is lost.
  void fail(Fault fault, const std::string& why) {
    if (_state == State::gone) return;
    const bool was_open = _state == State::open;
    if (fault == Fault::refused || fault == Fault::invalid) {
      _log.warn(_name + ": " + why);
    } else {
      _log.info(_name + ": " + why);
    }
    end(fault, why);
    if (was_open) asio::post(_executor, std::move(_lost));
  }

  // Answers everything unanswered, and is done with the store node.
  void end(Fault fault, const std::string& why) {
    if (_state == State::gone) return;
    if (std::exchange(_state, State::gone) == State::connecting) {
      dannan::contract::answer_now<Connected>(_executor, std::move(_done), Connected::failure(fault, _name + ": " + why));
    }
    if (_messages) _messages->abort();
    for (auto& [number, all] : std::exchange(_waiting, {})) {
      for (Waiting& one : all) unreached(one.executor, std::move(one.done));
    }
  }

  static void unreached(const Executor& executor, Done<Answered> done) {
    dannan::contract::answer_now<Answered>(executor, std::move(done), Answered::failure(Fault::unavailable, "there is no connection to a store node"));
  }

 private:
  enum class State : uint8_t { connecting, open, gone };
  struct Waiting {
    Executor executor;
    Done<Answered> done;
  };

  void received(const data::Bytes& message) {
    if (_state == State::connecting) return greeted(client::decode_welcome(message));
    if (_state != State::open) return;
    const auto response = client::decode_response(message);
    if (!response) return fail(Fault::invalid, "the store node sent what is no answer");
    // Under one number there may be several: a request sent again before its answer came.
    auto all = _waiting.extract(response->number);
    if (all.empty()) return;
    for (Waiting& one : all.mapped()) dannan::contract::answer_now<Answered>(one.executor, std::move(one.done), Answered::success(*response));
  }

  void greeted(std::optional<client::Welcome> welcome) {
    if (!welcome) return fail(Fault::invalid, "the store node did not answer the hello as this version does");
    switch (*welcome) {
      case client::Welcome::refused:
        return fail(Fault::refused,
                    "the store node refuses this client: its volume has ended, or its capability is not there, has ended, or is another certificate's");
      case client::Welcome::unavailable:
        return fail(Fault::unavailable, "the store node cannot serve the volume now");
      case client::Welcome::welcome:
        break;
    }
    _state = State::open;
    _messages->allow(client::response_max);
    _log.info(_name + ": connected");
    dannan::contract::answer_now<Connected>(_executor, std::move(_done), Connected::success());
  }

  const std::string _name;
  const Executor _executor;
  Done<Connected> _done;
  std::function<void()> _lost;
  const dannan::status::ScopedLogger _log;
  State _state = State::connecting;
  std::shared_ptr<MessageStream> _messages;
  std::map<uint64_t, std::vector<Waiting>> _waiting;
};

StreamConnection::StreamConnection(dannan::listen::StreamConnector& connector, std::vector<Server> servers, Access access, Executor strand,
                                   dannan::contract::Schedule schedule, dannan::status::ScopedLogger log)
    : _connector(connector),
      _servers(std::move(servers)),
      _access(std::move(access)),
      _strand(std::move(strand)),
      _schedule(std::move(schedule)),
      _log(std::move(log)) {
  if (_servers.empty()) throw std::invalid_argument("a client has at least one store node to connect to");
  // Throws for an identity that no hello carries, now rather than at the first connect.
  client::encode(client::Hello{_access.volume, _access.capability, {}});
}

StreamConnection::~StreamConnection() {
  asio::post(_strand, [current = _current] {
    if (const auto link = std::exchange(current->link, nullptr)) link->end(Fault::cancelled, "the client has stopped");
  });
}

void StreamConnection::connect(size_t server, const client::SessionToken& token, Deadline deadline, Executor executor,
                               Done<Outcome<dannan::contract::Nothing>> done, std::function<void()> lost) {
  const Server& to = _servers.at(server);
  auto link = std::make_shared<Link>(to.host + ":" + std::to_string(to.port), std::move(executor), std::move(done), std::move(lost), _log);
  _schedule(deadline, [strand = _strand, weak = std::weak_ptr<Link>(link)] {
    // Decided on the strand, where the welcome is: one of them comes first.
    asio::post(strand, [weak] {
      if (const auto self = weak.lock(); self && self->connecting()) self->fail(Fault::timed_out, "the store node did not answer in time");
    });
  });
  auto hello = client::encode(client::Hello{_access.volume, _access.capability, token});
  asio::post(_strand,
             [&connector = _connector, current = _current, strand = _strand, link = std::move(link), to, deadline, hello = std::move(hello)]() mutable {
               if (const auto former = std::exchange(current->link, link)) former->end(Fault::cancelled, "another connect took its place");
               connector.connect(
                   strand, to.host, to.port, to.tls, deadline,
                   [weak = std::weak_ptr<Link>(link), hello = std::move(hello)](const std::shared_ptr<dannan::listen::Stream>& stream, const std::string& why) {
                     const auto self = weak.lock();
                     if (self && self->connecting()) return stream ? self->reached(stream, hello) : self->fail(Fault::unavailable, why);
                     if (stream) stream->abort();
                   });
             });
}

void StreamConnection::send(const client::Request& request, Executor executor, Done<Outcome<Response>> done) {
  asio::post(_strand,
             [current = _current, number = request.number, bytes = client::encode(request), executor = std::move(executor), done = std::move(done)]() mutable {
               if (!current->link) return Link::unreached(executor, std::move(done));
               current->link->send(number, std::move(bytes), std::move(executor), std::move(done));
             });
}

}  // namespace ath::adapters
