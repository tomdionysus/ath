//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// A client's session over the connections it loses (decisions 89 and 90; M.36 and M.37), against real
// sessions on two store nodes of one filesystem. A change is made once, or its caller is told that it
// may have been; what the client has seen, holds and has locked goes with it to another store node before
// it asks anything there; and a lock that did not come along is told to its holder.

#include <gtest/gtest.h>

#include <boost/asio/io_context.hpp>
#include <chrono>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "ath/client/remote_session.h"
#include "ath/client/session.h"
#include "ath/test/fakes/client_fakes.h"
#include "ath/test/fakes/data_fakes.h"
#include "ath/test/fakes/fs_fakes.h"
#include "ath/test/fakes/lock_fakes.h"
#include "ath/test/fakes/meta_fakes.h"
#include "dannan/crypto/openssl/adapters.h"

namespace ath::client {
namespace {

using namespace std::chrono_literals;
using meta::Error;
using meta::InodeRef;
using meta::Type;

HeadClock clock_of(uint8_t author, uint64_t sequence) {
  dagda::heads::NodeId id;
  id.bytes.fill(author);
  return {{id, sequence}};
}

InodeRef ref(const meta::Attr& attr) { return {attr.ino, attr.generation}; }

class ClientRemoteSessionTest : public ::testing::Test {
 protected:
  using Answer = RemoteSession::Answer;
  using Answers = std::shared_ptr<std::vector<Answer>>;

  // One client's session on a store node, with the locks that node runs for it.
  struct Served {
    std::unique_ptr<test::MountLocks> locks;
    std::unique_ptr<Session> session;
  };
  // A store node. It forgets the client when it restarts, and a Begin starts anew; what it served
  // before is kept aside, its locks not given up.
  struct StoreNode {
    std::vector<Served> served;
    bool knows = false;
    test::FenceFake fence;
    test::StagePinsFake pins;

    test::MountLocks& locks() { return *served.back().locks; }
  };

  ClientRemoteSessionTest() {
    file = made("f", Type::regular);
    capability.id.fill(9);
    capability.root = meta::root_ino;
    metadata.getattr(meta::root_ino, 1s, io.get_executor(), [&](auto got) { capability.root = ref(got.value.value); });
    tasks.drain();
    capability.expires_ms = wall.unix_ms() + 3'600'000;
    token.fill(4);
    for (StoreNode* node : {&first, &second}) {
      connection.nodes.push_back({[this, node](const Request& request, Requests::Send send) { serve(*node, request, std::move(send)); }});
    }
    timing.longest_wait = 1s;
  }

  InodeRef made(const std::string& name, Type type) {
    InodeRef out;
    metadata.make(meta::root_ino, name, {type, 0755, 0, ""}, {}, 1s, io.get_executor(), [&](auto got) {
      ASSERT_TRUE(got.ok() && got.value.ok()) << name;
      out = ref(got.value.value);
    });
    tasks.drain();
    return out;
  }
  bool exists(const std::string& name) {
    bool out = false;
    metadata.lookup(meta::root_ino, name, 1s, io.get_executor(), [&](auto got) { out = got.ok() && got.value.ok(); });
    tasks.drain();
    return out;
  }

  void serve(StoreNode& node, const Request& request, Requests::Send send) {
    if (std::holds_alternative<Begin>(request.operation)) {
      Served next;
      next.locks = std::make_unique<test::MountLocks>(cluster, tasks, time, io.get_executor(), ++tag, lock::Renewal::when_asked);
      lock::RegisterLocks& locks = next.locks->locks;
      next.session = std::make_unique<Session>(
          tag, capability,
          Session::Services{metadata, pieces, hash, node.pins, locks,
                            [&locks](auto deadline, auto executor, auto done) { locks.keep(deadline, executor, std::move(done)); },
                            [&locks](auto executor, auto done) { locks.lease(executor, std::move(done)); },
                            [&locks](const TakeOver& over, auto deadline, auto executor, auto done) {
                              locks.take_over(over.place, over.holder, over.pid, over.under.lease, deadline, executor, std::move(done));
                            },
                            node.fence, [&node] { return node.fence.head(); }, handles, wall, time},
          io.get_executor());
      node.served.push_back(std::move(next));
      node.knows = true;
    }
    if (!node.knows) return send(Response{request.number, Fault::refused, Error::none, {}, {}, {}});
    node.served.back().session->ask(request, std::move(send));
  }

  void open() {
    remote = std::make_unique<RemoteSession>(connection, token, time, tasks.schedule(), [] { return uint64_t{0}; }, limits, timing, io.get_executor());
  }
  // Begins on the first store node.
  void start() {
    open();
    std::optional<Response> got;
    remote->start(5s, io.get_executor(), [&](Response response) { got = std::move(response); });
    tasks.drain();
    ASSERT_TRUE(got);
    ASSERT_EQ(got->fault, Fault::none);
  }
  // The store nodes are both gone, and the client knows.
  void cut() {
    for (auto& node : connection.nodes) node.up = false;
    connection.drop();
    tasks.drain();
  }
  // Only the second is back, and the client has found it.
  void move() {
    connection.nodes[1].up = true;
    tasks.pass(1s);
    ASSERT_EQ(connection.server(), 1u);
  }

