//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// What a store node does for one client (design 4.2 and 4.3, decisions 84 to 88). It serves nothing it
// has not caught up for; it refuses what the capability does not allow, an inode it did not give, a
// directory outside the subtree and a piece that is not the client's to name; a request sent twice is run
// once; a client that stops asking loses its locks; the end lets go of all the session had; and a quota
// refuses what would grow past it and nothing else (M.41, decision 100).

#include <gtest/gtest.h>

#include <boost/asio/io_context.hpp>
#include <chrono>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "ath/client/capabilities.h"
#include "ath/client/open_sessions.h"
#include "ath/client/session.h"
#include "ath/test/fakes/client_fakes.h"
#include "ath/test/fakes/data_fakes.h"
#include "ath/test/fakes/fs_fakes.h"
#include "ath/test/fakes/lock_fakes.h"
#include "ath/test/fakes/meta_fakes.h"
#include "dannan/crypto/openssl/adapters.h"
#include "dannan/test/fixtures/crypto_fakes.h"

namespace ath::client {
namespace {

using namespace std::chrono_literals;
using meta::Error;
using meta::InodeRef;
using meta::Type;

constexpr meta::SessionId session_id = 77;

HeadClock clock_of(uint8_t author, uint64_t sequence) {
  dagda::heads::NodeId id;
  id.bytes.fill(author);
  return {{id, sequence}};
}

InodeRef ref(const meta::Attr& attr) { return {attr.ino, attr.generation}; }

// A client whose root is /home, which holds the directory a and the file f; /other, beside it, holds
// the file secret and is not the client's.
class ClientSessionTest : public ::testing::Test {
 protected:
  using Sent = std::shared_ptr<std::vector<Response>>;

  ClientSessionTest() {
    home = made(meta::root_ino, "home", Type::directory);
    inner = made(home, "a", Type::directory);
    file = made(home, "f", Type::regular);
    other = made(meta::root_ino, "other", Type::directory);
    secret = made(other, "secret", Type::regular);
    capability.id.fill(9);
    capability.root = home;
    capability.expires_ms = wall.unix_ms() + 3'600'000;
  }

  InodeRef made(InodeRef parent, const std::string& name, Type type) {
    InodeRef out;
    metadata.make(parent, name, {type, 0755, 0, ""}, {}, 1s, io.get_executor(), [&](auto got) {
      ASSERT_TRUE(got.ok() && got.value.ok()) << name;
      out = ref(got.value.value);
    });
    tasks.drain();
    return out;
  }
  void moved(InodeRef from, const std::string& name, InodeRef to, const std::string& new_name) {
    metadata.rename(from, name, to, new_name, meta::RenameFlag::none, {}, 1s, io.get_executor(), [](auto got) { ASSERT_TRUE(got.ok() && got.value.ok()); });
    tasks.drain();
  }

  void open(meta::SessionId id = session_id) {
    session = std::make_unique<Session>(
        id, capability,
        Session::Services{metadata, usage, pieces, hash, pins, locks.locks,
                          [this](auto deadline, auto executor, auto done) { locks.locks.keep(deadline, executor, std::move(done)); },
                          [this](auto executor, auto done) { locks.locks.lease(executor, std::move(done)); },
                          [this](const TakeOver& over, auto deadline, auto executor, auto done) {
                            locks.locks.take_over(over.place, over.holder, over.pid, over.under.lease, deadline, executor, std::move(done));
                          },
                          fence, [this] { return fence.head(); }, handles, wall, time},
        io.get_executor());
  }
  void begin() {
    open();
    ASSERT_EQ(ask(Begin{}).fault, Fault::none);
  }
  // The client's root is the volume's, so that the engine is asked for nothing but the change itself.
  void begin_at_the_top(const meta::Quota& quota) {
    capability.root = meta::root_ino;
    capability.quota = quota;
    begin();
  }
  Write write_of(const data::PieceRef& piece, uint64_t offset) const { return {file, offset, piece, 0, piece.size, {}, std::nullopt}; }

  Proof proof(const InodeRef& ino) const {
    meta::Attr attr;
    attr.ino = ino.ino;
    attr.generation = ino.generation;
    Response given;
    given.result = attr;
    handles.prove(capability.id, given);
    return given.proofs.at(0);
  }
  Request request(Operation operation, uint32_t slot = 0) {
    Request out{++number, slot, 5000, std::move(operation), {}};
    for (const InodeRef& ino : inodes_of(out.operation)) out.proofs.push_back(proof(ino));
    return out;
  }
  Sent send(const Request& asked) {
    auto sent = std::make_shared<std::vector<Response>>();
    session->ask(asked, [sent](const Response& response) { sent->push_back(response); });
    tasks.drain();
    return sent;
  }
  Response only(const Sent& sent) {
    EXPECT_EQ(sent->size(), 1u);
    return sent->empty() ? Response{0, Fault::unavailable, Error::none, {}, {}, {}} : sent->front();
  }
  Response ask(Operation operation, uint32_t slot = 0) { return only(send(request(std::move(operation), slot))); }

  data::PieceRef put(const data::Bytes& bytes) {
    const Response got = ask(Put{bytes});
    EXPECT_EQ(got.fault, Fault::none);
    const auto* piece = std::get_if<data::PieceRef>(&got.result);
    EXPECT_NE(piece, nullptr);
    return piece == nullptr ? data::PieceRef{} : *piece;
  }
  TakeLock lock_of(InodeRef of, uint64_t holder, Waits waits) const {
    return {{lock::Place(of), {lock::Kind::flock, holder}, 5, {0, 9, lock::Mode::write}}, waits};
  }

