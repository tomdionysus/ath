//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "ath/client/frames.h"

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace ath::client {
namespace {

constexpr uint32_t part_bit = 1u << 31;
constexpr uint32_t last_bit = 1u << 30;
constexpr uint32_t length_mask = last_bit - 1;

void put_frame(data::Bytes& out, uint32_t flags, std::span<const uint8_t> bytes) {
  const uint32_t header = flags | static_cast<uint32_t>(bytes.size());
  for (int shift = 24; shift >= 0; shift -= 8) out.push_back(static_cast<uint8_t>(header >> shift));
  out.insert(out.end(), bytes.begin(), bytes.end());
}

}  // namespace

void FrameWriter::push(data::Bytes message) {
  if (message.empty()) throw std::invalid_argument("an empty message");
  const size_t size = message.size();
  (size <= frame_max ? _short : _long).push_back(std::move(message));
  _queued += size;
}

data::Bytes FrameWriter::next() {
  data::Bytes out;
  while (!_short.empty() && (out.empty() || out.size() + frame_header_size + _short.front().size() <= shorts_max)) {
    put_frame(out, last_bit, _short.front());
    _queued -= _short.front().size();
    _short.pop_front();
  }
  if (_long.empty()) return out;
  const auto rest = std::span<const uint8_t>(_long.front()).subspan(_given);
  const auto part = rest.first(std::min(rest.size(), frame_max));
  const bool last = part.size() == rest.size();
  put_frame(out, last ? part_bit | last_bit : part_bit, part);
  _queued -= part.size();
  _given += part.size();
  if (last) {
    _long.pop_front();
    _given = 0;
  }
  return out;
}

void FrameReader::feed(std::span<const uint8_t> bytes) {
  if (_broken) return;
  _fed.erase(_fed.begin(), _fed.begin() + static_cast<std::ptrdiff_t>(_read));
  _read = 0;
  _fed.insert(_fed.end(), bytes.begin(), bytes.end());
}

std::optional<data::Bytes> FrameReader::next() {
  while (!_broken) {
    const auto rest = std::span<const uint8_t>(_fed).subspan(_read);
    if (rest.size() < frame_header_size) return std::nullopt;
    uint32_t header = 0;
    for (const uint8_t byte : rest.first(frame_header_size)) header = header << 8 | byte;
    const bool part = (header & part_bit) != 0, last = (header & last_bit) != 0;
    const size_t length = header & length_mask;
    // A message goes in parts only when it is longer than one frame, and then every part but the last is full.
    const bool made = length > 0 && length <= frame_max && (part ? (last ? !_parts.empty() : length == frame_max) : last);
    if (!made || (part ? _parts.size() : 0) + length > _longest) {
      _broken = true;
      _fed = {};
      _parts = {};
      _read = 0;
      return std::nullopt;
    }
    if (rest.size() < frame_header_size + length) return std::nullopt;
    const auto bytes = rest.subspan(frame_header_size, length);
    _read += frame_header_size + length;
    if (!part) return data::Bytes(bytes.begin(), bytes.end());
    _parts.insert(_parts.end(), bytes.begin(), bytes.end());
    if (last) return std::exchange(_parts, {});
  }
  return std::nullopt;
}

}  // namespace ath::client
