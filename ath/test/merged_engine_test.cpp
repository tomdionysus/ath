//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// The merged engine (ath/merged/engine.h) over a fake of its heads. What it proves:
//
//   Decision 29  founding gives the founders prefixes 1..N in NodeId order, a root and no counter,
//                the same head from the same configuration; a node with no prefix makes nothing.
//   Decision 48  a node that founded nothing claims the prefix after the highest before its first
//                make, once, and a policy commit puts it in the head; a failed claim makes nothing
//                and the next make claims again; Joining leaves genesis and a head that already
//                gives it a prefix alone, and refuses a prefix another node holds.
//   Decision 64  a make whose every draw under the node's newest prefix is held claims one more
//                prefix, once, and numbers under it; with every prefix spent it answers no_space,
//                and with no majority read_only, the next full make asking again; a claim not yet
//                in the head is not claimed again.
//   Decision 45  founding writes the volume's record, refusing one out of its bounds, and the
//                engine reads it back; a head without one answers no_entry.
//   M.1          a change is answered once it is committed here, and this node's reads see it.
//   The port     a refusal commits nothing; a space that throws answers unavailable; an answer is
//                posted, never inline; a deadline that passes first answers timed_out, and work
//                not yet started is not started.
//   K.9          a file whose last name goes while held here keeps working, with no names, until
//                its last hold goes; a hold of nothing is stale, a release of none invalid; the
//                holds are bounded; end_session drops a session's holds. It keeps all its content:
//                extents past the record's bound and extended attributes with it.
//   Decision 88  a write sent again goes only over what its writer had seen; on a file kept past its
//                last name, where a change since cannot be told from one seen, it is io.
//   Decision 71  an append goes at the end, and its later pieces give the group it answered; one asked
//                again after its answer was lost is laid once, whether it had landed, was running or
//                was never started; one whose answer came is forgotten; a group the engine never gave
//                is invalid.

#include <gtest/gtest.h>

#include <boost/asio/io_context.hpp>
#include <chrono>
#include <functional>
#include <optional>
#include <vector>

#include "ath/merged/engine.h"
#include "ath/test/fakes/merged_fakes.h"
#include "ath/test/fakes/meta_fakes.h"

