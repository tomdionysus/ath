//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// The piece store on Dagda's objects, on a real Dagda cluster of one (two where a case needs a peer;
// Dagda's own fixture). From
// the PieceStore port (ath/data/ports.h): a put stores the bytes as one object and answers its id,
// the same id for the same bytes, once one node has them (M.4); a get answers the range asked for, not_found for an object no node
// holds and invalid for a range past its end. A piece holds at least one byte, and control work
// moves no data (law 1). Every answer is posted to the caller's executor, never made inline (the
// executor rule), refusals known at once included.

#include <gtest/gtest.h>

#include <atomic>
#include <boost/asio/executor_work_guard.hpp>
#include <boost/asio/io_context.hpp>
#include <chrono>
#include <cstdint>
#include <future>
#include <memory>
#include <string>
#include <thread>

#include "ath/adapters/object_piece_store.h"
#include "dagda/store/object_id.h"
#include "dagda/test/fixtures/cluster.h"

namespace ath::adapters {
namespace {

using dannan::contract::Fault;
using dannan::contract::Outcome;
using dannan::sched::WorkClass;

constexpr std::chrono::milliseconds kDeadline{10000};

data::Bytes text(const std::string& s) { return data::Bytes(s.begin(), s.end()); }

// The caller's side: its own executor, on its own thread, so an answer made inline is told apart
// from one posted.
class Caller {
 public:
  Caller() : _thread([this] { _io.run(); }) {}
  ~Caller() {
    _work.reset();
    _thread.join();
  }

  struct Answer {
    Outcome<data::Bytes> outcome;
    bool posted = false;       // Arrived on the caller's executor's thread.
    bool inline_call = false;  // Arrived on the calling thread, inside the call.
  };

  // Runs `call` with the caller's executor and a done, and waits for the one answer. An answer made
  // inline runs on the calling thread; a flag set after the call returns would race a posted answer
  // that the caller's thread runs first.
  template <class Call>
  Answer await(Call call) {
    auto promise = std::make_shared<std::promise<Answer>>();
    const auto io_thread = _thread.get_id();
    const auto calling_thread = std::this_thread::get_id();
    call(_io.get_executor(), [promise, io_thread, calling_thread](Outcome<data::Bytes> outcome) {
      const auto here = std::this_thread::get_id();
      promise->set_value(Answer{std::move(outcome), here == io_thread, here == calling_thread});
    });
    auto future = promise->get_future();
    EXPECT_EQ(future.wait_for(kDeadline + std::chrono::seconds(5)), std::future_status::ready) << "no answer by the deadline";
    return future.get();
  }

 private:
  boost::asio::io_context _io;
  boost::asio::executor_work_guard<boost::asio::io_context::executor_type> _work{_io.get_executor()};
  std::thread _thread;
};

class ObjectPieceStoreTest : public ::testing::Test {
 protected:
  // The cluster's size: one node, a cluster of one, unless a case needs a peer.
  virtual size_t nodes() const { return 1; }

  void SetUp() override {
    for (size_t i = 0; i < nodes(); ++i) _cluster.add("n" + std::to_string(i));
    _cluster.start_all();
    ASSERT_TRUE(_cluster.converged());
    _store = std::make_unique<ObjectPieceStore>(_cluster[0].api().objects());
  }

  Caller::Answer put(data::Bytes bytes, WorkClass work = WorkClass::foreground, std::chrono::milliseconds deadline = kDeadline) {
    return _caller.await([&](auto executor, auto done) { _store->put(std::move(bytes), work, deadline, executor, std::move(done)); });
  }
  Caller::Answer get(const data::Bytes& object, uint64_t offset, uint64_t length, WorkClass work = WorkClass::foreground,
                     std::chrono::milliseconds deadline = kDeadline) {
    return _caller.await([&](auto executor, auto done) { _store->get({2, 1, 0}, object, offset, length, work, deadline, executor, std::move(done)); });
  }

