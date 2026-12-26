//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// The volumes a node serves, as its door asks for them (ath/adapters/served_volumes.h):
// - one is served from when it is listed to when it is withdrawn, agreed by the catalogue yet or not;
// - one not listed is not said to have ended, since another node may serve it;
// - one whose end is agreed is ended at once, listed or not;
// - a client on its way in keeps the volume it was given.

#include <gtest/gtest.h>

#include <memory>
#include <vector>

#include "ath/adapters/served_volumes.h"
#include "ath/client/capabilities.h"
#include "ath/test/fakes/client_fakes.h"
#include "ath/test/fakes/meta_fakes.h"
#include "ath/test/fakes/volume_fakes.h"
#include "dannan/crypto/openssl/adapters.h"
#include "dannan/test/fixtures/crypto_fakes.h"

namespace ath::adapters {
namespace {

using volume::State;

constexpr volume::VolumeId media{{1}};
constexpr volume::VolumeId photos{{2}};

class ServedVolumesTest : public ::testing::Test {
 protected:
  std::shared_ptr<const ClientDoor::Volume> volume() {
    return std::make_shared<const ClientDoor::Volume>(ClientDoor::Volume{_capabilities, [](const std::shared_ptr<ClientDoor::Client>&) {}});
  }
  void know(const volume::VolumeId& id, State state) { catalogue.entries.push_back({.id = id, .name = "media", .state = state}); }

  test::FakeCatalogue catalogue;
  ServedVolumes served{catalogue};

 private:
  test::CapabilityStoreFake _store;
  test::WallFake _wall;
  dannan::crypto::openssl::EvpHmac _mac{dannan::crypto::algorithm::sha384};
  dannan::test::SeededEntropy _entropy{7};
  client::Capabilities _capabilities{{_store, _mac, _entropy, _wall},
                                     dannan::crypto::Secret(std::vector<uint8_t>(32, 1)),
                                     media,
                                     false,
                                     dannan::status::ScopedLogger(std::make_shared<dannan::status::NullSink>(), "clients")};
};

TEST_F(ServedVolumesTest, AListedVolumeIsServedUntilWithdrawn) {
  for (const auto state : {State::no_entry, State::to_be, State::decided}) {
    catalogue.entries.clear();
    know(media, state);
    const auto listed = volume();
    served.serve(media, listed);
    EXPECT_EQ(served.find(media).volume, listed);
    EXPECT_FALSE(served.find(media).ended);
    EXPECT_EQ(served.find(photos).volume, nullptr);

    served.withdraw(media);
    EXPECT_EQ(served.find(media).volume, nullptr);
    EXPECT_FALSE(served.find(media).ended) << "another node may serve it";
  }
  served.withdraw(photos);
}

TEST_F(ServedVolumesTest, AVolumeTheCatalogueHasNotHeardOfIsServed) {
  const auto listed = volume();
  served.serve(media, listed);
  EXPECT_EQ(served.find(media).volume, listed);
}

TEST_F(ServedVolumesTest, AnAgreedEndIsAnsweredWhateverIsListed) {
  know(media, State::decided);
  know(photos, State::ended);
  served.serve(media, volume());
  catalogue.entries[0].state = State::ended;
  for (const auto& id : {media, photos}) {
    EXPECT_TRUE(served.find(id).ended);
    EXPECT_EQ(served.find(id).volume, nullptr);
  }
}

TEST_F(ServedVolumesTest, ListingAgainReplacesAndTheOldIsKeptByItsClientAlone) {
  const auto first = [&] {
    auto listed = volume();
    served.serve(media, listed);
    return std::weak_ptr<const ClientDoor::Volume>(listed);
  }();
  auto entering = served.find(media).volume;
  const auto second = volume();
  served.serve(media, second);
  EXPECT_EQ(served.find(media).volume, second);
  EXPECT_FALSE(first.expired());
  entering.reset();
  EXPECT_TRUE(first.expired());
}

}  // namespace
}  // namespace ath::adapters
