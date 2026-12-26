//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// The sessions open on a store node, each ended when its capability is no longer good (design 4.3), or when
// the cluster is founded again.
//
// A capability is read when its client connects, and a revocation may come at any time after, from any
// node. So each time the head of the volume moves, the capability of every open session is read again,
// and the sessions of one that is refused are ended. One that cannot be read ends nobody: it is read
// again, after a wait that doubles. A session is read for as it opens too, since the revocation may
// have come between its admission and its opening.
//
// A session itself refuses what is asked after its capability has ended, but only as it is asked: a
// lock waited for for ever would be waited for still. So the end of each is kept here by the clock,
// whether or not the capability can be read.
//
// A session belongs to the founding its client was told at its welcome (ath/client/hello.h). In another, its
// inodes and opens name nothing, so it is ended; the client connects again and is told the new one. Each is
// opened with its founding, since the change may come between its welcome and its opening.
//
// Thread safety: every member may be called from any thread; the state is the strand's alone.

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "ath/client/capabilities.h"
#include "ath/client/capability.h"
#include "ath/meta/ports.h"
#include "dannan/contract/completion.h"
#include "dannan/contract/time_source.h"
#include "dannan/status/log.h"

namespace ath::client {

class OpenSessions {
 public:
  using Deadline = dannan::contract::Deadline;
  using Executor = dannan::contract::Executor;
  using Done = dannan::contract::Done<dannan::contract::Outcome<>>;

  struct Timing {
    // How long reading one capability may take.
    std::chrono::milliseconds read_within{5'000};
    // Between a look that could not read them all and the next.
    std::chrono::milliseconds first_wait{100};
    std::chrono::milliseconds longest_wait{10'000};
    // The longest the clock is trusted to run as it did: one put forward is noticed after this.
    std::chrono::milliseconds longest_sleep{3'600'000};
  };

  // `strand` runs one task at a time. The capabilities, the clock and the schedule outlive this.
  OpenSessions(Capabilities& capabilities, const dannan::contract::WallClock& wall, const dannan::contract::Schedule& schedule, Executor strand, Timing timing,
               dannan::status::ScopedLogger log);
  OpenSessions(const OpenSessions&) = delete;
  OpenSessions& operator=(const OpenSessions&) = delete;

  // The volume is served in this founding from here on: every session of another is ended. Called before
  // the first session is opened, and at a new founding before any client is served in it.
  void founded(std::string founding);
  // The session `id`, not open yet, was admitted under `capability` with `certificate`, and its client
  // welcomed in `founding`. `end` is called on the strand, once at most, when it is to be ended; it is then
  // no longer open here.
  void open(meta::SessionId id, const Capability& capability, const Thumbprint& certificate, std::string founding, std::function<void()> end);
  // The session is over, or was never open. Once this has answered, its `end` is not called.
  void close(meta::SessionId id, Executor executor, Done done);

  // This node's head of the volume has moved.
  void head_moved();

  // Answers once nothing is being read, which takes read_within at most; no `end` is called from then on,
  // nor anything read. The owner calls it once, and destroys this only after it has answered.
  void stop(Executor executor, Done done);

 private:
  // One client's capability, which many sessions may be under.
  using Key = std::pair<CapabilityId, Thumbprint>;
  struct Open {
    Key key;
    uint64_t expires_ms = 0;
    std::string founding;
    std::function<void()> end;
  };

  // Reads every capability again: now, or once more after the look under way.
  void look();
  void read_next();
  void looked();
  // Ends the sessions `over` says are.
  void end_those(const std::function<bool(const Open&)>& over);
  // Looks again when the first capability to end does.
  void watch_the_clock();
  // Runs `task` on the strand after `wait`, unless this has stopped by then.
  void later(std::chrono::milliseconds wait, std::function<void()> task);

  Capabilities& _capabilities;
  const dannan::contract::WallClock& _wall;
  const dannan::contract::Schedule& _schedule;
  const Executor _strand;
  const Timing _timing;
  const dannan::status::ScopedLogger _log;

  std::string _founding;
  std::map<meta::SessionId, Open> _open;
  // The look under way: what it has still to read, and whether any could not be.
  bool _looking = false;
  std::set<Key> _unread;
  bool _faulted = false;
  // Another was asked for since it began.
  bool _again = false;
  // After a look that could not read them all.
  std::chrono::milliseconds _wait;
  bool _retry_booked = false;
  // When the clock is next looked at, by the wall clock.
  std::optional<uint64_t> _alarm_ms;
  // Shared with what is booked, which may come due after this is gone.
  const std::shared_ptr<bool> _stopped = std::make_shared<bool>(false);
  std::function<void()> _on_stopped;
};

}  // namespace ath::client
