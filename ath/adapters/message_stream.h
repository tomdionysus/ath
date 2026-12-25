//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// Messages both ways over one of Dannan's streams, in the frames of ath/client/frames.h, at either end of
// a client's connection to a store node (decision 99).
//
// What this end holds for the other is counted: each message received, for as long as its Hold lives and
// with whatever its receiver adds to that, and each message sent, until it is written. While that is at
// the window or over it nothing more is read, so a peer that asks for more than it takes waits, and is
// not closed. A message is taken whenever less than the window is held, however long the message is.
// Whilst nothing is read, neither is the peer's going away: the stream's idle bound is what ends it.
//
// Made by std::make_shared; it keeps itself until its stream has finished.

#include <array>
#include <atomic>
#include <cstddef>
#include <functional>
#include <memory>
#include <string>

#include "ath/client/frames.h"
#include "ath/data/ports.h"
#include "dannan/listen/stream.h"

namespace ath::adapters {

class MessageStream : public std::enable_shared_from_this<MessageStream> {
 public:
  // One received message's part of the window, given back when it is destroyed. Any thread.
  class Hold {
   public:
    Hold(std::weak_ptr<MessageStream> stream, size_t size);
    ~Hold();
    Hold(const Hold&) = delete;
    Hold& operator=(const Hold&) = delete;
    // Counts `more` bytes with it: an answer's, before there is one. From one thread at a time.
    void add(size_t more);

   private:
    const std::weak_ptr<MessageStream> _stream;
    size_t _size = 0;
  };

  struct Bounds {
    // The longest message taken from the peer.
    size_t longest = 0;
    size_t window = 0;
  };
  using Received = std::function<void(data::Bytes message, std::shared_ptr<Hold> hold)>;
  using Ended = std::function<void(const std::string& why)>;

  MessageStream(std::shared_ptr<dannan::listen::Stream> stream, Bounds bounds);

  // Begins to read, once. `received` has each message in turn, and `ended` is called once, when the stream
  // has finished, whoever ended it, and nothing is received after it: both on the stream's executor. Any
  // thread.
  void start(Received received, Ended ended);
  // Changes the longest message taken, from the next on. On the stream's executor.
  void allow(size_t longest);
  // Sends `message`, which is not empty; dropped if the stream is closing or has finished. Any thread.
  void send(data::Bytes message);
  // Receives nothing more, writes what was sent before, and closes the stream. Any thread.
  void close();
  // Ends it at once. Any thread.
  void abort();

 private:
  // All of these on the stream's executor.
  void pump();
  void read();
  void write();
  void fail(std::string why);
  void finished();
  // Any thread.
  void take(size_t size) noexcept { _held.fetch_add(size); }
  void give_back(size_t size);

  const std::shared_ptr<dannan::listen::Stream> _stream;
  const size_t _window;
  std::atomic<size_t> _held{0};

  // The rest is the stream's executor's.
  client::FrameReader _reader;
  client::FrameWriter _writer;
  std::array<uint8_t, client::frame_max> _in{};
  data::Bytes _out;
  Received _received;
  Ended _ended;
  std::string _why;
  bool _paused = false;
  bool _writing = false;
  bool _closing = false;
  bool _finished = false;
};

}  // namespace ath::adapters
