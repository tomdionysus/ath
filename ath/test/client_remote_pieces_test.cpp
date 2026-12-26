//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// A client's pieces against real sessions on two store nodes. What data::PieceStore and fs::StagePins
// say of put, get, stage and unstage; a store node is not believed when what it answers is not what was
// asked for; and a piece put to one store node can be put to the next until it is unstaged, within the
// bound on what is kept.

#include <gtest/gtest.h>

#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <utility>
#include <variant>

#include "ath/client/remote_metadata.h"
#include "ath/client/remote_pieces.h"
#include "ath/test/fakes/client_nodes.h"

namespace ath::client {
namespace {

using namespace std::chrono_literals;
using dannan::contract::Nothing;
using dannan::contract::Outcome;
using dannan::sched::WorkClass;

class ClientRemotePiecesTest : public test::ClientNodes {
 protected:
  void begin(uint64_t kept_max = 1000) {
    start();
    volume = std::make_unique<RemoteVolume>(*remote, *beginning);
    store = std::make_unique<RemotePieces>(*volume, hash, kept_max);
    client = std::make_unique<RemoteMetadata>(
        *volume, [this](const data::PieceRef& piece, auto deadline, auto executor, auto done) { store->put_again(piece, deadline, executor, std::move(done)); },
        time, on);
    client->lookup(meta::root_ino, "f", 5s, on, [](auto got) { EXPECT_TRUE(got.ok() && got.value.ok()); });
    tasks.drain();
  }

  // What `call` was answered, once, after `passing` at most.
  template <typename T, typename Call>
  Outcome<T> ask(Call call, std::chrono::milliseconds passing = 0ms) {
    std::vector<Outcome<T>> got;
    call([&got](Outcome<T> answer) { got.push_back(std::move(answer)); });
    tasks.drain();
    if (got.empty() && passing > 0ms) tasks.pass(passing);
    EXPECT_EQ(got.size(), 1u);
    return got.empty() ? Outcome<T>::failure(Fault::invalid, "not answered") : got.front();
  }
  Outcome<data::Bytes> put(const data::Bytes& given, std::chrono::milliseconds within = 5s) {
    return ask<data::Bytes>([&](auto done) { store->put(given, WorkClass::foreground, within, on, done); }, within);
  }
  Outcome<data::Bytes> get(const data::Bytes& object, uint64_t offset, uint64_t length) {
    return ask<data::Bytes>([&](auto done) { store->get({file.ino, file.generation, offset}, object, offset, length, WorkClass::loader, 5s, on, done); });
  }
  Outcome<Nothing> unstage(const data::Bytes& object) {
    return ask<Nothing>([&](auto done) { store->unstage(1, object, 5s, on, done); });
  }
  data::PieceRef ref(const data::Bytes& given, const data::Bytes& object) { return {hash.digest(given), object, given.size()}; }
  Outcome<data::PieceRef> again(const data::Bytes& given, const data::Bytes& object) {
    return ask<data::PieceRef>([&](auto done) { store->put_again(ref(given, object), 5s, on, done); });
  }
  bool write(const data::Bytes& given, const data::Bytes& object) {
    const auto got =
        ask<meta::Reply<meta::Attr>>([&](auto done) { client->write(file, 0, ref(given, object), 0, given.size(), {}, std::nullopt, 5s, on, done); });
    return got.ok() && got.value.ok();
  }
  // The store node's answers are changed on their way.
  void change(size_t node, std::function<void(Response&)> how) {
    connection.nodes[node].serve = [serve = connection.nodes[node].serve, how](const Request& request, Requests::Send answer) {
      serve(request, [how, answer = std::move(answer)](Response response) {
        how(response);
        answer(std::move(response));
      });
    };
  }

