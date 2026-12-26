//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// What a client's ports share (decisions 87 and 89), against real sessions on two store nodes. A client
// asks with the proof of every inode it names, and keeps each for as long as it holds the inode and no
// fewer than its bound of the others; and its root, whatever inode that is, is the kernel's inode 1. In
// another founding it keeps none of them, and a release of a hold it had before lets go of none it has now
// (decision 109).

#include <gtest/gtest.h>

#include <chrono>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "ath/client/remote_volume.h"
#include "ath/test/fakes/client_nodes.h"

namespace ath::client {
namespace {

using namespace std::chrono_literals;
using meta::Error;
using meta::InodeRef;
using meta::Type;

class ClientRemoteVolumeTest : public test::ClientNodes {
 protected:
  using Answers = std::shared_ptr<std::vector<RemoteVolume::Answer>>;

  // Begins, and gives the volume its bound of proofs.
  void begin(size_t kept = RemoteVolume::kept_default) {
    start();
    volume = std::make_unique<RemoteVolume>(*remote, *beginning, kept);
    remote->watch([this](const Response& begun, uint64_t founding) { volume->founded(begun, founding); });
  }
  Answers send(Operation operation, std::optional<std::chrono::milliseconds> within = 5000ms) {
    auto out = std::make_shared<std::vector<RemoteVolume::Answer>>();
    volume->ask(
        std::move(operation), within, io.get_executor(), [out](RemoteVolume::Answer got) { out->push_back(std::move(got)); },
        [this](std::optional<Response> late) { overs.push_back(std::move(late)); });
    tasks.drain();
    return out;
  }
  Response ask(Operation operation) {
    const Answers got = send(std::move(operation));
    EXPECT_EQ(got->size(), 1u);
    return got->empty() ? Response{0, Fault::invalid, Error::none, {}, {}, {}} : got->front().response;
  }
  // The client looks `name` up in its root, and so is given its proof.
  InodeRef given(const std::string& name) {
    const Response got = ask(Lookup{meta::root_ino, name});
    EXPECT_TRUE(succeeded(got)) << name;
    return succeeded(got) ? test::ref_of(std::get<meta::Attr>(got.result)) : InodeRef{};
  }
  // Whether the client still has the proof of `ino`; asking uses it.
  bool has(InodeRef ino) {
    const Response got = ask(Getattr{ino});
    EXPECT_EQ(got.fault, Fault::none);
    return got.error == Error::none;
  }
  // Has the client be given others than the one in question.
  void crowd_out() {
    for (const char* name : {"other", "another"}) {
      if (!exists(name)) made(name, Type::regular);
      given(name);
    }
  }

  // The cluster is founded again, and the client has moved into it.
  void found(const std::string& founding) {
    cut();
    found_again(founding);
    move();
  }

