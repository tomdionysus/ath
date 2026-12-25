//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// The lock register names a node keeps, over Dagda's real acceptor store on Dannan's simulated disk
// (decision 101): the pages together give each table's and each lease's name that holds something once, no
// page is longer than asked, a name that has gone does not lose the place, and a store that does not answer
// is a fault at the deadline.

#include <gtest/gtest.h>

#include <algorithm>
#include <boost/asio/io_context.hpp>
#include <chrono>
#include <memory>
#include <optional>
#include <set>
#include <utility>
#include <vector>

#include "ath/adapters/stored_lock_names.h"
#include "ath/lock/register_form.h"
#include "ath/test/fakes/fs_fakes.h"
#include "ath/test/fakes/lock_fakes.h"
#include "dagda/test/fixtures/crypto.h"
#include "dagda/test/fixtures/ledger.h"
#include "dannan/test/fixtures/sim/disk.h"

namespace ath::adapters {
namespace {

using namespace std::chrono_literals;
using dagda::agree::DurableStore;
using dannan::contract::Fault;
using lock::LeaseId;
using lock::Place;
using Page = lock::KeptNames::Page;
using Slot = DurableStore::Slot;

constexpr LeaseId lease{9};
constexpr LeaseId other_lease{7};

Place place_of(uint64_t number) { return Place(meta::InodeRef{number, 1}); }

dannan::agree::Ballot ballot(uint64_t counter) {
  dannan::agree::Ballot out;
  out.counter = counter;
  out.node.bytes.fill(1);
  out.epoch.bytes.fill(2);
  return out;
}

class StoredLockNamesTest : public ::testing::Test {
 protected:
  static dagda::agree::DurableStoreOptions fresh() {
    dagda::agree::DurableStoreOptions options;
    options.fresh = true;
    return options;
  }

  // Keeps `value` under `name`, or clears the name when there is none.
  void keep(Slot slot, const data::Bytes& name, std::optional<data::Bytes> value) {
    dannan::agree::AcceptorState state;
    state.promised = state.accepted = state.changed_at = ballot(++counter);
    state.value = std::move(value);
    dannan::agree::Held held;
    held.slot.served = dannan::agree::ReplicaSet::of({ballot(1).node}, 1);
    held.names.push_back(name);
    held.states.push_back(std::move(state));
    bool answered = false;
    store.keep(slot, held, [&](DurableStore::Kept) { answered = true; });
    storage.restart();
    storage.poll();
    ASSERT_TRUE(answered);
  }
  void keep(Slot slot, const data::Bytes& name) { keep(slot, name, data::Bytes{1}); }

  lock::Outcome<Page> page(data::Bytes after, size_t most) {
    std::optional<lock::Outcome<Page>> out;
    names.page(std::move(after), most, 5s, io.get_executor(), [&](lock::Outcome<Page> answer) { out = std::move(answer); });
    for (int turn = 0; turn < 100 && !out; ++turn) {
      storage.restart();
      storage.poll();
      tasks.drain();
    }
    EXPECT_TRUE(out) << "no answer";
    return out ? std::move(*out) : lock::Outcome<Page>::failure(Fault::failed, "no answer");
  }

  // Every page of `most` names, from the first.
  void read_all(size_t most) {
    data::Bytes after;
    for (int pages = 0; pages < 100; ++pages) {
      auto answer = page(after, most);
      ASSERT_TRUE(answer.ok()) << answer.message;
      EXPECT_LE(answer.value.places.size() + answer.value.leases.size(), most);
      places.insert(places.end(), answer.value.places.begin(), answer.value.places.end());
      leases.insert(leases.end(), answer.value.leases.begin(), answer.value.leases.end());
      if (!answer.value.next) return;
      after = *answer.value.next;
    }
    FAIL() << "the pages do not end";
  }

