//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// A piece is named by the plain SHA-256 of its bytes (invariant 8, decision 13): the adapter gives
// FIPS 180-4's digests for its published vectors, 32 bytes long.

#include <gtest/gtest.h>

#include <string>

#include "ath/adapters/sha256_hash.h"

namespace ath::adapters {
namespace {

std::string hex(const data::Bytes& bytes) {
  static const char digits[] = "0123456789abcdef";
  std::string out;
  for (const uint8_t b : bytes) {
    out.push_back(digits[b >> 4]);
    out.push_back(digits[b & 0x0f]);
  }
  return out;
}

data::Bytes text(const std::string& s) { return data::Bytes(s.begin(), s.end()); }

TEST(Sha256Hash, GivesThePublishedDigests) {
  const Sha256Hash hash;
  EXPECT_EQ(hash.size(), data::piece_name_size);
  EXPECT_EQ(hex(hash.digest(text(""))), "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
  EXPECT_EQ(hex(hash.digest(text("abc"))), "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
  EXPECT_EQ(hex(hash.digest(text("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq"))),
            "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
}

}  // namespace
}  // namespace ath::adapters