  std::unique_ptr<RemoteVolume> volume;
  std::vector<std::optional<Response>> overs;
};

TEST_F(ClientRemoteVolumeTest, AnOperationCarriesTheProofOfEveryInodeItNames) {
  const InodeRef dir = made("d", Type::directory);
  begin();
  EXPECT_EQ(given("f"), file);
  EXPECT_EQ(given("d"), dir);
  EXPECT_TRUE(succeeded(ask(Link{file, dir, "g", {}})));
  EXPECT_EQ(connection.sent_of<Link>().at(0).request.proofs.size(), 2u);
}

TEST_F(ClientRemoteVolumeTest, AListingGivesTheProofOfEachEntry) {
  begin();
  const Response got = ask(Readdir{meta::root_ino, 0, 100});
  ASSERT_TRUE(succeeded(got));
  EXPECT_TRUE(has(file));
}

TEST_F(ClientRemoteVolumeTest, AnInodeWithNoProofIsAnsweredStaleAndNotSent) {
  begin();
  EXPECT_EQ(ask(Getattr{file}).error, Error::stale);
  EXPECT_TRUE(connection.sent_of<Getattr>().empty());
}

TEST_F(ClientRemoteVolumeTest, TheRootIsTheKernelsWhateverInodeItIs) {
  const InodeRef dir = made("d", Type::directory);
  const InodeRef inner = made("inner", Type::regular, dir);
  capability.root = dir;
  begin();
  // The kernel may name it with a generation it was given, or with none.
  for (const InodeRef named : {InodeRef(meta::root_ino), InodeRef(meta::root_ino, dir.generation)}) {
    const Response got = ask(Getattr{named});
    ASSERT_TRUE(succeeded(got));
    EXPECT_EQ(std::get<meta::Attr>(got.result).ino, meta::root_ino);
  }
  EXPECT_EQ(given("inner"), inner);
  const Response listed = ask(Readdir{meta::root_ino, 0, 100});
  ASSERT_TRUE(succeeded(listed));
  for (const meta::DirEntry& entry : std::get<meta::DirPage>(listed.result).entries) {
    EXPECT_EQ(entry.attr.ino, entry.name == "inner" ? inner.ino : meta::root_ino) << entry.name;
  }
  // A lock's place too.
  const TakeLock lock{{lock::Place(meta::root_ino), {lock::Kind::flock, 1}, 5, {0, 9, lock::Mode::write}}, Waits::no};
  EXPECT_TRUE(succeeded(ask(lock)));
  EXPECT_EQ(std::get<TakeLock>(connection.sent_of<TakeLock>().at(0).request.operation).want.place.inode, dir);
}

TEST_F(ClientRemoteVolumeTest, TheProofLastUsedIsKeptAndTheOldestGoes) {
  const InodeRef second_file = made("g", Type::regular);
  made("h", Type::regular);
  begin(2);
  given("f");
  given("g");
  EXPECT_TRUE(has(file));
  given("h");
  EXPECT_TRUE(has(file));
  EXPECT_FALSE(has(second_file));
}

TEST_F(ClientRemoteVolumeTest, AProofIsKeptForAsLongAsItsInodeIsHeld) {
  begin(1);
  given("f");
  ASSERT_TRUE(succeeded(ask(Hold{file})));
  ASSERT_TRUE(succeeded(ask(Hold{file})));
  crowd_out();
  EXPECT_TRUE(has(file));
  ASSERT_TRUE(succeeded(ask(Release{file})));
  crowd_out();
  EXPECT_TRUE(has(file)) << "held twice, let go once";
  ASSERT_TRUE(succeeded(ask(Release{file})));
  crowd_out();
  EXPECT_FALSE(has(file));
}

TEST_F(ClientRemoteVolumeTest, TheRootsProofIsNeverLetGo) {
  begin(1);
  given("f");
  crowd_out();
  EXPECT_TRUE(has(meta::root_ino));
}

TEST_F(ClientRemoteVolumeTest, AHoldKeepsTheProofFromWhenItIsAskedAndNotOnceItFailed) {
  begin(1);
  given("f");
  given("f");
  cut();
  const Answers held = send(Hold{file}, 10'000ms);
  EXPECT_TRUE(held->empty());
  move();
  ASSERT_EQ(held->size(), 1u);
  ASSERT_TRUE(succeeded(held->front().response));
  crowd_out();
  EXPECT_TRUE(has(file));

  given("other");
  const InodeRef other = given("other");
  cut();
  connection.nodes[1].up = false;
  const Answers failed = send(Hold{other}, 100ms);
  tasks.pass(100ms);
  ASSERT_EQ(failed->size(), 1u);
  EXPECT_EQ(failed->front().response.fault, Fault::timed_out);
  move();
  given("another");
  EXPECT_FALSE(has(other));
}

TEST_F(ClientRemoteVolumeTest, AHoldInDoubtKeepsTheProofUntilItIsKnownNotToBe) {
  begin(1);
  given("f");
  connection.lose_requests = true;
  const Answers held = send(Hold{file}, 100ms);
  tasks.pass(100ms);
  connection.lose_requests = false;
  ASSERT_EQ(held->size(), 1u);
  ASSERT_TRUE(held->front().in_doubt);
  crowd_out();
  EXPECT_TRUE(has(file)) << "granted late, it is to be released, which needs the proof";
  // At a move a hold in doubt is dropped.
  cut();
  move();
  ASSERT_EQ(overs.size(), 1u);
  EXPECT_FALSE(overs.front());
  crowd_out();
  EXPECT_FALSE(has(file));
}

TEST_F(ClientRemoteVolumeTest, AHoldGrantedLateKeepsTheProofUntilItIsReleased) {
  begin(1);
  given("f");
  connection.lose_answers = true;
  const Answers held = send(Hold{file}, 100ms);
  tasks.pass(100ms);
  connection.lose_answers = false;
  ASSERT_TRUE(held->size() == 1 && held->front().in_doubt);
  connection.drop();
  tasks.drain();
  ASSERT_EQ(overs.size(), 1u);
  ASSERT_TRUE(overs.front() && succeeded(*overs.front()));
  crowd_out();
  EXPECT_TRUE(has(file));
  ASSERT_TRUE(succeeded(ask(Release{file})));
  crowd_out();
  EXPECT_FALSE(has(file));
}

TEST_F(ClientRemoteVolumeTest, AReleaseInDoubtLetsTheProofGoOnceItIsMade) {
  begin(1);
  given("f");
  ASSERT_TRUE(succeeded(ask(Hold{file})));
  connection.lose_requests = true;
  const Answers released = send(Release{file}, 100ms);
  tasks.pass(100ms);
  connection.lose_requests = false;
  ASSERT_TRUE(released->size() == 1 && released->front().in_doubt);
  crowd_out();
  EXPECT_TRUE(has(file));
  connection.drop();
  tasks.drain();
  ASSERT_EQ(overs.size(), 1u);
  ASSERT_TRUE(overs.front() && succeeded(*overs.front()));
  crowd_out();
  EXPECT_FALSE(has(file));
}

TEST_F(ClientRemoteVolumeTest, APinKeepsTheProofUntilItIsUndoneAsOften) {
  begin(1);
  EXPECT_FALSE(volume->pin(file)) << "never given";
  given("f");
  EXPECT_TRUE(volume->pin(file));
  EXPECT_TRUE(volume->pin(file));
  EXPECT_TRUE(volume->pin(meta::root_ino));
  volume->unpin(meta::root_ino, 0);
  volume->unpin(file, 0);
  crowd_out();
  EXPECT_TRUE(has(file));
  volume->unpin(file, 0);
  crowd_out();
  EXPECT_FALSE(has(file));
}

TEST_F(ClientRemoteVolumeTest, ProofsHoldOnAnotherStoreNode) {
  begin();
  given("f");
  cut();
  move();
  EXPECT_TRUE(has(file));
}

TEST_F(ClientRemoteVolumeTest, AnAnswerThatGaveNoRootMakesNoVolume) {
  start();
  Response refused = *beginning;
  refused.error = Error::access;
  EXPECT_THROW(RemoteVolume(*remote, refused), std::invalid_argument);
  Response other = *beginning;
  other.result = std::string("not a root");
  EXPECT_THROW(RemoteVolume(*remote, other), std::invalid_argument);
}

TEST_F(ClientRemoteVolumeTest, AnotherFoundingHasItsOwnRootAndNoProofOfTheLast) {
  const InodeRef dir = made("d", Type::directory);
  begin();
  given("f");
  first.fence.advance(dagda::heads::HeadClock{{dagda::heads::NodeId{}, 7}});
  EXPECT_FALSE(ask(Getattr{file}).seen.empty());
  capability.root = dir;
  found("f2");
  EXPECT_EQ(volume->founding(), 1u);
  EXPECT_TRUE(volume->seen().empty());
  EXPECT_FALSE(has(file));
  const Response root = ask(Getattr{meta::root_ino});
  ASSERT_TRUE(succeeded(root));
  EXPECT_EQ(std::get<meta::Attr>(root.result).ino, meta::root_ino);
  EXPECT_EQ(std::get<Getattr>(connection.sent_of<Getattr>().back().request.operation).ino, dir);
}

TEST_F(ClientRemoteVolumeTest, AReleaseOfAnEarlierFoundingsHoldLetsGoOfNoneOfThis) {
  begin(1);
  given("f");
  ASSERT_TRUE(succeeded(ask(Hold{file})));
  ASSERT_TRUE(succeeded(ask(Hold{file})));
  ASSERT_TRUE(succeeded(ask(Hold{meta::root_ino})));
  found("f2");
  // The same number, given again.
  given("f");
  ASSERT_TRUE(succeeded(ask(Hold{file})));
  EXPECT_TRUE(succeeded(ask(Release{file})));
  EXPECT_TRUE(succeeded(ask(Release{file})));
  EXPECT_TRUE(succeeded(ask(Release{meta::root_ino})));
  EXPECT_TRUE(connection.sent_of<Release>().empty());
  crowd_out();
  EXPECT_TRUE(has(file));
  EXPECT_TRUE(succeeded(ask(Release{file})));
  EXPECT_EQ(connection.sent_of<Release>().size(), 1u);
  crowd_out();
  EXPECT_FALSE(has(file));
}

TEST_F(ClientRemoteVolumeTest, AHoldOrAReleaseUnderWayAtAnotherFoundingLeavesNothingOwed) {
  begin(1);
  const InodeRef other = made("other", Type::regular);
  given("f");
  ASSERT_TRUE(succeeded(ask(Hold{file})));
  given("other");
  cut();
  const Answers released = send(Release{file}, 60s);
  const Answers held = send(Hold{other}, 60s);
  found_again("f2");
  move();
  ASSERT_TRUE(released->size() == 1 && held->size() == 1);
  EXPECT_TRUE(succeeded(released->front().response));
  EXPECT_EQ(held->front().response.error, Error::io);
  for (const char* name : {"f", "other"}) {
    const InodeRef again = given(name);
    ASSERT_TRUE(succeeded(ask(Hold{again})));
    const size_t before = connection.sent_of<Release>().size();
    EXPECT_TRUE(succeeded(ask(Release{again})));
    EXPECT_EQ(connection.sent_of<Release>().size(), before + 1) << name;
  }
}

TEST_F(ClientRemoteVolumeTest, AnUnpinOfAnEarlierFoundingUndoesNoPinOfThis) {
  begin(1);
  given("f");
  const auto before = volume->pin(file);
  ASSERT_TRUE(before);
  found("f2");
  given("f");
  const auto now = volume->pin(file);
  ASSERT_TRUE(now);
  EXPECT_NE(*before, *now);
  volume->unpin(file, *before);
  crowd_out();
  EXPECT_TRUE(has(file));
  volume->unpin(file, *now);
  crowd_out();
  EXPECT_FALSE(has(file));
}

}  // namespace
}  // namespace ath::client
