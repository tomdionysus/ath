//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// The extent map's stored form over untrusted bytes (a directory shard's inode record, a peer's
// answer): decode never throws, answers invalid for anything it refuses, and a form it takes is
// canonical: encoding the map gives back the same bytes, and the map's runs cover its size exactly,
// each inside its piece.

#include <algorithm>
#include <stdexcept>
#include <vector>

#include "ath/data/extent_map.h"
#include "dannan/fuzz/fuzz.h"

namespace ath::fuzz {
namespace {

using data::Bytes;
using data::ExtentMap;
using data::PieceRef;

void decode_and_check(std::span<const uint8_t> input) {
  const auto decoded = ExtentMap::decode(input);
  if (!decoded.ok()) {
    if (decoded.fault != dannan::contract::Fault::invalid) throw std::logic_error("a refusal that is not invalid");
    return;
  }
  const ExtentMap& map = decoded.value;
  const Bytes again = map.encode();
  if (!std::equal(again.begin(), again.end(), input.begin(), input.end())) throw std::logic_error("a taken form is not canonical");
  uint64_t at = 0;
  for (const auto& segment : map.segments()) {
    if (segment.offset != at || segment.length == 0) throw std::logic_error("runs leave a gap or are empty");
    if (segment.piece && segment.length > segment.piece->size - segment.piece_offset) throw std::logic_error("a run past its piece");
    at += segment.length;
  }
  if (at != map.size()) throw std::logic_error("runs do not cover the size");
}

PieceRef piece(uint8_t tag, uint64_t size) {
  PieceRef out;
  out.name = Bytes(data::piece_name_size, tag);
  out.object = Bytes{0x01, tag};
  out.size = size;
  return out;
}

const dannan::fuzz::Registration extent_map("extent_map", decode_and_check, [] {
  std::vector<Bytes> out;
  out.push_back(ExtentMap().encode());
  ExtentMap map;
  map.write(0, piece(1, 10), 0, 10);
  out.push_back(map.encode());
  map.write(3, piece(2, 4), 1, 3);
  map.write(40, piece(3, 4096), 100, 50);
  map.truncate(200);
  out.push_back(map.encode());
  return out;
});

}  // namespace
}  // namespace ath::fuzz
