//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// The act that makes a volume (ath/node/create.h). What it proves, from decision 109 and the cluster
// design's 4.1 and R20:
//
//   A volume is its entry, then this node's mark, then its first head, and is answered once the head is durable.
//   A name borne by a volume this node knows, or being made here, is refused; one that has ended frees it.
//   A making cut short answers the identity, and is finished with it: here, under its name, and nowhere
//   else, since a second founding would give two nodes one prefix.

#include <gtest/gtest.h>

#include <algorithm>
#include <boost/asio/io_context.hpp>
#include <chrono>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "ath/node/create.h"
#include "ath/test/fakes/volume_fakes.h"

namespace ath::node {
namespace {

namespace contract = dannan::contract;
using contract::Fault;
using test::FakeUnfinished;
using volume::Entry;
using volume::State;
using volume::VolumeId;

constexpr contract::Deadline soon = std::chrono::seconds(5);

VolumeId id(uint8_t tag) {
  VolumeId out;
  out.bytes.fill(tag);
  return out;
}

// Holds each founding until the test answers it.
struct FakeFounder : Founder {
  struct Asked {
    VolumeId id;
    Making making;
    bool marked;
    contract::Executor executor;
    Done done;
  };

  explicit FakeFounder(const Unfinished& marks) : unfinished(marks) {}

  void found(const VolumeId& which, const Making& making, contract::Deadline, contract::Executor executor, Done done) override {
    asked.push_back({which, making, unfinished.holds(which), std::move(executor), std::move(done)});
  }
  void answer(contract::Outcome<> outcome) {
    auto held = std::exchange(asked, {});
    for (auto& one : held) contract::answer_now(one.executor, std::move(one.done), outcome);
  }

  const Unfinished& unfinished;
  std::vector<Asked> asked;
};

class NodeCreate : public ::testing::Test {
 protected:
  using Answer = contract::Outcome<Entry>;

  static Making named(std::string name, std::optional<VolumeId> finishing) {
    Making out;
    out.name = std::move(name);
    out.id = finishing;
    return out;
  }
  // The answer, filled in when it comes.
  std::shared_ptr<std::optional<Answer>> create(const std::string& name, std::optional<VolumeId> finishing = std::nullopt) {
    auto out = std::make_shared<std::optional<Answer>>();
    act.create(named(name, finishing), soon, io.get_executor(), [out](Answer answer) { *out = std::move(answer); });
    return out;
  }
  void run() {
    io.restart();
    io.run();
  }

