//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// Fakes for the mount's ports (ath/mount/reply.h, ath/mount/mount.h): a reply that records what it
// was told and how often, with a kernel buffer that fits as many directory entries as a test says;
// and a cluster that becomes reachable when a test says. Single-threaded, as the other fakes.

#include <algorithm>
#include <cstddef>
#include <functional>
#include <limits>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "ath/mount/mount.h"
#include "ath/mount/reply.h"

namespace ath::test {

class ReplyFake final : public mount::Reply {
 public:
  enum class Kind { unanswered, error, entry, attr, open, create, written, data, link_target, usage, xattr_size, directory, lock, position, none };

  explicit ReplyFake(size_t fits = std::numeric_limits<size_t>::max()) : _fits(fits) {}

  void error(int value) override {
    answer(Kind::error);
    errnum = value;
  }
  void entry(const meta::Attr& value) override {
    answer(Kind::entry);
    attributes = value;
  }
  void attr(const meta::Attr& value) override {
    answer(Kind::attr);
    attributes = value;
  }
  void open(uint64_t value) override {
    answer(Kind::open);
    handle = value;
  }
  void create(const meta::Attr& value, uint64_t opened) override {
    answer(Kind::create);
    attributes = value;
    handle = opened;
  }
  void written(uint64_t value) override {
    answer(Kind::written);
    count = value;
  }
  void data(const data::Bytes& value) override {
    answer(Kind::data);
    bytes = value;
  }
  void link_target(const std::string& value) override {
    answer(Kind::link_target);
    target = value;
  }
  void usage(const mount::Usage& value) override {
    answer(Kind::usage);
    stat = value;
  }
  void xattr_size(size_t value) override {
    answer(Kind::xattr_size);
    size = value;
  }
  size_t directory(const std::vector<meta::DirEntry>& entries, bool with_attributes) override {
    answer(Kind::directory);
    const size_t sent = std::min(_fits, entries.size());
    listed.assign(entries.begin(), entries.begin() + static_cast<std::ptrdiff_t>(sent));
    plus = with_attributes;
    return sent;
  }
  void lock(const std::optional<lock::Table::Conflict>& value) override {
    answer(Kind::lock);
    conflict = value;
  }
  void position(uint64_t value) override {
    answer(Kind::position);
    offset = value;
  }
  void none() override { answer(Kind::none); }
  void on_interrupt(std::function<void()> interrupted) override {
    _interrupted = std::move(interrupted);
    if (interrupted_already) interrupt();
  }

  // The kernel interrupted the request before the mount asked to be told: it is told at once.
  bool interrupted_already = false;

  // The kernel interrupts the request.
  void interrupt() {
    if (_interrupted) _interrupted();
  }

  Kind kind = Kind::unanswered;
  int answers = 0;
  int errnum = -1;
  meta::Attr attributes;
  uint64_t handle = 0;
  uint64_t count = 0;
  uint64_t offset = 0;
  data::Bytes bytes;
  std::string target;
  mount::Usage stat;
  size_t size = 0;
  std::vector<meta::DirEntry> listed;
  bool plus = false;
  std::optional<lock::Table::Conflict> conflict;

 private:
  void answer(Kind what) {
    kind = what;
    ++answers;
  }

  size_t _fits;
  std::function<void()> _interrupted;
};

// The cluster's reachability: a mount's subscriptions wait until reach().
class ReachFake {
 public:
  mount::WhenReachable port() {
    return [this](std::function<void()> reachable) { _waiting.push_back(std::move(reachable)); };
  }
  void reach() {
    auto waiting = std::move(_waiting);
    _waiting.clear();
    for (auto& reachable : waiting) reachable();
  }
  size_t subscriptions() const { return _waiting.size(); }

 private:
  std::vector<std::function<void()>> _waiting;
};

}  // namespace ath::test
