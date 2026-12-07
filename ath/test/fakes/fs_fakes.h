//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// Fakes for libath's file-data ports (ath/fs/ports.h) and a steady time a test moves. Single-threaded:
// a test drives them and its io_context from one thread. Every answer is posted to the executor
// given, as the real ones are.

#include <algorithm>
#include <boost/asio/post.hpp>
#include <chrono>
#include <cstdint>
#include <optional>
#include <set>
#include <utility>
#include <vector>

#include "ath/data/ports.h"
#include "ath/fs/ports.h"
#include "dannan/contract/time_source.h"

namespace ath::test {

// Steady time that moves only when told.
class TimeFake final : public dannan::contract::TimeSource {
 public:
  dannan::contract::TimePoint now() const noexcept override { return _now; }
  void advance(std::chrono::milliseconds by) { _now += by; }

 private:
  dannan::contract::TimePoint _now{std::chrono::hours(1)};
};

// Holds (session, object) pairs in memory, up to `bound` per session. A test may fail the next
// stage or unstage calls.
class StagePinsFake final : public fs::StagePins {
 public:
  explicit StagePinsFake(size_t bound = 1024) : _bound(bound) {}

  void stage(meta::SessionId session, const data::Bytes& object, Deadline, Executor executor, Done done) override {
    ++stages;
    dannan::contract::Outcome<dannan::contract::Nothing> answer;
    if (auto failure = take_failure()) {
      answer = decltype(answer)::failure(*failure, "the fake was told to fail");
    } else if (!_held.count({session, object}) && count(session) >= _bound) {
      answer = decltype(answer)::failure(dannan::contract::Fault::refused, "the session's bound is reached");
    } else {
      _held.insert({session, object});
      answer = decltype(answer)::success();
    }
    boost::asio::post(executor, [done = std::move(done), answer = std::move(answer)]() mutable { done(std::move(answer)); });
  }

  void unstage(meta::SessionId session, const data::Bytes& object, Deadline, Executor executor, Done done) override {
    ++unstages;
    dannan::contract::Outcome<dannan::contract::Nothing> answer;
    if (auto failure = take_failure()) {
      answer = decltype(answer)::failure(*failure, "the fake was told to fail");
    } else {
      _held.erase({session, object});
      answer = decltype(answer)::success();
    }
    boost::asio::post(executor, [done = std::move(done), answer = std::move(answer)]() mutable { done(std::move(answer)); });
  }

  // The next `count` calls fail with `fault` and change nothing.
  void fail_next(dannan::contract::Fault fault, int count = 1) {
    _failure = fault;
    _failures = count;
  }
  size_t count(meta::SessionId session) const {
    size_t n = 0;
    for (const auto& pair : _held) n += pair.first == session ? 1 : 0;
    return n;
  }
  bool holds(meta::SessionId session, const data::Bytes& object) const { return _held.count({session, object}) != 0; }

  int stages = 0;
  int unstages = 0;

 private:
  struct Less {
    bool operator()(const std::pair<meta::SessionId, data::Bytes>& a, const std::pair<meta::SessionId, data::Bytes>& b) const noexcept {
      if (a.first != b.first) return a.first < b.first;
      return data::BytesLess{}(a.second, b.second);
    }
  };
  std::optional<dannan::contract::Fault> take_failure() {
    if (_failures <= 0) return std::nullopt;
    --_failures;
    return _failure;
  }

  const size_t _bound;
  std::set<std::pair<meta::SessionId, data::Bytes>, Less> _held;
  dannan::contract::Fault _failure = dannan::contract::Fault::none;
  int _failures = 0;
};

// Cuts into pieces of `size` bytes, the last shorter. A test may set the lengths it answers instead.
class CutterFake final : public fs::Cutter {
 public:
  explicit CutterFake(uint64_t size = 4096) : _size(size) {}
  std::vector<uint64_t> cut(std::span<const uint8_t> bytes) const override {
    if (answer) return *answer;
    std::vector<uint64_t> lengths;
    for (uint64_t at = 0; at < bytes.size(); at += _size) lengths.push_back(std::min<uint64_t>(_size, bytes.size() - at));
    return lengths;
  }

  // Answered for every cut while set, whatever the bytes.
  std::optional<std::vector<uint64_t>> answer;

 private:
  const uint64_t _size;
};

}  // namespace ath::test