  meta::Metadata::Executor on = io.get_executor();
  const data::Bytes bytes = data::Bytes(100, 7);
  const data::Bytes other = data::Bytes(100, 8);
  std::unique_ptr<RemoteVolume> volume;
  std::unique_ptr<RemotePieces> store;
  std::unique_ptr<RemoteMetadata> client;
};

TEST_F(ClientRemotePiecesTest, APieceIsPutLaidAndReadBack) {
  begin();
  const auto object = put(bytes);
  ASSERT_TRUE(object.ok());
  EXPECT_TRUE(pieces.holds(object.value));
  ASSERT_TRUE(write(bytes, object.value));
  const auto got = get(object.value, 10, 20);
  ASSERT_TRUE(got.ok());
  EXPECT_EQ(got.value, data::Bytes(20, 7));
}

TEST_F(ClientRemotePiecesTest, StagingSendsNothingAndUnstagingTellsTheStoreNode) {
  begin();
  const auto object = put(bytes);
  const size_t sent = connection.sent.size();
  EXPECT_TRUE(ask<Nothing>([&](auto done) { store->stage(1, object.value, 5s, on, done); }).ok());
  EXPECT_EQ(connection.sent.size(), sent);
  EXPECT_TRUE(unstage(object.value).ok());
  const auto unstaged = connection.sent_of<Unstage>();
  ASSERT_EQ(unstaged.size(), 1u);
  EXPECT_EQ(std::get<Unstage>(unstaged[0].request.operation).object, object.value);
}

TEST_F(ClientRemotePiecesTest, AFileThatNoLongerHasThePieceIsAConflict) {
  begin();
  const auto object = put(bytes);
  EXPECT_EQ(get(object.value, 0, 100).fault, Fault::conflict);
}

TEST_F(ClientRemotePiecesTest, TheCopiesOfAFilesPiecesAreWaitedFor) {
  begin();
  const auto spread = [this](std::vector<data::LaidPiece> asked) {
    return ask<Nothing>([&](auto done) { store->spread(std::move(asked), WorkClass::foreground, 5s, on, done); });
  };
  const data::FilePlace place{file.ino, file.generation, 0};
  pieces.cut_off();
  const auto object = put(bytes);
  EXPECT_EQ(spread({{place, 100, object.value}}).fault, Fault::conflict);
  ASSERT_TRUE(write(bytes, object.value));
  EXPECT_EQ(spread({{place, 100, object.value}}).fault, Fault::timed_out);
  pieces.copies_come();
  EXPECT_TRUE(spread({{place, 100, object.value}}).ok());
  const size_t sent = connection.sent.size();
  EXPECT_TRUE(spread({}).ok());
  EXPECT_EQ(spread({{place, 100, object.value}, {{file.ino + 1, 1, 0}, 100, object.value}}).fault, Fault::invalid);
  EXPECT_EQ(connection.sent.size(), sent);
}

TEST_F(ClientRemotePiecesTest, AFaultIsToldAsItCameAndARefusalIsAFailure) {
  begin();
  pieces.fail_next(Fault::unavailable);
  EXPECT_EQ(put(bytes).fault, Fault::unavailable);
  change(0, [](Response& response) {
    response.error = meta::Error::access;
    response.result = {};
  });
  EXPECT_EQ(put(bytes).fault, Fault::failed);
  EXPECT_EQ(get({1}, 0, 1).fault, Fault::conflict);
  EXPECT_EQ(unstage({1}).fault, Fault::failed);
}

TEST_F(ClientRemotePiecesTest, AStoreNodeIsNotBelievedWhenItsAnswerIsNotWhatWasAskedFor) {
  begin();
  const auto object = put(bytes);
  ASSERT_TRUE(write(bytes, object.value));
  change(0, [](Response& response) {
    if (auto* piece = std::get_if<data::PieceRef>(&response.result)) piece->name.front() ^= 1;
    if (auto* read = std::get_if<data::Bytes>(&response.result)) read->pop_back();
  });
  EXPECT_EQ(put(other).fault, Fault::failed);
  EXPECT_EQ(get(object.value, 0, 100).fault, Fault::failed);
  change(0, [](Response& response) { response.result = {}; });
  EXPECT_EQ(put(other).fault, Fault::failed);
  EXPECT_EQ(get(object.value, 0, 100).fault, Fault::failed);
}

TEST_F(ClientRemotePiecesTest, AfterAMoveAWriteFindsItsPieceOnTheNextStoreNode) {
  begin();
  const auto object = put(bytes);
  cut();
  move();
  EXPECT_TRUE(write(bytes, object.value));
  EXPECT_EQ(connection.sent_of<Put>().size(), 2u);
}

TEST_F(ClientRemotePiecesTest, APieceNamedOtherwiseByTheNextStoreNodeIsUnstagedByThatName) {
  begin();
  const auto object = put(bytes);
  cut();
  move();
  change(1, [](Response& response) {
    if (auto* piece = std::get_if<data::PieceRef>(&response.result)) piece->object = {42};
  });
  const auto now = again(bytes, object.value);
  ASSERT_TRUE(now.ok());
  EXPECT_EQ(now.value.object, data::Bytes{42});
  EXPECT_TRUE(unstage(object.value).ok());
  const auto unstaged = connection.sent_of<Unstage>();
  ASSERT_EQ(unstaged.size(), 1u);
  EXPECT_EQ(std::get<Unstage>(unstaged[0].request.operation).object, data::Bytes{42});
}

TEST_F(ClientRemotePiecesTest, APieceIsKeptUntilUnstagedAsOftenAsItWasPut) {
  begin();
  const auto object = put(bytes);
  EXPECT_EQ(put(bytes).value, object.value);
  unstage(object.value);
  EXPECT_TRUE(again(bytes, object.value).ok());
  unstage(object.value);
  const size_t sent = connection.sent.size();
  EXPECT_EQ(again(bytes, object.value).fault, Fault::not_found);
  EXPECT_EQ(connection.sent.size(), sent);
}

TEST_F(ClientRemotePiecesTest, WhatIsKeptIsBoundedAndTheLongestKeptGoesFirst) {
  begin(250);
  const data::Bytes third(100, 9);
  const auto a = put(bytes);
  const auto b = put(other);
  // Put again by its writer, the first is now the later of the two.
  put(bytes);
  const auto c = put(third);
  EXPECT_EQ(again(other, b.value).fault, Fault::not_found);
  EXPECT_TRUE(again(bytes, a.value).ok());
  EXPECT_TRUE(again(third, c.value).ok());
  // One no longer kept is still unstaged on the store node.
  EXPECT_TRUE(unstage(b.value).ok());
  EXPECT_EQ(connection.sent_of<Unstage>().size(), 1u);
}

TEST_F(ClientRemotePiecesTest, APieceLongerThanTheBoundIsPutAndStagedButNotKept) {
  begin(150);
  const auto a = put(bytes);
  const data::Bytes big(151, 3);
  const auto b = put(big);
  ASSERT_TRUE(b.ok());
  EXPECT_TRUE(ask<Nothing>([&](auto done) { store->stage(1, b.value, 5s, on, done); }).ok());
  EXPECT_TRUE(write(big, b.value));
  EXPECT_EQ(again(big, b.value).fault, Fault::not_found);
  // Nor does it push out what is.
  EXPECT_TRUE(again(bytes, a.value).ok());
}

TEST_F(ClientRemotePiecesTest, APutNotAnsweredInTimeIsToldSo) {
  begin();
  connection.lose_requests = true;
  EXPECT_EQ(put(bytes, 100ms).fault, Fault::timed_out);
}

}  // namespace
}  // namespace ath::client
