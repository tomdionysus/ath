//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// A connection's frames over untrusted bytes: the reader never throws, gives no message that is empty or
// past its limit, and reads the same messages whether the bytes come at once or in two halves.

#include <algorithm>
#include <stdexcept>
#include <vector>

#include "ath/client/frames.h"
#include "dannan/fuzz/fuzz.h"

namespace ath::fuzz {
namespace {

constexpr size_t longest = 2 * client::frame_max;

void take(client::FrameReader& reader, std::vector<data::Bytes>& into) {
  while (auto got = reader.next()) {
    if (got->empty() || got->size() > longest) throw std::logic_error("a message outside the bounds");
    into.push_back(std::move(*got));
  }
}

void read_and_check(std::span<const uint8_t> input) {
  client::FrameReader whole(longest), halves(longest);
  std::vector<data::Bytes> at_once, in_two;
  whole.feed(input);
  take(whole, at_once);
  const size_t half = input.size() / 2;
  halves.feed(input.first(half));
  take(halves, in_two);
  halves.feed(input.subspan(half));
  take(halves, in_two);
  if (at_once != in_two || whole.broken() != halves.broken()) throw std::logic_error("the reading depends on how the bytes came");
}

data::Bytes framed(std::initializer_list<size_t> sizes) {
  client::FrameWriter writer;
  for (const size_t size : sizes) writer.push(data::Bytes(size, 1));
  data::Bytes out;
  for (data::Bytes some = writer.next(); !some.empty(); some = writer.next()) out.insert(out.end(), some.begin(), some.end());
  return out;
}

const dannan::fuzz::Registration client_frames("client_frames", read_and_check,
                                               [] { return std::vector<data::Bytes>{framed({1}), framed({5, 9, 300}), framed({client::frame_max + 3, 5})}; });

}  // namespace
}  // namespace ath::fuzz
