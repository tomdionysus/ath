//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// A session's requests (ath/client/requests.h): a change sent again is done once, and answered as it was
// the first time; a request that changes nothing is run again; a slot has one request at a time, and its
// next one forgets the last; and a request that waits holds up no slot but its own.

#include <gtest/gtest.h>

#include <utility>
#include <vector>

#include "ath/client/requests.h"

namespace ath::client {
namespace {

using Turn = Requests::Turn;

constexpr uint32_t slot = 3;

Request change(uint64_t number, uint32_t in = slot) { return {number, in, 5000, Unlink{meta::root_ino, "x", {}}}; }
Request look(uint64_t number, uint32_t in = slot) { return {number, in, 5000, Getattr{meta::root_ino}}; }

Response answer(uint64_t number, meta::Error error = meta::Error::none) { return {number, Fault::none, error, {}, Nothing{}}; }

struct RequestsTest : ::testing::Test {
  // Sends note which connection they went by, and the number answered.
  Requests::Send by(int connection) {
    return [this, connection](const Response& response) { sent.emplace_back(connection, response.number); };
  }
  void finish(const Response& response, uint32_t in = slot) {
    const auto send = requests.finish(in, response);
    ASSERT_TRUE(send);
    send(response);
  }

  Requests requests;
  std::vector<std::pair<int, uint64_t>> sent;
};

TEST_F(RequestsTest, ARequestIsRunAndItsAnswerSentOnce) {
  EXPECT_EQ(requests.admit(change(1), by(1)).turn, Turn::run);
  EXPECT_EQ(requests.running(), 1u);
  finish(answer(1));
  EXPECT_EQ(sent, (std::vector<std::pair<int, uint64_t>>{{1, 1}}));
  EXPECT_EQ(requests.running(), 0u);
  EXPECT_FALSE(requests.finish(slot, answer(1)));
}

TEST_F(RequestsTest, AChangeSentAgainWhileUnderWayIsNotRunAgainAndAnswersTheNewConnection) {
  ASSERT_EQ(requests.admit(change(1), by(1)).turn, Turn::run);
  EXPECT_EQ(requests.admit(change(1), by(2)).turn, Turn::running);
  EXPECT_EQ(requests.running(), 1u);
  finish(answer(1));
  EXPECT_EQ(sent, (std::vector<std::pair<int, uint64_t>>{{2, 1}}));
}

TEST_F(RequestsTest, AReadSentAgainWhileUnderWayIsNotRunBesideItself) {
  ASSERT_EQ(requests.admit(look(1), by(1)).turn, Turn::run);
  EXPECT_EQ(requests.admit(look(1), by(2)).turn, Turn::running);
  finish(answer(1));
  EXPECT_EQ(sent, (std::vector<std::pair<int, uint64_t>>{{2, 1}}));
}

TEST_F(RequestsTest, AChangeSentAgainAfterItsAnswerGetsTheFirstAnswer) {
  ASSERT_EQ(requests.admit(change(1), by(1)).turn, Turn::run);
  finish(answer(1, meta::Error::no_entry));
  for (int again = 0; again < 2; ++again) {
    const auto got = requests.admit(change(1), by(2));
    EXPECT_EQ(got.turn, Turn::answered);
    ASSERT_TRUE(got.answer);
    EXPECT_EQ(got.answer->number, 1u);
    EXPECT_EQ(got.answer->error, meta::Error::no_entry);
  }
  EXPECT_EQ(requests.running(), 0u);
}

TEST_F(RequestsTest, AReadSentAgainAfterItsAnswerIsRunAgain) {
  ASSERT_EQ(requests.admit(look(1), by(1)).turn, Turn::run);
  finish(answer(1));
  EXPECT_EQ(requests.admit(look(1), by(2)).turn, Turn::run);
  finish(answer(1));
  EXPECT_EQ(sent, (std::vector<std::pair<int, uint64_t>>{{1, 1}, {2, 1}}));
}

TEST_F(RequestsTest, ARequestOlderThanItsSlotsLastIsNeverRun) {
  ASSERT_EQ(requests.admit(change(1), by(1)).turn, Turn::run);
  finish(answer(1));
  ASSERT_EQ(requests.admit(change(2), by(1)).turn, Turn::run);
  EXPECT_EQ(requests.admit(change(1), by(1)).turn, Turn::past);
  finish(answer(2));
  EXPECT_EQ(requests.admit(change(1), by(1)).turn, Turn::past);
  // Nor one that would only read: its slot says the client is done with it.
  EXPECT_EQ(requests.admit(look(1), by(1)).turn, Turn::past);
  EXPECT_EQ(requests.admit(change(2), by(1)).turn, Turn::answered);
}

TEST_F(RequestsTest, ASlotTakesNoRequestWhileItsLastIsUnderWay) {
  ASSERT_EQ(requests.admit(change(1), by(1)).turn, Turn::run);
  EXPECT_EQ(requests.admit(change(2), by(2)).turn, Turn::busy);
  EXPECT_EQ(requests.running(), 1u);
  finish(answer(1));
  EXPECT_EQ(sent, (std::vector<std::pair<int, uint64_t>>{{1, 1}}));
  EXPECT_EQ(requests.admit(change(2), by(2)).turn, Turn::run);
}

TEST_F(RequestsTest, ARequestThatWaitsHoldsUpNoOtherSlot) {
  const Request waits{1, 0, 0, TakeLock{{lock::Place({12, 13}), {}, 1, {0, 1, lock::Mode::write}}, Waits::for_ever}};
  ASSERT_EQ(requests.admit(waits, by(1)).turn, Turn::run);
  for (uint64_t number = 2; number < 10; ++number) {
    ASSERT_EQ(requests.admit(change(number), by(1)).turn, Turn::run);
    finish(answer(number));
  }
  EXPECT_EQ(requests.running(), 1u);
  EXPECT_EQ(requests.admit(waits, by(2)).turn, Turn::running);
  sent.clear();
  finish(answer(1), 0);
  EXPECT_EQ(sent, (std::vector<std::pair<int, uint64_t>>{{2, 1}}));
}

}  // namespace
}  // namespace ath::client
