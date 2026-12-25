//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "ath/adapters/stored_lock_names.h"

#include <algorithm>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "ath/lock/register_form.h"
#include "dannan/agree/caspaxos.h"

namespace ath::adapters {
namespace {

using dagda::agree::DurableStore;
using dannan::contract::Completion;
using dannan::contract::Fault;
using lock::Outcome;
using Page = lock::KeptNames::Page;
using Name = DurableStore::Name;
using Slot = DurableStore::Slot;

constexpr size_t slot_bytes = sizeof(Slot);

struct Cursor {
  Slot slot = 0;
  Name name;
};

data::Bytes encode(const Cursor& cursor) {
  data::Bytes out(slot_bytes + cursor.name.size());
  for (size_t i = 0; i < slot_bytes; ++i) out.at(i) = static_cast<uint8_t>(cursor.slot >> (8 * (slot_bytes - 1 - i)));
  std::copy(cursor.name.begin(), cursor.name.end(), out.begin() + slot_bytes);
  return out;
}

// None unless a page could have given it: no register has an empty name.
std::optional<Cursor> decode(std::span<const uint8_t> bytes) {
  if (bytes.size() <= slot_bytes) return std::nullopt;
  Cursor out;
  for (const uint8_t byte : bytes.first(slot_bytes)) out.slot = (out.slot << 8) | byte;
  const auto name = bytes.subspan(slot_bytes);
  out.name.assign(name.begin(), name.end());
  return out;
}

// One page under way. The store's answers come one at a time, each asked for by the one before.
struct Reading : std::enable_shared_from_this<Reading> {
  Reading(const DurableStore& from, std::shared_ptr<Completion<Outcome<Page>>> answer, std::optional<Cursor> after, size_t most)
      : store(from), completion(std::move(answer)), at(std::move(after)), left(most) {}

  void take_slots(const std::vector<std::pair<Slot, dannan::agree::SlotState>>& records) {
    for (const auto& [slot, state] : records) {
      if (!at || slot >= at->slot) slots.push_back(slot);
    }
    // From the last, so that the next one is at the back.
    std::sort(slots.rbegin(), slots.rend());
    next_slot();
  }

  void next_slot() {
    // Nobody is left to tell once the deadline has passed.
    if (completion->answered()) return;
    if (slots.empty()) return completion->finish(Outcome<Page>::success(std::move(page)));
    if (left == 0) {
      page.next = encode(*at);
      return completion->finish(Outcome<Page>::success(std::move(page)));
    }
    const Slot slot = slots.back();
    std::optional<Name> after;
    if (at && at->slot == slot) after = at->name;
    store.page(slot, std::move(after), {.names = left, .values = false},
               [self = shared_from_this(), slot](std::optional<DurableStore::Page> found) { self->take_names(slot, std::move(found)); });
  }

  void take_names(Slot slot, std::optional<DurableStore::Page> found) {
    if (!found) return completion->finish(Outcome<Page>::failure(Fault::failed, "the store of the lock registers could not be read"));
    for (const auto& [name, state] : found->names) {
      if (auto place = lock::place_named(name)) {
        page.places.push_back(std::move(*place));
      } else if (const auto lease = lock::lease_named(name)) {
        page.leases.push_back(*lease);
      }
    }
    left -= std::min(left, found->names.size());
    if (!found->names.empty()) at = Cursor{slot, std::move(found->names.back().first)};
    if (!found->more) slots.pop_back();
    next_slot();
  }

  const DurableStore& store;
  const std::shared_ptr<Completion<Outcome<Page>>> completion;
  // The last name passed.
  std::optional<Cursor> at;
  size_t left;
  std::vector<Slot> slots;
  Page page;
};

}  // namespace

StoredLockNames::StoredLockNames(DurableStore& store, dannan::contract::Schedule schedule) : _store(store), _schedule(std::move(schedule)) {}

void StoredLockNames::page(data::Bytes after, size_t most, lock::Deadline deadline, lock::Executor executor, lock::Done<Outcome<Page>> done) {
  std::optional<Cursor> cursor;
  if (!after.empty()) {
    cursor = decode(after);
    if (!cursor) {
      return dannan::contract::answer_now<Outcome<Page>>(executor, std::move(done),
                                                         Outcome<Page>::failure(Fault::invalid, "no page of lock register names ended there"));
    }
  }
  auto completion = Completion<Outcome<Page>>::start(
      deadline, std::move(executor), std::move(done),
      [] { return Outcome<Page>::failure(Fault::timed_out, "the store of the lock registers did not answer in time"); }, _schedule);
  const auto reading = std::make_shared<Reading>(_store, std::move(completion), std::move(cursor), most);
  _store.records([reading](std::vector<std::pair<Slot, dannan::agree::SlotState>> records) { reading->take_slots(records); });
}

}  // namespace ath::adapters
