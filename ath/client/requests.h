//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// One session's requests on the store node that serves it: which are to be run, and what was answered to
// those that were, so that a change sent again after its answer was lost is done once (decision 84).
//
// A client sends each request in a slot, and one slot has one request at a time. The next request in a
// slot, with a higher number, says that the client has the last one's answer, which is then forgotten. So
// what is kept is bounded by the slots, and a lock waited for all day holds up its own slot and no other.
//
// A request that changes nothing is not kept: sent again, it is run again. Its answer may be a whole
// piece, and a later one is as true.
//
// Plain code: no I/O, no clock. Not thread-safe; the session it belongs to guards it.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>

#include "ath/client/message.h"

namespace ath::client {

class Requests {
 public:
  // Sends an answer to the client, on the connection its request came by.
  using Send = std::function<void(const Response&)>;

  enum class Turn : uint8_t {
    // To be run now, and its answer given to finish().
    run,
    // Under way already: `send` takes the place of the one before it, whose connection is gone.
    running,
    // Answered before: `answer` is what was answered.
    answered,
    // Its slot has gone on to a later request, so the client had its answer, or gave it up.
    past,
    // Its slot has an earlier request still under way.
    busy,
  };
  struct Admitted {
    Turn turn = Turn::run;
    std::optional<Response> answer;
  };

  Admitted admit(const Request& request, Send send);

  // The answer to a request admit() gave to be run: where it is to be sent, once. None for a request not
  // under way.
  Send finish(uint32_t slot, const Response& answer);

  // The requests under way.
  size_t running() const;

 private:
  struct Slot {
    uint64_t number = 0;
    // Under way, and whether its answer is to be kept.
    bool running = false;
    bool keep = false;
    Send send;
    std::optional<Response> answer;
  };

  std::map<uint32_t, Slot> _slots;
};

}  // namespace ath::client
