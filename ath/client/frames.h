//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// How messages share one connection between a client and a store node (decision 99), as values: messages
// in and bytes out, bytes in and messages out.
//
// A piece may take a slow link longer than a client waits for a sign that its store node is there. So a
// message no longer than one frame goes whole, ahead of a longer one, which is cut into frames and sent
// one such message at a time. Each lane keeps its order; between the two there is none.
//
// A frame is four bytes, the highest bit set for a part of a long message, the next for a message's last
// frame, and the rest its length; then its bytes. Every part of a long message but the last is
// frame_max long. The reader is a parser of untrusted bytes: it takes only what the writer makes, and
// what it holds grows with what has come, never with what a length claims.
//
// Neither is thread-safe.

#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>
#include <span>

#include "ath/data/ports.h"

namespace ath::client {

inline constexpr size_t frame_max = size_t{64} << 10;
inline constexpr size_t frame_header_size = 4;
// The most of the short messages that go before the next part of a long one.
inline constexpr size_t shorts_max = size_t{256} << 10;

class FrameWriter {
 public:
  // Queues `message`. Throws std::invalid_argument for an empty one, which is none.
  void push(data::Bytes message);
  // The bytes to write next, empty when nothing is queued: short messages, up to shorts_max or one, and
  // then one part of the long message.
  data::Bytes next();
  // The bytes of messages queued and not yet given by next().
  size_t queued() const noexcept { return _queued; }

 private:
  std::deque<data::Bytes> _short;
  std::deque<data::Bytes> _long;
  // How much of the first long message was given.
  size_t _given = 0;
  size_t _queued = 0;
};

class FrameReader {
 public:
  // Refuses a message longer than `longest`.
  explicit FrameReader(size_t longest) : _longest(longest) {}
  // The same from the next frame on.
  void allow(size_t longest) noexcept { _longest = longest; }

  // Takes bytes as they came. They are kept until next() has gone through them: the caller feeds no more
  // until it answers none.
  void feed(std::span<const uint8_t> bytes);
  // The next message whose bytes have all come, or none.
  std::optional<data::Bytes> next();
  // Whether what came is no writer's: nothing more is read, and the connection is to end.
  bool broken() const noexcept { return _broken; }

 private:
  size_t _longest;
  data::Bytes _fed;
  // How much of it next() has gone through.
  size_t _read = 0;
  // The parts that have come of a long message.
  data::Bytes _parts;
  bool _broken = false;
};

}  // namespace ath::client
