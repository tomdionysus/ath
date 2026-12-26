//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// libath's filesystem over a client's ports, against real sessions on two store nodes. An fsync answers
// once the client's store node has committed what was written, and not before (M.4, decision 86). A write
// whose answer never came is sent again under the clock it was first sent under (M.36), with the bytes it
// then had; what was written over them since goes after it, as a write of its own. In another founding of
// the cluster nothing written in the last is sent, and an open file of the last fails until it is released
// (decision 109).

#include <gtest/gtest.h>

#include <chrono>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "ath/client/remote_locks.h"
#include "ath/client/remote_metadata.h"
#include "ath/client/remote_pieces.h"
#include "ath/client/remote_volume.h"
#include "ath/fs/filesystem.h"
#include "ath/test/fakes/client_nodes.h"

namespace ath::client {
namespace {

using namespace std::chrono_literals;
using dagda::heads::HeadClock;
using dannan::contract::Nothing;

template <typename T>
using Told = dannan::contract::Outcome<meta::Reply<T>>;

HeadClock clock_of(uint8_t author, uint64_t sequence) {
  dagda::heads::NodeId id;
  id.bytes.fill(author);
  return {{id, sequence}};
}

data::Bytes text(const std::string& value) { return data::Bytes(value.begin(), value.end()); }

class ClientFilesystemTest : public test::ClientNodes {
 protected:
  // The file "f", open for reading and writing.
  void begin() {
    for (StoreNode* node : {&first, &second}) node->fence.advance(clock_of(3, 1));
    start();
    volume = std::make_unique<RemoteVolume>(*remote, *beginning);
    client_pieces = std::make_unique<RemotePieces>(*volume, hash, 1 << 20);
    client_metadata = std::make_unique<RemoteMetadata>(
        *volume,
        [this](const data::PieceRef& piece, auto deadline, auto executor, auto done) {
          client_pieces->put_again(piece, deadline, std::move(executor), std::move(done));
        },
        time, on);
    client_locks = std::make_unique<RemoteLocks>(*volume, time, tasks.schedule(), on);
    filesystem =
        std::make_unique<fs::Filesystem>(fs::Ports{*client_metadata, *client_pieces, hash, cutter, *client_pieces, *client_locks}, time, tasks.schedule(), on,
                                         1, fs::Limits{}, dannan::status::ScopedLogger(std::make_shared<dannan::status::NullSink>(), "fs"));
    // In the order the root tells them.
    remote->watch([this](const Response& begun, uint64_t founding) {
      volume->founded(begun, founding);
      client_locks->founded();
      filesystem->founded();
    });
    open_file();
  }
  void open_file() {
    const auto found = value<meta::Attr>([&](auto done) { filesystem->lookup(meta::root_ino, "f", 5s, on, done); });
    handle = value<fs::Handle>([&](auto done) { filesystem->open(test::ref_of(found), fs::OpenFlags{true, true, false, false}, {}, 5s, on, done); });
  }

  template <typename T, typename Call>
  T value(Call call) {
    std::optional<Told<T>> out;
    call([&](Told<T> got) { out = std::move(got); });
    tasks.drain();
    EXPECT_TRUE(out && out->ok() && out->value.ok());
    return out && out->ok() ? std::move(out->value.value) : T{};
  }

  void write(uint64_t offset, const std::string& bytes) {
    EXPECT_EQ(value<uint64_t>([&](auto done) { filesystem->write(handle, offset, text(bytes), 5s, on, done); }), bytes.size());
  }
  std::string read(uint64_t length) {
    const auto got = value<data::Bytes>([&](auto done) { filesystem->read(handle, 0, length, 5s, on, done); });
    return std::string(got.begin(), got.end());
  }
  // What the flush was told, once it was.
  std::shared_ptr<std::optional<Told<Nothing>>> flush(std::chrono::milliseconds within = 5s) {
    auto out = std::make_shared<std::optional<Told<Nothing>>>();
    filesystem->flush(handle, within, on, [out](Told<Nothing> got) { *out = std::move(got); });
    tasks.drain();
    return out;
  }
  static bool saved(const std::shared_ptr<std::optional<Told<Nothing>>>& told) { return *told && (*told)->ok() && (*told)->value.ok(); }

  // A flush whose write is laid, and whose answer never comes.
  void flush_in_doubt() {
    connection.loses_answer = [](const Request& request) { return std::holds_alternative<Write>(request.operation); };
    const auto told = flush(1s);
    EXPECT_FALSE(*told);
    tasks.pass(1s);
    ASSERT_TRUE(*told);
    EXPECT_EQ((*told)->fault, Fault::timed_out);
    connection.loses_answer = nullptr;
  }
  // The client learns of changes made since, by others.
  void see_more() {
    for (StoreNode* node : {&first, &second}) node->fence.advance(clock_of(5, 9));
    value<meta::StatFs>([&](auto done) { client_metadata->statfs(5s, on, done); });
  }
  std::vector<Write> writes() const {
    std::vector<Write> out;
    for (const auto& sent : connection.sent_of<Write>()) out.push_back(std::get<Write>(sent.request.operation));
    return out;
  }

