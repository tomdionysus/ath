//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "ath/client/open_sessions.h"

#include <algorithm>
#include <boost/asio/post.hpp>
#include <limits>

namespace ath::client {

using Outcome = dannan::contract::Outcome<>;

OpenSessions::OpenSessions(Capabilities& capabilities, const dannan::contract::WallClock& wall, const dannan::contract::Schedule& schedule, Executor strand,
                           Timing timing, dannan::status::ScopedLogger log)
    : _capabilities(capabilities),
      _wall(wall),
      _schedule(schedule),
      _strand(std::move(strand)),
      _timing(timing),
      _log(std::move(log)),
      _wait(timing.first_wait) {}

void OpenSessions::founded(std::string founding) {
  boost::asio::post(_strand, [this, founding = std::move(founding)]() mutable {
    if (*_stopped) return;
    _founding = std::move(founding);
    end_those([this](const Open& open) { return open.founding != _founding; });
  });
}

void OpenSessions::open(meta::SessionId id, const Capability& capability, const Thumbprint& certificate, std::string founding, std::function<void()> end) {
  Open open{{capability.id, certificate}, capability.expires_ms, std::move(founding), std::move(end)};
  boost::asio::post(_strand, [this, id, open = std::move(open)]() mutable {
    if (*_stopped) return;
    if (open.founding != _founding) return open.end();
    _open.insert_or_assign(id, std::move(open));
    look();
  });
}

void OpenSessions::close(meta::SessionId id, Executor executor, Done done) {
  boost::asio::post(_strand, [this, id, executor = std::move(executor), done = std::move(done)]() mutable {
    _open.erase(id);
    dannan::contract::answer_now(executor, std::move(done), Outcome::success());
  });
}

void OpenSessions::head_moved() {
  boost::asio::post(_strand, [this] { look(); });
}

void OpenSessions::stop(Executor executor, Done done) {
  boost::asio::post(_strand, [this, executor = std::move(executor), done = std::move(done)]() mutable {
    *_stopped = true;
    _open.clear();
    _on_stopped = [executor = std::move(executor), done = std::move(done)] { dannan::contract::answer_now(executor, done, Outcome::success()); };
    if (!_looking) _on_stopped();
  });
}

void OpenSessions::look() {
  if (*_stopped) return;
  if (_looking) {
    _again = true;
    return;
  }
  _looking = true;
  _again = false;
  _faulted = false;
  const uint64_t now = _wall.unix_ms();
  end_those([now](const Open& open) { return open.expires_ms <= now; });
  for (const auto& [id, open] : _open) _unread.insert(open.key);
  read_next();
}

void OpenSessions::read_next() {
  if (*_stopped) return _on_stopped();
  if (_unread.empty()) return looked();
  const Key key = _unread.extract(_unread.begin()).value();
  _capabilities.admit(key.first, key.second, _timing.read_within, _strand, [this, key](const auto& got) {
    if (!got.ok()) {
      _faulted = true;
    } else if (!got.value.ok() && !*_stopped) {
      end_those([&key](const Open& open) { return open.key == key; });
    }
    read_next();
  });
}

void OpenSessions::looked() {
  _looking = false;
  if (!_faulted) {
    _wait = _timing.first_wait;
  } else if (!_retry_booked) {
    if (_wait == _timing.first_wait) _log.warn("the capabilities of open sessions cannot be read, and will be asked for again");
    _retry_booked = true;
    later(_wait, [this] {
      _retry_booked = false;
      look();
    });
    _wait = std::min(_wait * 2, _timing.longest_wait);
  }
  if (_again) return look();
  watch_the_clock();
}

void OpenSessions::end_those(const std::function<bool(const Open&)>& over) {
  std::vector<std::function<void()>> ends;
  for (auto at = _open.begin(); at != _open.end();) {
    if (over(at->second)) {
      ends.push_back(std::move(at->second.end));
      at = _open.erase(at);
    } else {
      ++at;
    }
  }
  for (const auto& end : ends) end();
}

void OpenSessions::watch_the_clock() {
  if (_open.empty()) return;
  uint64_t first = std::numeric_limits<uint64_t>::max();
  for (const auto& [id, open] : _open) first = std::min(first, open.expires_ms);
  const uint64_t now = _wall.unix_ms();
  // One ended during the look.
  if (first <= now) return look();
  const uint64_t sleep = std::min(first - now, static_cast<uint64_t>(_timing.longest_sleep.count()));
  const uint64_t due = now + sleep;
  if (_alarm_ms && *_alarm_ms <= due) return;
  _alarm_ms = due;
  later(std::chrono::milliseconds(sleep), [this, due] {
    // An earlier one was booked since, and has looked, or will.
    if (_alarm_ms != due) return;
    _alarm_ms.reset();
    look();
  });
}

void OpenSessions::later(std::chrono::milliseconds wait, std::function<void()> task) {
  _schedule(wait, [strand = _strand, stopped = _stopped, task = std::move(task)] {
    boost::asio::post(strand, [stopped, task] {
      if (!*stopped) task();
    });
  });
}

}  // namespace ath::client
