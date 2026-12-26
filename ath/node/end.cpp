//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "ath/node/end.h"

#include <algorithm>
#include <utility>

namespace ath::node {

namespace contract = dannan::contract;
using contract::Fault;
using volume::Entry;
using volume::State;

using Answer = contract::Outcome<Entry>;

void End::end(const volume::VolumeId& id, const std::string& name, contract::Deadline deadline, contract::Executor executor, Done done) {
  const auto volumes = _catalogue.list();
  const auto entry = std::ranges::find(volumes, id, &Entry::id);
  if (entry == volumes.end()) {
    auto why = "this node knows no volume " + to_string(id) + ", or its entry has not reached this node yet";
    return contract::answer_now(executor, std::move(done), Answer::failure(Fault::unavailable, std::move(why)));
  }
  if (entry->name != name) {
    auto why = "volume " + to_string(id) + " is named " + entry->name + ", not " + name;
    return contract::answer_now(executor, std::move(done), Answer::failure(Fault::refused, std::move(why), *entry));
  }
  if (entry->state == State::ended) {
    _unfinished.remove(id);
    return contract::answer_now(executor, std::move(done), Answer::success(*entry));
  }
  _catalogue.end(id, deadline, executor, [this, known = *entry, done = std::move(done)](Answer ended) mutable {
    if (ended.ok()) {
      _unfinished.remove(known.id);
      return done(std::move(ended));
    }
    if (ended.fault == Fault::timed_out) ended.message = "it is not known whether volume " + to_string(known.id) + " has ended; run this again to learn it";
    ended.value = std::move(known);
    done(std::move(ended));
  });
}

}  // namespace ath::node
