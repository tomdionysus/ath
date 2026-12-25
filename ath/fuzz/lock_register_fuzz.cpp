//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// A lock register's name and the stored forms of a lease and of the floor over untrusted bytes (another
// node's notice or value): no reader throws, and what one takes, its writer gives back byte for byte.

#include <algorithm>
#include <stdexcept>
#include <vector>

#include "ath/lock/register_form.h"
#include "dannan/fuzz/fuzz.h"

namespace ath::fuzz {
namespace {

void same(const data::Bytes& again, std::span<const uint8_t> input) {
  if (!std::equal(again.begin(), again.end(), input.begin(), input.end())) throw std::logic_error("a taken form is not canonical");
}

void read_and_check(std::span<const uint8_t> input) {
  if (const auto place = lock::place_named(input)) same(lock::table_name(*place), input);
  if (const auto lease = lock::lease_named(input)) same(lock::lease_name(*lease), input);
  if (const auto count = lock::decode_lease(input)) same(lock::encode_lease(*count), input);
  if (const auto floor = lock::decode_floor(input)) same(lock::encode_floor(*floor), input);
}

const dannan::fuzz::Registration lock_register("lock_register", read_and_check, [] {
  dagda::heads::NodeId author;
  author.bytes.fill(3);
  return std::vector<data::Bytes>{lock::table_name(meta::InodeRef{7, 9}),
                                  lock::table_name({meta::InodeRef{7, 9}, "name"}),
                                  lock::lease_name({1, 2, 3}),
                                  lock::encode_lease(12),
                                  lock::floor_name(),
                                  lock::encode_floor({{author, 12}})};
});

}  // namespace
}  // namespace ath::fuzz
