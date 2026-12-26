//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// A client's locks against real sessions on two store nodes, which run the real locks over one cluster's
// registers. Every operation of lock::Locks does there what it says (P.1 to P.5, M.16); one holder's
// requests at one place go in order, one at a time; and what a caller was told is made true: a lock
// granted late is given back, and one given up late is given up (decisions 91 and 94). In another founding
// of the cluster no holder has a lock of the last: giving one up is made without asking, none is given back
// there, and a holder locks anew once the client has been given the inode again (decision 109).

#include <gtest/gtest.h>

#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "ath/client/remote_locks.h"
#include "ath/test/fakes/client_nodes.h"

namespace ath::client {
namespace {

using namespace std::chrono_literals;
using lock::Mode;
using lock::Range;
using lock::Ranges;

class ClientRemoteLocksTest : public test::ClientNodes {
 protected:
  using Told = std::shared_ptr<std::vector<dannan::contract::Outcome<>>>;

  void begin(size_t proofs = RemoteVolume::kept_default) {
    start();
    volume = std::make_unique<RemoteVolume>(*remote, *beginning, proofs);
    client = std::make_unique<RemoteLocks>(*volume, time, tasks.schedule(), on);
    remote->watch([this](const Response& begun, uint64_t founding) {
      volume->founded(begun, founding);
      client->founded();
    });
    look("f");
  }
  // The client finds the cluster founded again.
  void found(const std::string& founding) {
    cut();
    found_again(founding);
    move();
  }
  // Has the client given an inode's proof, as every inode it names was.
  void look(const std::string& name) {
    bool found = false;
    volume->ask(Lookup{meta::root_ino, name}, 5s, on, [&](const RemoteVolume::Answer& got) { found = succeeded(got.response); });
    tasks.drain();
    ASSERT_TRUE(found) << name;
  }

  static lock::Holder holder(uint64_t id) { return {lock::Kind::record, id}; }
  lock::Want want(uint64_t id, Range range) const { return {file, holder(id), static_cast<uint32_t>(70 + id), range}; }

  template <typename Call>
  Told send(Call call) {
    auto out = std::make_shared<std::vector<dannan::contract::Outcome<>>>();
    call([out](dannan::contract::Outcome<> got) { out->push_back(std::move(got)); });
    tasks.drain();
    return out;
  }
  Told try_lock(uint64_t id, Range range, std::chrono::milliseconds within = 5s) {
    return send([&](auto done) { client->try_lock(want(id, range), within, on, done); });
  }
  Told lock_by(uint64_t id, Range range, std::chrono::milliseconds within = 5s) {
    return send([&](auto done) { client->lock_by(want(id, range), within, on, done); });
  }
  Told unlock(uint64_t id, uint64_t from, uint64_t to, std::chrono::milliseconds within = 5s) {
    return send([&](auto done) { client->unlock(file, holder(id), from, to, within, on, done); });
  }
  Told forget(uint64_t id, std::chrono::milliseconds within = 5s) {
    return send([&](auto done) { client->forget(file, holder(id), within, on, done); });
  }
  Told stands(uint64_t id) {
    return send([&](auto done) { client->stands(file, holder(id), 5s, on, done); });
  }
  // What a caller was told, once; `invalid` when it was not told once.
  static Fault only(const Told& told) { return told->size() == 1 ? told->front().fault : Fault::invalid; }

  // Another mount of the cluster takes or gives up a lock.
  Fault other_takes(Range range) {
    return only(send([&](auto done) { others.locks.try_lock({file, holder(1), 1, range}, 1s, on, done); }));
  }
  void other_gives() {
    EXPECT_EQ(only(send([&](auto done) { others.locks.forget(file, holder(1), 1s, on, done); })), Fault::none);
    tasks.pass(100ms);
  }
  // What the cluster's register has of the client's holder, under whichever of its leases.
  Ranges held(uint64_t id) const {
    Ranges out;
    const lock::Table table = cluster.table(file);
    for (const auto& [owner, entry] : table.owners()) {
      if (owner.lease[0] != others.mount && owner.id == id) out.insert(out.end(), entry.ranges.begin(), entry.ranges.end());
    }
    return out;
  }

