//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// The client protocol's messages over untrusted bytes (a client's requests, a store node's answers):
// neither reader ever throws, and a message either takes is canonical: encoding it gives the same bytes.

#include <algorithm>
#include <stdexcept>
#include <vector>

#include "ath/client/message.h"
#include "dannan/fuzz/fuzz.h"

namespace ath::fuzz {
namespace {

void check_canonical(const data::Bytes& again, std::span<const uint8_t> input) {
  if (!std::equal(again.begin(), again.end(), input.begin(), input.end())) throw std::logic_error("a taken message is not canonical");
}

void decode_and_check(std::span<const uint8_t> input) {
  if (const auto request = client::decode_request(input)) check_canonical(client::encode(*request), input);
  if (const auto response = client::decode_response(input)) check_canonical(client::encode(*response), input);
}

const dannan::fuzz::Registration client_message("client_message", decode_and_check, [] {
  dagda::heads::NodeId author;
  author.bytes.fill(3);
  const client::HeadClock clock{{author, 12}};
  const data::PieceRef piece{data::Bytes(data::piece_name_size, 1), data::Bytes(33, 2), 4096};
  const meta::Caller caller{1, 2, {3}};
  std::vector<data::Bytes> out;
  out.push_back(client::encode(client::Request{1, 0, 1000, client::Begin{{4}, clock}}));
  out.push_back(client::encode(client::Request{2, 1, 1000, client::Make{{1, 1}, "name", {meta::Type::symlink, 0777, 0, "to"}, caller}, {{4}}}));
  out.push_back(client::encode(client::Request{3, 2, 1000, client::Write{{5, 6}, 0, piece, 0, 4096, caller, clock}, {{5}}}));
  out.push_back(client::encode(client::Request{4, 3, 1000, client::TakeLock{{lock::Place({5, 6}), {}, 7, {}}, client::Waits::no}, {{6}}}));
  out.push_back(client::encode(client::Response{5, client::Fault::none, meta::Error::none, clock, meta::DirPage{{{"a", {}, 3}}, true}, {{7}}}));
  out.push_back(client::encode(client::Response{6, client::Fault::none, meta::Error::none, clock, data::ExtentRange{4096, {{0, 4096, piece, 0}}}}));
  out.push_back(client::encode(client::Response{7, client::Fault::none, meta::Error::no_entry, clock, client::Nothing{}}));
  const client::ProvenLease under{{8}, {9}};
  out.push_back(client::encode(client::Request{8, 4, 1000, client::TakeOver{lock::Place({5, 6}), {}, 7, under}, {{6}}}));
  out.push_back(client::encode(client::Response{9, client::Fault::none, meta::Error::none, clock, under}));
  out.push_back(client::encode(client::Response{10, client::Fault::none, meta::Error::none, clock, client::TakenOver{under, {{}}}}));
  out.push_back(client::encode(client::Request{11, 5, 1000, client::Seek{{5, 6}, 4096, meta::Seek::hole}, {{5}}}));
  out.push_back(client::encode(client::Response{12, client::Fault::none, meta::Error::none, clock, meta::Sought{8192, true}}));
  return out;
});

}  // namespace
}  // namespace ath::fuzz