namespace ath::merged {
namespace {

using dagda::heads::MemoryTreeNodeStore;
using dannan::contract::Fault;
using dannan::contract::Nothing;
using dannan::contract::Outcome;
using meta::Attr;
using meta::Caller;
using meta::Error;
using meta::NewNode;
using meta::Reply;
using meta::root_ino;
using meta::Type;

NodeId node(uint8_t tag) {
  NodeId out;
  out.bytes.fill(tag);
  return out;
}

data::PieceRef piece(uint8_t tag, uint64_t size) {
  data::PieceRef out;
  out.name = Bytes(data::piece_name_size, tag);
  out.object = Bytes(object_id_size, tag);
  out.size = size;
  return out;
}

NewNode regular(uint32_t mode = 0644) { return NewNode{Type::regular, mode, 0, {}}; }

const Caller owner{501, 20, {}};
constexpr std::chrono::milliseconds deadline{1000};

class MergedEngineTest : public ::testing::Test {
 protected:
  MergedEngineTest()
      : heads(store, founding(tree, store, {node(3), node(1), node(2)}, Edit::Root{0, 0, 0777}, Volume{1 << 20}, 1'000'000'000), node(1), node(101), wall),
        engine(tree, heads, joining, draws.draw(), work.get_executor(), schedule, wall, Engine::Limits{4}) {
    heads.reconfigure_with([this](const dagda::heads::State& head) { return joining.reconfigure(head); });
  }

  // The next make's draws all find held numbers under the newest prefix, the first being `held`.
  void fill_draws(uint64_t held) {
    for (unsigned i = 0; i < Edit::draws_max; ++i) draws.line_up({held});
  }

  // Calls `call` with the caller's executor and an answer that keeps what it is given, runs the
  // work and then the answer, and returns it.
  template <typename T, typename Call>
  Outcome<Reply<T>> ask(Call call) {
    std::optional<Outcome<Reply<T>>> got;
    call(caller.get_executor(), [&](Outcome<Reply<T>> answer) { got = std::move(answer); });
    // Posted, never inline.
    EXPECT_FALSE(got.has_value());
    drain();
    EXPECT_TRUE(got.has_value());
    return got ? *got : Outcome<Reply<T>>::failure(Fault::failed, "not answered");
  }

  void drain() {
    work.run();
    work.restart();
    caller.run();
    caller.restart();
  }

  Reply<Attr> getattr(meta::Ino ino) {
    return ask<Attr>([&](auto executor, auto done) { engine.getattr(ino, deadline, executor, done); }).value;
  }
  Reply<Attr> make(meta::Ino parent, const std::string& name) {
    return ask<Attr>([&](auto executor, auto done) { engine.make(parent, name, regular(), owner, deadline, executor, done); }).value;
  }
  Reply<Nothing> unlink(meta::Ino parent, const std::string& name) {
    return ask<Nothing>([&](auto executor, auto done) { engine.unlink(parent, name, owner, deadline, executor, done); }).value;
  }
  Reply<Nothing> hold(meta::Ino ino, meta::SessionId session) {
    return ask<Nothing>([&](auto executor, auto done) { engine.hold(ino, session, deadline, executor, done); }).value;
  }
  Reply<Nothing> release(meta::Ino ino, meta::SessionId session) {
    return ask<Nothing>([&](auto executor, auto done) { engine.release(ino, session, deadline, executor, done); }).value;
  }

  const Values values;
  const Tree tree{values, tree_form()};
  MemoryTreeNodeStore store;
  test::WallFake wall;
  boost::asio::io_context work;
  boost::asio::io_context caller;
  std::vector<std::function<void()>> timers;
  const dannan::contract::Schedule schedule = [this](std::chrono::milliseconds, std::function<void()> task) { timers.push_back(std::move(task)); };
  // The agreement's prefixes; this node, node(1), is a founder and claims only when its prefix is full.
  test::PrefixRegister prefixes;
  test::PrefixClaimFake claim{prefixes, node(1)};
  Joining joining{node(1), claim};
  test::DrawFake draws{42};
  test::HeadsFake heads;
  Engine engine;
};

TEST_F(MergedEngineTest, FoundingGivesPrefixesInNodeIdOrderAndOneHead) {
  const auto state = heads.head();
  const Head& head = Codec::head_of(state);
  EXPECT_EQ(head.floor, 1u);
  EXPECT_EQ(head.prefixes.size(), 3u);
  EXPECT_EQ(head.prefixes.at(1), node(1));
  EXPECT_EQ(head.prefixes.at(2), node(2));
  EXPECT_EQ(head.prefixes.at(3), node(3));
  // The same configuration, in any order, is the same head.
  MemoryTreeNodeStore other;
  const auto again = founding(tree, other, {node(2), node(3), node(1)}, Edit::Root{0, 0, 0777}, Volume{1 << 20}, 1'000'000'000);
  EXPECT_EQ(Codec::head_of(again), head);

  const Reply<Attr> root = getattr(root_ino);
  ASSERT_TRUE(root.ok());
  EXPECT_EQ(root.value.type, Type::directory);
  EXPECT_EQ(root.value.mode, 0777u);
  EXPECT_EQ(root.value.mtime, 1'000'000'000);
}

TEST_F(MergedEngineTest, AReadNotedCommitsOnlyWhenItMovesTheAtime) {  // M.19, T.6
  const auto note = [&](meta::Ino ino) { return ask<Nothing>([&](auto executor, auto done) { engine.note_read(ino, deadline, executor, done); }).value; };
  const Reply<Attr> made = make(root_ino, "f");
  ASSERT_TRUE(made.ok());
  const meta::Ino f = made.value.ino;
  wall.advance_us(1000);
  ASSERT_TRUE(note(f).ok());
  Attr moved = made.value;
  moved.atime = getattr(f).value.atime;
  EXPECT_GT(moved.atime, made.value.atime);
  EXPECT_EQ(getattr(f).value, moved);

  const auto head = heads.head();
  wall.advance_us(1000);
  EXPECT_TRUE(note(f).ok());
  EXPECT_EQ(heads.head(), head) << "a read that moves nothing was committed";
  EXPECT_EQ(note(f + 1000).error, Error::stale);
}

TEST_F(MergedEngineTest, AReadOfAFileRemovedWhileOpenIsNoted) {  // M.19, U.3
  const meta::Ino f = make(root_ino, "f").value.ino;
  ASSERT_TRUE(hold(f, 1).ok());
  ASSERT_TRUE(unlink(root_ino, "f").ok());
  const int64_t before = getattr(f).value.atime;
  wall.advance_us(1000);
  ASSERT_TRUE(ask<Nothing>([&](auto executor, auto done) { engine.note_read(f, deadline, executor, done); }).value.ok());
  EXPECT_GT(getattr(f).value.atime, before);
}

TEST_F(MergedEngineTest, FoundingRefusesABadFounderSet) {
  MemoryTreeNodeStore other;
  EXPECT_THROW(founding(tree, other, {}, Edit::Root{}, Volume{1 << 20}, 0), std::invalid_argument);
  EXPECT_THROW(founding(tree, other, {node(1), node(1)}, Edit::Root{}, Volume{1 << 20}, 0), std::invalid_argument);
}

TEST_F(MergedEngineTest, FoundingWritesTheVolumeRecordAndTheEngineReadsIt) {
  const auto got = ask<Volume>([&](auto executor, auto done) { engine.volume(deadline, executor, done); });
  ASSERT_TRUE(got.ok());
  ASSERT_TRUE(got.value.ok()) << meta::error_name(got.value.error);
  EXPECT_EQ(got.value.value.extent_size, uint64_t{1} << 20);
  // Another size is another head: nodes configured apart found two volumes.
  MemoryTreeNodeStore other;
  const auto small = founding(tree, other, {node(1), node(2), node(3)}, Edit::Root{0, 0, 0777}, Volume{64 << 10}, 1'000'000'000);
  EXPECT_NE(Codec::head_of(small).root, Codec::head_of(heads.head()).root);
  // A size out of its bounds founds nothing.
  EXPECT_THROW(founding(tree, other, {node(1)}, Edit::Root{}, Volume{0}, 0), std::invalid_argument);
  EXPECT_THROW(founding(tree, other, {node(1)}, Edit::Root{}, Volume{3 << 20}, 0), std::invalid_argument);
}

TEST_F(MergedEngineTest, AHeadWithoutAVolumeRecordAnswersNoEntry) {
  MemoryTreeNodeStore bare_store;
  Edit made(tree, std::nullopt, bare_store, Stamp{1, NodeId{}, dagda::heads::Dot{}}, 0, nullptr);
  ASSERT_TRUE(made.found(Edit::Root{0, 0, 0777}).ok());
  Head head;
  head.root = tree.update(tree.build({}, bare_store), bare_store, made.changes());
  head.prefixes[1] = node(1);
  test::HeadsFake bare(bare_store, std::make_shared<const Head>(std::move(head)), node(1), node(101), wall);
  Engine without(tree, bare, joining, draws.draw(), work.get_executor(), schedule, wall, Engine::Limits{4});
  const auto got = ask<Volume>([&](auto executor, auto done) { without.volume(deadline, executor, done); });
  ASSERT_TRUE(got.ok());
  EXPECT_EQ(got.value.error, Error::no_entry);
}

TEST_F(MergedEngineTest, ACapabilityIsIssuedReadAndRevokedHere) {  // M.41
  const CapabilityKey id{1};
  const auto held = [&] { return ask<CapabilityEntry>([&](auto executor, auto done) { engine.capability(id, deadline, executor, done); }).value; };
  EXPECT_EQ(held().error, Error::no_entry);
  CapabilityEntry entry;
  entry.root = meta::InodeRef(root_ino, getattr(root_ino).value.generation);
  entry.expires_ms = 5000;
  EXPECT_TRUE(ask<Nothing>([&](auto executor, auto done) { engine.issue_capability(id, entry, deadline, executor, done); }).value.ok());
  EXPECT_EQ(heads.commits(), 1u);
  ASSERT_TRUE(held().ok());
  // The commit's own change, which this head's clock covers.
  EXPECT_TRUE(dagda::heads::clock_covers(Codec::head_of(heads.head()).clock, held().value.issued.dot));
  EXPECT_NE(held().value.issued, Stamp{});
  EXPECT_FALSE(held().value.revoked);
  EXPECT_TRUE(ask<Nothing>([&](auto executor, auto done) { engine.revoke_capability(id, deadline, executor, done); }).value.ok());
  EXPECT_TRUE(held().value.revoked);
}

TEST_F(MergedEngineTest, AChangeIsCommittedHereAndReadHere) {
  draws.line_up({7});
  const Reply<Attr> made = make(root_ino, "f");
  ASSERT_TRUE(made.ok()) << meta::error_name(made.error);
  // Numbered under this node's prefix by the engine's draw (decision 50).
  EXPECT_EQ(made.value.ino, make_ino(1, 7));
  EXPECT_EQ(heads.commits(), 1u);

  const auto found = ask<Attr>([&](auto executor, auto done) { engine.lookup(root_ino, "f", deadline, executor, done); });
  ASSERT_TRUE(found.ok());
  ASSERT_TRUE(found.value.ok());
  EXPECT_EQ(found.value.value, made.value);

  const auto page = ask<meta::DirPage>([&](auto executor, auto done) { engine.readdir(root_ino, 0, 10, deadline, executor, done); });
  ASSERT_TRUE(page.value.ok());
  // L.1: the listing holds . and .. besides the entry.
  ASSERT_EQ(page.value.value.entries.size(), 3u);
  EXPECT_EQ(page.value.value.entries[0].name, ".");
  EXPECT_EQ(page.value.value.entries[1].name, "..");
  EXPECT_EQ(page.value.value.entries[2].name, "f");

  const auto usage = ask<meta::StatFs>([&](auto executor, auto done) { engine.statfs(deadline, executor, done); });
  ASSERT_TRUE(usage.value.ok());
  EXPECT_EQ(usage.value.value.inodes, 2u);
}

// Decision 50: a made file's counter is drawn; a draw of 0, of a number kept clear at the top, or of
// one the tree holds is drawn again.
TEST_F(MergedEngineTest, AMakeDrawsAgainPastAHeldOrUnusableNumber) {
  draws.line_up({7});
  ASSERT_EQ(make(root_ino, "f").value.ino, make_ino(1, 7));
  draws.line_up({7, 0, ino_counter_max, make_ino(9, 7), 8});
  const Reply<Attr> again = make(root_ino, "g");
  ASSERT_TRUE(again.ok()) << meta::error_name(again.error);
  EXPECT_EQ(again.value.ino, make_ino(1, 8));
  EXPECT_EQ(draws.draws(), 6u);
  // Only the low 40 bits of a draw are used.
  draws.line_up({make_ino(9, 11)});
  EXPECT_EQ(make(root_ino, "h").value.ino, make_ino(1, 11));
}

// The draws are bounded: a make that finds every draw held, with every prefix spent (decision 64),
// answers no_space and commits nothing.
TEST_F(MergedEngineTest, AMakeWhoseEveryDrawIsHeldAnswersNoSpace) {
  draws.line_up({7});
  ASSERT_TRUE(make(root_ino, "f").ok());
  prefixes.spend_to(prefix_max);
  for (int i = 0; i < 40; ++i) draws.line_up({7});
  EXPECT_EQ(make(root_ino, "g").error, Error::no_space);
  EXPECT_EQ(heads.commits(), 1u);
  EXPECT_LT(draws.draws(), 41u);
  EXPECT_EQ(claim.claims(), 1u);
  EXPECT_EQ(heads.policy_commits(), 0u);
}

// Decision 64: a make whose every draw under the newest prefix is held claims the prefix above
// every one the head holds, numbers under it, and goes on numbering under it without claiming again.
TEST_F(MergedEngineTest, AFullPrefixClaimsTheNextAndTheMakeNumbersUnderIt) {
  draws.line_up({7});
  ASSERT_EQ(make(root_ino, "f").value.ino, make_ino(1, 7));
  fill_draws(7);
  draws.line_up({9});
  const Reply<Attr> made = make(root_ino, "g");
  ASSERT_TRUE(made.ok()) << meta::error_name(made.error);
  // The founders hold 1 to 3.
  EXPECT_EQ(made.value.ino, make_ino(4, 9));
  EXPECT_EQ(claim.claims(), 1u);
  EXPECT_EQ(heads.policy_commits(), 1u);
  const auto state = heads.head();
  const Head& head = Codec::head_of(state);
  EXPECT_EQ(head.prefixes.at(1), node(1));
  EXPECT_EQ(head.prefixes.at(4), node(1));
  EXPECT_EQ(newest_prefix(head, node(1)), 4u);

  draws.line_up({7});
  EXPECT_EQ(make(root_ino, "h").value.ino, make_ino(4, 7));
  EXPECT_EQ(claim.claims(), 1u);
  EXPECT_EQ(heads.policy_commits(), 1u);
}

// A full prefix whose claim cannot reach a majority answers read_only and commits nothing; the next
// full make claims again.
TEST_F(MergedEngineTest, AFullPrefixWhoseClaimFailsAnswersReadOnly) {
  draws.line_up({7});
  ASSERT_TRUE(make(root_ino, "f").ok());
  prefixes.fail_next();
  fill_draws(7);
  EXPECT_EQ(make(root_ino, "g").error, Error::read_only);
  EXPECT_EQ(heads.commits(), 1u);
  EXPECT_EQ(heads.policy_commits(), 0u);

  fill_draws(7);
  draws.line_up({9});
  const Reply<Attr> made = make(root_ino, "g");
  ASSERT_TRUE(made.ok()) << meta::error_name(made.error);
  EXPECT_EQ(made.value.ino, make_ino(4, 9));
  EXPECT_EQ(claim.claims(), 2u);
}

// Joining's extend asks for this node's next place in its claims, claims nothing more while a prefix
// it claimed is not yet in the head, and says when every prefix is spent.
TEST_F(MergedEngineTest, ExtendClaimsNothingWhileAClaimIsPending) {
  const Head founded = Codec::head_of(heads.head());
  EXPECT_TRUE(joining.extend(founded));
  EXPECT_EQ(claim.claims(), 1u);
  EXPECT_TRUE(joining.extend(founded));
  EXPECT_EQ(claim.claims(), 1u);

  const auto joined = joining.reconfigure(heads.head());
  ASSERT_TRUE(joined.has_value());
  const Head& with = Codec::head_of(*joined);
  EXPECT_EQ(with.prefixes.at(4), node(1));
  EXPECT_FALSE(joining.reconfigure(*joined).has_value());
  EXPECT_TRUE(joining.extend(with));
  EXPECT_EQ(claim.claims(), 2u);
  const auto again = joining.reconfigure(*joined);
  ASSERT_TRUE(again.has_value());
  EXPECT_EQ(Codec::head_of(*again).prefixes.at(5), node(1));
  EXPECT_EQ(newest_prefix(Codec::head_of(*again), node(1)), 5u);

  prefixes.spend_to(prefix_max);
  EXPECT_FALSE(joining.extend(Codec::head_of(*again)));
}

TEST_F(MergedEngineTest, ARefusalCommitsNothing) {
  ASSERT_TRUE(make(root_ino, "f").ok());
  const auto before = heads.head();
  EXPECT_EQ(make(root_ino, "f").error, Error::exists);
  EXPECT_EQ(heads.commits(), 1u);
  EXPECT_EQ(heads.head(), before);
  EXPECT_EQ(unlink(root_ino, "none").error, Error::no_entry);
}

TEST_F(MergedEngineTest, ASpaceThatThrowsAnswersUnavailable) {
  heads.fail_next();
  const auto answer = ask<Attr>([&](auto executor, auto done) { engine.make(root_ino, "f", regular(), owner, deadline, executor, done); });
  EXPECT_EQ(answer.fault, Fault::unavailable);
  EXPECT_EQ(heads.commits(), 0u);
  heads.fail_next();
  EXPECT_EQ(ask<Attr>([&](auto executor, auto done) { engine.getattr(root_ino, deadline, executor, done); }).fault, Fault::unavailable);
}

TEST_F(MergedEngineTest, ADeadlineFirstAnswersTimedOutAndSkipsTheWork) {
  std::optional<Outcome<Reply<Attr>>> got;
  engine.make(root_ino, "f", regular(), owner, deadline, caller.get_executor(), [&](Outcome<Reply<Attr>> answer) { got = std::move(answer); });
  ASSERT_EQ(timers.size(), 1u);
  timers[0]();
  caller.run();
  caller.restart();
  ASSERT_TRUE(got.has_value());
  EXPECT_EQ(got->fault, Fault::timed_out);
  // The work, run late, is not started.
  drain();
  EXPECT_EQ(heads.commits(), 0u);
}

TEST_F(MergedEngineTest, ANodeWithNoPrefixMakesNothing) {
  test::HeadsFake stranger(store, heads.head(), node(9), node(109), wall);
  test::PrefixClaimFake stranger_claim(prefixes, node(9));
  Joining stranger_joining(node(9), stranger_claim);
  stranger.reconfigure_with([&](const dagda::heads::State& head) { return stranger_joining.reconfigure(head); });
  Engine other(tree, stranger, stranger_joining, draws.draw(), work.get_executor(), schedule, wall, Engine::Limits{});
  // Its claim cannot be had now, so it holds no prefix.
  prefixes.fail_next();
  const auto answer = ask<Attr>([&](auto executor, auto done) { other.make(root_ino, "f", regular(), owner, deadline, executor, done); });
  ASSERT_TRUE(answer.ok());
  EXPECT_EQ(answer.value.error, Error::read_only);
  EXPECT_EQ(stranger.commits(), 0u);
  EXPECT_EQ(stranger.policy_commits(), 0u);
}

// Decision 29's second half (decision 48): a node that founded nothing claims a prefix above every
// one its head holds before its first make, once, and its head gives it that prefix by a policy commit.
TEST_F(MergedEngineTest, ANodeThatJoinsLaterNumbersUnderThePrefixAfterTheHighest) {
  test::HeadsFake joiner(store, heads.head(), node(9), node(109), wall);
  test::PrefixClaimFake joiner_claim(prefixes, node(9));
  Joining joiner_joining(node(9), joiner_claim);
  joiner.reconfigure_with([&](const dagda::heads::State& head) { return joiner_joining.reconfigure(head); });
  Engine other(tree, joiner, joiner_joining, draws.draw(), work.get_executor(), schedule, wall, Engine::Limits{});

  draws.line_up({5, 6});
  const auto first = ask<Attr>([&](auto executor, auto done) { other.make(root_ino, "f", regular(), owner, deadline, executor, done); });
  ASSERT_TRUE(first.ok());
  ASSERT_TRUE(first.value.ok()) << meta::error_name(first.value.error);
  // The founders hold 1 to 3.
  EXPECT_EQ(first.value.value.ino, make_ino(4, 5));
  const auto second = ask<Attr>([&](auto executor, auto done) { other.make(root_ino, "g", regular(), owner, deadline, executor, done); });
  ASSERT_TRUE(second.value.ok());
  EXPECT_EQ(second.value.value.ino, make_ino(4, 6));

  EXPECT_EQ(joiner_claim.claims(), 1u);
  EXPECT_EQ(joiner.policy_commits(), 1u);
  const auto state = joiner.head();
  const Head& head = Codec::head_of(state);
  EXPECT_EQ(head.prefixes.at(4), node(9));
  EXPECT_EQ(head.prefixes.size(), 4u);
  // A founder never claims.
  ASSERT_TRUE(make(root_ino, "h").ok());
  EXPECT_EQ(claim.claims(), 0u);
}

// A claim that fails leaves the node no prefix, so its make is read_only; the next make claims again.
TEST_F(MergedEngineTest, AFailedClaimIsAskedAgainByTheNextMake) {
  test::HeadsFake joiner(store, heads.head(), node(9), node(109), wall);
  test::PrefixClaimFake joiner_claim(prefixes, node(9));
  Joining joiner_joining(node(9), joiner_claim);
  joiner.reconfigure_with([&](const dagda::heads::State& head) { return joiner_joining.reconfigure(head); });
  Engine other(tree, joiner, joiner_joining, draws.draw(), work.get_executor(), schedule, wall, Engine::Limits{});

  prefixes.fail_next();
  const auto refused = ask<Attr>([&](auto executor, auto done) { other.make(root_ino, "f", regular(), owner, deadline, executor, done); });
  ASSERT_TRUE(refused.ok());
  EXPECT_EQ(refused.value.error, Error::read_only);
  const auto made = ask<Attr>([&](auto executor, auto done) { other.make(root_ino, "f", regular(), owner, deadline, executor, done); });
  ASSERT_TRUE(made.value.ok()) << meta::error_name(made.value.error);
  EXPECT_EQ(ino_prefix(made.value.value.ino), 4);
  EXPECT_EQ(joiner_claim.claims(), 2u);
}

// Joining as Dagda's reconfigure: genesis and a head that already gives this node a prefix are left
// alone, and a claimed prefix another node holds is refused rather than given twice.
TEST_F(MergedEngineTest, JoiningChangesOnlyAHeadThatLacksItsPrefix) {
  test::PrefixClaimFake joiner_claim(prefixes, node(9));
  Joining joiner_joining(node(9), joiner_claim);
  // Nothing claimed: nothing to add.
  EXPECT_FALSE(joiner_joining.reconfigure(heads.head()).has_value());
  joiner_joining.take(Codec::head_of(heads.head()));
  ASSERT_TRUE(joiner_joining.holds());
  Head genesis;
  genesis.floor = 0;
  EXPECT_FALSE(joiner_joining.reconfigure(std::make_shared<const Head>(genesis)).has_value());

  const auto joined = joiner_joining.reconfigure(heads.head());
  ASSERT_TRUE(joined.has_value());
  EXPECT_EQ(Codec::head_of(*joined).prefixes.at(4), node(9));
  EXPECT_TRUE(Codec::head_of(*joined).merge_parents.empty());
  EXPECT_FALSE(joiner_joining.reconfigure(*joined).has_value());

  Head taken = Codec::head_of(heads.head());
  taken.prefixes[4] = node(8);
  EXPECT_THROW(joiner_joining.reconfigure(std::make_shared<const Head>(taken)), std::logic_error);
  // A founder's head gives it its prefix: it holds one without a claim.
  Joining founder(node(2), joiner_claim);
  founder.take(Codec::head_of(heads.head()));
  EXPECT_TRUE(founder.holds());
  EXPECT_EQ(joiner_claim.claims(), 1u);
}

TEST_F(MergedEngineTest, AHeldFileKeepsWorkingAfterItsLastNameGoes) {
  const Attr f = make(root_ino, "f").value;
  ASSERT_TRUE(hold(f.ino, 7).ok());
  ASSERT_TRUE(unlink(root_ino, "f").ok());

  const Reply<Attr> kept = getattr(f.ino);
  ASSERT_TRUE(kept.ok()) << meta::error_name(kept.error);
  EXPECT_EQ(kept.value.nlink, 0u);
  // Written and read back from the copy; the head has no such file.
  const auto written = ask<Attr>([&](auto executor, auto done) { engine.write(f.ino, 0, piece(5, 4096), 0, 4096, owner, {}, deadline, executor, done); });
  ASSERT_TRUE(written.value.ok()) << meta::error_name(written.value.error);
  EXPECT_EQ(written.value.value.size, 4096u);
  EXPECT_EQ(written.value.value.nlink, 0u);
  const auto map = ask<data::ExtentRange>([&](auto executor, auto done) { engine.extents(f.ino, 0, 4096, deadline, executor, done); });
  ASSERT_TRUE(map.value.ok());
  EXPECT_EQ(map.value.value.size, 4096u);
  ASSERT_EQ(map.value.value.extents.size(), 1u);
  EXPECT_EQ(map.value.value.extents[0].length, 4096u);
  EXPECT_FALSE(tree.contains(*Codec::head_of(heads.head()).root, file_key(f.ino), store));

  // A second hold keeps it past the first release; the last frees it.
  ASSERT_TRUE(hold(f.ino, 8).ok());
  ASSERT_TRUE(release(f.ino, 7).ok());
  EXPECT_TRUE(getattr(f.ino).ok());
  ASSERT_TRUE(release(f.ino, 8).ok());
  EXPECT_EQ(getattr(f.ino).error, Error::stale);
}

TEST_F(MergedEngineTest, AnUnheldFileGoesWithItsLastName) {
  const Attr f = make(root_ino, "f").value;
  ASSERT_TRUE(unlink(root_ino, "f").ok());
  EXPECT_EQ(getattr(f.ino).error, Error::stale);
}

TEST_F(MergedEngineTest, HoldsAreCheckedAndBounded) {
  EXPECT_EQ(hold(make_ino(1, 99), 7).error, Error::stale);
  EXPECT_EQ(release(root_ino, 7).error, Error::invalid);
  for (int i = 0; i < 4; ++i) ASSERT_TRUE(hold(root_ino, 7).ok());
  EXPECT_EQ(hold(root_ino, 8).error, Error::too_many_files);
  ASSERT_TRUE(release(root_ino, 7).ok());
  EXPECT_TRUE(hold(root_ino, 8).ok());
}

TEST_F(MergedEngineTest, EndingASessionDropsItsHolds) {
  const Attr f = make(root_ino, "f").value;
  ASSERT_TRUE(hold(f.ino, 7).ok());
  ASSERT_TRUE(hold(f.ino, 7).ok());
  ASSERT_TRUE(unlink(root_ino, "f").ok());
  ASSERT_TRUE(getattr(f.ino).ok());
  ASSERT_TRUE(ask<Nothing>([&](auto executor, auto done) { engine.end_session(7, deadline, executor, done); }).value.ok());
  EXPECT_EQ(getattr(f.ino).error, Error::stale);
  EXPECT_EQ(release(f.ino, 7).error, Error::invalid);
  // Its holds are counted no more: the bound has room for four again.
  for (int i = 0; i < 4; ++i) ASSERT_TRUE(hold(root_ino, 9).ok());
}

TEST_F(MergedEngineTest, AHeldFileKeepsItsKeyedContentAfterItsLastNameGoes) {
  const Attr f = make(root_ino, "f").value;
  ASSERT_TRUE(hold(f.ino, 7).ok());
  // Every other block, so no two join and the file is keyed.
  const uint64_t blocks = held_extents_max + 2;
  for (uint64_t i = 0; i < blocks; ++i) {
    const auto written =
        ask<Attr>([&](auto executor, auto done) { engine.write(f.ino, i * 8192, piece(5, 4096), 0, 4096, owner, {}, deadline, executor, done); });
    ASSERT_TRUE(written.value.ok()) << meta::error_name(written.value.error);
  }
  ASSERT_TRUE(ask<Nothing>([&](auto executor, auto done) {
                engine.setxattr(f.ino, "user.a", Bytes{1, 2}, meta::XattrFlag::either, owner, deadline, executor, done);
              }).value.ok());
  ASSERT_TRUE(unlink(root_ino, "f").ok());

  const auto map = ask<data::ExtentRange>([&](auto executor, auto done) { engine.extents(f.ino, 0, blocks * 8192, deadline, executor, done); });
  ASSERT_TRUE(map.value.ok()) << meta::error_name(map.value.error);
  EXPECT_EQ(map.value.value.extents.size(), blocks);
  const auto value = ask<Bytes>([&](auto executor, auto done) { engine.getxattr(f.ino, "user.a", owner, deadline, executor, done); });
  ASSERT_TRUE(value.value.ok()) << meta::error_name(value.value.error);
  EXPECT_EQ(value.value.value, (Bytes{1, 2}));
}

TEST_F(MergedEngineTest, AFilesHolesAreSoughtHeldOrOnTheHead) {  // D.10
  const Attr f = make(root_ino, "f").value;
  ASSERT_TRUE(hold(f.ino, 7).ok());
  ASSERT_TRUE(ask<Attr>([&](auto executor, auto done) { engine.write(f.ino, 4096, piece(5, 4096), 0, 4096, owner, {}, deadline, executor, done); }).value.ok());
  const auto seek = [&](uint64_t offset, meta::Seek what) {
    return ask<meta::Sought>([&](auto executor, auto done) { engine.seek(f.ino, offset, what, deadline, executor, done); }).value;
  };
  EXPECT_EQ(seek(0, meta::Seek::data).value, (meta::Sought{4096, true}));
  EXPECT_EQ(seek(5000, meta::Seek::hole).value, (meta::Sought{8192, true}));
  ASSERT_TRUE(unlink(root_ino, "f").ok());
  EXPECT_EQ(seek(0, meta::Seek::data).value, (meta::Sought{4096, true}));
  EXPECT_EQ(seek(8192, meta::Seek::hole).error, Error::no_address);
}

TEST_F(MergedEngineTest, AWriteSentAgainGoesOnlyOverWhatItsWriterHadSeen) {
  const Attr f = make(root_ino, "f").value;
  const auto write = [&](uint8_t tag, std::optional<meta::Seen> first_sent) {
    return ask<Attr>([&](auto executor, auto done) { engine.write(f.ino, 0, piece(tag, 4096), 0, 4096, owner, first_sent, deadline, executor, done); }).value;
  };
  const auto standing = [&] {
    const auto map = ask<data::ExtentRange>([&](auto executor, auto done) { engine.extents(f.ino, 0, 4096, deadline, executor, done); }).value;
    EXPECT_TRUE(map.ok() && map.value.extents.size() == 1);
    return map.ok() && !map.value.extents.empty() ? map.value.extents[0].piece : data::PieceRef{};
  };
  const meta::Seen before = Codec::head_of(heads.head()).clock;
  ASSERT_TRUE(write(5, {}).ok());
  const meta::Seen after = Codec::head_of(heads.head()).clock;
  EXPECT_TRUE(write(6, before).ok());
  EXPECT_EQ(standing(), piece(5, 4096));
  EXPECT_TRUE(write(6, after).ok());
  EXPECT_EQ(standing(), piece(6, 4096));

  // Kept past its last name, a change since is one no clock counts.
  ASSERT_TRUE(hold(f.ino, 7).ok());
  ASSERT_TRUE(unlink(root_ino, "f").ok());
  const meta::Seen last = Codec::head_of(heads.head()).clock;
  EXPECT_TRUE(write(7, last).ok());
  EXPECT_EQ(standing(), piece(7, 4096));
  EXPECT_EQ(write(8, last).error, Error::io);
  EXPECT_EQ(standing(), piece(7, 4096));
}

class MergedEngineAppendTest : public MergedEngineTest {
 protected:
  using Answer = Outcome<Reply<meta::Appended>>;

  MergedEngineAppendTest() : f(make(root_ino, "f").value) { timers.clear(); }

  // Asks for 100 bytes of a piece of their own at the end, the answer to go to `got`.
  void start(uint64_t sequence, std::optional<Answer>& got, Bytes group = {}, meta::SessionId session = 7) {
    engine.append(f.ino, meta::AppendId{session, sequence}, std::move(group), piece(5, 100), 0, 100, owner, deadline, caller.get_executor(),
                  [&got](Answer answer) { got = std::move(answer); });
  }
  Answer append(uint64_t sequence, Bytes group = {}, meta::SessionId session = 7) {
    std::optional<Answer> got;
    start(sequence, got, std::move(group), session);
    drain();
    EXPECT_TRUE(got.has_value());
    return got ? *got : Answer::failure(Fault::failed, "not answered");
  }
  uint64_t size() { return getattr(f.ino).value.size; }

  const Attr f;
};

TEST_F(MergedEngineAppendTest, AnAppendGoesAtTheEndAndItsNextPieceIsOfItsGroup) {
  const Answer first = append(1);
  ASSERT_TRUE(first.ok() && first.value.ok());
  EXPECT_EQ(first.value.value.attr.size, 100u);
  EXPECT_FALSE(first.value.value.group.empty());
  const Answer second = append(2, first.value.value.group);
  ASSERT_TRUE(second.ok() && second.value.ok());
  EXPECT_EQ(second.value.value.attr.size, 200u);
  EXPECT_EQ(second.value.value.group, first.value.value.group);
  // Another write's first piece begins another group.
  const Answer third = append(3);
  ASSERT_TRUE(third.ok() && third.value.ok());
  EXPECT_EQ(third.value.value.attr.size, 300u);
  EXPECT_NE(third.value.value.group, first.value.value.group);
}

TEST_F(MergedEngineAppendTest, AGroupTheEngineNeverGaveIsInvalid) {
  EXPECT_EQ(append(1, Bytes{1, 2, 3}).value.error, Error::invalid);
  EXPECT_EQ(append(2, Bytes(48, 0)).value.error, Error::invalid);
  EXPECT_EQ(size(), 0u);
}

TEST_F(MergedEngineAppendTest, AnAppendThatLandedAfterItsDeadlineIsLaidOnce) {
  // The deadline passes inside the commit: the append lands and its only caller hears timed_out.
  std::optional<Answer> lost;
  start(1, lost);
  heads.before_commit([this] { timers.back()(); });
  const uint64_t before = heads.commits();
  drain();
  ASSERT_TRUE(lost.has_value());
  EXPECT_EQ(lost->fault, Fault::timed_out);
  EXPECT_EQ(heads.commits(), before + 1);
  EXPECT_EQ(size(), 100u);

  const Answer again = append(1);
  ASSERT_TRUE(again.ok() && again.value.ok());
  EXPECT_EQ(again.value.value.attr.size, 100u);
  EXPECT_EQ(heads.commits(), before + 1);
  EXPECT_EQ(size(), 100u);
}

TEST_F(MergedEngineAppendTest, AnAppendAskedAgainWhileItRunsJoinsIt) {
  const uint64_t before = heads.commits();
  std::optional<Answer> lost;
  std::optional<Answer> joined;
  start(1, lost);
  timers.back()();
  start(1, joined);
  drain();
  ASSERT_TRUE(lost.has_value());
  EXPECT_EQ(lost->fault, Fault::timed_out);
  ASSERT_TRUE(joined.has_value());
  ASSERT_TRUE(joined->ok() && joined->value.ok());
  EXPECT_EQ(joined->value.value.attr.size, 100u);
  EXPECT_EQ(heads.commits(), before + 1);
  EXPECT_EQ(size(), 100u);
}

TEST_F(MergedEngineAppendTest, AnAppendNeverStartedIsLaidWhenAskedAgain) {
  std::optional<Answer> lost;
  start(1, lost);
  timers.back()();
  drain();
  ASSERT_TRUE(lost.has_value());
  EXPECT_EQ(lost->fault, Fault::timed_out);
  EXPECT_EQ(size(), 0u);
  EXPECT_TRUE(append(1).value.ok());
  EXPECT_EQ(size(), 100u);
}

TEST_F(MergedEngineAppendTest, AnAppendThatFailedIsLaidWhenAskedAgain) {
  heads.fail_next();
  EXPECT_EQ(append(1).fault, Fault::unavailable);
  EXPECT_EQ(size(), 0u);
  EXPECT_TRUE(append(1).value.ok());
  EXPECT_EQ(size(), 100u);
}

TEST_F(MergedEngineAppendTest, AnAppendThatFailedAfterItsDeadlineIsLaidWhenAskedAgain) {
  // Its caller heard timed_out, not that it failed: the failure is not what asking again answers.
  std::optional<Answer> lost;
  start(1, lost);
  heads.before_commit([this] {
    timers.back()();
    heads.fail_next();
  });
  drain();
  ASSERT_TRUE(lost.has_value());
  EXPECT_EQ(lost->fault, Fault::timed_out);
  EXPECT_EQ(size(), 0u);
  EXPECT_TRUE(append(1).value.ok());
  EXPECT_EQ(size(), 100u);
}

TEST_F(MergedEngineAppendTest, AnAppendKeptForItsSessionIsNotAnothersAnswer) {
  std::optional<Answer> lost;
  start(1, lost, {}, 7);
  heads.before_commit([this] { timers.back()(); });
  drain();
  ASSERT_TRUE(lost.has_value());
  ASSERT_EQ(lost->fault, Fault::timed_out);
  // Another session's first append is its own, and leaves the kept one to be asked for.
  const Answer other = append(1, {}, 8);
  ASSERT_TRUE(other.ok() && other.value.ok());
  EXPECT_EQ(other.value.value.attr.size, 200u);
  const Answer again = append(1, {}, 7);
  ASSERT_TRUE(again.ok() && again.value.ok());
  EXPECT_EQ(again.value.value.attr.size, 100u);
  EXPECT_EQ(size(), 200u);
}

TEST_F(MergedEngineAppendTest, SessionsNameTheirAppendsApart) {
  EXPECT_TRUE(append(1, {}, 7).value.ok());
  EXPECT_TRUE(append(1, {}, 8).value.ok());
  EXPECT_EQ(size(), 200u);
}

TEST_F(MergedEngineAppendTest, AnAppendToAHeldFileWithNoNameIsLaidInItsCopy) {
  ASSERT_TRUE(hold(f.ino, 7).ok());
  ASSERT_TRUE(append(1).value.ok());
  ASSERT_TRUE(unlink(root_ino, "f").ok());
  const Answer kept = append(2);
  ASSERT_TRUE(kept.ok() && kept.value.ok());
  EXPECT_EQ(kept.value.value.attr.size, 200u);
  EXPECT_EQ(kept.value.value.attr.nlink, 0u);
}

}  // namespace
}  // namespace ath::merged
