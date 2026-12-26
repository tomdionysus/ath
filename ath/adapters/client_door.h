//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// Where a store node lets clients in (decision 99): each stream its listener accepts says its hello here,
// and one whose capability stands is handed on, to be served.
//
// A stranger costs little. Until a client is served, one message is read from it, no longer than a hello,
// and one deadline is on all of it: what has not come to being served by then is ended. A client is told
// only that it is welcome, refused, or that this node cannot serve it now, which another may. One for a
// volume that has ended is refused: no other node would serve it, now or later.
//
// A client that is served is still not trusted. What is no request ends its connection. What is held for
// it is bounded: its requests until each is answered, what those that read ask for, and the answers not
// yet written. Past that nothing more is read from it until it has taken some.

#include <chrono>
#include <cstddef>
#include <functional>
#include <memory>
#include <string>

#include "ath/adapters/message_stream.h"
#include "ath/client/capabilities.h"
#include "ath/client/capability.h"
#include "ath/client/hello.h"
#include "ath/client/message.h"
#include "ath/client/requests.h"
#include "ath/volume/catalogue.h"
#include "dannan/contract/completion.h"
#include "dannan/listen/stream.h"
#include "dannan/status/log.h"

namespace ath::adapters {

class ClientDoor {
 public:
  struct Limits {
    // From the stream's being accepted to the client's being served.
    std::chrono::milliseconds hello{10'000};
    // How long a client may send nothing, renewing being the least it does: a client gone without a word
    // is found by this.
    std::chrono::milliseconds idle{30'000};
    // The bytes held for one client past which no more is read from it.
    size_t window = size_t{128} << 20;
  };

  // A client that has been let in. Thread-safe. It keeps itself until its connection has ended.
  class Client;
  // Has a client let in for the volume, on its stream's executor. It is to be served or turned away.
  using LetIn = std::function<void(std::shared_ptr<Client>)>;
  struct Volume {
    client::Capabilities& capabilities;
    LetIn let_in;
  };

  // What this node says of a volume: it is served, or it is known here to have ended, or neither.
  struct Found {
    std::shared_ptr<const Volume> volume;
    bool ended = false;
  };
  // Asked as each client says its hello, on its stream's executor, since volumes are made and ended while
  // the door is open. Thread-safe, and waits on nothing. The door holds what it is given until the client
  // is handed on or gone, so whoever ends a volume may let go of it at once.
  using Find = std::function<Found(const volume::VolumeId&)>;

  // `find`, and what it reads, outlive every stream accepted; this need not.
  ClientDoor(Find find, Limits limits, dannan::contract::Schedule schedule, dannan::status::ScopedLogger log);

  // Takes a stream of tls_for_clients. On the stream's executor.
  void accept(std::shared_ptr<dannan::listen::Stream> stream);

 private:
  struct Shared {
    const Find find;
    const Limits limits;
    const dannan::status::ScopedLogger log;
  };

  const std::shared_ptr<const Shared> _shared;
  const dannan::contract::Schedule _schedule;
};

class ClientDoor::Client : public std::enable_shared_from_this<Client> {
 public:
  using Asked = std::function<void(client::Request request, client::Requests::Send send)>;

  Client(std::shared_ptr<dannan::listen::Stream> stream, std::shared_ptr<const Shared> shared);

  // What it may do, who it is and the session it is to begin or go on with: set before it is handed on.
  const client::Capability& capability() const { return _capability; }
  const client::Thumbprint& certificate() const { return _certificate; }
  const client::SessionToken& session() const { return _session; }

  // Welcomes it, naming the founding that what serves it belongs to: whoever serves it knows, and it may
  // have changed since the client was let in. Throws std::invalid_argument for an id no welcome carries
  // (ath/client/hello.h), and then the client is still to be served or turned away. `asked` then has each request, with what sends its answer, which may be
  // called from any thread, or dropped, and does nothing once the connection has ended. `gone` is called once, when it has, and `asked` not after it: both on
  // the stream's executor. Once, and not after turn_away().
  void serve(const std::string& founding, Asked asked, std::function<void()> gone);
  // Tells it that this node cannot serve it now.
  void turn_away();
  // Ends the connection once the answers given so far are written.
  void close();

 private:
  friend class ClientDoor;
  enum class State : uint8_t { hello, admitting, let_in, served, over };

  // All of these on the stream's executor.
  void start();
  void late();
  void received(const data::Bytes& message, const std::shared_ptr<MessageStream::Hold>& hold);
  void greeted(const data::Bytes& message);
  void admitted(const dannan::contract::Outcome<meta::Reply<client::Capability>>& got);
  void requested(const data::Bytes& message, const std::shared_ptr<MessageStream::Hold>& hold);
  // Answers the hello with anything but a welcome.
  void send_off(client::Welcome why);
  void ended(const std::string& why);

  const std::shared_ptr<dannan::listen::Stream> _stream;
  const std::shared_ptr<MessageStream> _messages;
  const std::shared_ptr<const Shared> _shared;

  // Set before the client is handed on, and not changed after.
  client::Capability _capability;
  client::Thumbprint _certificate{};
  client::SessionToken _session{};

  // The rest is the stream's executor's.
  State _state = State::hello;
  // Held only until the client is handed on.
  std::shared_ptr<const Volume> _volume;
  // Keeps what follows the hello unread until the client is served.
  std::shared_ptr<MessageStream::Hold> _unread;
  Asked _asked;
  std::function<void()> _gone;
};

}  // namespace ath::adapters