  boost::asio::io_context io;
  test::FakeCatalogue catalogue;
  FakeUnfinished unfinished;
  FakeFounder founder{unfinished};
  Create act{catalogue, unfinished, founder};
};

TEST_F(NodeCreate, IsTheEntryThenTheMarkThenTheHead) {
  const auto answer = create("apt");
  run();
  ASSERT_EQ(catalogue.entries.size(), 1u);
  ASSERT_EQ(founder.asked.size(), 1u);
  EXPECT_EQ(founder.asked[0].id, catalogue.entries[0].id);
  EXPECT_EQ(founder.asked[0].making.name, "apt");
  EXPECT_TRUE(founder.asked[0].marked);
  EXPECT_FALSE(*answer) << "answered before the head was durable";

  founder.answer(contract::Outcome<>::success());
  run();
  ASSERT_TRUE(*answer);
  EXPECT_TRUE((*answer)->ok()) << (*answer)->message;
  EXPECT_EQ((*answer)->value, catalogue.entries[0]);
  EXPECT_TRUE(unfinished.marks.empty());
}

TEST_F(NodeCreate, ANameBorneByAVolumeKnownHereIsRefusedAndTheVolumeNamed) {
  catalogue.entries = {{id(1), "apt", State::to_be}};
  const auto answer = create("apt");
  run();
  ASSERT_TRUE(*answer);
  EXPECT_EQ((*answer)->fault, Fault::duplicate);
  EXPECT_EQ((*answer)->value.id, id(1));
  EXPECT_NE((*answer)->message.find(to_string(id(1))), std::string::npos) << (*answer)->message;
  EXPECT_EQ(catalogue.entries.size(), 1u);
}

TEST_F(NodeCreate, TheNameOfAVolumeThatHasEndedIsFree) {
  catalogue.entries = {{id(1), "apt", State::ended}};
  const auto answer = create("apt");
  run();
  founder.answer(contract::Outcome<>::success());
  run();
  ASSERT_TRUE(*answer);
  EXPECT_TRUE((*answer)->ok()) << (*answer)->message;
}

TEST_F(NodeCreate, OfTwoActsAtOnceUnderOneNameTheSecondIsRefused) {
  const auto first = create("apt");
  const auto second = create("apt");
  run();
  ASSERT_TRUE(*second);
  EXPECT_EQ((*second)->fault, Fault::duplicate);
  EXPECT_EQ(catalogue.entries.size(), 1u);
  founder.answer(contract::Outcome<>::success());
  run();
  ASSERT_TRUE(*first);
  EXPECT_TRUE((*first)->ok());
}

TEST_F(NodeCreate, AnEntryThatCouldNotBeMadeFoundsNothingAndFreesTheName) {
  catalogue.refuse = Fault::unavailable;
  const auto answer = create("apt");
  run();
  ASSERT_TRUE(*answer);
  EXPECT_EQ((*answer)->fault, Fault::unavailable);
  EXPECT_TRUE(founder.asked.empty());

  catalogue.refuse = Fault::none;
  create("apt");
  run();
  EXPECT_EQ(founder.asked.size(), 1u);
}

TEST_F(NodeCreate, WithoutItsMarkNothingIsFounded) {
  unfinished.disk = false;
  const auto answer = create("apt");
  run();
  ASSERT_TRUE(*answer);
  EXPECT_EQ((*answer)->fault, Fault::failed);
  ASSERT_EQ(catalogue.entries.size(), 1u);
  EXPECT_EQ((*answer)->value.id, catalogue.entries[0].id);
  EXPECT_TRUE(founder.asked.empty());
}

TEST_F(NodeCreate, AMakingCutShortAnswersTheIdentityAndIsFinishedWithIt) {
  const auto cut = create("apt");
  run();
  founder.answer(contract::Outcome<>::failure(Fault::timed_out, "the head was not durable in time"));
  run();
  ASSERT_TRUE(*cut);
  EXPECT_EQ((*cut)->fault, Fault::timed_out);
  ASSERT_EQ(catalogue.entries.size(), 1u);
  const auto made = catalogue.entries[0].id;
  EXPECT_EQ((*cut)->value.id, made);

  const auto finished = create("apt", made);
  run();
  ASSERT_EQ(founder.asked.size(), 1u);
  EXPECT_EQ(founder.asked[0].id, made);
  founder.answer(contract::Outcome<>::success());
  run();
  ASSERT_TRUE(*finished);
  EXPECT_TRUE((*finished)->ok()) << (*finished)->message;
  EXPECT_EQ(catalogue.entries.size(), 1u);
  EXPECT_TRUE(unfinished.marks.empty());
}

TEST_F(NodeCreate, OnlyTheNodeThatWasMakingAVolumeFinishesIt) {
  catalogue.entries = {{id(1), "apt", State::decided}};
  const auto answer = create("apt", id(1));
  run();
  ASSERT_TRUE(*answer);
  EXPECT_EQ((*answer)->fault, Fault::refused);
  EXPECT_TRUE(founder.asked.empty());
}

TEST_F(NodeCreate, AVolumeUnknownEndedOrOfAnotherNameIsNotFinished) {
  catalogue.entries = {{id(1), "apt", State::ended}, {id(2), "home", State::to_be}};
  unfinished.marks = {id(1), id(2), id(3)};
  const auto ended = create("apt", id(1));
  run();
  const auto other_name = create("apt", id(2));
  run();
  const auto unknown = create("apt", id(3));
  run();
  ASSERT_TRUE(*ended && *other_name && *unknown);
  EXPECT_EQ((*ended)->fault, Fault::refused);
  EXPECT_EQ((*other_name)->fault, Fault::refused);
  // Its entry may only not have come yet.
  EXPECT_EQ((*unknown)->fault, Fault::unavailable);
  EXPECT_TRUE(founder.asked.empty());
}

}  // namespace
}  // namespace ath::node
