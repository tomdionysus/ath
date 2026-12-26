//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// A client's metadata against real sessions on two store nodes. Every operation of meta::Metadata does on
// the filesystem what it says and answers what the engine answered; a write whose piece a store node
// lacks has it put again, and keeps the clock it was first sent under (M.36); and what its caller was
// told of a hold or a release is made true.

#include <gtest/gtest.h>

#include <boost/asio/post.hpp>
#include <chrono>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "ath/client/remote_metadata.h"
#include "ath/test/fakes/client_nodes.h"

namespace ath::client {
namespace {

using namespace std::chrono_literals;
using dannan::contract::Nothing;
using meta::Error;
using meta::InodeRef;
using meta::Type;

template <typename T>
using Told = dannan::contract::Outcome<meta::Reply<T>>;

class ClientRemoteMetadataTest : public test::ClientNodes {
 protected:
  void begin() {
    start();
    volume = std::make_unique<RemoteVolume>(*remote, *beginning);
    client = std::make_unique<RemoteMetadata>(
        *volume,
        [this](const data::PieceRef& piece, auto deadline, auto executor, auto done) {
          put_again.push_back(piece);
          if (put_fails) {
            return dannan::contract::answer_now<dannan::contract::Outcome<data::PieceRef>>(
                executor, std::move(done), dannan::contract::Outcome<data::PieceRef>::failure(Fault::unavailable, "no store"));
          }
          volume->ask(Put{bytes}, deadline, executor, [this, done](RemoteVolume::Answer got) {
            auto put = std::get<data::PieceRef>(got.response.result);
            if (put_lies) put.object.front() ^= 1;
            done(dannan::contract::Outcome<data::PieceRef>::success(std::move(put)));
          });
        },
        time, io.get_executor());
  }

  // Calls the client's metadata, and gives what it was told, once.
  template <typename T, typename Call>
  std::shared_ptr<std::vector<Told<T>>> send(Call call) {
    auto out = std::make_shared<std::vector<Told<T>>>();
    call([out](Told<T> got) { out->push_back(std::move(got)); });
    tasks.drain();
    return out;
  }
  template <typename T, typename Call>
  Told<T> ask(Call call) {
    const auto got = send<T>(std::move(call));
    EXPECT_EQ(got->size(), 1u);
    return got->empty() ? Told<T>::failure(Fault::invalid, "not answered") : got->front();
  }
  template <typename T, typename Call>
  T value(Call call) {
    Told<T> got = ask<T>(std::move(call));
    EXPECT_TRUE(got.ok() && got.value.ok()) << got.message << meta::error_name(got.value.error);
    return std::move(got.value.value);
  }

  InodeRef look(const std::string& name) {
    return test::ref_of(value<meta::Attr>([&](auto done) { client->lookup(meta::root_ino, name, 5s, on, done); }));
  }
  data::PieceRef put() {
    std::optional<data::PieceRef> out;
    volume->ask(Put{bytes}, 5s, on, [&](RemoteVolume::Answer got) { out = std::get<data::PieceRef>(got.response.result); });
    tasks.drain();
    return out.value_or(data::PieceRef{});
  }
  std::shared_ptr<std::vector<Told<meta::Attr>>> write(const data::PieceRef& piece, std::chrono::milliseconds within = 5s) {
    return send<meta::Attr>([&](auto done) { client->write(file, 0, piece, 0, bytes.size(), {}, std::nullopt, within, on, done); });
  }
  std::shared_ptr<std::vector<Told<Nothing>>> hold(std::chrono::milliseconds within = 5s) {
    return send<Nothing>([&](auto done) { client->hold(file, 1, within, on, done); });
  }
  std::shared_ptr<std::vector<Told<Nothing>>> release(std::chrono::milliseconds within = 5s) {
    return send<Nothing>([&](auto done) { client->release(file, 1, within, on, done); });
  }
  // How many holds the store node last begun on has of the file for the client, which are let go by this.
  int holds() {
    for (int count = 0;; ++count) {
      std::optional<Error> got;
      metadata.release(file, tag, 1s, on, [&](Told<Nothing> told) { got = told.value.error; });
      tasks.drain();
      if (got != Error::none) return count;
    }
  }

