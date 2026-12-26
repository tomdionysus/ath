//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "ath/node/create.h"

#include <algorithm>
#include <utility>

namespace ath::node {

namespace contract = dannan::contract;
using contract::Fault;
using contract::Lock;
using volume::Entry;
using volume::State;

using Answer = contract::Outcome<Entry>;

void Create::create(const Making& making, contract::Deadline deadline, contract::Executor executor, Done done) {
  const auto refuse = [&](Fault fault, std::string why, Entry entry = {}) {
    contract::answer_now(executor, std::move(done), Answer::failure(fault, std::move(why), std::move(entry)));
  };
  // Taken before the catalogue is read, so that of two acts at once the second sees the first's entry.
  if (!take(making.name)) return refuse(Fault::duplicate, "a volume named " + making.name + " is being made on this node");

  const auto volumes = _catalogue.list();
  if (const auto& id = making.id) {
    const auto found_entry = std::ranges::find(volumes, *id, &Entry::id);
    std::string why;
    if (found_entry == volumes.end()) {
      why = "this node knows no volume " + to_string(*id) + ", or its entry has not reached this node yet";
    } else if (found_entry->state == State::ended) {
      why = "volume " + to_string(*id) + " has ended";
    } else if (found_entry->name != making.name) {
      why = "volume " + to_string(*id) + " is named " + found_entry->name + ", not " + making.name;
    } else if (!_unfinished.holds(*id)) {
      why = "this node has no unfinished making of volume " + to_string(*id) + ": it is made already, or another node was making it";
    }
    if (!why.empty()) {
      release(making.name);
      return refuse(found_entry == volumes.end() ? Fault::unavailable : Fault::refused, std::move(why));
    }
    return found(making, *found_entry, deadline, executor, std::move(done));
  }

  const auto same = std::ranges::find_if(volumes, [&](const Entry& entry) { return entry.name == making.name && entry.state != State::ended; });
  if (same != volumes.end()) {
    release(making.name);
    return refuse(Fault::duplicate, "volume " + to_string(same->id) + " is named " + making.name + " already", *same);
  }

  _catalogue.make(making.name, deadline, executor, [this, making, deadline, executor, done = std::move(done)](Answer made) mutable {
    if (!made.ok()) {
      release(making.name);
      return done(std::move(made));
    }
    if (!_unfinished.add(made.value.id)) {
      release(making.name);
      auto why = "volume " + to_string(made.value.id) + " has an entry and no head: this node could not keep its mark, so it can only be ended";
      return done(Answer::failure(Fault::failed, std::move(why), std::move(made.value)));
    }
    found(making, std::move(made.value), deadline, executor, std::move(done));
  });
}

void Create::found(const Making& making, Entry entry, contract::Deadline deadline, const contract::Executor& executor, Done done) {
  const auto id = entry.id;
  _founder.found(id, making, deadline, executor,
                 [this, name = making.name, entry = std::move(entry), done = std::move(done)](contract::Outcome<> founded) mutable {
                   // A mark that stays does no harm: a head that is there is left as it is.
                   if (founded.ok()) _unfinished.remove(entry.id);
                   release(name);
                   if (founded.ok()) return done(Answer::success(std::move(entry)));
                   done(Answer::failure(founded.fault, std::move(founded.message), std::move(entry)));
                 });
}

bool Create::take(const std::string& name) {
  const Lock lock(_mutex);
  return _making.insert(name).second;
}

void Create::release(const std::string& name) {
  const Lock lock(_mutex);
  _making.erase(name);
}

}  // namespace ath::node
