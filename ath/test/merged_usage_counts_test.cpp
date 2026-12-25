//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// The counts of a store node (ath/merged/usage_counts.h), against decision 100:
// - a directory is counted once it is open, and again each time the head has moved, by one run at a
//   time, however many moves came during one;
// - growth that would pass a quota is refused, in bytes and in files each by itself, with what is held
//   counted beside what is there, for all that have the directory open; what grows in neither, or has
//   no bound, is not refused, nor is anything while the directory is first counted;
// - growth whose change failed is let go at once; any other once a run that read the head after the
//   change was answered has ended, with no move of the head needed, and not by a run that had read it
//   before;
// - the count is one while any has the directory open, and gone, with its holds and its walk, after;
// - a run that fails is tried again after a wait that doubles to its longest, nothing else starting one
//   meanwhile, and is told of once; the last count stands; a volume not founded here yet is such a
//   failure, and not an empty one;
// - who waits for the first count is answered by it, by the deadline, or when the count ends;
// - a stop ends the walk under way, answers only after it, and nothing is read from then on.

#include <gtest/gtest.h>

#include <boost/asio/io_context.hpp>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ath/merged/mutation.h"
#include "ath/merged/usage_counts.h"
#include "ath/test/fakes/lock_fakes.h"
#include "ath/test/fakes/merged_fakes.h"
#include "ath/test/fakes/meta_fakes.h"

namespace ath::merged {
namespace {

using namespace std::chrono_literals;
using dagda::heads::State;
using dagda::heads::TreeNodeStore;
using dannan::contract::Fault;
using dannan::contract::Outcome;
using meta::NewNode;
using meta::Quota;
using meta::root_ino;
using meta::Type;
using Hold = meta::Usage::Hold;

const meta::Caller superuser{0, 0, {}};

NodeId node(uint8_t tag) {
  NodeId out;
  out.bytes.fill(tag);
  return out;
}

class Lines : public dannan::status::LogSink {
 public:
  bool enabled(dannan::status::LogLevel) const noexcept override { return true; }
  void write(dannan::status::LogLevel, std::string_view, std::string_view message) override { said.emplace_back(message); }
  std::vector<std::string> said;
};

// The heads as a run reads them: counted, failing when told to, and doing something else once in the
// middle of a read, after the head was taken.
class WatchedHeads final : public Heads {
 public:
  WatchedHeads(test::HeadsFake& under, dagda::heads::MemoryTreeNodeStore& store) : _under(under), _store(store) {}

  void read(const std::function<void(const State& head, const TreeNodeStore& reader)>& use) override {
    ++reads;
    if (failing) throw std::runtime_error("the heads were told to fail");
    const State head = founded ? _under.head() : std::make_shared<const Head>();
    use(head, Nodes{*this});
  }
  void commit(const dagda::heads::MutationFactory& mutation) override { _under.commit(mutation); }

  int reads = 0;
  int nodes_read = 0;
  bool failing = false;
  bool founded = true;
  std::function<void()> meanwhile;

 private:
  class Nodes final : public TreeNodeStore {
   public:
    explicit Nodes(WatchedHeads& heads) : _heads(heads) {}
    ObjectId put(std::span<const uint8_t> bytes) override { return _heads._store.put(bytes); }
    std::optional<Bytes> get(const ObjectId& id) const override {
      if (const auto what = std::exchange(_heads.meanwhile, nullptr)) what();
      ++_heads.nodes_read;
      return _heads._store.get(id);
    }

   private:
    WatchedHeads& _heads;
  };

  test::HeadsFake& _under;
  dagda::heads::MemoryTreeNodeStore& _store;
};

// A volume with one directory to count, which has a file of 100 bytes in it.
class UsageCountsTest : public ::testing::Test {
 protected:
  UsageCountsTest() {
    counted = make(root_ino, "counted", Type::directory);
    grow(100);
  }

  void change(const std::function<meta::Error(Edit&)>& operation) {
    heads.commit([&](const State& parent) { return std::make_unique<EditMutation>(tree, parent, draws.draw(), operation); });
  }
  meta::Ino make(meta::Ino parent, const std::string& name, Type type) {
    meta::Ino made = 0;
    change([&](Edit& edit) {
      const auto reply = edit.make(parent, name, NewNode{type, 0755, 0, {}}, superuser);
      made = reply.value.ino;
      return reply.error;
    });
    EXPECT_NE(made, 0u) << name;
    return made;
  }
  // One more file in the directory, of `length` bytes.
  void grow(uint64_t length) {
    const meta::Ino made = make(counted, "f" + std::to_string(++_files), Type::regular);
    data::PieceRef piece;
    piece.name = Bytes(data::piece_name_size, _files);
    piece.object = Bytes(object_id_size, _files);
    piece.size = length;
    change([&](Edit& edit) { return edit.write(made, 0, piece, 0, length, superuser).error; });
  }
  void open() {
    counts->open(counted);
    tasks.drain();
  }
  void head_moves() {
    counts->head_moved();
    tasks.drain();
  }
  // Runs the next thing posted, and no more.
  void step() {
    io.restart();
    io.poll_one();
  }