  std::vector<Proof> proofs_of(const Operation& operation) const {
    std::vector<Proof> out;
    for (const InodeRef& ino : inodes_of(operation)) {
      meta::Attr attr;
      attr.ino = ino.ino;
      attr.generation = ino.generation;
      Response given;
      given.result = attr;
      handles.prove(capability.id, given);
      out.push_back(given.proofs.at(0));
    }
    return out;
  }
  // `overs` gets what each request answered in doubt came to.
  using Overs = std::vector<std::optional<Response>>;
  Answers send(Operation operation, std::optional<std::chrono::milliseconds> within = 5000ms, RemoteSession::Ticket* ticket = nullptr, Overs* overs = nullptr) {
    auto out = std::make_shared<std::vector<Answer>>();
    std::vector<Proof> proofs = proofs_of(operation);
    const auto given = remote->ask(
        std::move(operation), std::move(proofs), within, io.get_executor(), [out](Answer got) { out->push_back(std::move(got)); },
        [overs, out](std::optional<Response> late) {
          EXPECT_EQ(out->size(), 1u) << "over before it was answered";
          if (overs != nullptr) overs->push_back(std::move(late));
        });
    if (ticket != nullptr) *ticket = given;
    tasks.drain();
    return out;
  }
  static Answer only(const Answers& answers) {
    EXPECT_EQ(answers->size(), 1u);
    return answers->empty() ? Answer{Response{0, Fault::invalid, Error::none, {}, {}, {}}, {}} : answers->front();
  }
  Response ask(Operation operation) { return only(send(std::move(operation))).response; }

  Make make_of(const std::string& name) const { return {capability.root, name, {Type::regular, 0644, 0, ""}, {}}; }
  TakeLock lock_of(uint64_t holder, Waits waits = Waits::no) const {
    return {{lock::Place(file), {lock::Kind::flock, holder}, 5, {0, 9, lock::Mode::write}}, waits};
  }
  Unlock unlock_of(uint64_t holder) const { return {lock::Place(file), {lock::Kind::flock, holder}, 0, lock::last_byte}; }
  LockStands stands_of(uint64_t holder) const { return {file, {lock::Kind::flock, holder}}; }

