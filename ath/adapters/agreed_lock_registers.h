//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// The real lock registers (ath/lock/ports.h) on Dannan's agreement: each a register of one space, named
// by ath/lock/register_form.h. The space is served by the composition root, which hands every notice
// of it to on_committed; without those, watch hears nothing.
//
// A change is never told to the agreement as repeatable, so one whose outcome it cannot tell answers
// `failed`, and any other not made answers `unavailable`. A register whose bytes do not read back
// answers `invalid` and is never written over: another version's, it is not ours to change.
//
// A lease found ended is then forgotten, best effort, so that ended leases do not pile up: its id is
// never used again, and an absent register reads as ended.
//
// Thread-safe. No call waits.

#include <cstdint>
#include <functional>
#include <map>

#include "ath/lock/ports.h"
#include "dannan/agree/registers.h"
#include "dannan/contract/thread_safety.h"

namespace ath::adapters {

class AgreedLockRegisters final : public lock::Registers {
 public:
  // `registers`, those of the locks' own space, outlives this and every answer still to come.
  explicit AgreedLockRegisters(dannan::agree::Registers& registers) : _registers(registers) {}

  void change(const lock::Place& place, TableEdit edit, lock::Deadline deadline, lock::Executor executor,
              lock::Done<lock::Outcome<lock::Stands<lock::Table>>> done) override;
  void read(const lock::Place& place, lock::Deadline deadline, lock::Executor executor, lock::Done<lock::Outcome<lock::Table>> done) override;
  void read_floor(lock::Deadline deadline, lock::Executor executor, lock::Done<lock::Outcome<dagda::heads::HeadClock>> done) override;
  void raise_floor(dagda::heads::HeadClock by, lock::Deadline deadline, lock::Executor executor,
                   lock::Done<lock::Outcome<dagda::heads::HeadClock>> done) override;
  void change_lease(const lock::LeaseId& lease, LeaseEdit edit, lock::Deadline deadline, lock::Executor executor,
                    lock::Done<lock::Outcome<lock::Stands<lock::LeaseCount>>> done) override;
  void read_lease(const lock::LeaseId& lease, lock::Deadline deadline, lock::Executor executor, lock::Done<lock::Outcome<lock::LeaseCount>> done) override;

  uint64_t watch(lock::Executor executor, std::function<void(const lock::Place& place)> changed) override DANNAN_EXCLUDES(_mutex);
  void unwatch(uint64_t token) override DANNAN_EXCLUDES(_mutex);

  // A notice of the space: tells the watchers when it is of a place's table.
  void on_committed(const dannan::agree::Notice& notice) DANNAN_EXCLUDES(_mutex);

 private:
  struct Watcher {
    lock::Executor executor;
    std::function<void(const lock::Place& place)> changed;
  };

  dannan::agree::Registers& _registers;
  dannan::contract::Mutex _mutex;
  std::map<uint64_t, Watcher> _watchers DANNAN_GUARDED_BY(_mutex);
  uint64_t _next_token DANNAN_GUARDED_BY(_mutex) = 1;
};

}  // namespace ath::adapters