  meta::Metadata::Executor on = io.get_executor();
  test::CutterFake cutter{1024};
  std::unique_ptr<RemoteVolume> volume;
  std::unique_ptr<RemotePieces> client_pieces;
  std::unique_ptr<RemoteMetadata> client_metadata;
  std::unique_ptr<RemoteLocks> client_locks;
  std::unique_ptr<fs::Filesystem> filesystem;
  fs::Handle handle = 0;
};

TEST_F(ClientFilesystemTest, AnFsyncAnswersOnlyOnceTheStoreNodesEngineHasCommitted) {
  begin();
  write(0, "saved");
  metadata.hold_answers(true);
  const auto told = flush();
  // The write is with the engine, which has not said that it is done.
  ASSERT_EQ(writes().size(), 1u);
  EXPECT_EQ(metadata.held(), 1u);
  EXPECT_FALSE(*told);
  tasks.pass(1s);
  EXPECT_FALSE(*told);
  metadata.hold_answers(false);
  metadata.release_answers();
  tasks.drain();
  EXPECT_TRUE(saved(told));
}

TEST_F(ClientFilesystemTest, AnFsyncIsNotAnsweredWhileTheStoreNodesAnswerIsOutstanding) {
  begin();
  write(0, "saved");
  connection.loses_answer = [](const Request& request) { return std::holds_alternative<Write>(request.operation); };
  const auto told = flush();
  // Laid, and the client cannot know.
  EXPECT_EQ(metadata.space().extents(file.ino, 0, 0).value.size, 5u);
  EXPECT_FALSE(*told);
  tasks.pass(5s);
  ASSERT_TRUE(*told);
  EXPECT_FALSE(saved(told));
}

TEST_F(ClientFilesystemTest, AWriteInDoubtIsFlushedAgainUnderTheClockItWasFirstSentUnder) {
  begin();
  write(0, "first");
  flush_in_doubt();
  see_more();
  EXPECT_TRUE(saved(flush()));
  const auto sent = writes();
  ASSERT_GE(sent.size(), 2u);
  EXPECT_FALSE(sent.front().first_sent);
  EXPECT_EQ(sent.back().first_sent, clock_of(3, 1));
}

TEST_F(ClientFilesystemTest, AWriteInDoubtTwiceKeepsItsFirstClock) {
  begin();
  write(0, "first");
  flush_in_doubt();
  see_more();
  flush_in_doubt();
  EXPECT_TRUE(saved(flush()));
  EXPECT_EQ(writes().back().first_sent, clock_of(3, 1));
}

TEST_F(ClientFilesystemTest, WhatIsWrittenOverAWriteInDoubtGoesAfterItAsANewWrite) {
  begin();
  write(0, "first");
  flush_in_doubt();
  see_more();
  write(3, "newer");
  EXPECT_EQ(read(8), "firnewer");
  const size_t before = writes().size();
  EXPECT_TRUE(saved(flush()));
  const auto sent = writes();
  ASSERT_EQ(sent.size(), before + 2);
  EXPECT_EQ(sent[before].offset, 0u);
  EXPECT_EQ(sent[before].length, 5u);
  EXPECT_EQ(sent[before].first_sent, clock_of(3, 1));
  EXPECT_EQ(sent[before + 1].offset, 3u);
  EXPECT_EQ(sent[before + 1].length, 5u);
  EXPECT_FALSE(sent[before + 1].first_sent);
  EXPECT_EQ(read(8), "firnewer");
}

TEST_F(ClientFilesystemTest, OnlyTheWriteInDoubtKeepsAClock) {
  begin();
  write(0, "first");
  write(100, "other");
  flush_in_doubt();
  see_more();
  const size_t before = writes().size();
  EXPECT_TRUE(saved(flush()));
  const auto sent = writes();
  ASSERT_EQ(sent.size(), before + 2);
  EXPECT_EQ(sent[before].offset, 0u);
  EXPECT_TRUE(sent[before].first_sent);
  EXPECT_EQ(sent[before + 1].offset, 100u);
  EXPECT_FALSE(sent[before + 1].first_sent);
  // Decided now: the next write there is new.
  write(0, "third");
  EXPECT_TRUE(saved(flush()));
  EXPECT_FALSE(writes().back().first_sent);
}

TEST_F(ClientFilesystemTest, NothingOfTheLastFoundingIsSentInAnother) {  // decision 109
  begin();
  write(0, "lost");
  cut();
  found_again("two");
  move();
  const auto told = flush();
  ASSERT_TRUE(*told);
  EXPECT_EQ((*told)->fault, Fault::failed);
  EXPECT_TRUE(writes().empty());
  // The old file is still open while a new one is used, and its release says nothing to the store node.
  const fs::Handle old = std::exchange(handle, 0);
  open_file();
  write(0, "kept");
  EXPECT_TRUE(saved(flush()));
  EXPECT_EQ(writes().size(), 1u);
  std::optional<Told<Nothing>> released;
  filesystem->release(old, 5s, on, [&](Told<Nothing> got) { released = std::move(got); });
  tasks.drain();
  EXPECT_TRUE(released);
  EXPECT_TRUE(connection.sent_of<Release>().empty());
  EXPECT_EQ(read(4), "kept");
}

}  // namespace
}  // namespace ath::client