  // What the store runs on, apart from what the caller does.
  boost::asio::io_context storage;
  boost::asio::io_context io;
  test::TimeFake time;
  test::TasksFake tasks{io, time};
  dagda::test::CryptoRoot crypto;
  dannan::test::sim::Random random{7};
  dannan::test::sim::Disk disk{random};
  DurableStore store{
      DurableStore::Parts{disk, "/state/agree/locks", dagda::test::key_of(9), dagda::domain::domain_v1, "locks", storage.get_executor(), storage.get_executor(),
                          dannan::status::ScopedLogger(std::make_shared<dannan::status::NullSink>(), "agree"), crypto.dannan()},
      {},
      fresh()};
  StoredLockNames names{store, tasks.schedule()};
  uint64_t counter = 1;
  std::vector<Place> places;
  std::vector<LeaseId> leases;
};

TEST_F(StoredLockNamesTest, ThePagesGiveEachTableAndLeaseOnceAndNothingElse) {
  const std::vector<Place> kept{place_of(1), place_of(2), place_of(3), {meta::InodeRef{4, 1}, "name"}};
  keep(5, lock::table_name(kept.at(0)));
  keep(0, lock::table_name(kept.at(1)));
  keep(2, lock::table_name(kept.at(2)));
  keep(2, lock::table_name(kept.at(3)));
  keep(2, lock::lease_name(lease));
  keep(5, lock::lease_name(other_lease));
  // The floor, a name of nothing known, and a table that has been cleared.
  keep(0, lock::floor_name());
  keep(2, data::Bytes{250, 1});
  keep(5, lock::table_name(place_of(8)), std::nullopt);
  for (const size_t most : {1, 2, 64}) {
    places.clear();
    leases.clear();
    ASSERT_NO_FATAL_FAILURE(read_all(most));
    EXPECT_EQ(places.size(), kept.size()) << most;
    EXPECT_EQ(std::set<Place>(places.begin(), places.end()), std::set<Place>(kept.begin(), kept.end())) << most;
    EXPECT_EQ(leases.size(), 2U) << most;
    EXPECT_EQ(std::set<LeaseId>(leases.begin(), leases.end()), (std::set<LeaseId>{lease, other_lease})) << most;
  }
}

TEST_F(StoredLockNamesTest, AStoreThatKeepsNothingIsOneEmptyPage) {
  const auto answer = page({}, 2);
  ASSERT_TRUE(answer.ok()) << answer.message;
  EXPECT_TRUE(answer.value.places.empty());
  EXPECT_TRUE(answer.value.leases.empty());
  EXPECT_FALSE(answer.value.next);
}

TEST_F(StoredLockNamesTest, TheNextPageGoesOnThoughTheNameItFollowsHasGone) {
  for (uint64_t number = 1; number <= 3; ++number) keep(1, lock::table_name(place_of(number)));
  const auto first = page({}, 1);
  ASSERT_TRUE(first.ok()) << first.message;
  ASSERT_EQ(first.value.places.size(), 1U);
  ASSERT_TRUE(first.value.next);
  keep(1, lock::table_name(first.value.places.at(0)), std::nullopt);
  const auto rest = page(*first.value.next, 64);
  ASSERT_TRUE(rest.ok()) << rest.message;
  EXPECT_EQ(rest.value.places.size(), 2U);
  EXPECT_EQ(std::count(rest.value.places.begin(), rest.value.places.end(), first.value.places.at(0)), 0);
  EXPECT_FALSE(rest.value.next);
}

TEST_F(StoredLockNamesTest, APlaceToGoOnFromThatNoPageGaveIsRefused) {
  keep(1, lock::table_name(place_of(1)));
  EXPECT_EQ(page({0, 0, 1}, 2).fault, Fault::invalid);
  EXPECT_EQ(page({0, 0, 0, 1}, 2).fault, Fault::invalid);
}

TEST_F(StoredLockNamesTest, AStoreThatDoesNotAnswerIsAFaultAtTheDeadlineAndSaidOnce) {
  keep(1, lock::table_name(place_of(1)));
  std::vector<Fault> answers;
  names.page({}, 2, 5s, io.get_executor(), [&](lock::Outcome<Page> answer) { answers.push_back(answer.fault); });
  tasks.pass(4s);
  EXPECT_TRUE(answers.empty());
  tasks.pass(1s);
  EXPECT_EQ(answers, std::vector<Fault>{Fault::timed_out});
  storage.restart();
  storage.poll();
  tasks.drain();
  EXPECT_EQ(answers.size(), 1U);
}

}  // namespace
}  // namespace ath::adapters