  boost::asio::io_context io;
  test::TimeFake time;
  test::WallFake wall;
  test::MetadataFake metadata{wall, {}};
  test::UsageFake usage;
  test::PieceStoreFake pieces;
  test::HashFake hash;
  test::StagePinsFake pins;
  test::TasksFake tasks{io, time};
  test::LockCluster cluster;
  test::MountLocks locks{cluster, tasks, time, io.get_executor(), 1, lock::Renewal::when_asked};
  test::MountLocks others{cluster, tasks, time, io.get_executor(), 2};
  test::FenceFake fence;
  dannan::crypto::openssl::EvpHmac mac{dannan::crypto::algorithm::sha384};
  Handles handles{mac, dannan::crypto::Secret(std::vector<uint8_t>(32, 1))};
  Capability capability;
  InodeRef home, inner, file, other, secret;
  std::unique_ptr<Session> session;
  uint64_t number = 0;
};

TEST_F(ClientSessionTest, BeginGivesTheClientItsRootWithItsProof) {
  open();
  const Response got = ask(Begin{});
  ASSERT_EQ(got.fault, Fault::none);
  ASSERT_TRUE(std::holds_alternative<meta::Attr>(got.result));
  EXPECT_EQ(ref(std::get<meta::Attr>(got.result)), home);
  EXPECT_EQ(got.proofs, std::vector<Proof>{proof(home)});
}

TEST_F(ClientSessionTest, NothingIsServedBeforeThisNodeHasSeenWhatTheClientHad) {
  open();
  const int before = metadata.calls;
  const Sent begun = send(request(Begin{{}, clock_of(1, 5)}, 1));
  EXPECT_TRUE(begun->empty());
  EXPECT_EQ(ask(Getattr{home}).fault, Fault::refused);
  EXPECT_EQ(metadata.calls, before);
  fence.advance(clock_of(1, 5));
  tasks.drain();
  const Response got = only(begun);
  EXPECT_EQ(got.fault, Fault::none);
  EXPECT_EQ(got.seen, clock_of(1, 5));
  EXPECT_EQ(ask(Getattr{home}).fault, Fault::none);
}

TEST_F(ClientSessionTest, ABeginThisNodeCannotCatchUpForTimesOutAndServesNothing) {
  open();
  const Sent begun = send(request(Begin{{}, clock_of(1, 5)}));
  fence.time_out();
  tasks.drain();
  EXPECT_EQ(only(begun).fault, Fault::timed_out);
  EXPECT_EQ(ask(Getattr{home}).fault, Fault::refused);
}

TEST_F(ClientSessionTest, AnAnswerCarriesTheHeadAsItIsOnceTheAnswerIsKnown) {
  begin();
  metadata.hold_answers(true);
  const Sent sent = send(request(Getattr{file}));
  fence.advance(clock_of(2, 8));
  metadata.hold_answers(false);
  while (metadata.held() > 0) {
    metadata.release_answers();
    tasks.drain();
  }
  EXPECT_EQ(only(sent).seen, clock_of(2, 8));
}

TEST_F(ClientSessionTest, AReadOnlyCapabilityRefusesAChangeAndServesARead) {
  capability.read_only = true;
  begin();
  const int before = metadata.calls;
  EXPECT_EQ(ask(Make{home, "x", {}, {}}).error, Error::read_only);
  EXPECT_EQ(ask(Put{{1, 2}}).error, Error::read_only);
  EXPECT_EQ(metadata.calls, before);
  EXPECT_EQ(pieces.puts, 0);
  const Response got = ask(Lookup{home, "f"});
  EXPECT_EQ(got.fault, Fault::none);
  EXPECT_EQ(got.error, Error::none);
}

TEST_F(ClientSessionTest, AnExpiredCapabilityIsRefused) {
  begin();
  wall.advance_us(uint64_t{3'600'000} * 1000);
  EXPECT_EQ(ask(Getattr{file}).error, Error::access);
}

TEST_F(ClientSessionTest, AnInodeTheClientWasNotGivenIsStaleBeforeTheEngineIsAsked) {
  begin();
  Request guessed = request(Getattr{secret});
  guessed.proofs = {proof(file)};
  const int before = metadata.calls;
  EXPECT_EQ(only(send(guessed)).error, Error::stale);
  EXPECT_EQ(metadata.calls, before);
}

TEST_F(ClientSessionTest, WhatALookupFindsMayThenBeNamed) {
  begin();
  const Response found = ask(Lookup{home, "a"});
  ASSERT_EQ(found.proofs.size(), 1u);
  Request next{++number, 0, 5000, Make{inner, "x", {}, {}}, found.proofs};
  const Response made_it = only(send(next));
  EXPECT_EQ(made_it.fault, Fault::none);
  EXPECT_EQ(made_it.error, Error::none);
  EXPECT_EQ(made_it.proofs.size(), 1u);
}

// The proof still checks: only the walk up from the directory shows it has left.
TEST_F(ClientSessionTest, ADirectoryMovedOutOfTheSubtreeIsStaleAndSoIsEachBelowIt) {
  const InodeRef deep = made(inner, "deep", Type::directory);
  begin();
  ASSERT_EQ(ask(Getattr{deep}).error, Error::none);
  moved(home, "a", other, "a");
  for (const Operation& operation : std::vector<Operation>{Getattr{deep}, Lookup{inner, "deep"}, Readdir{deep, 0, 10}, Make{deep, "x", {}, {}}, Hold{inner},
                                                           Rename{home, "f", deep, "f", {}, {}}, lock_of(deep, 1, Waits::no)}) {
    EXPECT_EQ(ask(operation).error, Error::stale) << operation.index();
  }
  EXPECT_EQ(metadata.space().lookup(home.ino, "f").error, Error::none);
}

TEST_F(ClientSessionTest, AFileTheClientReachedStaysItsOwnWhenItIsMovedOut) {
  begin();
  moved(home, "f", other, "f");
  EXPECT_EQ(ask(Getattr{file}).error, Error::none);
}

TEST_F(ClientSessionTest, WhatTheSessionHasOfADirectoryMovedOutMayStillBeGivenUp) {
  begin();
  ASSERT_EQ(ask(Hold{inner}).error, Error::none);
  ASSERT_EQ(ask(lock_of(inner, 1, Waits::no)).fault, Fault::none);
  moved(home, "a", other, "a");
  const Response unlocked = ask(Unlock{lock::Place(inner), {lock::Kind::flock, 1}, 0, lock::last_byte});
  EXPECT_EQ(unlocked.fault, Fault::none);
  EXPECT_EQ(unlocked.error, Error::none);
  EXPECT_TRUE(cluster.table(inner).owners().empty());
  EXPECT_EQ(ask(Release{inner}).error, Error::none);
}

TEST_F(ClientSessionTest, ARemovedDirectoryStillHeldIsServed) {
  begin();
  ASSERT_EQ(ask(Hold{inner}).error, Error::none);
  ASSERT_EQ(ask(Rmdir{home, "a", {}}).error, Error::none);
  EXPECT_EQ(ask(Getattr{inner}).error, Error::none);
}

TEST_F(ClientSessionTest, AboveTheClientsRootIsThatRoot) {
  begin();
  for (const uint64_t after : {0, 1}) {
    const Response got = ask(Readdir{home, after, 10});
    ASSERT_TRUE(std::holds_alternative<meta::DirPage>(got.result));
    const auto& entries = std::get<meta::DirPage>(got.result).entries;
    ASSERT_EQ(entries.size(), 4u - after);
    EXPECT_EQ(entries[1 - after].name, "..");
    EXPECT_EQ(ref(entries[1 - after].attr), home);
    EXPECT_EQ(entries[1 - after].cookie, 2u);
  }
  const Response below = ask(Readdir{inner, 1, 1});
  ASSERT_TRUE(std::holds_alternative<meta::DirPage>(below.result));
  EXPECT_EQ(ref(std::get<meta::DirPage>(below.result).entries.at(0).attr), home);
}

TEST_F(ClientSessionTest, APiecePutIsHeldForTheSessionAndMayBeWritten) {
  begin();
  const data::PieceRef piece = put({1, 2, 3, 4});
  EXPECT_EQ(piece.name, hash.digest(data::Bytes{1, 2, 3, 4}));
  EXPECT_EQ(piece.size, 4u);
  EXPECT_TRUE(pins.holds(session_id, piece.object));
  const Response wrote = ask(Write{file, 0, piece, 0, 4, {}, std::nullopt});
  EXPECT_EQ(wrote.error, Error::none);
  ASSERT_TRUE(std::holds_alternative<meta::Attr>(wrote.result));
  EXPECT_EQ(std::get<meta::Attr>(wrote.result).size, 4u);
  const Response read = ask(Get{file, 1, piece.object, 1, 2});
  ASSERT_TRUE(std::holds_alternative<data::Bytes>(read.result));
  EXPECT_EQ(std::get<data::Bytes>(read.result), (data::Bytes{2, 3}));
}

TEST_F(ClientSessionTest, APieceThisSessionDidNotPutIsNotLaidInAFile) {
  data::PieceRef foreign{hash.digest(data::Bytes{7, 7}), {}, 2};
  pieces.put({7, 7}, dannan::sched::WorkClass::foreground, 1s, io.get_executor(), [&](auto got) { foreign.object = got.value; });
  tasks.drain();
  begin();
  const int before = metadata.calls;
  EXPECT_EQ(ask(Write{file, 0, foreign, 0, 2, {}, std::nullopt}).fault, Fault::not_found);
  EXPECT_EQ(ask(Append{file, 1, {}, foreign, 0, 2, {}}).fault, Fault::not_found);
  // Its own piece, but said to be longer than it is; and one it has let go.
  data::PieceRef own = put({1, 2});
  own.size = 9;
  EXPECT_EQ(ask(Write{file, 0, own, 0, 9, {}, std::nullopt}).fault, Fault::not_found);
  own.size = 2;
  EXPECT_EQ(ask(Unstage{own.object}).fault, Fault::none);
  EXPECT_FALSE(pins.holds(session_id, own.object));
  EXPECT_EQ(ask(Write{file, 0, own, 0, 2, {}, std::nullopt}).fault, Fault::not_found);
  EXPECT_TRUE(metadata.writes_first_sent.empty());
  EXPECT_TRUE(metadata.appends.empty());
  EXPECT_GE(metadata.calls, before);
}

TEST_F(ClientSessionTest, OnlyTheBytesAFileHasAreReadOfAPiece) {
  begin();
  const data::PieceRef piece = put({1, 2, 3, 4});
  ASSERT_EQ(ask(Write{file, 10, piece, 1, 2, {}, std::nullopt}).error, Error::none);
  const int before = pieces.gets;
  // Another file's place, a place in the hole, the piece's bytes before and past the file's, a shifted
  // place, and no bytes at all.
  const InodeRef empty = made(home, "empty", Type::regular);
  EXPECT_EQ(ask(Get{empty, 10, piece.object, 1, 2}).fault, Fault::conflict);
  EXPECT_EQ(ask(Get{file, 9, piece.object, 0, 2}).fault, Fault::conflict);
  EXPECT_EQ(ask(Get{file, 10, piece.object, 0, 2}).fault, Fault::conflict);
  EXPECT_EQ(ask(Get{file, 10, piece.object, 1, 3}).fault, Fault::conflict);
  EXPECT_EQ(ask(Get{file, 11, piece.object, 1, 1}).fault, Fault::conflict);
  EXPECT_EQ(ask(Get{file, 10, {5, 5}, 1, 2}).fault, Fault::conflict);
  EXPECT_EQ(ask(Get{file, 10, piece.object, 1, UINT64_MAX}).fault, Fault::conflict);
  EXPECT_EQ(pieces.gets, before);
  EXPECT_EQ(ask(Get{file, 11, piece.object, 2, 1}).fault, Fault::none);
  ASSERT_FALSE(pieces.places.empty());
  EXPECT_EQ(pieces.places.back(), (data::FilePlace{file.ino, file.generation, 11}));
}

TEST_F(ClientSessionTest, OnlyThePiecesAFileHasAreWaitedFor) {
  begin();
  const data::PieceRef near = put({1, 2, 3, 4});
  const data::PieceRef far = put({5, 6});
  const uint64_t away = 3 * meta::extents_range_max;
  ASSERT_EQ(ask(Write{file, 10, near, 0, 4, {}, std::nullopt}).error, Error::none);
  ASSERT_EQ(ask(Write{file, away, far, 0, 2, {}, std::nullopt}).error, Error::none);
  const InodeRef empty = made(home, "empty", Type::regular);
  // Another file's, an object the file has elsewhere, one it has not, and one of several.
  EXPECT_EQ(ask(Spread{empty, {{10, 4, near.object}}}).fault, Fault::conflict);
  EXPECT_EQ(ask(Spread{file, {{14, 4, near.object}}}).fault, Fault::conflict);
  EXPECT_EQ(ask(Spread{file, {{10, 4, {5, 5}}}}).fault, Fault::conflict);
  EXPECT_EQ(ask(Spread{file, {{10, 4, near.object}, {away, 2, near.object}}}).fault, Fault::conflict);
  EXPECT_TRUE(pieces.spreads.empty());
  // In either order, and with part of one written over.
  ASSERT_EQ(ask(Write{file, 10, far, 0, 2, {}, std::nullopt}).error, Error::none);
  const Response got = ask(Spread{file, {{away, 2, far.object}, {10, 4, near.object}}});
  EXPECT_EQ(got.fault, Fault::none);
  EXPECT_EQ(got.error, Error::none);
  ASSERT_EQ(pieces.spreads.size(), 1u);
  EXPECT_EQ(pieces.spreads[0],
            (std::vector<data::LaidPiece>{{{file.ino, file.generation, away}, 2, far.object}, {{file.ino, file.generation, 10}, 4, near.object}}));
}

TEST_F(ClientSessionTest, AWaitForCopiesThatFallsShortSaysSo) {
  begin();
  pieces.cut_off();
  const data::PieceRef piece = put({1, 2});
  ASSERT_EQ(ask(Write{file, 0, piece, 0, 2, {}, std::nullopt}).error, Error::none);
  EXPECT_EQ(ask(Spread{file, {{0, 2, piece.object}}}).fault, Fault::timed_out);
  pieces.copies_come();
  EXPECT_EQ(ask(Spread{file, {{0, 2, piece.object}}}).fault, Fault::none);
}

TEST_F(ClientSessionTest, AWriteSentAgainCarriesWhatItsWriterHadSeen) {
  begin();
  const data::PieceRef piece = put({1});
  ASSERT_EQ(ask(Write{file, 0, piece, 0, 1, {}, clock_of(3, 4)}).error, Error::none);
  EXPECT_EQ(metadata.writes_first_sent, (std::vector<std::optional<meta::Seen>>{clock_of(3, 4)}));
}

TEST_F(ClientSessionTest, AnAppendIsNamedForThisSession) {
  begin();
  const data::PieceRef piece = put({1});
  const Response got = ask(Append{file, 6, {}, piece, 0, 1, {}});
  ASSERT_TRUE(std::holds_alternative<meta::Appended>(got.result));
  EXPECT_EQ(got.proofs.size(), 1u);
  ASSERT_EQ(metadata.appends.size(), 1u);
  EXPECT_EQ(metadata.appends[0].id.session, session_id);
  EXPECT_EQ(metadata.appends[0].id.sequence, 6u);
}

TEST_F(ClientSessionTest, AChangeSentTwiceIsMadeOnce) {
  begin();
  const Request make = request(Make{home, "x", {}, {}});
  EXPECT_EQ(only(send(make)).error, Error::none);
  EXPECT_EQ(only(send(make)).error, Error::none) << "run again, it would be exists";
}

TEST_F(ClientSessionTest, ASecondRequestInABusySlotIsRefusedAndALateOneIsNotAnswered) {
  begin();
  const Request early = request(Getattr{file});
  metadata.hold_answers(true);
  const Sent first = send(request(Getattr{home}));
  EXPECT_EQ(ask(Getattr{home}).fault, Fault::refused);
  metadata.hold_answers(false);
  while (metadata.held() > 0) {
    metadata.release_answers();
    tasks.drain();
  }
  EXPECT_EQ(only(first).fault, Fault::none);
  EXPECT_TRUE(send(early)->empty());
}

TEST_F(ClientSessionTest, AFaultOfTheEngineIsTheAnswer) {
  begin();
  metadata.fail_next(Fault::unavailable);
  EXPECT_EQ(ask(Statfs{}).fault, Fault::unavailable);
}

TEST_F(ClientSessionTest, AClientThatStopsAskingLosesItsLocksAndOneThatRenewsKeepsThem) {
  begin();
  ASSERT_EQ(ask(lock_of(file, 1, Waits::no)).fault, Fault::none);
  std::optional<Fault> taken;
  others.locks.lock({lock::Place(file), {lock::Kind::flock, 1}, 6, {0, 9, lock::Mode::write}}, io.get_executor(), [&](auto got) { taken = got.fault; });
  for (int i = 0; i < 6; ++i) {
    tasks.pass(20s);
    ASSERT_EQ(ask(Renew{}).fault, Fault::none);
  }
  EXPECT_FALSE(taken);
  tasks.pass(40s);
  EXPECT_EQ(taken, Fault::none);
  // Back again, it is told.
  EXPECT_EQ(ask(Renew{}).fault, Fault::failed);
  EXPECT_EQ(ask(LockStands{file, {lock::Kind::flock, 1}}).fault, Fault::failed);
}

TEST_F(ClientSessionTest, ALockTakenIsAnsweredWithItsLeaseAndTheProofOfIt) {
  SessionToken token{};
  token.fill(4);
  open();
  ASSERT_EQ(ask(Begin{token, {}}).fault, Fault::none);
  uint64_t holder = 0;
  for (const Waits waits : {Waits::no, Waits::until_deadline, Waits::for_ever}) {
    TakeLock take = lock_of(file, ++holder, waits);
    take.want.range = {holder * 100, holder * 100 + 9, lock::Mode::write};
    const Response got = ask(take);
    ASSERT_EQ(got.fault, Fault::none);
    ASSERT_TRUE(std::holds_alternative<ProvenLease>(got.result)) << holder;
    const auto& under = std::get<ProvenLease>(got.result);
    EXPECT_EQ(under.lease, locks.lease_id(1));
    EXPECT_TRUE(handles.proven(capability.id, token, take.want.holder, under));
  }
}

TEST_F(ClientSessionTest, ALockOfAnotherStoreNodeIsTakenOverByItsProof) {
  test::MountLocks old{cluster, tasks, time, io.get_executor(), 3, lock::Renewal::when_asked};
  const TakeLock take = lock_of(file, 1, Waits::no);
  std::optional<Fault> taken;
  old.locks.try_lock(take.want, 5s, io.get_executor(), [&](auto got) { taken = got.fault; });
  tasks.drain();
  ASSERT_EQ(taken, Fault::none);

  SessionToken token{};
  token.fill(4);
  open();
  ASSERT_EQ(ask(Begin{token, {}}).fault, Fault::none);
  const Response got = ask(TakeOver{lock::Place(file), take.want.holder, 5, handles.prove(capability.id, token, take.want.holder, old.lease_id(1))});
  ASSERT_EQ(got.fault, Fault::none);
  ASSERT_EQ(got.error, Error::none);
  ASSERT_TRUE(std::holds_alternative<TakenOver>(got.result));
  const auto& over = std::get<TakenOver>(got.result);
  EXPECT_EQ(over.ranges, lock::Ranges{take.want.range});
  EXPECT_EQ(over.under.lease, locks.lease_id(1));
  EXPECT_TRUE(handles.proven(capability.id, token, take.want.holder, over.under));
  EXPECT_EQ(cluster.table(file).held({locks.lease_id(1), lock::Kind::flock, 1}), lock::Ranges{take.want.range});
}

TEST_F(ClientSessionTest, ALockWhoseOldLeaseEndedIsToldAsLost) {
  SessionToken token{};
  open();
  ASSERT_EQ(ask(Begin{token, {}}).fault, Fault::none);
  const lock::Holder holder{lock::Kind::flock, 1};
  EXPECT_EQ(ask(TakeOver{lock::Place(file), holder, 5, handles.prove(capability.id, token, holder, others.lease_id(9))}).fault, Fault::failed);
}

TEST_F(ClientSessionTest, ATakeoverWithoutThisSessionsAndThisHoldersProofIsRefusedBeforeItRuns) {
  test::MountLocks old{cluster, tasks, time, io.get_executor(), 3, lock::Renewal::when_asked};
  const lock::Holder holder{lock::Kind::flock, 1};
  old.locks.try_lock(lock_of(file, 1, Waits::no).want, 5s, io.get_executor(), [](auto) {});
  tasks.drain();
  const lock::Table before = cluster.table(file);
  ASSERT_EQ(before.owners().size(), 1u);

  SessionToken token{}, another{};
  token.fill(4);
  another.fill(5);
  open();
  ASSERT_EQ(ask(Begin{token, {}}).fault, Fault::none);
  const auto refused = [&](const ProvenLease& under) {
    const Response got = ask(TakeOver{lock::Place(file), holder, 5, under});
    EXPECT_EQ(got.fault, Fault::none);
    return got.error;
  };
  const lock::LeaseId lease = old.lease_id(1);
  EXPECT_EQ(refused(handles.prove(capability.id, another, holder, lease)), Error::stale);
  EXPECT_EQ(refused(handles.prove(capability.id, token, {lock::Kind::flock, 2}, lease)), Error::stale);
  EXPECT_EQ(refused(handles.prove(capability.id, token, {lock::Kind::record, 1}, lease)), Error::stale);
  EXPECT_EQ(refused({lease, {}}), Error::stale);
  ProvenLease other_lease = handles.prove(capability.id, token, holder, old.lease_id(2));
  other_lease.lease = lease;
  EXPECT_EQ(refused(other_lease), Error::stale);
  EXPECT_EQ(locks.registers.changes + locks.registers.lease_changes + locks.registers.lease_reads, 0);
  EXPECT_EQ(cluster.table(file).encode(), before.encode());
}

TEST_F(ClientSessionTest, ALaterBeginMayNotNameAnotherSession) {
  SessionToken token{}, another{};
  token.fill(4);
  another.fill(5);
  open();
  // Named by the first, though it did not succeed.
  const Sent first = send(request(Begin{token, clock_of(1, 5)}));
  fence.time_out();
  tasks.drain();
  ASSERT_EQ(only(first).fault, Fault::timed_out);
  EXPECT_EQ(ask(Begin{another, {}}).fault, Fault::refused);
  EXPECT_EQ(ask(Begin{token, {}}).fault, Fault::none);
  EXPECT_EQ(ask(Begin{another, {}}).fault, Fault::refused);
  EXPECT_EQ(ask(Getattr{home}).fault, Fault::none);
}

TEST_F(ClientSessionTest, ALockInTheWayIsToldAsAProcessAndARange) {
  begin();
  ASSERT_EQ(ask(lock_of(file, 1, Waits::no)).fault, Fault::none);
  const Response got = ask(TestLock{lock_of(file, 2, Waits::no).want});
  ASSERT_TRUE(std::holds_alternative<Tested>(got.result));
  EXPECT_EQ(std::get<Tested>(got.result).blocking, (Blocking{5, {0, 9, lock::Mode::write}}));
}

TEST_F(ClientSessionTest, AWaitForALockEndsWhenItIsInterruptedEvenBeforeTheLocksWereAsked) {
  begin();
  ASSERT_EQ(ask(lock_of(file, 1, Waits::no)).fault, Fault::none);
  Request waiting = request(lock_of(file, 2, Waits::for_ever), 1);
  waiting.within_ms = 0;
  const Sent waited = send(waiting);
  EXPECT_TRUE(waited->empty());
  EXPECT_EQ(ask(InterruptLock{waiting.number}).fault, Fault::none);
  EXPECT_EQ(only(waited).fault, Fault::cancelled);

  metadata.hold_answers(true);
  Request held = request(lock_of(inner, 2, Waits::for_ever), 1);
  held.within_ms = 0;
  const Sent stopped = send(held);
  EXPECT_EQ(ask(InterruptLock{held.number}).fault, Fault::none);
  metadata.hold_answers(false);
  while (metadata.held() > 0) {
    metadata.release_answers();
    tasks.drain();
  }
  EXPECT_EQ(only(stopped).fault, Fault::cancelled);
  EXPECT_TRUE(cluster.table(inner).owners().empty());
}

TEST_F(ClientSessionTest, TheEndLetsGoOfAllTheSessionHadAndRefusesWhatFollows) {
  begin();
  const data::PieceRef piece = put({1, 2});
  ASSERT_EQ(ask(Hold{file}).error, Error::none);
  ASSERT_EQ(ask(Unlink{home, "f", {}}).error, Error::none);
  ASSERT_EQ(ask(lock_of(inner, 1, Waits::no)).fault, Fault::none);
  const Sent waited = send(request(lock_of(inner, 2, Waits::for_ever), 1));
  ASSERT_TRUE(waited->empty());
  EXPECT_EQ(ask(End{}).fault, Fault::none);
  EXPECT_EQ(only(waited).fault, Fault::cancelled);
  EXPECT_EQ(pins.count(session_id), 0u);
  EXPECT_EQ(metadata.space().getattr(file.ino).error, Error::stale);
  EXPECT_EQ(ask(Getattr{home}).fault, Fault::refused);
  EXPECT_EQ(ask(Begin{}).fault, Fault::refused);
}

// Nothing more is asked of the session, so it cannot find out for itself.
TEST_F(ClientSessionTest, AWaitForEverEndsWithTheCapabilityItWasAskedUnder) {
  test::CapabilityStoreFake store;
  dannan::test::SeededEntropy entropy{7};
  const dannan::status::ScopedLogger log(std::make_shared<dannan::status::NullSink>(), "clients");
  Capabilities capabilities({store, mac, entropy, wall}, dannan::crypto::Secret(std::vector<uint8_t>(32, 2)), volume::VolumeId{{1}}, true, log);
  const dannan::contract::Schedule schedule = tasks.schedule();
  const Capability terms = capability;
  for (const bool revoked : {true, false}) {
    SCOPED_TRACE(revoked ? "revoked" : "ended");
    capability = terms;
    capability.expires_ms = wall.unix_ms() + 60'000;
    capabilities.issue(capability, Thumbprint{1}, 1s, io.get_executor(), [this](auto got) {
      ASSERT_TRUE(got.ok() && got.value.ok());
      capability = got.value.value;
    });
    tasks.drain();
    begin();
    OpenSessions sessions(capabilities, wall, schedule, io.get_executor(), {}, log);
    bool over = false;
    sessions.founded("one");
    sessions.open(session_id, capability, Thumbprint{1}, "one", [this, &over] { session->end(1s, io.get_executor(), [&over](auto got) { over = got.ok(); }); });
    ASSERT_EQ(ask(lock_of(file, 1, Waits::no)).fault, Fault::none);
    const Sent waited = send(request(lock_of(file, 2, Waits::for_ever), 1));
    sessions.head_moved();
    tasks.drain();
    EXPECT_TRUE(waited->empty());
    if (revoked) {
      store.held.at(capability.id).revoked = true;
      sessions.head_moved();
      tasks.drain();
    } else {
      wall.advance_us(60'000'000);
      tasks.pass(60s);
    }
    EXPECT_EQ(only(waited).fault, Fault::cancelled);
    EXPECT_TRUE(over);
    sessions.stop(io.get_executor(), [](auto) {});
    tasks.drain();
  }
}

// The pins do not say in which order they took the two, so the piece may not be held.
TEST_F(ClientSessionTest, APieceLetGoWhileItIsPutAgainIsNotLaidAndIsLetGoAtTheEnd) {
  begin();
  const data::PieceRef piece = put({1, 2});
  int answered = 0;
  const auto count = [&answered](const Response& response) { answered += response.fault == Fault::none ? 1 : 0; };
  // The put reaches the pins while the letting go is still under way there.
  session->ask(request(Put{{1, 2}}, 1), count);
  io.poll_one();
  session->ask(request(Unstage{piece.object}, 2), count);
  tasks.drain();
  EXPECT_EQ(answered, 2);
  const bool held = pins.holds(session_id, piece.object);
  EXPECT_EQ(ask(Write{file, 0, piece, 0, 2, {}, std::nullopt}).fault == Fault::none, held && metadata.writes_first_sent.size() == 1);
  EXPECT_EQ(put({1, 2}), piece);
  EXPECT_EQ(ask(Write{file, 0, piece, 0, 2, {}, std::nullopt}).fault, Fault::none);
  EXPECT_EQ(ask(End{}).fault, Fault::none);
  EXPECT_EQ(pins.count(session_id), 0u);
}

// A piece whose hold is granted after the end would otherwise be held by no one's leave.
TEST_F(ClientSessionTest, TheEndWaitsForWhatIsUnderWayAndLeavesNoPieceHeld) {
  begin();
  pieces.hold(true);
  const Sent putting = send(request(Put{{1, 2}}, 1));
  std::optional<Fault> ended;
  session->end(5s, io.get_executor(), [&](auto got) { ended = got.fault; });
  tasks.drain();
  EXPECT_FALSE(ended);
  pieces.hold(false);
  pieces.release();
  tasks.drain();
  EXPECT_EQ(only(putting).fault, Fault::cancelled);
  EXPECT_EQ(ended, Fault::none);
  EXPECT_EQ(pins.count(session_id), 0u);
}

TEST_F(ClientSessionTest, AnEndThatFailedIsAskedAgainAndGoesOn) {
  begin();
  put({1, 2});
  pins.fail_next(Fault::unavailable);
  EXPECT_EQ(ask(End{}).fault, Fault::unavailable);
  EXPECT_EQ(pins.count(session_id), 1u);
  EXPECT_EQ(ask(End{}).fault, Fault::none);
  EXPECT_EQ(pins.count(session_id), 0u);
}

TEST_F(ClientSessionTest, ARequestPastItsDeadlineGoesNoFurther) {
  begin();
  metadata.hold_answers(true);
  const Sent below = send(request(Make{inner, "x", {}, {}}));
  // The walk up from the directory is answered once the time is over: the change is not asked for.
  time.advance(6s);
  metadata.hold_answers(false);
  metadata.release_answers();
  tasks.drain();
  EXPECT_EQ(only(below).fault, Fault::timed_out);
  EXPECT_EQ(metadata.space().lookup(inner.ino, "x").error, Error::no_entry);
}

TEST_F(ClientSessionTest, AQuotasCountIsOpenFromTheFirstBeginThatSucceedsToTheEnd) {
  capability.quota = {100, 10};
  open();
  metadata.fail_next(Fault::unavailable);
  EXPECT_EQ(ask(Begin{}).fault, Fault::unavailable);
  EXPECT_EQ(usage.opens, 0);
  EXPECT_EQ(ask(Begin{}).fault, Fault::none);
  EXPECT_EQ(ask(Begin{}).fault, Fault::none);
  EXPECT_EQ(usage.opens, 1);
  EXPECT_EQ(usage.users[home.ino], 1);

  metadata.hold_answers(true);
  const Sent making = send(request(Make{home, "x", {}, {}}, 1));
  const Sent ending = send(request(End{}, 2));
  EXPECT_EQ(usage.closes, 0) << "a change is under way";
  metadata.hold_answers(false);
  metadata.release_answers();
  tasks.drain();
  EXPECT_EQ(only(ending).fault, Fault::none);
  EXPECT_EQ(usage.closes, 1);
  EXPECT_TRUE(usage.unsettled.empty());
  EXPECT_EQ(ask(End{}).fault, Fault::none);
  EXPECT_EQ(usage.closes, 1);
  EXPECT_EQ(usage.users[home.ino], 0);
}

TEST_F(ClientSessionTest, AClientWithNoQuotaIsNeitherCountedNorBounded) {
  begin();
  EXPECT_EQ(ask(Make{home, "x", {}, {}}).error, Error::none);
  EXPECT_EQ(ask(write_of(put({1, 2}), 0)).error, Error::none);
  const Response got = ask(Statfs{});
  ASSERT_TRUE(std::holds_alternative<meta::StatFs>(got.result));
  EXPECT_EQ(std::get<meta::StatFs>(got.result).quota, meta::Quota{});
  EXPECT_EQ(std::get<meta::StatFs>(got.result).bytes, 2u);
  EXPECT_EQ(ask(End{}).fault, Fault::none);
  EXPECT_EQ(usage.opens + usage.closes + usage.takes, 0);
}

TEST_F(ClientSessionTest, AChangeThatWouldPassTheQuotaIsRefusedAndNotMade) {
  capability.quota = {4, 3};
  usage.counted = {3, 3};
  begin();
  const data::PieceRef piece = put({1, 2});
  EXPECT_EQ(ask(Make{home, "x", {}, {}}).error, Error::quota);
  EXPECT_EQ(ask(write_of(piece, 0)).error, Error::quota);
  EXPECT_EQ(ask(Append{file, 1, {}, piece, 0, 2, {}}).error, Error::quota);
  EXPECT_EQ(ask(Setxattr{file, "user.a", {1}, {}, {}}).error, Error::quota);
  EXPECT_EQ(metadata.space().lookup(home.ino, "x").error, Error::no_entry);
  EXPECT_TRUE(metadata.writes_first_sent.empty());
  EXPECT_TRUE(metadata.appends.empty());
  EXPECT_EQ(metadata.space().getxattr(file.ino, "user.a", {}).error, Error::no_data);
  EXPECT_TRUE(usage.held.empty());
  // What does fit is let through.
  EXPECT_EQ(ask(write_of(put({3}), 0)).error, Error::none);
}

TEST_F(ClientSessionTest, EachBoundOfAQuotaStandsAloneAndNoneIsNoBound) {
  begin_at_the_top({0, 1});
  usage.counted = {500, 1};
  EXPECT_EQ(ask(write_of(put({1, 2}), 0)).error, Error::none);
  EXPECT_EQ(ask(Make{home, "x", {}, {}}).error, Error::quota);
}

TEST_F(ClientSessionTest, WhatFreesOrAddsNothingIsDoneThoughTheQuotaIsPassed) {
  begin_at_the_top({10, 1});
  ASSERT_EQ(ask(write_of(put({1, 2}), 0)).error, Error::none);
  ASSERT_EQ(ask(Setxattr{file, "user.a", {1}, {}, {}}).error, Error::none);
  usage.follow({50, 50});
  ASSERT_EQ(ask(Make{home, "x", {}, {}}).error, Error::quota);
  const data::PieceRef piece = put({3, 4});
  EXPECT_EQ(ask(Unstage{piece.object}).fault, Fault::none);
  meta::SetAttr longer;
  longer.size = 100;
  for (const Operation& operation :
       std::vector<Operation>{Setattr{file, longer, {}}, Punch{file, 0, 1, {}}, Removexattr{file, "user.a", {}}, Link{file, home, "g", {}},
                              Rename{home, "g", inner, "g", {}, {}}, Unlink{inner, "g", {}}, Hold{file}, Release{file}, Rmdir{home, "a", {}}}) {
    const Response got = ask(operation);
    EXPECT_EQ(got.fault, Fault::none) << operation.index();
    EXPECT_EQ(got.error, Error::none) << operation.index();
  }
}

TEST_F(ClientSessionTest, AnOverwriteAtTheQuotaTakesOnlyWhatItAdds) {
  begin_at_the_top({4, 0});
  ASSERT_EQ(ask(write_of(put({1, 2, 3, 4}), 0)).error, Error::none);
  usage.follow({4, 1});
  const data::PieceRef four = put({5, 6, 7, 8});
  EXPECT_EQ(ask(write_of(four, 0)).error, Error::none);
  EXPECT_EQ(ask(write_of(put({9, 9}), 2)).error, Error::none);
  // Half of it lies over the file, and half past its end.
  EXPECT_EQ(ask(write_of(four, 2)).error, Error::quota);
  usage.follow({2, 1});
  EXPECT_EQ(ask(write_of(four, 2)).error, Error::none);
}

TEST_F(ClientSessionTest, AnOverwriteLongerThanAnAnswerOfExtentsIsFreedInFull) {
  const uint64_t size = meta::extents_range_max + 2;
  begin_at_the_top({size, 0});
  ASSERT_EQ(ask(write_of(put(data::Bytes(size, 1)), 0)).error, Error::none);
  usage.follow({size, 1});
  const data::PieceRef again = put(data::Bytes(size, 2));
  EXPECT_EQ(ask(write_of(again, 0)).error, Error::none);
  EXPECT_EQ(ask(write_of(again, 1)).error, Error::quota);
}

TEST_F(ClientSessionTest, AWriteSaidToBeLongerThanItsPieceIsNotLookedUnder) {
  begin_at_the_top({4, 0});
  const data::PieceRef piece = put({1, 2});
  const int before = metadata.calls;
  EXPECT_EQ(ask(Write{file, 0, piece, 0, uint64_t{1} << 60, {}, std::nullopt}).error, Error::invalid);
  EXPECT_EQ(ask(Write{file, UINT64_MAX, piece, 0, 2, {}, std::nullopt}).error, Error::file_too_big);
  usage.counted = {4, 1};
  EXPECT_EQ(ask(Write{file, UINT64_MAX, piece, 0, 2, {}, std::nullopt}).error, Error::file_too_big);
  EXPECT_EQ(metadata.calls, before + 3) << "the engine was asked for each write and nothing else";
}

TEST_F(ClientSessionTest, AMakeOfANameThatIsThereSaysSoAtTheQuota) {
  begin_at_the_top({0, 1});
  metadata.lose_next();
  EXPECT_EQ(ask(Make{home, "x", {}, {}}).fault, Fault::timed_out);
  usage.follow({0, 1});
  EXPECT_EQ(ask(Make{home, "x", {}, {}}).error, Error::exists) << "it had landed";
  EXPECT_EQ(ask(Make{home, "y", {}, {}}).error, Error::quota);
}

TEST_F(ClientSessionTest, AnAttributeSetAgainTakesOnlyWhatItAdds) {
  begin_at_the_top({10, 0});
  const meta::Caller writer{1000, 1000, {}};
  meta::SetAttr write_only;
  write_only.mode = 0622;
  ASSERT_EQ(ask(Setattr{file, write_only, {}}).error, Error::none);
  ASSERT_EQ(ask(Setxattr{file, "user.a", {1, 2, 3, 4}, {}, writer}).error, Error::none);
  usage.follow({10, 1});
  EXPECT_EQ(ask(Setxattr{file, "user.a", {5, 6, 7, 8}, {}, writer}).error, Error::none) << "by one who may not read it";
  EXPECT_EQ(ask(Setxattr{file, "user.a", {1, 2, 3, 4, 5}, {}, writer}).error, Error::quota);
  EXPECT_EQ(ask(Setxattr{file, "user.b", {}, {}, writer}).error, Error::quota);
  EXPECT_EQ(ask(Setxattr{file, "user.a", {1}, {}, writer}).error, Error::none);
}

TEST_F(ClientSessionTest, AnAppendThatFilledTheQuotaUnseenIsNotRefusedWhenSentAgain) {
  begin_at_the_top({2, 0});
  const data::PieceRef piece = put({1, 2});
  const Append first{file, 1, {}, piece, 0, 2, {}};
  metadata.lose_next();
  EXPECT_EQ(ask(first).fault, Fault::timed_out);
  usage.follow({2, 1});
  // This one was not made, which says nothing of the first.
  metadata.fail_next(Fault::unavailable);
  EXPECT_EQ(ask(first).fault, Fault::unavailable);
  const Response got = ask(first);
  EXPECT_EQ(got.error, Error::none);
  ASSERT_TRUE(std::holds_alternative<meta::Appended>(got.result));
  EXPECT_EQ(std::get<meta::Appended>(got.result).attr.size, 2u) << "laid once";
  EXPECT_EQ(ask(Append{file, 2, {}, piece, 0, 2, {}}).error, Error::quota);
  EXPECT_EQ(ask(first).error, Error::quota) << "answered, it is remembered no longer";
}

TEST_F(ClientSessionTest, TheAppendsWhoseAnswersWereLostAreRememberedToABound) {
  std::vector<InodeRef> files;
  for (size_t i = 0; i <= lost_appends_max; ++i) files.push_back(made(home, "n" + std::to_string(i), Type::regular));
  begin_at_the_top({files.size(), 0});
  const data::PieceRef piece = put({1});
  for (const InodeRef& each : files) {
    metadata.lose_next();
    ASSERT_EQ(ask(Append{each, 1, {}, piece, 0, 1, {}}).fault, Fault::timed_out);
  }
  usage.follow({files.size(), files.size()});
  EXPECT_EQ(ask(Append{files.front(), 1, {}, piece, 0, 1, {}}).error, Error::quota);
  EXPECT_EQ(ask(Append{files.at(1), 1, {}, piece, 0, 1, {}}).error, Error::none);
  EXPECT_EQ(ask(Append{files.back(), 1, {}, piece, 0, 1, {}}).error, Error::none);
}

TEST_F(ClientSessionTest, RoomIsGivenBackOnlyForAChangeThatWillNotHappen) {
  begin_at_the_top({0, 100});
  EXPECT_EQ(ask(Make{home, "f", {}, {}}).error, Error::exists);
  EXPECT_TRUE(usage.held.empty());
  metadata.fail_next(Fault::unavailable);
  EXPECT_EQ(ask(Make{home, "x", {}, {}}).fault, Fault::unavailable);
  EXPECT_TRUE(usage.held.empty());
  metadata.fail_next(Fault::cancelled);
  EXPECT_EQ(ask(Make{home, "x", {}, {}}).fault, Fault::cancelled);
  EXPECT_EQ(usage.held.size(), 1u);
  metadata.lose_next();
  EXPECT_EQ(ask(Make{home, "x", {}, {}}).fault, Fault::timed_out);
  EXPECT_EQ(usage.held.size(), 2u);
  EXPECT_EQ(ask(Make{home, "y", {}, {}}).error, Error::none);
  EXPECT_EQ(usage.held.size(), 3u);
  EXPECT_TRUE(usage.unsettled.empty());
  EXPECT_FALSE(usage.settled_twice);
}

TEST_F(ClientSessionTest, TwoSessionsOfOneRootDoNotEachTakeTheLastOfAQuota) {
  begin_at_the_top({0, 1});
  const std::unique_ptr<Session> first = std::move(session);
  open(session_id + 1);
  ASSERT_EQ(ask(Begin{}).fault, Fault::none);
  EXPECT_EQ(usage.users[meta::root_ino], 2);
  EXPECT_EQ(ask(Make{home, "x", {}, {}}).error, Error::none);
  EXPECT_EQ(ask(End{}).fault, Fault::none);
  EXPECT_EQ(usage.users[meta::root_ino], 1);
  auto answer = std::make_shared<std::vector<Response>>();
  first->ask(request(Make{home, "y", {}, {}}), [answer](const Response& response) { answer->push_back(response); });
  tasks.drain();
  EXPECT_EQ(only(answer).error, Error::quota);
}

TEST_F(ClientSessionTest, StatfsUnderAQuotaIsOfTheSubtreeAndGivesTheQuota) {
  capability.quota = {100, 10};
  usage.counted = {7, 3};
  begin();
  const Response got = ask(Statfs{});
  ASSERT_TRUE(std::holds_alternative<meta::StatFs>(got.result));
  const auto& stat = std::get<meta::StatFs>(got.result);
  EXPECT_EQ(stat.bytes, 7u);
  EXPECT_EQ(stat.inodes, 3u);
  EXPECT_EQ(stat.max_name, meta::name_max);
  EXPECT_EQ(stat.quota, (meta::Quota{100, 10}));
  usage.failure = Fault::timed_out;
  EXPECT_EQ(ask(Statfs{}).fault, Fault::timed_out);
}

}  // namespace
}  // namespace ath::client
