//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// A lock register's stored form over untrusted bytes (another node's value): decode never throws, and
// a form it takes is canonical: encoding the table gives back the same bytes, and laying each of an
// owner's ranges over nothing, in turn, gives back the owner's list.

#include <algorithm>
#include <stdexcept>
#include <vector>

#include "ath/lock/table.h"
#include "dannan/fuzz/fuzz.h"

namespace ath::fuzz {
namespace {

using lock::Table;

void decode_and_check(std::span<const uint8_t> input) {
  const auto table = Table::decode(input);
  if (!table) return;
  const data::Bytes again = table->encode();
  if (!std::equal(again.begin(), again.end(), input.begin(), input.end())) throw std::logic_error("a taken form is not canonical");
  for (const auto& [owner, held] : table->owners()) {
    lock::Ranges laid;
    for (const auto& range : held.ranges) laid = lock::lay(laid, range.first, range.last, range.mode);
    if (laid != held.ranges || laid.empty()) throw std::logic_error("an owner's ranges are not in their one form");
  }
}

const dannan::fuzz::Registration lock_table("lock_table", decode_and_check, [] {
  std::vector<data::Bytes> out;
  out.push_back(Table().encode());
  Table table;
  dagda::heads::NodeId author;
  author.bytes.fill(3);
  table.raise({{author, 12}});
  table.set({{1}, lock::Kind::record, 7}, 70, {{0, 9, lock::Mode::write}, {10, 19, lock::Mode::read}});
  table.set({{2}, lock::Kind::flock, 8}, 80, {{0, lock::last_byte, lock::Mode::write}});
  out.push_back(table.encode());
  return out;
});

}  // namespace
}  // namespace ath::fuzz
