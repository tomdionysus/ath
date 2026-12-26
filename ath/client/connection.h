//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//
#pragma once

// A client's connection to a store node, one at a time. It carries requests and their answers and
// decides nothing: once lost it is not made again until connect is called, so that no request reaches a
// store node that the client's session (ath/client/remote_session.h) has not begun on or looked at.

#include <cstddef>
#include <functional>
#include <string>

#include "ath/client/message.h"
#include "dannan/contract/completion.h"

namespace ath::client {

class Connection {
 public:
  using Deadline = dannan::contract::Deadline;
  using Executor = dannan::contract::Executor;
  template <typename T>
  using Done = dannan::contract::Done<T>;
  template <typename T>
  using Outcome = dannan::contract::Outcome<T>;

  virtual ~Connection() = default;

  // How many store nodes may be connected to, at least one. Never fewer than before; a server keeps its
  // index. Waits on nothing; any thread.
  virtual size_t servers() const = 0;

  // Drops the connection there is, whose unanswered requests are then answered unavailable, and
  // connects to `server`, naming the client's session by `token`: the store node goes on with the one it
  // has of that name, if it has one. Answered once, on `executor`, by the deadline: the id of the
  // founding the store node serves the volume in, or a fault and then nothing is connected. Should the connection made be lost, but for another connect,
  // `lost` is called once on `executor`, whether or not a request is under way: what is sent on a
  // connection already gone has an outcome nobody knows, for want of having been told. Any thread.
  virtual void connect(size_t server, const SessionToken& token, Deadline deadline, Executor executor, Done<Outcome<std::string>> done,
                       std::function<void()> lost) = 0;

  // Sends `request` and answers, once and on `executor`, with the store node's answer, or unavailable
  // when the connection is lost first or there is none. Requests that fit one frame (ath/client/frames.h)
  // arrive in the order they are sent, and so do longer ones, but a short one may overtake a longer one:
  // whatever must follow a long request waits for its answer. It has no deadline: a store node may take
  // as long as the request allows it, and the session drops a connection that has gone silent. Any thread.
  virtual void send(const Request& request, Executor executor, Done<Outcome<Response>> done) = 0;
};

}  // namespace ath::client
