//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// The names of the lock registers this node keeps (ath/lock/ports.h), read from the store its acceptor of
// the registers' space votes from. A page goes through the slots in order and through each slot's names in
// order, and gives those that name a lock table or a lease. Only names are read, never what they hold, so
// the disk is not touched. What the page passes over counts towards its bound, so a page may come back
// empty and not be the last.
//
// `next` is the slot and the name the page ended at. The names after it are found by order, so a page asked
// for later goes on from there though that name, or its whole slot, has gone.
//
// Thread-safe. No call waits.

#include <cstddef>

#include "ath/lock/ports.h"
#include "dagda/agree/durable_store.h"
#include "dannan/contract/completion.h"

namespace ath::adapters {

class StoredLockNames final : public lock::KeptNames {
 public:
  // `store` outlives this and every page under way, one past its deadline among them: the owner stops the
  // store's completion executor before it destroys the store. `schedule` keeps the deadlines, and is called
  // only within page.
  StoredLockNames(dagda::agree::DurableStore& store, dannan::contract::Schedule schedule);

  // `most` is not 0.
  void page(data::Bytes after, size_t most, lock::Deadline deadline, lock::Executor executor, lock::Done<lock::Outcome<Page>> done) override;

 private:
  dagda::agree::DurableStore& _store;
  const dannan::contract::Schedule _schedule;
};

}  // namespace ath::adapters