  meta::Metadata::Executor on = io.get_executor();
  data::Bytes bytes = data::Bytes(100, 7);
  std::vector<data::PieceRef> put_again;
  bool put_fails = false;
  bool put_lies = false;
  std::unique_ptr<RemoteVolume> volume;
  std::unique_ptr<RemoteMetadata> client;
};

TEST_F(ClientRemoteMetadataTest, AReadIsNotedOnTheStoreNode) {  // T.6
  begin();
  ASSERT_EQ(look("f"), file);
  value<Nothing>([&](auto done) { client->note_read(file, 5s, on, done); });
  EXPECT_EQ(metadata.reads_noted, std::vector<meta::Ino>{file.ino});
}

TEST_F(ClientRemoteMetadataTest, NamesAreMadeListedMovedAndRemoved) {
  begin();
  const auto dir = test::ref_of(value<meta::Attr>([&](auto done) { client->make(meta::root_ino, "d", {Type::directory, 0755, 0, ""}, {}, 5s, on, done); }));
  const auto link = test::ref_of(value<meta::Attr>([&](auto done) { client->make(dir, "s", {Type::symlink, 0777, 0, "f"}, {}, 5s, on, done); }));
  EXPECT_EQ(value<std::string>([&](auto done) { client->readlink(link, 5s, on, done); }), "f");
  EXPECT_EQ(look("f"), file);
  EXPECT_EQ(value<meta::Attr>([&](auto done) { client->link(file, dir, "g", {}, 5s, on, done); }).nlink, 2u);
  EXPECT_EQ(value<meta::Attr>([&](auto done) { client->getattr(file, 5s, on, done); }).nlink, 2u);
  const auto page = value<meta::DirPage>([&](auto done) { client->readdir(dir, 2, SIZE_MAX, 5s, on, done); });
  EXPECT_EQ(page.entries.size(), 2u);
  EXPECT_TRUE(page.end);
  value<Nothing>([&](auto done) { client->rename(dir, "g", meta::root_ino, "h", meta::RenameFlag::noreplace, {}, 5s, on, done); });
  EXPECT_TRUE(exists("h"));
  value<Nothing>([&](auto done) { client->unlink(meta::root_ino, "h", {}, 5s, on, done); });
  EXPECT_FALSE(exists("h"));
  value<Nothing>([&](auto done) { client->unlink(dir, "s", {}, 5s, on, done); });
  value<Nothing>([&](auto done) { client->rmdir(meta::root_ino, "d", {}, 5s, on, done); });
  EXPECT_FALSE(exists("d"));
}

TEST_F(ClientRemoteMetadataTest, AttributesAreSetAndRead) {
  begin();
  look("f");
  meta::SetAttr set;
  set.mode = 0600;
  EXPECT_EQ(value<meta::Attr>([&](auto done) { client->setattr(file, set, {}, 5s, on, done); }).mode, 0600u);
  value<Nothing>([&](auto done) { client->setxattr(file, "user.a", {1, 2}, meta::XattrFlag::create, {}, 5s, on, done); });
  EXPECT_EQ(value<data::Bytes>([&](auto done) { client->getxattr(file, "user.a", {}, 5s, on, done); }), (data::Bytes{1, 2}));
  EXPECT_EQ(value<std::vector<std::string>>([&](auto done) { client->listxattr(file, {}, 5s, on, done); }), std::vector<std::string>{"user.a"});
  value<Nothing>([&](auto done) { client->removexattr(file, "user.a", {}, 5s, on, done); });
  EXPECT_EQ(ask<data::Bytes>([&](auto done) { client->getxattr(file, "user.a", {}, 5s, on, done); }).value.error, Error::no_data);
  EXPECT_GT(value<meta::StatFs>([&](auto done) { client->statfs(5s, on, done); }).inodes, 0u);
}

TEST_F(ClientRemoteMetadataTest, BytesAreLaidAppendedAndPunched) {
  begin();
  look("f");
  const data::PieceRef piece = put();
  const auto laid = write(piece);
  ASSERT_TRUE(laid->size() == 1 && laid->front().ok() && laid->front().value.ok());
  EXPECT_EQ(laid->front().value.value.size, 100u);
  const auto appended = value<meta::Appended>([&](auto done) { client->append(file, {1, 1}, {}, piece, 0, 100, {}, 5s, on, done); });
  EXPECT_EQ(appended.attr.size, 200u);
  value<meta::Attr>([&](auto done) { client->punch(file, 0, 100, {}, 5s, on, done); });
  const auto range = value<data::ExtentRange>([&](auto done) { client->extents(file, 0, 200, 5s, on, done); });
  ASSERT_EQ(range.extents.size(), 1u);
  EXPECT_EQ(range.extents.front().offset, 100u);
  EXPECT_EQ(value<meta::Sought>([&](auto done) { client->seek(file, 0, meta::Seek::data, 5s, on, done); }), (meta::Sought{100, true}));
  EXPECT_EQ(value<meta::Sought>([&](auto done) { client->seek(file, 100, meta::Seek::hole, 5s, on, done); }), (meta::Sought{200, true}));
  EXPECT_EQ(ask<meta::Sought>([&](auto done) { client->seek(file, 200, meta::Seek::hole, 5s, on, done); }).value.error, Error::no_address);
  EXPECT_TRUE(put_again.empty());
}

TEST_F(ClientRemoteMetadataTest, ARefusalAndAFaultAreToldAsTheyCame) {
  begin();
  const auto none = ask<meta::Attr>([&](auto done) { client->lookup(meta::root_ino, "none", 5s, on, done); });
  EXPECT_TRUE(none.ok());
  EXPECT_EQ(none.value.error, Error::no_entry);
  cut();
  const auto late = send<meta::Attr>([&](auto done) { client->lookup(meta::root_ino, "f", 100ms, on, done); });
  tasks.pass(100ms);
  ASSERT_EQ(late->size(), 1u);
  EXPECT_EQ(late->front().fault, Fault::timed_out);
}

TEST_F(ClientRemoteMetadataTest, APieceTheStoreNodeLacksIsPutAgainAndTheChangeAskedOnceMore) {
  begin();
  look("f");
  const data::PieceRef piece = put();
  cut();
  move();
  const auto laid = write(piece);
  ASSERT_EQ(laid->size(), 1u);
  EXPECT_TRUE(laid->front().ok() && laid->front().value.ok());
  EXPECT_EQ(put_again.size(), 1u);
  // An append likewise.
  cut();
  connection.nodes[0].up = true;
  first.knows = false;
  tasks.pass(1s);
  const auto appended = value<meta::Appended>([&](auto done) { client->append(file, {1, 1}, {}, piece, 0, 100, {}, 5s, on, done); });
  EXPECT_EQ(appended.attr.size, 200u);
  EXPECT_EQ(put_again.size(), 2u);
}

TEST_F(ClientRemoteMetadataTest, AWriteWhosePieceIsPutAgainKeepsTheClockItWasFirstSentUnder) {
  begin();
  look("f");
  const data::PieceRef piece = put();
  connection.lose_requests = true;
  const auto laid = write(piece, 10s);
  connection.lose_requests = false;
  cut();
  move();
  ASSERT_EQ(laid->size(), 1u);
  EXPECT_TRUE(laid->front().ok() && laid->front().value.ok());
  EXPECT_EQ(put_again.size(), 1u);
  const auto sent = connection.sent_of<Write>();
  ASSERT_EQ(sent.size(), 3u);
  EXPECT_FALSE(std::get<Write>(sent[0].request.operation).first_sent);
  EXPECT_TRUE(std::get<Write>(sent[2].request.operation).first_sent);
}

TEST_F(ClientRemoteMetadataTest, APieceThatCannotBePutAgainFailsTheChange) {
  begin();
  look("f");
  const data::PieceRef piece = put();
  cut();
  move();
  put_fails = true;
  const auto unstored = write(piece);
  ASSERT_EQ(unstored->size(), 1u);
  EXPECT_EQ(unstored->front().fault, Fault::unavailable);
  // Put, and still not there: told, not tried for ever.
  put_fails = false;
  put_lies = true;
  const auto lacking = write(piece);
  ASSERT_EQ(lacking->size(), 1u);
  EXPECT_EQ(lacking->front().fault, Fault::not_found);
  EXPECT_EQ(put_again.size(), 2u);
}

TEST_F(ClientRemoteMetadataTest, AHoldGrantedAfterItsCallerWasToldOtherwiseIsReleased) {
  begin();
  look("f");
  connection.lose_answers = true;
  const auto held = hold(100ms);
  tasks.pass(100ms);
  connection.lose_answers = false;
  ASSERT_EQ(held->size(), 1u);
  EXPECT_EQ(held->front().fault, Fault::timed_out);
  connection.drop();
  tasks.drain();
  EXPECT_EQ(connection.sent_of<Release>().size(), 1u);
  EXPECT_EQ(holds(), 0);
}

TEST_F(ClientRemoteMetadataTest, AReleaseOwedThatCouldNotBeSentIsMadeWhenAStoreNodeAnswers) {
  begin();
  look("f");
  connection.lose_answers = true;
  hold(100ms);
  tasks.pass(100ms);
  connection.lose_answers = false;
  // The store nodes go as soon as the late answer has come.
  auto serve_first = connection.nodes[0].serve;
  connection.nodes[0].serve = [this, serve_first](const Request& request, Requests::Send answer) {
    serve_first(request, std::move(answer));
    if (!std::holds_alternative<Hold>(request.operation)) return;
    boost::asio::post(io, [this] {
      for (auto& node : connection.nodes) node.up = false;
      connection.drop();
    });
  };
  connection.drop();
  tasks.drain();
  tasks.pass(RemoteMetadata::release_within + 1s);
  EXPECT_TRUE(connection.sent_of<Release>().empty());
  connection.nodes[0].serve = serve_first;
  connection.nodes[0].up = true;
  tasks.pass(20s);
  value<meta::StatFs>([&](auto done) { client->statfs(5s, on, done); });
  tasks.drain();
  EXPECT_EQ(connection.sent_of<Release>().size(), 1u);
  EXPECT_EQ(holds(), 0);
}

TEST_F(ClientRemoteMetadataTest, AReleaseInDoubtIsAnsweredAsDoneAndIsMadeOnce) {
  begin();
  look("f");
  hold();
  hold();
  connection.lose_requests = true;
  const auto released = release(100ms);
  tasks.pass(100ms);
  connection.lose_requests = false;
  ASSERT_EQ(released->size(), 1u);
  EXPECT_TRUE(released->front().ok() && released->front().value.ok());
  connection.drop();
  tasks.drain();
  EXPECT_EQ(holds(), 1);
}

TEST_F(ClientRemoteMetadataTest, AReleaseNeverSentIsToldAsNotDone) {
  begin();
  look("f");
  hold();
  cut();
  const auto released = release(100ms);
  tasks.pass(100ms);
  ASSERT_EQ(released->size(), 1u);
  EXPECT_EQ(released->front().fault, Fault::timed_out);
}

TEST_F(ClientRemoteMetadataTest, EndingTheSessionIsLeftToWhatBeganIt) {
  begin();
  look("f");
  hold();
  value<Nothing>([&](auto done) { client->end_session(1, 5s, on, done); });
  EXPECT_TRUE(connection.sent_of<End>().empty());
  EXPECT_EQ(holds(), 1);
}

}  // namespace
}  // namespace ath::client