  using Answers = std::vector<Outcome<Used>>;
  std::shared_ptr<Answers> ask(std::chrono::milliseconds deadline = 1s) {
    auto answers = std::make_shared<Answers>();
    counts->used(counted, deadline, io.get_executor(), [answers](Outcome<Used> got) { answers->push_back(std::move(got)); });
    return answers;
  }
  // The one answer to `used`, asked now.
  Outcome<Used> used() {
    const auto answers = ask();
    tasks.drain();
    if (answers->size() != 1) return Outcome<Used>::failure(Fault::failed, "not answered once");
    return answers->front();
  }
  void expect_used(uint64_t bytes, uint64_t inodes) {
    const auto got = used();
    EXPECT_TRUE(got.ok()) << got.message;
    EXPECT_EQ(got.value, (Used{bytes, inodes})) << got.value.bytes << " bytes, " << got.value.inodes << " inodes";
  }
  std::optional<Hold> take(uint64_t quota, uint64_t bytes) { return counts->take(counted, Quota{quota, 0}, Used{bytes, 0}); }
  // Whether `bytes` more fit in `quota` now; nothing is held after.
  bool fits(uint64_t quota, uint64_t bytes) {
    const auto hold = take(quota, bytes);
    if (hold) counts->settle(counted, *hold, true);
    return hold.has_value();
  }

