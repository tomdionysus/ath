//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// The catalogue of volumes, and the marks of unfinished makings, in memory, for one thread. A test sets and reads `entries` as it likes.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "ath/node/create.h"
#include "ath/volume/catalogue.h"

namespace ath::test {

struct FakeCatalogue : volume::Catalogue {
  using Answer = dannan::contract::Outcome<volume::Entry>;

  void make(std::string name, dannan::contract::Deadline, dannan::contract::Executor executor, Done done) override {
    if (refuse != dannan::contract::Fault::none) return answer_now(executor, std::move(done), Answer::failure(refuse, "the catalogue was told to refuse"));
    volume::Entry entry{.id = {}, .name = std::move(name), .state = volume::State::to_be};
    // Distinct from the identities tests write by hand, which repeat one small byte.
    entry.id.bytes.fill(0xa0);
    entry.id.bytes.back() = ++made;
    entries.push_back(entry);
    answer_now(executor, std::move(done), Answer::success(std::move(entry)));
  }

  std::vector<volume::Entry> list() const override { return entries; }

  void end(const volume::VolumeId& id, dannan::contract::Deadline, dannan::contract::Executor executor, Done done) override {
    const auto entry = std::ranges::find(entries, id, &volume::Entry::id);
    if (cut_off) return answer_now(executor, std::move(done), Answer::failure(dannan::contract::Fault::unavailable, "no majority in reach"));
    if (entry == entries.end()) return answer_now(executor, std::move(done), Answer::failure(dannan::contract::Fault::not_found, "no such volume"));
    ++ends;
    entry->state = volume::State::ended;
    if (unheard) return answer_now(executor, std::move(done), Answer::failure(dannan::contract::Fault::timed_out, "the deadline passed"));
    answer_now(executor, std::move(done), Answer::success(*entry));
  }

  std::vector<volume::Entry> entries;
  // What make() answers in place of making one.
  dannan::contract::Fault refuse = dannan::contract::Fault::none;
  // An end needs a majority; a making does not.
  bool cut_off = false;
  // The end is agreed, and its answer lost.
  bool unheard = false;
  uint8_t made = 0;
  size_t ends = 0;
};

struct FakeUnfinished : node::Unfinished {
  bool holds(const volume::VolumeId& which) const override { return std::ranges::find(marks, which) != marks.end(); }
  bool add(const volume::VolumeId& which) override {
    if (!disk) return false;
    marks.push_back(which);
    return true;
  }
  bool remove(const volume::VolumeId& which) override { return std::erase(marks, which) != 0; }

  std::vector<volume::VolumeId> marks;
  bool disk = true;
};

}  // namespace ath::test