  // From here the first store node's answers to locks taken are kept, until give_answers sends them.
  void keep_answers() {
    connection.nodes[0].serve = [this](const Request& request, Requests::Send send) {
      if (!std::holds_alternative<TakeLock>(request.operation)) return serve(first, request, std::move(send));
      serve(first, request, [this, send](const Response& response) { kept.push_back([send, response] { send(response); }); });
    };
  }
  void give_answers() {
    connection.nodes[0].serve = [this](const Request& request, Requests::Send send) { serve(first, request, std::move(send)); };
    for (const auto& answer : std::exchange(kept, {})) answer();
    tasks.drain();
  }
  // A lock the store node grants, whose caller is answered first that it is not.
  void granted_late(uint64_t id, Range range) {
    keep_answers();
    const Told late = lock_by(id, range, 100ms);
    EXPECT_FALSE(held(id).empty());
    tasks.pass(100ms);
    EXPECT_EQ(only(late), Fault::timed_out);
    give_answers();
  }

  RemoteLocks::Executor on = io.get_executor();
  std::vector<std::function<void()>> kept;
  std::unique_ptr<RemoteVolume> volume;
  std::unique_ptr<RemoteLocks> client;
};

TEST_F(ClientRemoteLocksTest, ALockIsTakenTestedAndGivenUp) {  // P.1, P.3
  begin();
  EXPECT_EQ(only(try_lock(1, {0, 9, Mode::write})), Fault::none);
  EXPECT_EQ(other_takes({5, 5, Mode::read}), Fault::conflict);
  using Found = dannan::contract::Outcome<std::optional<lock::Table::Conflict>>;
  std::vector<Found> found;
  client->test(want(2, {5, 20, Mode::read}), 5s, on, [&](Found got) { found.push_back(std::move(got)); });
  client->test(want(2, {10, 20, Mode::read}), 5s, on, [&](Found got) { found.push_back(std::move(got)); });
  tasks.drain();
  ASSERT_EQ(found.size(), 2u);
  ASSERT_TRUE(found[0].ok() && found[1].ok());
  ASSERT_TRUE(found[0].value);
  EXPECT_EQ(found[0].value->pid, 71u);
  EXPECT_EQ(found[0].value->range, (Range{0, 9, Mode::write}));
  EXPECT_FALSE(found[1].value);
  EXPECT_EQ(only(unlock(1, 0, 4)), Fault::none);
  EXPECT_EQ(held(1), (Ranges{{5, 9, Mode::write}}));
  EXPECT_EQ(only(forget(1)), Fault::none);
  EXPECT_TRUE(held(1).empty());
  EXPECT_EQ(other_takes({5, 5, Mode::read}), Fault::none);
  EXPECT_EQ(only(try_lock(1, {0, 9, Mode::write})), Fault::conflict);
}

TEST_F(ClientRemoteLocksTest, NoLockOfTheLastFoundingIsHeldInAnother) {  // decision 109
  begin();
  ASSERT_EQ(only(try_lock(1, {0, 9, Mode::write})), Fault::none);
  ASSERT_EQ(only(try_lock(2, {40, 49, Mode::write})), Fault::none);
  found("two");
  EXPECT_EQ(only(unlock(1, 0, 9)), Fault::none);
  EXPECT_EQ(only(forget(2)), Fault::none);
  EXPECT_TRUE(connection.sent_of<Unlock>().empty());
  EXPECT_TRUE(connection.sent_of<ForgetHolder>().empty());
}

TEST_F(ClientRemoteLocksTest, AHolderLocksAnewInAnotherFoundingOnceTheInodeIsGivenAgain) {  // decision 109
  made("g", meta::Type::regular);
  begin(1);
  ASSERT_EQ(only(try_lock(1, {0, 9, Mode::write})), Fault::none);
  found("two");
  EXPECT_EQ(only(try_lock(1, {20, 29, Mode::write})), Fault::refused);
  EXPECT_EQ(connection.sent_of<TakeLock>().size(), 1u);
  look("f");
  EXPECT_EQ(only(try_lock(1, {20, 29, Mode::write})), Fault::none);
  // The one proof kept is now another's, but for the lock's own hold on it.
  look("g");
  EXPECT_EQ(only(unlock(1, 20, 29)), Fault::none);
  EXPECT_EQ(connection.sent_of<Unlock>().size(), 1u);
  // The last founding's lock, which nobody gave up, stands in this fake alone.
  EXPECT_EQ(held(1), (Ranges{{0, 9, Mode::write}}));
}

TEST_F(ClientRemoteLocksTest, ALockAskedForInTheLastFoundingIsNotGrantedNorGivenBack) {  // decision 109
  begin();
  ASSERT_EQ(other_takes({0, 9, Mode::write}), Fault::none);
  const Told waits = lock_by(1, {0, 9, Mode::write});
  const Told queued = lock_by(1, {20, 29, Mode::write});
  found("two");
  ASSERT_EQ(waits->size(), 1u);
  EXPECT_NE(only(waits), Fault::none);
  EXPECT_EQ(only(queued), Fault::refused);
  EXPECT_EQ(connection.sent_of<TakeLock>().size(), 1u);
  EXPECT_TRUE(connection.sent_of<ForgetHolder>().empty());
}

TEST_F(ClientRemoteLocksTest, AnUnlockNotYetMadeIsOverInAnotherFounding) {  // decision 109
  begin();
  ASSERT_EQ(only(try_lock(1, {0, 9, Mode::write})), Fault::none);
  cut();
  const Told under_way = unlock(1, 0, 4);
  const Told queued = unlock(1, 5, 9);
  EXPECT_TRUE(under_way->empty() && queued->empty());
  found_again("two");
  move();
  // One that waits to be tried again finds the founding gone when it wakes.
  tasks.pass(2s);
  EXPECT_EQ(only(under_way), Fault::none);
  EXPECT_EQ(only(queued), Fault::none);
  EXPECT_TRUE(connection.sent_of<Unlock>().empty());
}

TEST_F(ClientRemoteLocksTest, ATryOutOfTimeIsAConflict) {  // M.16
  begin();
  cut();
  const Told tried = try_lock(1, {0, 9, Mode::write}, 100ms);
  const Told waited = lock_by(2, {20, 29, Mode::write}, 100ms);
  tasks.pass(100ms);
  EXPECT_EQ(only(tried), Fault::conflict);
  EXPECT_EQ(only(waited), Fault::timed_out);
}

TEST_F(ClientRemoteLocksTest, OneHoldersRequestsGoOneAtATime) {
  begin();
  ASSERT_EQ(other_takes({0, 9, Mode::write}), Fault::none);
  const Told waits = lock_by(1, {0, 9, Mode::write});
  const Told next = lock_by(1, {20, 29, Mode::write});
  const Told last = unlock(1, 0, 4);
  EXPECT_EQ(connection.sent_of<TakeLock>().size(), 1u);
  // Another holder does not wait for this one.
  EXPECT_EQ(only(lock_by(2, {40, 49, Mode::write})), Fault::none);
  EXPECT_TRUE(waits->empty() && next->empty() && last->empty());
  other_gives();
  EXPECT_EQ(only(waits), Fault::none);
  EXPECT_EQ(only(next), Fault::none);
  EXPECT_EQ(only(last), Fault::none);
  EXPECT_EQ(held(1), (Ranges{{5, 9, Mode::write}, {20, 29, Mode::write}}));
}

TEST_F(ClientRemoteLocksTest, OneStillQueuedIsAnsweredAtItsDeadlineAndNeverSent) {
  begin();
  ASSERT_EQ(other_takes({0, 9, Mode::write}), Fault::none);
  const Told waits = lock_by(1, {0, 9, Mode::write});
  const Told tried = try_lock(1, {20, 29, Mode::write}, 100ms);
  const Told queued = lock_by(1, {30, 39, Mode::write}, 100ms);
  tasks.pass(100ms);
  EXPECT_EQ(only(tried), Fault::conflict);
  EXPECT_EQ(only(queued), Fault::timed_out);
  other_gives();
  EXPECT_EQ(only(waits), Fault::none);
  EXPECT_EQ(connection.sent_of<TakeLock>().size(), 1u);
  EXPECT_EQ(held(1), (Ranges{{0, 9, Mode::write}}));
}

TEST_F(ClientRemoteLocksTest, AWaitIsInterruptedQueuedOrUnderWay) {
  begin();
  ASSERT_EQ(other_takes({0, 9, Mode::write}), Fault::none);
  lock::Locks::Ticket under_way = 0;
  lock::Locks::Ticket behind = 0;
  const Told waits = send([&](auto done) { under_way = client->lock(want(1, {0, 9, Mode::write}), on, done); });
  const Told queued = send([&](auto done) { behind = client->lock(want(1, {20, 29, Mode::write}), on, done); });
  client->interrupt(behind);
  tasks.drain();
  EXPECT_EQ(only(queued), Fault::cancelled);
  EXPECT_EQ(connection.sent_of<TakeLock>().size(), 1u);
  EXPECT_TRUE(waits->empty());
  client->interrupt(under_way);
  tasks.drain();
  EXPECT_EQ(only(waits), Fault::cancelled);
  other_gives();
  EXPECT_TRUE(held(1).empty());
  EXPECT_EQ(only(try_lock(1, {0, 9, Mode::write})), Fault::none);
}

TEST_F(ClientRemoteLocksTest, OneGrantedLateToAHolderOfNothingIsGivenBack) {
  begin();
  granted_late(1, {0, 9, Mode::write});
  EXPECT_TRUE(held(1).empty());
  EXPECT_EQ(only(try_lock(1, {0, 4, Mode::read})), Fault::none);
  EXPECT_EQ(held(1), (Ranges{{0, 4, Mode::read}}));
}

TEST_F(ClientRemoteLocksTest, OneWhoseAnswerWasLostIsGivenBack) {
  begin();
  connection.loses_answer = [](const Request& request) { return std::holds_alternative<TakeLock>(request.operation); };
  const Told late = lock_by(1, {0, 9, Mode::write}, 100ms);
  tasks.pass(100ms);
  EXPECT_EQ(only(late), Fault::timed_out);
  EXPECT_FALSE(held(1).empty());
  connection.loses_answer = nullptr;
  connection.drop();
  tasks.pass(1s);
  EXPECT_TRUE(held(1).empty());
}

TEST_F(ClientRemoteLocksTest, OneGrantedLateLeavesWhatTheHolderHad) {
  begin();
  ASSERT_EQ(only(try_lock(1, {5, 9, Mode::write})), Fault::none);
  ASSERT_EQ(only(try_lock(1, {20, 29, Mode::write})), Fault::none);
  granted_late(1, {0, 24, Mode::write});
  EXPECT_EQ(held(1), (Ranges{{5, 9, Mode::write}, {20, 29, Mode::write}}));
}

TEST_F(ClientRemoteLocksTest, OneGrantedLateLeavesTheWeakerOfTheTwoModes) {
  begin();
  ASSERT_EQ(only(try_lock(1, {5, 9, Mode::write})), Fault::none);
  granted_late(1, {0, 19, Mode::read});
  EXPECT_EQ(held(1), (Ranges{{5, 9, Mode::read}}));
  ASSERT_EQ(only(try_lock(2, {30, 39, Mode::read})), Fault::none);
  granted_late(2, {30, 49, Mode::write});
  EXPECT_EQ(held(2), (Ranges{{30, 39, Mode::read}}));
}

// The store node's answer comes at the caller's deadline, just after the client's own.
TEST_F(ClientRemoteLocksTest, NothingIsGivenBackAfterALateRefusal) {
  begin();
  ASSERT_EQ(other_takes({0, 9, Mode::write}), Fault::none);
  const Told late = lock_by(1, {0, 9, Mode::write}, 100ms);
  tasks.pass(200ms);
  EXPECT_EQ(only(late), Fault::timed_out);
  EXPECT_TRUE(connection.sent_of<ForgetHolder>().empty());
  EXPECT_TRUE(connection.sent_of<Unlock>().empty());
}

// The session took the late grant for the holder's, and marks the holder lost when its lease has ended at
// a move. The caller, told of no lock, forgets nothing, and must be able to lock again.
TEST_F(ClientRemoteLocksTest, AHolderWhoseLateGrantWasLostAtAMoveLocksAgain) {
  begin();
  connection.loses_answer = [](const Request& request) {
    return std::holds_alternative<ForgetHolder>(request.operation) || std::holds_alternative<Unlock>(request.operation);
  };
  granted_late(1, {0, 9, Mode::write});
  first.locks().end_lease();
  cut();
  connection.loses_answer = nullptr;
  move();
  tasks.pass(1s);
  EXPECT_EQ(only(try_lock(1, {0, 9, Mode::write})), Fault::none);
}

// A lock granted under a lease that ended before the answer: the store node's locks have the holder as
// lost, and its caller knows of nothing to forget.
TEST_F(ClientRemoteLocksTest, AHolderOfNothingToldThatItsLocksAreLostIsForgotten) {
  begin();
  connection.nodes[0].serve = [this](const Request& request, Requests::Send send) {
    if (std::holds_alternative<TakeLock>(request.operation)) return send(Response{request.number, Fault::failed, meta::Error::none, {}, {}, {}});
    serve(first, request, std::move(send));
  };
  EXPECT_EQ(only(try_lock(1, {0, 9, Mode::write})), Fault::failed);
  EXPECT_EQ(connection.sent_of<ForgetHolder>().size(), 1u);
}

TEST_F(ClientRemoteLocksTest, AnUnlockPastItsDeadlineIsMadeBeforeTheHoldersNextRequest) {
  begin();
  ASSERT_EQ(only(try_lock(1, {0, 9, Mode::write})), Fault::none);
  cut();
  const Told given = unlock(1, 0, 9, 100ms);
  const Told next = lock_by(1, {5, 5, Mode::read}, 30s);
  tasks.pass(100ms);
  EXPECT_EQ(only(given), Fault::timed_out);
  EXPECT_FALSE(held(1).empty());
  move();
  tasks.pass(1s);
  EXPECT_EQ(only(next), Fault::none);
  EXPECT_EQ(held(1), (Ranges{{5, 5, Mode::read}}));
}

TEST_F(ClientRemoteLocksTest, AForgetPastItsDeadlineIsMade) {
  begin();
  ASSERT_EQ(only(try_lock(1, {0, 9, Mode::write})), Fault::none);
  cut();
  const Told given = forget(1, 100ms);
  tasks.pass(100ms);
  EXPECT_EQ(only(given), Fault::timed_out);
  move();
  tasks.pass(1s);
  EXPECT_TRUE(held(1).empty());
}

TEST_F(ClientRemoteLocksTest, TheProofIsKeptWhileALockIsHeldAndNoLonger) {
  made("g", meta::Type::regular);
  begin(1);
  ASSERT_EQ(only(try_lock(1, {0, 9, Mode::write})), Fault::none);
  look("g");
  EXPECT_EQ(only(stands(1)), Fault::none);
  EXPECT_EQ(only(unlock(1, 0, 9)), Fault::none);
  EXPECT_TRUE(held(1).empty());
  look("g");
  EXPECT_EQ(only(try_lock(1, {0, 9, Mode::write})), Fault::refused);
}

// Filesystem takes `failed` from stands for a lost lock.
TEST_F(ClientRemoteLocksTest, AnErrorIsNeverToldAsFailed) {
  made("g", meta::Type::regular);
  begin(1);
  look("g");
  EXPECT_EQ(only(stands(1)), Fault::refused);
  EXPECT_EQ(only(try_lock(1, {0, 9, Mode::write})), Fault::refused);
  // Nothing can be held there.
  EXPECT_EQ(only(unlock(1, 0, 9)), Fault::none);
  EXPECT_EQ(only(forget(1)), Fault::none);
}

TEST_F(ClientRemoteLocksTest, AChangeIsConfirmedAndAFlushRecorded) {  // M.15, M.16
  begin();
  ASSERT_EQ(only(try_lock(1, {0, 9, Mode::write})), Fault::none);
  const int before = first.locks().fence.publishes;
  EXPECT_EQ(only(send([&](auto done) { client->confirm(file, holder(1), 5s, on, done); })), Fault::none);
  EXPECT_EQ(first.locks().fence.publishes, before + 1);
  EXPECT_EQ(only(send([&](auto done) { client->record(file, 5s, on, done); })), Fault::none);
  EXPECT_EQ(first.locks().fence.publishes, before + 2);
  // One that holds nothing has nothing to confirm.
  EXPECT_EQ(only(send([&](auto done) { client->confirm(file, holder(2), 5s, on, done); })), Fault::failed);
}

TEST_F(ClientRemoteLocksTest, ALostHolderIsToldAndLocksAgainOnceForgotten) {  // P.5
  begin();
  ASSERT_EQ(only(try_lock(1, {0, 9, Mode::write})), Fault::none);
  EXPECT_EQ(only(stands(1)), Fault::none);
  first.locks().end_lease();
  tasks.pass(11s);
  EXPECT_EQ(only(stands(1)), Fault::failed);
  EXPECT_EQ(only(try_lock(1, {20, 29, Mode::write})), Fault::failed);
  EXPECT_EQ(only(forget(1)), Fault::none);
  EXPECT_EQ(only(try_lock(1, {0, 9, Mode::write})), Fault::none);
}

}  // namespace
}  // namespace ath::client
