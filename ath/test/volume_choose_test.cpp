//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// Which volume is meant (ath/volume/choose.h). What it proves, from decision 109 and the cluster
// design's 4.1 and R20:
//
//   A volume is its identity and its name an attribute: an identity chooses whatever the name.
//   Two volumes of one name are never taken for each other: the name chooses neither, and says which
//   they are.
//   A volume whose entry is not decided, or is not there, is served; one that has ended is not, and
//   does not keep its name from another.

#include <gtest/gtest.h>

#include "ath/volume/choose.h"

namespace ath::volume {
namespace {

VolumeId id(uint8_t tag) {
  VolumeId out;
  out.bytes.fill(tag);
  return out;
}

bool mentions(const Choice& choice, const std::string& text) { return choice.why.find(text) != std::string::npos; }

TEST(VolumeChoose, ANameChoosesTheOneVolumeThatBearsIt) {
  const Entry apt{id(1), "apt", State::decided};
  const Entry home{id(2), "home", State::decided};
  EXPECT_EQ(choose({apt, home}, "home", std::nullopt).entry, home);
}

TEST(VolumeChoose, AVolumeNotYetDecidedAndOneBroughtAreServed) {
  const Entry made{id(1), "made", State::to_be};
  const Entry brought{id(2), "brought", State::no_entry};
  EXPECT_EQ(choose({made, brought}, "made", std::nullopt).entry, made);
  EXPECT_EQ(choose({made, brought}, "brought", std::nullopt).entry, brought);
}

TEST(VolumeChoose, ANameTwoVolumesBearChoosesNeitherAndNamesBoth) {
  const auto choice = choose({{id(1), "shared", State::decided}, {id(2), "shared", State::to_be}, {id(3), "apt", State::decided}}, "shared", std::nullopt);
  EXPECT_FALSE(choice.entry);
  EXPECT_TRUE(mentions(choice, to_string(id(1)))) << choice.why;
  EXPECT_TRUE(mentions(choice, to_string(id(2)))) << choice.why;
  EXPECT_FALSE(mentions(choice, to_string(id(3)))) << choice.why;
}

TEST(VolumeChoose, AnIdentityChoosesAmongVolumesOfOneName) {
  const Entry one{id(1), "shared", State::decided};
  const Entry two{id(2), "shared", State::decided};
  EXPECT_EQ(choose({one, two}, "shared", id(2)).entry, two);
}

TEST(VolumeChoose, AnIdentityChoosesWhateverTheName) {
  const Entry renamed{id(1), "new", State::decided};
  EXPECT_EQ(choose({renamed}, "old", id(1)).entry, renamed);
  EXPECT_EQ(choose({renamed}, "", id(1)).entry, renamed);
}

TEST(VolumeChoose, AnIdentityNotKnownIsNotReplacedByItsName) {
  const auto choice = choose({{id(1), "shared", State::decided}}, "shared", id(2));
  EXPECT_FALSE(choice.entry);
  EXPECT_TRUE(mentions(choice, to_string(id(2)))) << choice.why;
}

TEST(VolumeChoose, AnEndedVolumeIsNotServedAndTheReasonSaysSo) {
  const std::vector<Entry> volumes{{id(1), "gone", State::ended}};
  const auto by_name = choose(volumes, "gone", std::nullopt);
  const auto by_id = choose(volumes, "", id(1));
  EXPECT_FALSE(by_name.entry);
  EXPECT_TRUE(mentions(by_name, "ended")) << by_name.why;
  EXPECT_FALSE(by_id.entry);
  EXPECT_TRUE(mentions(by_id, "ended")) << by_id.why;
}

TEST(VolumeChoose, AnEndedVolumeLeavesItsNameToAnother) {
  const Entry now{id(2), "shared", State::decided};
  EXPECT_EQ(choose({{id(1), "shared", State::ended}, now}, "shared", std::nullopt).entry, now);
}

TEST(VolumeChoose, ANameNoVolumeBearsIsSaidToBeUnknownHere) {
  const auto choice = choose({}, "nowhere", std::nullopt);
  EXPECT_FALSE(choice.entry);
  EXPECT_TRUE(mentions(choice, "nowhere")) << choice.why;
}

}  // namespace
}  // namespace ath::volume