  boost::asio::io_context io;
  test::TimeFake time;
  test::WallFake wall;
  test::MetadataFake metadata{wall, {}};
  test::PieceStoreFake pieces;
  test::HashFake hash;
  test::TasksFake tasks{io, time};
  test::LockCluster cluster;
  dannan::crypto::openssl::EvpHmac mac{dannan::crypto::algorithm::sha384};
  Handles handles{mac, dannan::crypto::Secret(std::vector<uint8_t>(32, 1))};
  Capability capability;
  SessionToken token{};
  InodeRef file;
  uint8_t tag = 10;
  test::MountLocks others{cluster, tasks, time, io.get_executor(), 2};
  StoreNode first, second;
  test::ConnectionFake connection{time};
  RemoteSession::Limits limits;
  RemoteSession::Timing timing;
  std::unique_ptr<RemoteSession> remote;
};

TEST_F(ClientRemoteSessionTest, TheStartAnswersWithTheRootAndEveryRequestIsAnswered) {
  open();
  std::optional<Response> got;
  remote->start(5s, io.get_executor(), [&](Response response) { got = std::move(response); });
  const Answers early = send(Getattr{file});
  ASSERT_TRUE(got);
  ASSERT_TRUE(std::holds_alternative<meta::Attr>(got->result));
  EXPECT_EQ(ref(std::get<meta::Attr>(got->result)), capability.root);
  EXPECT_EQ(only(early).response.fault, Fault::none);
  EXPECT_EQ(ask(make_of("x")).error, Error::none);
  EXPECT_TRUE(exists("x"));
  EXPECT_EQ(connection.tokens, std::vector<SessionToken>{token});
}

TEST_F(ClientRemoteSessionTest, TheStartTriesTheNextServer) {
  connection.nodes[0].up = false;
  start();
  EXPECT_EQ(connection.server(), 1u);
}

TEST_F(ClientRemoteSessionTest, AStartThatReachesNobodyIsAnsweredAtItsDeadlineAndGoesOnTrying) {
  open();
  for (auto& node : connection.nodes) node.up = false;
  std::vector<Fault> got;
  remote->start(5s, io.get_executor(), [&](Response response) { got.push_back(response.fault); });
  tasks.pass(5s);
  EXPECT_EQ(got, std::vector<Fault>{Fault::timed_out});
  connection.nodes[1].up = true;
  tasks.pass(20s);
  EXPECT_EQ(ask(Getattr{file}).fault, Fault::none);
  EXPECT_EQ(got.size(), 1u);
}

TEST_F(ClientRemoteSessionTest, AClientThatIsRefusedIsToldWhy) {
  capability.expires_ms = wall.unix_ms() - 1;
  open();
  std::optional<Response> got;
  remote->start(5s, io.get_executor(), [&](Response response) { got = std::move(response); });
  const Answers queued = send(Getattr{file});
  ASSERT_TRUE(got);
  EXPECT_NE(got->error, Error::none);
  EXPECT_EQ(only(queued).response.error, got->error);
}

TEST_F(ClientRemoteSessionTest, TheWaitsBetweenRoundsGrowToTheirBound) {
  timing.longest_wait = 800ms;
  start();
  cut();
  const size_t before = connection.tried.size();
  tasks.pass(10s);
  std::vector<std::chrono::milliseconds> waits;
  for (size_t i = before; i < connection.tried.size(); ++i) {
    const auto gap = std::chrono::duration_cast<std::chrono::milliseconds>(connection.tried[i].at - connection.tried[i - 1].at);
    if (gap > 0ms) waits.push_back(gap);
  }
  ASSERT_GT(waits.size(), 5u);
  for (size_t i = 1; i < waits.size(); ++i) EXPECT_GE(waits[i], waits[i - 1]);
  EXPECT_GT(waits[2], waits[0]);
  EXPECT_LE(waits.back(), 800ms);
  EXPECT_GE(waits.back(), 400ms);
}

TEST_F(ClientRemoteSessionTest, AServerThatAcceptsAndThenDropsIsNotAskedInASpin) {
  timing.longest_wait = 10s;
  start();
  connection.drops_all = true;
  connection.drop();
  const size_t before = connection.tried.size();
  tasks.pass(10s);
  EXPECT_GT(connection.tried.size(), before);
  EXPECT_LT(connection.tried.size() - before, 40u);
}

TEST_F(ClientRemoteSessionTest, TheSessionIsRenewedOnTimeAndKeepsItsLocks) {
  start();
  ASSERT_EQ(ask(lock_of(1)).fault, Fault::none);
  tasks.pass(120s);
  EXPECT_GE(connection.sent_of<Renew>().size(), 11u);
  EXPECT_EQ(ask(stands_of(1)).fault, Fault::none);
  EXPECT_EQ(connection.tried.size(), 1u);
}

TEST_F(ClientRemoteSessionTest, AStoreNodeThatGoesSilentIsLeft) {
  start();
  connection.lose_requests = true;
  tasks.pass(timing.renew + timing.silent);
  EXPECT_GT(connection.tried.size(), 1u);
  connection.lose_requests = false;
  tasks.pass(20s);
  EXPECT_EQ(ask(Getattr{file}).fault, Fault::none);
}

TEST_F(ClientRemoteSessionTest, AChangeWhoseAnswerWasLostIsMadeOnceByTheNodeThatStillHasTheSession) {
  start();
  connection.lose_answers = true;
  const Answers made = send(make_of("x"));
  ASSERT_TRUE(exists("x"));
  ASSERT_TRUE(made->empty());
  connection.lose_answers = false;
  connection.drop();
  tasks.drain();
  EXPECT_EQ(only(made).response.fault, Fault::none);
  EXPECT_EQ(only(made).response.error, Error::none) << "made again, it would be exists";
  EXPECT_EQ(connection.server(), 0u);
  EXPECT_EQ(connection.sent_of<Begin>().size(), 1u);
}

TEST_F(ClientRemoteSessionTest, ARenewWhoseAnswerWasLostIsNotMistakenForALostSession) {
  start();
  ASSERT_EQ(ask(lock_of(1)).fault, Fault::none);
  // The store node is still at it, so a higher number in its slot would be refused.
  first.locks().registers.cut_off = true;
  connection.lose_answers = true;
  tasks.pass(timing.renew);
  ASSERT_EQ(connection.sent_of<Renew>().size(), 1u);
  connection.lose_answers = false;
  connection.drop();
  tasks.drain();
  first.locks().registers.cut_off = false;
  tasks.pass(1s);
  const auto renews = connection.sent_of<Renew>();
  ASSERT_GE(renews.size(), 2u);
  EXPECT_EQ(renews[0].request.number, renews[1].request.number);
  EXPECT_EQ(connection.sent_of<Begin>().size(), 1u);
}

TEST_F(ClientRemoteSessionTest, ARestartedNodeAtTheSameAddressIsAMoveAndALostChangeIsNotSentTwice) {
  start();
  connection.lose_answers = true;
  const Answers made = send(make_of("x"));
  const Answers appended = send(Append{file, 1, {}, {}, 0, 1, {}});
  const Answers read = send(Getattr{file});
  first.knows = false;
  connection.lose_answers = false;
  connection.drop();
  tasks.drain();
  EXPECT_EQ(connection.server(), 0u);
  EXPECT_EQ(connection.sent_of<Begin>().size(), 2u);
  EXPECT_EQ(only(made).response.fault, Fault::timed_out);
  EXPECT_EQ(only(appended).response.fault, Fault::timed_out);
  EXPECT_EQ(connection.sent_of<Make>().size(), 1u);
  EXPECT_EQ(connection.sent_of<Append>().size(), 1u);
  EXPECT_EQ(only(read).response.fault, Fault::none);
}

// The engine knows an append sent twice by its session's number, and the next store node has another.
TEST_F(ClientRemoteSessionTest, AnAppendLeftUndecidedIsNotSentToTheNextNode) {  // M.36, decision 91
  start();
  const Response put = ask(Put{{1, 2}});
  ASSERT_TRUE(std::holds_alternative<data::PieceRef>(put.result));
  const Append append{file, 7, {}, std::get<data::PieceRef>(put.result), 0, 2, {}};
  connection.lose_answers = true;
  const Answers lost = send(append);
  ASSERT_EQ(metadata.appends.size(), 1u);
  connection.lose_answers = false;
  cut();
  // Asked again before the move is made, or after it, and however often.
  move();
  EXPECT_EQ(only(lost).response.fault, Fault::timed_out);
  cut();
  const Answers queued = send(append);
  move();
  EXPECT_EQ(only(queued).response.error, Error::io);
  EXPECT_EQ(ask(append).error, Error::io);
  EXPECT_EQ(connection.sent_of<Append>().size(), 1u);
  EXPECT_EQ(metadata.appends.size(), 1u);
  // The next append is another change.
  Append next = append;
  next.sequence = 8;
  EXPECT_EQ(ask(next).fault, Fault::not_found);
  EXPECT_EQ(connection.sent_of<Append>().size(), 2u);
}

TEST_F(ClientRemoteSessionTest, AnAppendWhoseAnswerCameTooLateIsNotSentToTheNextNode) {  // M.36, decision 91
  start();
  const Response put = ask(Put{{1, 2}});
  ASSERT_TRUE(std::holds_alternative<data::PieceRef>(put.result));
  const Append append{file, 7, {}, std::get<data::PieceRef>(put.result), 0, 2, {}};
  metadata.hold_answers(true);
  const Answers late = send(append, 100ms);
  tasks.pass(100ms);
  EXPECT_EQ(only(late).response.fault, Fault::timed_out);
  metadata.hold_answers(false);
  metadata.release_answers();
  tasks.drain();
  ASSERT_EQ(metadata.appends.size(), 1u);
  cut();
  move();
  EXPECT_EQ(ask(append).error, Error::io);
  EXPECT_EQ(metadata.appends.size(), 1u);
}

TEST_F(ClientRemoteSessionTest, AnAppendWhoseRepeatWasRefusedMayStillHaveBeenLaidTheFirstTime) {  // M.36, decision 91
  start();
  const Response put = ask(Put{{1, 2}});
  ASSERT_TRUE(std::holds_alternative<data::PieceRef>(put.result));
  const auto piece = std::get<data::PieceRef>(put.result);
  const Append append{file, 7, {}, piece, 0, 2, {}};
  metadata.lose_next();
  ASSERT_EQ(ask(append).fault, Fault::timed_out);
  ASSERT_EQ(ask(Unstage{piece.object}).fault, Fault::none);
  ASSERT_EQ(ask(append).fault, Fault::not_found);
  cut();
  move();
  EXPECT_EQ(ask(append).error, Error::io);
  EXPECT_EQ(connection.sent_of<Append>().size(), 2u);
}

TEST_F(ClientRemoteSessionTest, AnAppendAskedAgainOfTheSameNodeOrNeverMadeIsSent) {  // M.36, decision 91
  start();
  // Refused by its store node, whose session never had the piece: nothing was laid.
  Append append{file, 7, {}, {}, 0, 2, {}};
  EXPECT_EQ(ask(append).fault, Fault::not_found);
  cut();
  move();
  const Response put = ask(Put{{1, 2}});
  ASSERT_TRUE(std::holds_alternative<data::PieceRef>(put.result));
  append.piece = std::get<data::PieceRef>(put.result);
  metadata.lose_next();
  const Response lost = ask(append);
  EXPECT_EQ(lost.fault, Fault::timed_out);
  const Response again = ask(append);
  EXPECT_EQ(again.fault, Fault::none);
  EXPECT_EQ(again.error, Error::none);
  EXPECT_EQ(connection.sent_of<Append>().size(), 3u);
}

// A request that a store node was sent, and that the session answered itself, is in doubt until its late
// answer, or until none can come.
TEST_F(ClientRemoteSessionTest, AnAnswerInDoubtIsFollowedByTheLateOne) {
  start();
  metadata.hold_answers(true);
  Overs overs;
  const Answers made = send(make_of("x"), 100ms, nullptr, &overs);
  tasks.pass(100ms);
  EXPECT_EQ(only(made).response.fault, Fault::timed_out);
  EXPECT_TRUE(only(made).in_doubt);
  EXPECT_TRUE(overs.empty());
  metadata.hold_answers(false);
  metadata.release_answers();
  tasks.drain();
  ASSERT_EQ(overs.size(), 1u);
  ASSERT_TRUE(overs[0]);
  EXPECT_EQ(overs[0]->fault, Fault::none);
  EXPECT_TRUE(std::holds_alternative<meta::Attr>(overs[0]->result));
}

TEST_F(ClientRemoteSessionTest, OnlyWhatAStoreNodeWasSentIsInDoubt) {
  start();
  Overs overs;
  EXPECT_FALSE(only(send(make_of("x"), 5s, nullptr, &overs)).in_doubt);
  // The store node's own refusal leaves no doubt either.
  const Answers refused = send(make_of("x"), 5s, nullptr, &overs);
  EXPECT_EQ(only(refused).response.error, Error::exists);
  EXPECT_FALSE(only(refused).in_doubt);
  cut();
  const Answers waiting = send(make_of("y"), 100ms, nullptr, &overs);
  RemoteSession::Ticket ticket = 0;
  const Answers taken_back = send(make_of("z"), 60s, &ticket, &overs);
  remote->interrupt(ticket);
  tasks.pass(100ms);
  EXPECT_EQ(only(waiting).response.fault, Fault::timed_out);
  EXPECT_FALSE(only(waiting).in_doubt);
  EXPECT_EQ(only(taken_back).response.fault, Fault::cancelled);
  EXPECT_FALSE(only(taken_back).in_doubt);
  move();
  EXPECT_TRUE(overs.empty());
}

TEST_F(ClientRemoteSessionTest, WhatIsNotSentToTheNextNodeIsOverAtTheMove) {
  start();
  connection.lose_answers = true;
  Overs made_overs, locked_overs;
  const Answers made = send(make_of("x"), 60s, nullptr, &made_overs);
  const Answers locked = send(lock_of(1), 2s, nullptr, &locked_overs);
  tasks.pass(2s);
  EXPECT_EQ(only(locked).response.fault, Fault::timed_out);
  EXPECT_TRUE(only(locked).in_doubt);
  connection.lose_answers = false;
  cut();
  // The store node it was sent to may be back with the session, and answer yet.
  EXPECT_TRUE(made->empty());
  EXPECT_TRUE(locked_overs.empty());
  move();
  EXPECT_EQ(only(made).response.fault, Fault::timed_out);
  EXPECT_TRUE(only(made).in_doubt);
  ASSERT_EQ(made_overs.size(), 1u);
  EXPECT_FALSE(made_overs[0]);
  ASSERT_EQ(locked_overs.size(), 1u);
  EXPECT_FALSE(locked_overs[0]);
}

TEST_F(ClientRemoteSessionTest, AWaitInterruptedWithNoStoreNodeIsInDoubtUntilOneIsFound) {
  start();
  ASSERT_EQ(ask(lock_of(1)).fault, Fault::none);
  Overs overs;
  RemoteSession::Ticket ticket = 0;
  const Answers waited = send(lock_of(2, Waits::for_ever), std::nullopt, &ticket, &overs);
  ASSERT_TRUE(waited->empty());
  cut();
  remote->interrupt(ticket);
  tasks.drain();
  EXPECT_EQ(only(waited).response.fault, Fault::cancelled);
  EXPECT_TRUE(only(waited).in_doubt);
  EXPECT_TRUE(overs.empty());
  // The node that has the session ends the wait. Which request it answered it does not say, so but for a
  // lock granted the answer is not passed on.
  connection.nodes[0].up = true;
  tasks.pass(1s);
  ASSERT_EQ(connection.server(), 0u);
  ASSERT_EQ(overs.size(), 1u);
  EXPECT_FALSE(overs[0]);
}

TEST_F(ClientRemoteSessionTest, ALockGrantedBeforeItsWaitWasGivenUpIsPassedOn) {
  start();
  connection.lose_answers = true;
  Overs overs;
  const Answers locked = send(lock_of(1), 2s, nullptr, &overs);
  tasks.pass(2s);
  ASSERT_EQ(only(locked).response.fault, Fault::timed_out);
  connection.lose_answers = false;
  connection.drop();
  tasks.drain();
  ASSERT_EQ(connection.server(), 0u);
  ASSERT_EQ(overs.size(), 1u);
  ASSERT_TRUE(overs[0]);
  EXPECT_TRUE(std::holds_alternative<ProvenLease>(overs[0]->result));
}

TEST_F(ClientRemoteSessionTest, ARequestThatEndsInTheQueueAfterItWasSentBeforeIsInDoubtAndOver) {
  start();
  ASSERT_EQ(ask(lock_of(1)).fault, Fault::none);
  connection.loses_answer = [](const Request& request) {
    return std::holds_alternative<TakeLock>(request.operation) || std::holds_alternative<TakeOver>(request.operation);
  };
  Overs overs;
  const Answers again = send(lock_of(1), 5s, nullptr, &overs);
  cut();
  move();
  ASSERT_EQ(connection.sent_of<TakeOver>().size(), 1u);
  ASSERT_TRUE(again->empty());
  tasks.pass(5s);
  EXPECT_EQ(connection.sent_of<TakeLock>().size(), 2u);
  EXPECT_EQ(only(again).response.fault, Fault::timed_out);
  EXPECT_TRUE(only(again).in_doubt);
  ASSERT_EQ(overs.size(), 1u);
  EXPECT_FALSE(overs[0]);
}

TEST_F(ClientRemoteSessionTest, AReleaseInDoubtIsOverOnceTheNextNodeHasMadeIt) {
  start();
  ASSERT_EQ(ask(Hold{file}).error, Error::none);
  connection.lose_requests = true;
  Overs overs;
  const Answers released = send(Release{file}, 2s, nullptr, &overs);
  tasks.pass(2s);
  EXPECT_TRUE(only(released).in_doubt);
  connection.lose_requests = false;
  cut();
  EXPECT_TRUE(overs.empty());
  move();
  EXPECT_EQ(connection.sent_of<Release>().size(), 2u);
  ASSERT_EQ(overs.size(), 1u);
  ASSERT_TRUE(overs[0]);
  EXPECT_EQ(overs[0]->error, Error::none);
}

TEST_F(ClientRemoteSessionTest, AtStopNothingIsLeftInDoubt) {
  start();
  connection.lose_answers = true;
  Overs overs;
  const Answers made = send(make_of("x"), 60s, nullptr, &overs);
  const Answers timed_out = send(make_of("y"), 100ms, nullptr, &overs);
  tasks.pass(100ms);
  EXPECT_TRUE(only(timed_out).in_doubt);
  bool stopped = false;
  remote->stop(1s, io.get_executor(), [&](auto) { stopped = true; });
  tasks.pass(1s);
  ASSERT_TRUE(stopped);
  EXPECT_EQ(only(made).response.fault, Fault::cancelled);
  EXPECT_TRUE(only(made).in_doubt);
  ASSERT_EQ(overs.size(), 2u);
  EXPECT_FALSE(overs[0]);
  EXPECT_FALSE(overs[1]);
}

TEST_F(ClientRemoteSessionTest, AChangeNeverSentIsOnlySent) {
  start();
  cut();
  const Answers made = send(make_of("x"));
  move();
  EXPECT_EQ(only(made).response.fault, Fault::none);
  EXPECT_TRUE(exists("x"));
}

TEST_F(ClientRemoteSessionTest, AMoveCarriesTheClockAndIsServedOnceTheNodeHasSeenIt) {
  start();
  first.fence.advance(clock_of(3, 4));
  ASSERT_EQ(ask(Getattr{file}).seen, clock_of(3, 4));
  cut();
  const Answers read = send(Getattr{file}, 60s);
  move();
  EXPECT_TRUE(read->empty());
  const auto begun = connection.sent_of<Begin>();
  EXPECT_EQ(std::get<Begin>(begun.back().request.operation).seen, clock_of(3, 4));
  second.fence.advance(clock_of(3, 4));
  tasks.pass(1s);
  EXPECT_EQ(only(read).response.fault, Fault::none);
}

TEST_F(ClientRemoteSessionTest, AWriteIsSentAgainWithTheClockItWasFirstSentWith) {
  start();
  first.fence.advance(clock_of(3, 4));
  const Response put = ask(Put{{1, 2}});
  ASSERT_TRUE(std::holds_alternative<data::PieceRef>(put.result));
  connection.lose_answers = true;
  const Answers written = send(Write{file, 0, std::get<data::PieceRef>(put.result), 0, 2, {}, {}}, 60s);
  EXPECT_FALSE(std::get<Write>(connection.sent_of<Write>().back().request.operation).first_sent);
  // The next node has seen more, and its Begin says so before the write goes again.
  second.fence.advance(clock_of(3, 9));
  connection.lose_answers = false;
  cut();
  move();
  const auto writes = connection.sent_of<Write>();
  ASSERT_EQ(writes.size(), 2u);
  EXPECT_EQ(std::get<Write>(writes[1].request.operation).first_sent, clock_of(3, 4));
  // The piece is not staged there: whoever puts it again repeats the write with that clock.
  EXPECT_EQ(only(written).response.fault, Fault::not_found);
  EXPECT_EQ(only(written).first_sent, clock_of(3, 4));
}

TEST_F(ClientRemoteSessionTest, HoldsAndLocksGoAlongBeforeAnythingIsAsked) {
  start();
  ASSERT_EQ(ask(Hold{file}).error, Error::none);
  ASSERT_EQ(ask(Hold{file}).error, Error::none);
  ASSERT_EQ(ask(lock_of(1)).fault, Fault::none);
  cut();
  const Answers read = send(Getattr{file});
  const size_t before = connection.sent.size();
  move();
  EXPECT_EQ(only(read).response.fault, Fault::none);
  std::vector<size_t> kinds;
  for (size_t i = before; i < connection.sent.size(); ++i) {
    kinds.push_back(connection.sent[i].request.operation.index());
    EXPECT_EQ(connection.sent[i].unanswered, 0u);
  }
  const auto index = [](const Operation& operation) { return operation.index(); };
  EXPECT_EQ(kinds, (std::vector<size_t>{index(Begin{}), index(Hold{}), index(Hold{}), index(TakeOver{}), index(Getattr{})}));

  // The lock is under the new node's lease, so the end of the old one does not drop it.
  EXPECT_EQ(cluster.table(file).held({second.locks().lease_id(1), lock::Kind::flock, 1}), (lock::Ranges{{0, 9, lock::Mode::write}}));
  first.locks().end_lease();
  tasks.pass(60s);
  EXPECT_EQ(ask(stands_of(1)).fault, Fault::none);
  // Held as often as before: a third release is one too many.
  EXPECT_EQ(ask(Release{file}).error, Error::none);
  EXPECT_EQ(ask(Release{file}).error, Error::none);
  EXPECT_EQ(ask(Release{file}).error, Error::invalid);
}

TEST_F(ClientRemoteSessionTest, ALockWhoseLeaseEndedInBetweenIsToldAsLostUntilItsHolderIsForgotten) {
  start();
  ASSERT_EQ(ask(lock_of(1)).fault, Fault::none);
  cut();
  first.locks().end_lease();
  move();
  EXPECT_EQ(connection.sent_of<TakeOver>().size(), 1u);
  EXPECT_EQ(ask(stands_of(1)).fault, Fault::failed);
  EXPECT_EQ(ask(ConfirmChange{lock::Place(file), {lock::Kind::flock, 1}}).fault, Fault::failed);
  EXPECT_EQ(ask(lock_of(1)).fault, Fault::failed);
  EXPECT_EQ(ask(unlock_of(1)).fault, Fault::none);
  EXPECT_EQ(ask(stands_of(1)).fault, Fault::failed);
  EXPECT_EQ(ask(ForgetHolder{lock::Place(file), {lock::Kind::flock, 1}}).fault, Fault::none);
  EXPECT_EQ(ask(lock_of(1)).fault, Fault::none);
}

TEST_F(ClientRemoteSessionTest, PastThePeriodEveryLockIsLostAndNoneIsAskedFor) {
  start();
  ASSERT_EQ(ask(lock_of(1)).fault, Fault::none);
  cut();
  tasks.pass(timing.period);
  connection.nodes[1].up = true;
  tasks.pass(20s);
  ASSERT_EQ(connection.server(), 1u);
  EXPECT_TRUE(connection.sent_of<TakeOver>().empty());
  EXPECT_EQ(ask(stands_of(1)).fault, Fault::failed);
}

TEST_F(ClientRemoteSessionTest, ALockNotTakenOverYetIsLostWhenItsOwnLeaseEndsThoughTheSessionMovedOn) {
  start();
  ASSERT_EQ(ask(lock_of(1)).fault, Fault::none);
  cut();
  tasks.pass(20s);
  // The second node's lease begins now, but the lock is still under the first one's.
  connection.loses_answer = [](const Request& request) { return std::holds_alternative<TakeOver>(request.operation); };
  move();
  ASSERT_EQ(connection.sent_of<TakeOver>().size(), 1u);
  cut();
  tasks.pass(10s);
  connection.loses_answer = nullptr;
  connection.nodes[0].up = true;
  tasks.pass(1s);
  ASSERT_EQ(connection.server(), 0u);
  EXPECT_EQ(connection.sent_of<TakeOver>().size(), 1u);
  EXPECT_EQ(ask(stands_of(1)).fault, Fault::failed);
}

TEST_F(ClientRemoteSessionTest, AHoldWhoseAnswerWasLostCountsOnceThoughAnotherNodeWasTriedInBetween) {
  start();
  ASSERT_EQ(ask(Hold{file}).error, Error::none);
  cut();
  connection.loses_answer = [](const Request& request) { return std::holds_alternative<Hold>(request.operation); };
  move();
  ASSERT_EQ(connection.sent_of<Hold>().size(), 2u);
  // Before it is answered the first node is tried, which does not answer.
  cut();
  connection.nodes[0].up = true;
  connection.loses_answer = [](const Request& request) { return std::holds_alternative<Begin>(request.operation); };
  tasks.pass(1s);
  ASSERT_EQ(connection.server(), 0u);
  connection.loses_answer = nullptr;
  connection.nodes[1].up = true;
  tasks.pass(timing.silent);
  ASSERT_EQ(connection.server(), 1u);
  const auto holds = connection.sent_of<Hold>();
  ASSERT_EQ(holds.size(), 3u);
  EXPECT_EQ(holds[1].request.number, holds[2].request.number);
  EXPECT_EQ(ask(Release{file}).error, Error::none);
  EXPECT_EQ(ask(Release{file}).error, Error::invalid);
}

TEST_F(ClientRemoteSessionTest, AHolderThatGaveAllUpHasNothingToLose) {
  start();
  ASSERT_EQ(ask(lock_of(1)).fault, Fault::none);
  ASSERT_EQ(ask(unlock_of(1)).fault, Fault::none);
  ASSERT_EQ(ask(lock_of(2)).fault, Fault::none);
  // This one's unlock is made, and its answer lost.
  connection.lose_answers = true;
  const Answers unlocked = send(unlock_of(2), 60s);
  ASSERT_TRUE(cluster.table(file).owners().empty());
  connection.lose_answers = false;
  cut();
  move();
  EXPECT_EQ(only(unlocked).response.fault, Fault::none);
  EXPECT_EQ(connection.sent_of<TakeOver>().size(), 1u);
  EXPECT_EQ(ask(lock_of(2)).fault, Fault::none);
  EXPECT_EQ(ask(unlock_of(2)).fault, Fault::none);
  EXPECT_EQ(ask(lock_of(1)).fault, Fault::none);
}

TEST_F(ClientRemoteSessionTest, AHolderWhoseUnlockTimedOutBeforeTheMoveHasNothingToLose) {
  start();
  ASSERT_EQ(ask(lock_of(1)).fault, Fault::none);
  // Made, and its answer lost.
  connection.lose_answers = true;
  const Answers unlocked = send(unlock_of(1), 2s);
  ASSERT_TRUE(cluster.table(file).owners().empty());
  tasks.pass(2s);
  ASSERT_EQ(only(unlocked).response.fault, Fault::timed_out);
  connection.lose_answers = false;
  cut();
  move();
  EXPECT_EQ(connection.sent_of<TakeOver>().size(), 1u);
  EXPECT_EQ(ask(lock_of(1)).fault, Fault::none);
  // Not sent again, or it would have undone the lock taken since.
  EXPECT_EQ(connection.sent_of<Unlock>().size(), 1u);
  EXPECT_EQ(ask(stands_of(1)).fault, Fault::none);
}

TEST_F(ClientRemoteSessionTest, ALockTakenSinceAnUnlockTimedOutIsStillToldAsLost) {
  start();
  ASSERT_EQ(ask(lock_of(1)).fault, Fault::none);
  connection.loses_answer = [](const Request& request) { return std::holds_alternative<Unlock>(request.operation); };
  const Answers unlocked = send(unlock_of(1), 2s);
  tasks.pass(2s);
  ASSERT_EQ(only(unlocked).response.fault, Fault::timed_out);
  ASSERT_EQ(ask(lock_of(1)).fault, Fault::none);
  connection.loses_answer = nullptr;
  cut();
  first.locks().end_lease();
  move();
  EXPECT_EQ(ask(stands_of(1)).fault, Fault::failed);
}

TEST_F(ClientRemoteSessionTest, AReleaseThatTimedOutBeforeTheMoveLeavesNoHold) {
  start();
  ASSERT_EQ(ask(Hold{file}).error, Error::none);
  connection.lose_answers = true;
  const Answers released = send(Release{file}, 2s);
  tasks.pass(2s);
  ASSERT_EQ(only(released).response.fault, Fault::timed_out);
  connection.lose_answers = false;
  cut();
  move();
  EXPECT_EQ(released->size(), 1u);
  EXPECT_EQ(ask(Release{file}).error, Error::invalid) << "the hold went along, and nobody is left to release it";
}

TEST_F(ClientRemoteSessionTest, ALockWaitedForAtTheMoveIsWaitedForOnTheNewNode) {
  start();
  ASSERT_EQ(ask(lock_of(1)).fault, Fault::none);
  const Answers waited = send(lock_of(2, Waits::for_ever), std::nullopt);
  cut();
  move();
  EXPECT_TRUE(waited->empty());
  ASSERT_EQ(ask(unlock_of(1)).fault, Fault::none);
  // The first node waits for it too, until the lease nobody renews there ends.
  tasks.pass(90s);
  EXPECT_EQ(only(waited).response.fault, Fault::none);
  EXPECT_FALSE(cluster.table(file).held({second.locks().lease_id(1), lock::Kind::flock, 2}).empty());
}

TEST_F(ClientRemoteSessionTest, AnUnlockIsSentWhileEveryOtherSlotWaitsForTheLock) {
  limits.slots = 4;
  limits.kept = 1;
  start();
  ASSERT_EQ(ask(lock_of(1)).fault, Fault::none);
  std::vector<Answers> waiting;
  for (uint64_t holder = 2; holder < 8; ++holder) waiting.push_back(send(lock_of(holder, Waits::for_ever), std::nullopt));
  EXPECT_EQ(connection.sent_of<TakeLock>().size(), 4u);
  for (size_t unlocked = 1; unlocked <= waiting.size(); ++unlocked) {
    const lock::Table held = cluster.table(file);
    ASSERT_EQ(held.owners().size(), 1u);
    ASSERT_EQ(ask(unlock_of(held.owners().begin()->first.id)).fault, Fault::none);
    tasks.pass(1s);
    size_t granted = 0;
    for (const Answers& one : waiting) granted += one->size();
    EXPECT_EQ(granted, unlocked);
  }
}

TEST_F(ClientRemoteSessionTest, PastTheQueuesBoundARequestIsToldToTryAgain) {
  limits.queue = 2;
  start();
  cut();
  const Answers one = send(Getattr{file}), two = send(Getattr{file}), three = send(Getattr{file});
  EXPECT_TRUE(one->empty());
  EXPECT_TRUE(two->empty());
  EXPECT_EQ(only(three).response.error, Error::again);
  // Waits for locks have a queue of their own.
  EXPECT_TRUE(send(lock_of(1, Waits::for_ever), std::nullopt)->empty());
}

TEST_F(ClientRemoteSessionTest, ARequestIsAnsweredAtItsDeadlineAndAnOldChangeIsNotMadeAfterIt) {
  start();
  connection.lose_requests = true;
  const Answers made = send(make_of("x"), 2s);
  tasks.pass(2s);
  EXPECT_EQ(only(made).response.fault, Fault::timed_out);
  connection.lose_requests = false;
  connection.drop();
  tasks.drain();
  EXPECT_EQ(connection.sent_of<Begin>().size(), 1u);
  EXPECT_EQ(ask(Getattr{file}).fault, Fault::none);
  EXPECT_FALSE(exists("x"));
  EXPECT_EQ(made->size(), 1u);

  cut();
  const Answers queued = send(make_of("y"), 2s);
  tasks.pass(2s);
  EXPECT_EQ(only(queued).response.fault, Fault::timed_out);
  move();
  EXPECT_FALSE(exists("y"));
}

TEST_F(ClientRemoteSessionTest, AWaitForALockEndsWhenItIsInterruptedConnectedOrNot) {
  start();
  ASSERT_EQ(ask(lock_of(1)).fault, Fault::none);
  RemoteSession::Ticket ticket = 0;
  const Answers connected = send(lock_of(2, Waits::for_ever), std::nullopt, &ticket);
  EXPECT_TRUE(connected->empty());
  remote->interrupt(ticket);
  tasks.drain();
  EXPECT_EQ(only(connected).response.fault, Fault::cancelled);

  const Answers cut_off = send(lock_of(3, Waits::for_ever), std::nullopt, &ticket);
  connection.nodes[0].up = connection.nodes[1].up = false;
  connection.drop();
  tasks.drain();
  remote->interrupt(ticket);
  tasks.drain();
  EXPECT_EQ(only(cut_off).response.fault, Fault::cancelled);
  // The node that still has the session waits no longer either.
  connection.nodes[0].up = true;
  tasks.pass(1s);
  ASSERT_EQ(connection.sent_of<Begin>().size(), 1u);
  ASSERT_EQ(ask(unlock_of(1)).fault, Fault::none);
  tasks.pass(1s);
  EXPECT_TRUE(cluster.table(file).owners().empty());
}

TEST_F(ClientRemoteSessionTest, TheStopAnswersEverythingAndEndsTheSession) {
  start();
  ASSERT_EQ(ask(Hold{file}).error, Error::none);
  ASSERT_EQ(ask(lock_of(1)).fault, Fault::none);
  const Answers waiting = send(lock_of(2, Waits::for_ever), std::nullopt);
  std::vector<Fault> stopped;
  remote->stop(5s, io.get_executor(), [&](auto got) { stopped.push_back(got.fault); });
  tasks.pass(1s);
  EXPECT_EQ(only(waiting).response.fault, Fault::cancelled);
  EXPECT_EQ(stopped, std::vector<Fault>{Fault::none});
  EXPECT_EQ(connection.sent_of<End>().size(), 1u);
  EXPECT_EQ(ask(Getattr{file}).fault, Fault::cancelled);
  const size_t sent = connection.sent.size();
  tasks.pass(60s);
  EXPECT_EQ(connection.sent.size(), sent);
}

TEST_F(ClientRemoteSessionTest, AStopWithNoStoreNodeAnswersEverythingAndTriesNoMore) {
  start();
  cut();
  const Answers waiting = send(Getattr{file});
  std::vector<Fault> stopped;
  remote->stop(5s, io.get_executor(), [&](auto got) { stopped.push_back(got.fault); });
  tasks.drain();
  EXPECT_EQ(only(waiting).response.fault, Fault::cancelled);
  EXPECT_EQ(stopped, std::vector<Fault>{Fault::unavailable});
  const size_t tried = connection.tried.size();
  tasks.pass(60s);
  EXPECT_EQ(connection.tried.size(), tried);
}

}  // namespace
}  // namespace ath::client