  boost::asio::io_context io;
  test::TimeFake time;
  test::TasksFake tasks{io, time};
  const dannan::contract::Schedule schedule = tasks.schedule();
  test::WallFake wall;
  const Values values;
  const Tree tree{values, tree_form()};
  dagda::heads::MemoryTreeNodeStore store;
  test::HeadsFake heads{store, founding(tree, store, {node(1)}, Edit::Root{0, 0, 0777}, Volume{1 << 20}, 1'000'000'000), node(1), node(101), wall};
  test::DrawFake draws{7};
  WatchedHeads watched{heads, store};
  std::shared_ptr<Lines> lines = std::make_shared<Lines>();
  std::optional<UsageCounts> counts{
      std::in_place, tree, watched, io.get_executor(), schedule, UsageCounts::Timing{100ms, 300ms}, dannan::status::ScopedLogger(lines, "usage")};
  meta::Ino counted = 0;

 private:
  uint8_t _files = 0;
};

TEST_F(UsageCountsTest, WhoWaitsIsAnsweredByTheFirstCount) {
  counts->open(counted);
  const auto first = ask();
  const auto second = ask();
  EXPECT_TRUE(first->empty());
  tasks.drain();
  ASSERT_EQ(first->size(), 1u);
  EXPECT_EQ(first->front().value, (Used{100, 2}));
  ASSERT_EQ(second->size(), 1u);
  EXPECT_EQ(second->front().value, (Used{100, 2}));
  EXPECT_EQ(watched.reads, 1);
}

TEST_F(UsageCountsTest, TheCountFollowsTheHead) {
  open();
  grow(40);
  expect_used(100, 2);
  head_moves();
  expect_used(140, 3);
  EXPECT_EQ(watched.reads, 2);
}

TEST_F(UsageCountsTest, AVolumeNotFoundedHereYetIsNotCountedAsEmpty) {
  watched.founded = false;
  open();
  const auto answers = ask();
  tasks.drain();
  EXPECT_TRUE(answers->empty());
  EXPECT_TRUE(fits(1, 2));
  watched.founded = true;
  tasks.pass(100ms);
  tasks.drain();
  ASSERT_EQ(answers->size(), 1u);
  EXPECT_EQ(answers->front().value, (Used{100, 2}));
}

TEST_F(UsageCountsTest, MovesDuringARunAreOneRunMore) {
  watched.meanwhile = [this] {
    for (int i = 0; i < 3; ++i) {
      grow(10);
      counts->head_moved();
    }
  };
  open();
  expect_used(130, 5);
  EXPECT_EQ(watched.reads, 2);
}

TEST_F(UsageCountsTest, GrowthPastTheBytesIsRefusedWithWhatIsHeld) {
  open();
  EXPECT_FALSE(take(150, 51));
  const auto hold = take(150, 50);
  ASSERT_TRUE(hold);
  EXPECT_FALSE(take(150, 1));
  // A larger quota on the same directory, whose holder is told of what the other's holds.
  EXPECT_TRUE(fits(151, 1));
  EXPECT_FALSE(fits(151, 2));
  // What is there now may be past the quota.
  EXPECT_FALSE(take(90, 1));
  // Nor does a growth past what a number holds fit.
  EXPECT_FALSE(take(200, ~uint64_t{0}));
}

TEST_F(UsageCountsTest, GrowthPastTheFilesIsRefusedAndOnlyWhatGrowsIsAsked) {
  open();
  const Quota three{0, 3};
  const auto hold = counts->take(counted, three, Used{0, 1});
  ASSERT_TRUE(hold);
  EXPECT_FALSE(counts->take(counted, three, Used{0, 1}));
  // Full of files, and yet bytes may grow; and the other way about.
  EXPECT_TRUE(counts->take(counted, three, Used{1'000, 0}));
  EXPECT_FALSE(counts->take(counted, Quota{100, 0}, Used{1, 1}));
  EXPECT_TRUE(counts->take(counted, Quota{100, 0}, Used{0, 1}));
  // No bound at all.
  EXPECT_TRUE(counts->take(counted, Quota{}, Used{1'000, 1'000}));
}

TEST_F(UsageCountsTest, GrowthThatFailedIsLetGoAtOnce) {
  open();
  const auto hold = take(150, 50);
  ASSERT_TRUE(hold);
  EXPECT_FALSE(fits(150, 50));
  counts->settle(counted, *hold, true);
  EXPECT_TRUE(fits(150, 50));
  // Once only.
  counts->settle(counted, *hold, true);
  EXPECT_FALSE(fits(150, 51));
}

TEST_F(UsageCountsTest, GrowthThatLandedIsHeldUntilItIsCountedWithNoMoveOfTheHead) {
  open();
  const auto hold = take(150, 50);
  ASSERT_TRUE(hold);
  grow(50);
  counts->settle(counted, *hold, false);
  EXPECT_FALSE(fits(150, 1));
  EXPECT_TRUE(fits(151, 1));
  tasks.drain();
  // Counted, and no longer held as well.
  expect_used(150, 3);
  EXPECT_FALSE(fits(150, 1));
  EXPECT_TRUE(fits(151, 1));
}

TEST_F(UsageCountsTest, GrowthThatWasCountedBeforeItsAnswerIsLetGo) {
  open();
  const auto hold = take(200, 50);
  ASSERT_TRUE(hold);
  grow(50);
  head_moves();
  // In the count and in the hold.
  EXPECT_FALSE(fits(200, 1));
  counts->settle(counted, *hold, false);
  tasks.drain();
  EXPECT_TRUE(fits(200, 50));
}

TEST_F(UsageCountsTest, ARunThatReadTheHeadBeforeTheAnswerDoesNotLetGo) {
  watched.meanwhile = [this] {
    const auto hold = take(150, 50);
    ASSERT_TRUE(hold);
    grow(50);
    counts->settle(counted, *hold, false);
  };
  counts->open(counted);
  step();
  ASSERT_EQ(watched.reads, 1);
  // Its count is of the head before: 100, and the 50 still held.
  EXPECT_FALSE(fits(150, 1));
  EXPECT_TRUE(fits(151, 1));
  tasks.drain();
  EXPECT_EQ(watched.reads, 2);
  expect_used(150, 3);
  EXPECT_FALSE(fits(150, 1));
  EXPECT_TRUE(fits(151, 1));
}

TEST_F(UsageCountsTest, AllIsLetThroughWhileFirstCountedAndHeldAfter) {
  counts->open(counted);
  ASSERT_TRUE(take(10, 100));
  EXPECT_TRUE(take(10, 100));
  tasks.drain();
  EXPECT_FALSE(fits(10, 1));
  EXPECT_FALSE(fits(300, 1));
  EXPECT_TRUE(fits(301, 1));
}

TEST_F(UsageCountsTest, TheCountIsOneWhileAnyHasTheDirectoryOpen) {
  open();
  open();
  EXPECT_EQ(watched.reads, 1);
  ASSERT_TRUE(take(150, 50));
  counts->close(counted);
  EXPECT_FALSE(fits(150, 1));
  counts->close(counted);
  EXPECT_FALSE(take(0, 1));
  EXPECT_EQ(used().fault, Fault::unavailable);
  head_moves();
  EXPECT_EQ(watched.reads, 1);
  // Counted anew, and what was held is gone.
  open();
  EXPECT_EQ(watched.reads, 2);
  EXPECT_TRUE(fits(150, 50));
}

TEST_F(UsageCountsTest, ADirectoryThatIsNotOpenIsNotCounted) {
  EXPECT_FALSE(take(0, 1));
  EXPECT_EQ(used().fault, Fault::unavailable);
  counts->settle(counted, 1, false);
  counts->close(counted);
  head_moves();
  EXPECT_EQ(watched.reads, 0);
}

TEST_F(UsageCountsTest, ACloseEndsTheWalkUnderWay) {
  for (int i = 0; i < 20; ++i) grow(1);
  open();
  const int whole = watched.nodes_read;
  counts->close(counted);
  watched.nodes_read = 0;

  std::shared_ptr<Answers> waiting;
  watched.meanwhile = [this] { counts->close(counted); };
  counts->open(counted);
  waiting = ask();
  tasks.drain();
  EXPECT_EQ(watched.reads, 2);
  EXPECT_LT(watched.nodes_read, whole / 2);
  ASSERT_EQ(waiting->size(), 1u);
  EXPECT_EQ(waiting->front().fault, Fault::unavailable);
  EXPECT_EQ(lines->said, std::vector<std::string>{});
}

TEST_F(UsageCountsTest, ADirectoryOpenedAgainDuringItsLastWalkIsCountedAnew) {
  watched.meanwhile = [this] {
    counts->close(counted);
    grow(10);
    counts->open(counted);
  };
  open();
  EXPECT_EQ(watched.reads, 2);
  expect_used(110, 3);
}

TEST_F(UsageCountsTest, AFailureIsTriedAgainAfterAWaitThatDoublesToItsLongest) {
  watched.failing = true;
  open();
  EXPECT_EQ(watched.reads, 1);
  int reads = 1;
  for (const auto wait : {100ms, 200ms, 300ms, 300ms}) {
    tasks.pass(wait - 1ms);
    // Nothing else starts one.
    head_moves();
    EXPECT_EQ(watched.reads, reads) << wait.count();
    tasks.pass(1ms);
    EXPECT_EQ(watched.reads, ++reads) << wait.count();
  }
  EXPECT_EQ(lines->said.size(), 1u);

  watched.failing = false;
  tasks.pass(300ms);
  expect_used(100, 2);
  // Told of again, and waited for from the first wait again, and the last count stands.
  watched.failing = true;
  grow(10);
  head_moves();
  EXPECT_EQ(lines->said.size(), 2u);
  expect_used(100, 2);
  watched.failing = false;
  tasks.pass(100ms);
  expect_used(110, 3);
}

TEST_F(UsageCountsTest, WhoWaitsPastTheDeadlineIsToldSoOnce) {
  watched.failing = true;
  counts->open(counted);
  const auto waiting = ask(50ms);
  tasks.pass(49ms);
  EXPECT_TRUE(waiting->empty());
  tasks.pass(1ms);
  ASSERT_EQ(waiting->size(), 1u);
  EXPECT_EQ(waiting->front().fault, Fault::timed_out);
  watched.failing = false;
  tasks.pass(50ms);
  expect_used(100, 2);
  EXPECT_EQ(waiting->size(), 1u);
}

TEST_F(UsageCountsTest, AStopEndsTheWalkAndAnswersOnlyAfterIt) {
  for (int i = 0; i < 20; ++i) grow(1);
  open();
  const int whole = watched.nodes_read;
  counts->close(counted);
  watched.nodes_read = 0;

  boost::asio::io_context elsewhere;
  int stopped = 0;
  watched.meanwhile = [&] {
    counts->stop(elsewhere.get_executor(), [&stopped](const auto& got) { stopped += got.ok() ? 1 : 100; });
    elsewhere.poll();
    EXPECT_EQ(stopped, 0) << "answered during the walk";
  };
  counts->open(counted);
  const auto waiting = ask();
  tasks.drain();
  elsewhere.restart();
  elsewhere.poll();
  EXPECT_EQ(stopped, 1);
  EXPECT_LT(watched.nodes_read, whole / 2);
  ASSERT_EQ(waiting->size(), 1u);
  EXPECT_EQ(waiting->front().fault, Fault::unavailable);
  EXPECT_EQ(watched.reads, 2);
  // Nothing opens after it.
  open();
  head_moves();
  EXPECT_FALSE(take(0, 1));
  EXPECT_EQ(watched.reads, 2);
}

TEST_F(UsageCountsTest, ATryBookedBeforeAStopDoesNothingAfterIt) {
  watched.failing = true;
  open();
  ASSERT_EQ(watched.reads, 1);
  int stopped = 0;
  counts->stop(io.get_executor(), [&stopped](const auto&) { ++stopped; });
  tasks.drain();
  EXPECT_EQ(stopped, 1);
  counts.reset();
  tasks.pass(1s);
  EXPECT_EQ(watched.reads, 1);
}

}  // namespace
}  // namespace ath::merged
