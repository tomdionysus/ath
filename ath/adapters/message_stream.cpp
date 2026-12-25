//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "ath/adapters/message_stream.h"

#include <boost/asio/buffer.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/write.hpp>
#include <boost/system/error_code.hpp>
#include <stdexcept>
#include <utility>

namespace ath::adapters {

namespace asio = boost::asio;

MessageStream::Hold::Hold(std::weak_ptr<MessageStream> stream, size_t size) : _stream(std::move(stream)) { add(size); }

MessageStream::Hold::~Hold() {
  if (const auto stream = _stream.lock()) stream->give_back(_size);
}

void MessageStream::Hold::add(size_t more) {
  _size += more;
  if (const auto stream = _stream.lock()) stream->take(more);
}

MessageStream::MessageStream(std::shared_ptr<dannan::listen::Stream> stream, Bounds bounds)
    : _stream(std::move(stream)), _window(bounds.window), _reader(bounds.longest) {}

void MessageStream::start(Received received, Ended ended) {
  asio::post(_stream->get_executor(), [self = shared_from_this(), received = std::move(received), ended = std::move(ended)]() mutable {
    self->_received = std::move(received);
    self->_ended = std::move(ended);
    self->_stream->when_finished([self] { self->finished(); });
    self->pump();
  });
}

void MessageStream::allow(size_t longest) { _reader.allow(longest); }

void MessageStream::send(data::Bytes message) {
  if (message.empty()) throw std::invalid_argument("an empty message");
  // Counted before it is queued, so that whoever answers a message and lets its Hold go never seems to
  // hold nothing in between.
  take(message.size());
  asio::post(_stream->get_executor(), [self = shared_from_this(), message = std::move(message)]() mutable {
    if (self->_closing || self->_finished) return;
    self->_writer.push(std::move(message));
    self->write();
  });
}

void MessageStream::close() {
  asio::post(_stream->get_executor(), [self = shared_from_this()] {
    if (self->_closing || self->_finished) return;
    self->_closing = true;
    self->write();
  });
}

void MessageStream::abort() {
  asio::post(_stream->get_executor(), [self = shared_from_this()] { self->fail("ended here"); });
}

void MessageStream::pump() {
  _paused = false;
  while (!_closing && !_finished) {
    if (_held.load() >= _window) {
      // give_back() sees to it that this is called again: what it gives back after the look above, it
      // posts here, behind this.
      _paused = true;
      return;
    }
    auto message = _reader.next();
    if (!message) {
      if (_reader.broken()) return fail("what came is no message, or one too long");
      return read();
    }
    auto hold = std::make_shared<Hold>(weak_from_this(), message->size());
    _received(std::move(*message), std::move(hold));
  }
}

void MessageStream::read() {
  _stream->async_read_some(asio::buffer(_in), [self = shared_from_this()](const boost::system::error_code& error, size_t size) {
    // While it closes, what the peer does is no matter: what was sent is still to be written.
    if (self->_closing || self->_finished) return;
    if (error) return self->fail(error.message());
    self->_reader.feed(std::span<const uint8_t>(self->_in).first(size));
    self->pump();
  });
}

void MessageStream::write() {
  if (_writing || _finished) return;
  const size_t queued = _writer.queued();
  _out = _writer.next();
  if (_out.empty()) {
    if (_closing) _stream->close();
    return;
  }
  _writing = true;
  const size_t given = queued - _writer.queued();
  asio::async_write(*_stream, asio::buffer(_out), [self = shared_from_this(), given](const boost::system::error_code& error, size_t) {
    self->_writing = false;
    if (self->_finished) return;
    if (error) return self->fail(error.message());
    self->give_back(given);
    self->write();
  });
}

void MessageStream::fail(std::string why) {
  if (_finished) return;
  if (_why.empty()) _why = std::move(why);
  // Nothing more is received, though the stream has yet to say that it has finished.
  _closing = true;
  _stream->abort();
}

void MessageStream::finished() {
  _finished = true;
  _received = nullptr;
  _writer = {};
  const auto ended = std::exchange(_ended, nullptr);
  ended(_why);
}

void MessageStream::give_back(size_t size) {
  const size_t before = _held.fetch_sub(size);
  if (before < _window || before - size >= _window) return;
  asio::post(_stream->get_executor(), [self = shared_from_this()] {
    if (self->_paused) self->pump();
  });
}

}  // namespace ath::adapters
