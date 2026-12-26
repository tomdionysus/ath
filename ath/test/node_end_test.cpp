//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// The act that ends a volume (ath/node/end.h). What it proves, from decision 109, R18 and the cluster
// design's section 5:
//
//   A volume is ended by identity and name together; where they do not agree nothing is asked.
//   An end is agreed: a node cut off is refused, and the volume stands.
//   An end not heard of is "not known", and running the act again settles it.
//   The mark of an unfinished making goes with the volume, and stays while the volume does.

#include <gtest/gtest.h>

#include <boost/asio/io_context.hpp>
#include <chrono>
#include <optional>
#include <string>

#include "ath/node/end.h"
#include "ath/test/fakes/volume_fakes.h"

namespace ath::node {
namespace {

namespace contract = dannan::contract;
using contract::Fault;
using volume::Entry;
using volume::State;
using volume::VolumeId;

class NodeEnd : public ::testing::Test {
 protected:
  using Answer = contract::Outcome<Entry>;

  NodeEnd() {
    _catalogue.entries = {_media};
    _unfinished.marks = {_media.id};
  }

  Answer end(const VolumeId& id, const std::string& name) {
    std::optional<Answer> out;
    _end.end(id, name, std::chrono::seconds(5), _io.get_executor(), [&out](Answer answer) { out = std::move(answer); });
    EXPECT_FALSE(out) << "answered inline";
    _io.restart();
    _io.run();
    return out.value_or(Answer::failure(Fault::failed, "no answer"));
  }

  const Entry _media{.id = VolumeId{{1}}, .name = "media", .state = State::decided};
  boost::asio::io_context _io;
  test::FakeCatalogue _catalogue;
  test::FakeUnfinished _unfinished;
  End _end{_catalogue, _unfinished};
};

TEST_F(NodeEnd, AVolumeEndsAndItsMarkGoes) {
  const auto answer = end(_media.id, "media");
  EXPECT_TRUE(answer.ok()) << answer.message;
  EXPECT_EQ(answer.value.state, State::ended);
  EXPECT_FALSE(_unfinished.holds(_media.id));
}

TEST_F(NodeEnd, AnotherNameEndsNothing) {
  const auto answer = end(_media.id, "photos");
  EXPECT_EQ(answer.fault, Fault::refused);
  EXPECT_EQ(answer.value, _media);
  EXPECT_EQ(_catalogue.ends, 0u);
  EXPECT_TRUE(_unfinished.holds(_media.id));
}

TEST_F(NodeEnd, AVolumeNotKnownHereIsUnavailable) {
  // Its entry may only not have come yet.
  EXPECT_EQ(end(VolumeId{{2}}, "media").fault, Fault::unavailable);
  EXPECT_EQ(_catalogue.entries.front(), _media);
}

TEST_F(NodeEnd, CutOffItIsRefusedAndTheVolumeStands) {
  _catalogue.cut_off = true;
  const auto answer = end(_media.id, "media");
  EXPECT_EQ(answer.fault, Fault::unavailable);
  EXPECT_EQ(answer.value, _media);
  EXPECT_EQ(_catalogue.entries.front(), _media);
  EXPECT_TRUE(_unfinished.holds(_media.id));
}

TEST_F(NodeEnd, AnEndNotHeardOfIsNotKnownAndIsSettledByAskingAgain) {
  _catalogue.unheard = true;
  const auto unheard = end(_media.id, "media");
  EXPECT_EQ(unheard.fault, Fault::timed_out);
  EXPECT_NE(unheard.message.find("not known"), std::string::npos) << unheard.message;
  EXPECT_TRUE(_unfinished.holds(_media.id));

  const auto again = end(_media.id, "media");
  EXPECT_TRUE(again.ok()) << again.message;
  EXPECT_EQ(again.value.state, State::ended);
  EXPECT_EQ(_catalogue.ends, 1u);
  EXPECT_FALSE(_unfinished.holds(_media.id));
}

}  // namespace
}  // namespace ath::node
