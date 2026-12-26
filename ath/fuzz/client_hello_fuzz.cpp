//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// A client's hello and its answer over untrusted bytes: the readers never throw, and what they take, the
// writers give back byte for byte.

#include <algorithm>
#include <stdexcept>
#include <vector>

#include "ath/client/hello.h"
#include "dannan/fuzz/fuzz.h"

namespace ath::fuzz {
namespace {

void read_and_check(std::span<const uint8_t> input) {
  const auto same = [&](const data::Bytes& again) {
    if (!std::equal(again.begin(), again.end(), input.begin(), input.end())) throw std::logic_error("a taken form is not canonical");
  };
  if (const auto hello = client::decode_hello(input)) same(client::encode(*hello));
  if (const auto welcome = client::decode_welcome(input)) same(client::encode(*welcome));
}

const dannan::fuzz::Registration client_hello("client_hello", read_and_check, [] {
  return std::vector<data::Bytes>{client::encode(client::Hello{{{3}}, {1}, {2}}), client::encode(client::Welcomed{client::Welcome::refused, {}}),
                                  client::encode(client::Welcomed{client::Welcome::welcome, "5e1f"})};
});

}  // namespace
}  // namespace ath::fuzz
