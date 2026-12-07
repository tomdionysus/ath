//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// The metadata port's fake keeps the port's contract (ath/meta/ports.h): an answer is posted to the
// executor given, never made inline; a refusal is a decision, inside a successful Outcome; an engine
// that did not decide (C.5, C.7) answers with a fault and has changed nothing; answers held back
// arrive in the order they were decided.

#include "ath/test/fakes/meta_fakes.h"

#include <gtest/gtest.h>

#include <boost/asio/io_context.hpp>
#include <chrono>
#include <optional>
#include <vector>

namespace ath::test {
namespace {

using dannan::contract::Fault;
using dannan::contract::Outcome;
using meta::Attr;
using meta::Error;
using meta::Reply;
using meta::root_ino;

constexpr dannan::contract::Deadline deadline{std::chrono::seconds(5)};
const meta::Caller alice{1000, 100, {}};
const meta::NewNode file{meta::Type::regular, 0644, 0, {}};

class MetadataFakeTest : public ::testing::Test {
 protected:
  MetadataFakeTest() : fake(wall, meta::Namespace::Root{0, 0, 0777}) {}

  WallFake wall;
  MetadataFake fake;
  boost::asio::io_context io;
};

TEST_F(MetadataFakeTest, AnswersOnTheExecutorNeverInline) {
  std::optional<Outcome<Reply<Attr>>> made;
  fake.make(root_ino, "f", file, alice, deadline, io.get_executor(), [&](Outcome<Reply<Attr>> out) { made = std::move(out); });
  EXPECT_FALSE(made);
  io.run();
  ASSERT_TRUE(made && made->ok());
  ASSERT_TRUE(made->value.ok());
  EXPECT_EQ(made->value.value.uid, alice.uid);
  EXPECT_TRUE(fake.space().has(made->value.value.ino));
  EXPECT_EQ(fake.calls, 1);
}

TEST_F(MetadataFakeTest, ARefusalIsADecision) {
  std::optional<Outcome<Reply<Attr>>> found;
  fake.lookup(root_ino, "none", deadline, io.get_executor(), [&](Outcome<Reply<Attr>> out) { found = std::move(out); });
  io.run();
  ASSERT_TRUE(found && found->ok());
  EXPECT_EQ(found->value.error, Error::no_entry);
}

TEST_F(MetadataFakeTest, AFailedCallChangesNothing) {  // C.5, C.7
  fake.fail_next(Fault::unavailable);
  std::vector<Outcome<Reply<Attr>>> answers;
  const auto keep = [&](Outcome<Reply<Attr>> out) { answers.push_back(std::move(out)); };
  fake.make(root_ino, "f", file, alice, deadline, io.get_executor(), keep);
  fake.lookup(root_ino, "f", deadline, io.get_executor(), keep);
  io.run();
  ASSERT_EQ(answers.size(), 2u);
  EXPECT_EQ(answers[0].fault, Fault::unavailable);
  ASSERT_TRUE(answers[1].ok());
  EXPECT_EQ(answers[1].value.error, Error::no_entry);
  EXPECT_EQ(fake.space().statfs().inodes, 1u);
}

TEST_F(MetadataFakeTest, HeldAnswersArriveInOrderWhenReleased) {
  fake.hold_answers(true);
  std::vector<Error> order;
  const auto keep = [&](Outcome<Reply<Attr>> out) { order.push_back(out.value.error); };
  fake.make(root_ino, "f", file, alice, deadline, io.get_executor(), keep);
  fake.make(root_ino, "f", file, alice, deadline, io.get_executor(), keep);
  io.run();
  EXPECT_TRUE(order.empty());
  EXPECT_EQ(fake.held(), 2u);
  // Decided already: the name exists before any answer is seen.
  EXPECT_EQ(fake.space().lookup(root_ino, "f").error, Error::none);
  fake.hold_answers(false);
  fake.release_answers();
  io.restart();
  io.run();
  EXPECT_EQ(order, (std::vector<Error>{Error::none, Error::exists}));
  EXPECT_EQ(fake.held(), 0u);
}

TEST_F(MetadataFakeTest, StatfsAnswersTheNamespacesUsage) {  // F.1
  std::optional<Outcome<Reply<meta::StatFs>>> usage;
  fake.statfs(deadline, io.get_executor(), [&](Outcome<Reply<meta::StatFs>> out) { usage = std::move(out); });
  io.run();
  ASSERT_TRUE(usage && usage->ok() && usage->value.ok());
  EXPECT_EQ(usage->value.value.inodes, 1u);
  EXPECT_EQ(usage->value.value.max_name, meta::name_max);
}

}  // namespace
}  // namespace ath::test
