//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// The data layer's fakes keep the ports' contract (ath/data/ports.h), so tests over them prove
// something: an answer is posted to the executor, never made inline; storing the same bytes gives
// the same id; a read past a piece's end is invalid and of an unknown id not_found; the hash is
// deterministic and of the real one's size.

#include "ath/test/fakes/data_fakes.h"

#include <gtest/gtest.h>

#include <boost/asio/io_context.hpp>
#include <chrono>
#include <optional>

namespace ath::test {
namespace {

using dannan::sched::WorkClass;
constexpr dannan::contract::Deadline deadline{std::chrono::seconds(5)};
// The fake holds objects, not files: any place does.
constexpr data::FilePlace place{2, 1, 0};

TEST(PieceStoreFake, AnswersOnTheExecutorNeverInline) {
  boost::asio::io_context io;
  PieceStoreFake store;
  std::optional<Outcome<Bytes>> put;
  store.put(Bytes{1, 2, 3, 4}, WorkClass::foreground, deadline, io.get_executor(), [&](Outcome<Bytes> out) { put = std::move(out); });
  EXPECT_FALSE(put);
  io.run();
  ASSERT_TRUE(put && put->ok());
  EXPECT_EQ(store.last_work, WorkClass::foreground);

  std::optional<Outcome<Bytes>> got;
  io.restart();
  store.get(place, put->value, 1, 2, WorkClass::loader, deadline, io.get_executor(), [&](Outcome<Bytes> out) { got = std::move(out); });
  EXPECT_FALSE(got);
  io.run();
  ASSERT_TRUE(got && got->ok());
  EXPECT_EQ(got->value, (Bytes{2, 3}));
}

TEST(PieceStoreFake, KeepsTheStoreContract) {
  boost::asio::io_context io;
  PieceStoreFake store;
  std::vector<Outcome<Bytes>> answers;
  const auto keep = [&](Outcome<Bytes> out) { answers.push_back(std::move(out)); };
  store.put(Bytes{9, 9}, WorkClass::foreground, deadline, io.get_executor(), keep);
  store.put(Bytes{9, 9}, WorkClass::foreground, deadline, io.get_executor(), keep);
  store.put(Bytes{}, WorkClass::foreground, deadline, io.get_executor(), keep);
  io.run();
  ASSERT_EQ(answers.size(), 3u);
  EXPECT_EQ(answers[0].value, answers[1].value);
  EXPECT_NE(answers[0].value.size(), data::piece_name_size);
  EXPECT_EQ(answers[2].fault, Fault::invalid);
  EXPECT_EQ(store.objects(), 1u);

  answers.clear();
  io.restart();
  store.get(place, Bytes{0xff}, 0, 1, WorkClass::foreground, deadline, io.get_executor(), keep);
  io.run();
  ASSERT_EQ(answers.size(), 1u);
  EXPECT_EQ(answers[0].fault, Fault::not_found);
}

TEST(PieceStoreFake, FailsAndHoldsOnRequest) {
  boost::asio::io_context io;
  PieceStoreFake store;
  std::vector<Outcome<Bytes>> answers;
  const auto keep = [&](Outcome<Bytes> out) { answers.push_back(std::move(out)); };
  store.fail_next(Fault::unavailable);
  store.put(Bytes{1}, WorkClass::foreground, deadline, io.get_executor(), keep);
  store.hold(true);
  store.put(Bytes{1}, WorkClass::foreground, deadline, io.get_executor(), keep);
  io.run();
  ASSERT_EQ(answers.size(), 1u);
  EXPECT_EQ(answers[0].fault, Fault::unavailable);
  EXPECT_EQ(store.held(), 1u);
  store.release();
  io.restart();
  io.run();
  ASSERT_EQ(answers.size(), 2u);
  EXPECT_TRUE(answers[1].ok());
}

TEST(PieceStoreFake, ARangePastThePieceIsInvalid) {
  boost::asio::io_context io;
  PieceStoreFake store;
  std::vector<Outcome<Bytes>> answers;
  const auto keep = [&](Outcome<Bytes> out) { answers.push_back(std::move(out)); };
  store.put(Bytes{1, 2, 3}, WorkClass::foreground, deadline, io.get_executor(), keep);
  io.run();
  io.restart();
  store.get(place, answers[0].value, 2, 2, WorkClass::foreground, deadline, io.get_executor(), keep);
  store.get(place, answers[0].value, 4, 0, WorkClass::foreground, deadline, io.get_executor(), keep);
  io.run();
  ASSERT_EQ(answers.size(), 3u);
  EXPECT_EQ(answers[1].fault, Fault::invalid);
  EXPECT_EQ(answers[2].fault, Fault::invalid);
}

TEST(HashFake, IsDeterministicAndOfTheRealSize) {
  const HashFake hash;
  const Bytes a{1, 2, 3};
  EXPECT_EQ(hash.digest(a).size(), data::piece_name_size);
  EXPECT_EQ(hash.digest(a), hash.digest(a));
  EXPECT_NE(hash.digest(a), hash.digest(Bytes{1, 2, 4}));
}

}  // namespace
}  // namespace ath::test
