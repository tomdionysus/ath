//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "ath/adapters/client_door.h"

#include <algorithm>
#include <boost/asio/post.hpp>
#include <optional>
#include <utility>
#include <variant>

namespace ath::adapters {

namespace asio = boost::asio;

using client::Welcome;

ClientDoor::ClientDoor(Find find, Limits limits, dannan::contract::Schedule schedule, dannan::status::ScopedLogger log)
    : _shared(std::make_shared<const Shared>(Shared{std::move(find), limits, std::move(log)})), _schedule(std::move(schedule)) {}

void ClientDoor::accept(std::shared_ptr<dannan::listen::Stream> stream) {
  const auto executor = stream->get_executor();
  stream->set_idle(_shared->limits.idle);
  const auto client = std::make_shared<Client>(std::move(stream), _shared);
  _schedule(_shared->limits.hello, [executor, weak = std::weak_ptr<Client>(client)] {
    asio::post(executor, [weak] {
      if (const auto self = weak.lock()) self->late();
    });
  });
  client->start();
}

ClientDoor::Client::Client(std::shared_ptr<dannan::listen::Stream> stream, std::shared_ptr<const Shared> shared)
    : _stream(std::move(stream)),
      _messages(std::make_shared<MessageStream>(_stream, MessageStream::Bounds{client::hello_size, shared->limits.window})),
      _shared(std::move(shared)) {}

void ClientDoor::Client::start() {
  _messages->start([self = shared_from_this()](const data::Bytes& message, const std::shared_ptr<MessageStream::Hold>& hold) { self->received(message, hold); },
                   [self = shared_from_this()](const std::string& why) { self->ended(why); });
}

void ClientDoor::Client::serve(const std::string& founding, Asked asked, std::function<void()> gone) {
  asio::post(_stream->get_executor(), [self = shared_from_this(), welcome = client::encode(client::Welcomed{Welcome::welcome, founding}),
                                       asked = std::move(asked), gone = std::move(gone)]() mutable {
    if (self->_state != State::let_in) return gone();
    self->_state = State::served;
    self->_asked = std::move(asked);
    self->_gone = std::move(gone);
    self->_messages->allow(client::request_max);
    self->_messages->send(std::move(welcome));
    self->_unread.reset();
  });
}

void ClientDoor::Client::turn_away() {
  asio::post(_stream->get_executor(), [self = shared_from_this()] {
    if (self->_state == State::let_in) self->send_off(Welcome::unavailable);
  });
}

void ClientDoor::Client::close() { _messages->close(); }

void ClientDoor::Client::late() {
  if (_state == State::served || _state == State::over) return;
  _shared->log.info("a client was not served in time");
  // One that has said no hello is told nothing.
  if (_state == State::hello) return _messages->abort();
  send_off(Welcome::unavailable);
}

void ClientDoor::Client::received(const data::Bytes& message, const std::shared_ptr<MessageStream::Hold>& hold) {
  if (_state == State::served) return requested(message, hold);
  if (_state != State::hello) return;
  hold->add(_shared->limits.window);
  _unread = hold;
  greeted(message);
}

void ClientDoor::Client::greeted(const data::Bytes& message) {
  const auto hello = client::decode_hello(message);
  if (!hello) {
    _shared->log.info("what a client said is no hello of this version");
    _state = State::over;
    return _messages->abort();
  }
  auto found = _shared->find(hello->volume);
  if (found.ended) {
    _shared->log.info("a client asked for volume " + to_string(hello->volume) + ", which has ended");
    return send_off(Welcome::refused);
  }
  if (!found.volume) {
    _shared->log.info("a client asked for volume " + to_string(hello->volume) + ", which is not served here");
    return send_off(Welcome::unavailable);
  }
  _state = State::admitting;
  _volume = std::move(found.volume);
  _session = hello->session;
  std::optional<client::Thumbprint> certificate;
  if (const auto& given = _stream->client_certificate()) certificate = _certificate = given->thumbprint;
  _volume->capabilities.admit(hello->capability, certificate, _shared->limits.hello, _stream->get_executor(),
                              [self = shared_from_this()](const auto& got) { self->admitted(got); });
}

void ClientDoor::Client::admitted(const dannan::contract::Outcome<meta::Reply<client::Capability>>& got) {
  if (_state != State::admitting) return;
  if (!got.ok()) {
    _shared->log.warn("a client's capability cannot be read: " + got.message);
    return send_off(Welcome::unavailable);
  }
  // Why is in the log already.
  if (!got.value.ok()) return send_off(Welcome::refused);
  _state = State::let_in;
  _capability = got.value.value;
  const auto volume = std::exchange(_volume, nullptr);
  volume->let_in(shared_from_this());
}

void ClientDoor::Client::requested(const data::Bytes& message, const std::shared_ptr<MessageStream::Hold>& hold) {
  auto request = client::decode_request(message);
  if (!request) {
    _shared->log.warn("what a client sent is no request; its connection is ended");
    // Nothing that came behind it is served, though it is here already.
    _state = State::over;
    return _messages->abort();
  }
  if (const auto* get = std::get_if<client::Get>(&request->operation)) hold->add(std::min<uint64_t>(get->length, client::response_max));
  // The answer is counted by send() before the request's part is given back.
  _asked(std::move(*request), [weak = std::weak_ptr<MessageStream>(_messages), hold](const client::Response& response) {
    if (const auto messages = weak.lock()) messages->send(client::encode(response));
  });
}

void ClientDoor::Client::send_off(Welcome why) {
  _state = State::over;
  _messages->send(client::encode(client::Welcomed{why, {}}));
  _messages->close();
}

void ClientDoor::Client::ended(const std::string& why) {
  if (_gone) _shared->log.info("a client's connection has ended" + (why.empty() ? why : ": " + why));
  _state = State::over;
  _unread.reset();
  _asked = nullptr;
  if (const auto gone = std::exchange(_gone, nullptr)) gone();
}

}  // namespace ath::adapters
