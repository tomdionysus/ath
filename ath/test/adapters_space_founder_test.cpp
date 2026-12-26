//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// The writing of a volume's first head (ath/adapters/space_founder.h, decision 109):
// - the space is opened with this node as maker, its extent size and what the volume is made with (decision 45),
//   where waiting is allowed, and the answer comes on the caller's executor once it has returned;
// - a deadline answers the caller while the opening still waits, and one that passed first opens nothing;
// - an opening that fails is answered with why.

#include <gtest/gtest.h>

#include <boost/asio/io_context.hpp>
#include <chrono>
#include <functional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "ath/adapters/space_founder.h"
#include "ath/test/fakes/fs_fakes.h"
#include "ath/test/fakes/lock_fakes.h"
#include "ath/test/fakes/meta_fakes.h"

namespace ath::adapters {
namespace {

using namespace std::chrono_literals;
using dannan::contract::Fault;
using dannan::contract::Outcome;

constexpr volume::VolumeId media{{1}};
constexpr uint64_t extent = uint64_t{1} << 20;

class SpaceFounderTest : public ::testing::Test {
 protected:
  SpaceFounderTest() {
    making.name = "media";
    making.limits = meta::Limits{200, 1000, 4096, 100000};
    making.root = merged::Edit::Root{990, 991, 0750};
  }
  void found() {
    _founder.found(media, making, 5s, _caller.get_executor(), [this](Outcome<> outcome) { answers.push_back(std::move(outcome)); });
  }
  // Runs what may wait, as a thread that may would.
  void wait() {
    _waits.restart();
    _waits.poll();
  }

  const merged::NodeId self{{7}};
  node::Making making;
  std::vector<std::pair<volume::VolumeId, node::Founding>> opened;
  // What opening does besides.
  std::function<void()> opening = [] {};
  std::vector<Outcome<>> answers;

  boost::asio::io_context _caller;
  boost::asio::io_context _waits;
  test::TimeFake _time;
  test::TasksFake _tasks{_caller, _time};
  test::WallFake _wall;

 private:
  SpaceFounder _founder{[this](const volume::VolumeId& id, const node::Founding& founding) {
                          opened.emplace_back(id, founding);
                          opening();
                        },
                        self,
                        extent,
                        _wall,
                        _waits.get_executor(),
                        _tasks.schedule()};
};

TEST_F(SpaceFounderTest, TheSpaceIsOpenedWithWhatTheVolumeIsMadeWith) {
  found();
  _tasks.drain();
  EXPECT_TRUE(opened.empty()) << "opened on the caller's executor, which may not wait";
  _wall.advance_us(250);
  wait();
  ASSERT_EQ(opened.size(), 1u);
  EXPECT_EQ(opened[0].first, media);
  const auto& founding = opened[0].second;
  EXPECT_EQ(founding.maker, self);
  EXPECT_EQ(founding.record, merged::Volume(extent, making.limits));
  EXPECT_EQ(founding.root.uid, 990u);
  EXPECT_EQ(founding.root.gid, 991u);
  EXPECT_EQ(founding.root.mode, 0750u);
  EXPECT_EQ(founding.time_ns, static_cast<int64_t>(_wall.unix_us()) * 1000);

  EXPECT_TRUE(answers.empty()) << "answered inline";
  _tasks.drain();
  ASSERT_EQ(answers.size(), 1u);
  EXPECT_TRUE(answers[0].ok()) << answers[0].message;
}

TEST_F(SpaceFounderTest, AnOpeningThatFailsIsAnsweredWithWhy) {
  opening = [] { throw std::runtime_error("the disk is full"); };
  found();
  wait();
  _tasks.drain();
  ASSERT_EQ(answers.size(), 1u);
  EXPECT_EQ(answers[0].fault, Fault::failed);
  EXPECT_NE(answers[0].message.find("the disk is full"), std::string::npos) << answers[0].message;
  EXPECT_NE(answers[0].message.find(to_string(media)), std::string::npos) << answers[0].message;
}

TEST_F(SpaceFounderTest, OneWhoseDeadlinePassedBeforeItsTurnOpensNothing) {
  found();
  _tasks.pass(5s);
  ASSERT_EQ(answers.size(), 1u);
  EXPECT_EQ(answers[0].fault, Fault::timed_out);
  wait();
  _tasks.drain();
  EXPECT_TRUE(opened.empty());
  EXPECT_EQ(answers.size(), 1u);
}

TEST_F(SpaceFounderTest, ADeadlineAnswersWhileTheOpeningStillWaits) {
  opening = [this] {
    _tasks.pass(5s);
    EXPECT_EQ(answers.size(), 1u);
  };
  found();
  wait();
  _tasks.drain();
  EXPECT_EQ(opened.size(), 1u);
  ASSERT_EQ(answers.size(), 1u) << "answered twice";
  EXPECT_EQ(answers[0].fault, Fault::timed_out);
}

}  // namespace
}  // namespace ath::adapters
