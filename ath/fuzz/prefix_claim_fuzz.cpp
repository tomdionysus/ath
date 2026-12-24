//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// A prefix claim's stored form over untrusted bytes: the reader never throws, and what it takes, the
// writer gives back byte for byte.

#include <algorithm>
#include <stdexcept>
#include <vector>

#include "ath/merged/claim_form.h"
#include "dannan/fuzz/fuzz.h"

namespace ath::fuzz {
namespace {

void read_and_check(std::span<const uint8_t> input) {
  const auto prefix = merged::decode_claimed_prefix(input);
  if (!prefix) return;
  const auto again = merged::encode_claimed_prefix(*prefix);
  if (!std::equal(again.begin(), again.end(), input.begin(), input.end())) throw std::logic_error("a taken form is not canonical");
}

const dannan::fuzz::Registration prefix_claim("prefix_claim", read_and_check, [] {
  return std::vector<data::Bytes>{merged::encode_claimed_prefix(1), merged::encode_claimed_prefix(merged::prefix_max)};
});

}  // namespace
}  // namespace ath::fuzz