  dagda::test::Cluster _cluster;
  Caller _caller;
  std::unique_ptr<ObjectPieceStore> _store;
};

TEST_F(ObjectPieceStoreTest, APutPieceReadsBackWholeAndInPart) {
  const auto stored = put(text("the quick brown fox"));
  ASSERT_TRUE(stored.outcome.ok()) << stored.outcome.message;
  EXPECT_TRUE(stored.posted);
  EXPECT_FALSE(stored.inline_call);

  const auto whole = get(stored.outcome.value, 0, 19);
  ASSERT_TRUE(whole.outcome.ok()) << whole.outcome.message;
  EXPECT_EQ(whole.outcome.value, text("the quick brown fox"));
  EXPECT_TRUE(whole.posted);

  const auto part = get(stored.outcome.value, 4, 5);
  ASSERT_TRUE(part.outcome.ok()) << part.outcome.message;
  EXPECT_EQ(part.outcome.value, text("quick"));

  const auto empty_range = get(stored.outcome.value, 19, 0);
  ASSERT_TRUE(empty_range.outcome.ok()) << empty_range.outcome.message;
  EXPECT_TRUE(empty_range.outcome.value.empty());
}

TEST_F(ObjectPieceStoreTest, TheSameBytesGetTheSameIdAndTheIdIsDagdas) {
  const auto first = put(text("one piece"));
  const auto again = put(text("one piece"), WorkClass::loader);
  const auto other = put(text("another piece"));
  ASSERT_TRUE(first.outcome.ok() && again.outcome.ok() && other.outcome.ok());
  EXPECT_EQ(first.outcome.value, again.outcome.value);
  EXPECT_NE(first.outcome.value, other.outcome.value);
  const auto id = dagda::store::object_id(text("one piece"));
  EXPECT_EQ(first.outcome.value, data::Bytes(id.bytes.begin(), id.bytes.end()));
  EXPECT_LE(first.outcome.value.size(), data::max_object_id_size);
}

TEST_F(ObjectPieceStoreTest, ARangePastThePiecesEndIsInvalid) {
  const auto stored = put(text("short"));
  ASSERT_TRUE(stored.outcome.ok()) << stored.outcome.message;
  EXPECT_EQ(get(stored.outcome.value, 0, 6).outcome.fault, Fault::invalid);
  EXPECT_EQ(get(stored.outcome.value, 6, 0).outcome.fault, Fault::invalid);
  EXPECT_EQ(get(stored.outcome.value, 3, UINT64_MAX).outcome.fault, Fault::invalid);
}

// Dagda says not found only once a peer was asked and every one said so; a lone node asks none, so
// this case runs on two (told to Dagda: a cluster of one never answers not found).
class ObjectPieceStorePairTest : public ObjectPieceStoreTest {
 protected:
  size_t nodes() const override { return 2; }
};

TEST_F(ObjectPieceStorePairTest, AnObjectNoNodeHoldsIsNotFound) {
  const auto id = dagda::store::object_id(text("never stored"));
  const auto answer = get(data::Bytes(id.bytes.begin(), id.bytes.end()), 0, 1);
  EXPECT_EQ(answer.outcome.fault, Fault::not_found) << answer.outcome.message;
  EXPECT_TRUE(answer.posted);
}

TEST_F(ObjectPieceStorePairTest, APutIsAnsweredOnceOneNodeHasIt) {  // M.4
  _cluster[1].stop();
  const auto stored = put(text("alone"));
  ASSERT_TRUE(stored.outcome.ok()) << stored.outcome.message;
  EXPECT_EQ(get(stored.outcome.value, 0, 5).outcome.value, text("alone"));
}

TEST_F(ObjectPieceStoreTest, RefusalsKnownAtOnceArePostedNotInline) {
  const auto expect_refused = [](const Caller::Answer& answer) {
    EXPECT_EQ(answer.outcome.fault, Fault::invalid) << answer.outcome.message;
    EXPECT_TRUE(answer.posted);
    EXPECT_FALSE(answer.inline_call);
  };
  expect_refused(put({}));
  expect_refused(put(text("data"), WorkClass::control));
  expect_refused(put(text("data"), WorkClass::foreground, std::chrono::milliseconds(0)));

  const auto stored = put(text("held"));
  ASSERT_TRUE(stored.outcome.ok()) << stored.outcome.message;
  expect_refused(get(stored.outcome.value, 0, 1, WorkClass::control));
  expect_refused(get(stored.outcome.value, 0, 1, WorkClass::foreground, std::chrono::milliseconds(0)));
  // An id not of Dagda's form: a nine-byte one, as the fake gives.
  expect_refused(get(data::Bytes(9, 0xa7), 0, 1));
}

}  // namespace
}  // namespace ath::adapters
