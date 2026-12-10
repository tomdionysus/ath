//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// Fakes for the metadata port (ath/meta/ports.h): an engine that decides on one in-memory Namespace,
// so the rules it gives are the real ones, and a wall clock a test moves. Single-threaded: a test
// drives them and its io_context from one thread. Every answer is posted to the executor given.

#include <boost/asio/post.hpp>
#include <cstdint>
#include <deque>
#include <functional>
#include <optional>
#include <string>
#include <utility>

#include "ath/meta/namespace.h"
#include "ath/meta/ports.h"
#include "dannan/contract/time_source.h"

namespace ath::test {

// Wall time that moves only when told.
class WallFake final : public dannan::contract::WallClock {
 public:
  explicit WallFake(uint64_t start_us = 1'800'000'000'000'000) : _us(start_us) {}
  uint64_t unix_ms() const noexcept override { return _us / 1000; }
  uint64_t unix_us() const noexcept override { return _us; }
  void advance_us(uint64_t us) { _us += us; }

 private:
  uint64_t _us;
};

// An engine over one Namespace. A test may fail the next calls, which then change nothing, as an
// engine that could not be reached; or hold answers back, already decided, until it releases them.
class MetadataFake final : public meta::Metadata {
 public:
  MetadataFake(const dannan::contract::WallClock& wall, meta::Namespace::Root root) : _space(wall, root) {}

  void getattr(meta::Ino ino, Deadline, Executor executor, meta::Answer<meta::Attr> done) override {
    run(std::move(executor), std::move(done), [&] { return _space.getattr(ino); });
  }
  void lookup(meta::Ino parent, std::string name, Deadline, Executor executor, meta::Answer<meta::Attr> done) override {
    run(std::move(executor), std::move(done), [&] { return _space.lookup(parent, name); });
  }
  void readdir(meta::Ino dir, uint64_t after, size_t max, Deadline, Executor executor, meta::Answer<meta::DirPage> done) override {
    run(std::move(executor), std::move(done), [&] { return _space.readdir(dir, after, max); });
  }
  void readlink(meta::Ino ino, Deadline, Executor executor, meta::Answer<std::string> done) override {
    run(std::move(executor), std::move(done), [&] { return _space.readlink(ino); });
  }
  void make(meta::Ino parent, std::string name, meta::NewNode node, meta::Caller caller, Deadline, Executor executor, meta::Answer<meta::Attr> done) override {
    run(std::move(executor), std::move(done), [&] { return _space.make(parent, name, node, caller); });
  }
  void link(meta::Ino ino, meta::Ino parent, std::string name, meta::Caller caller, Deadline, Executor executor, meta::Answer<meta::Attr> done) override {
    run(std::move(executor), std::move(done), [&] { return _space.link(ino, parent, name, caller); });
  }
  void unlink(meta::Ino parent, std::string name, meta::Caller caller, Deadline, Executor executor, meta::Answer<Nothing> done) override {
    run(std::move(executor), std::move(done), [&] { return _space.unlink(parent, name, caller); });
  }
  void rmdir(meta::Ino parent, std::string name, meta::Caller caller, Deadline, Executor executor, meta::Answer<Nothing> done) override {
    run(std::move(executor), std::move(done), [&] { return _space.rmdir(parent, name, caller); });
  }
  void rename(meta::Ino parent, std::string name, meta::Ino new_parent, std::string new_name, meta::RenameFlag flag, meta::Caller caller, Deadline,
              Executor executor, meta::Answer<Nothing> done) override {
    run(std::move(executor), std::move(done), [&] { return _space.rename(parent, name, new_parent, new_name, flag, caller); });
  }
  void setattr(meta::Ino ino, meta::SetAttr set, meta::Caller caller, Deadline, Executor executor, meta::Answer<meta::Attr> done) override {
    run(std::move(executor), std::move(done), [&] { return _space.setattr(ino, set, caller); });
  }
  void getxattr(meta::Ino ino, std::string name, meta::Caller caller, Deadline, Executor executor, meta::Answer<meta::Bytes> done) override {
    run(std::move(executor), std::move(done), [&] { return _space.getxattr(ino, name, caller); });
  }
  void listxattr(meta::Ino ino, meta::Caller caller, Deadline, Executor executor, meta::Answer<std::vector<std::string>> done) override {
    run(std::move(executor), std::move(done), [&] { return _space.listxattr(ino, caller); });
  }
  void setxattr(meta::Ino ino, std::string name, meta::Bytes value, meta::XattrFlag flag, meta::Caller caller, Deadline, Executor executor,
                meta::Answer<Nothing> done) override {
    run(std::move(executor), std::move(done), [&] { return _space.setxattr(ino, name, value, flag, caller); });
  }
  void removexattr(meta::Ino ino, std::string name, meta::Caller caller, Deadline, Executor executor, meta::Answer<Nothing> done) override {
    run(std::move(executor), std::move(done), [&] { return _space.removexattr(ino, name, caller); });
  }
  void extents(meta::Ino ino, uint64_t offset, uint64_t length, Deadline, Executor executor, meta::Answer<data::ExtentRange> done) override {
    run(std::move(executor), std::move(done), [&] { return _space.extents(ino, offset, length); });
  }
  void write(meta::Ino ino, uint64_t offset, data::PieceRef piece, uint64_t piece_offset, uint64_t length, meta::Caller caller, Deadline, Executor executor,
             meta::Answer<meta::Attr> done) override {
    run(std::move(executor), std::move(done), [&] { return _space.write(ino, offset, piece, piece_offset, length, caller); });
  }
  void punch(meta::Ino ino, uint64_t offset, uint64_t length, meta::Caller caller, Deadline, Executor executor, meta::Answer<meta::Attr> done) override {
    run(std::move(executor), std::move(done), [&] { return _space.punch(ino, offset, length, caller); });
  }
  void hold(meta::Ino ino, meta::SessionId session, Deadline, Executor executor, meta::Answer<Nothing> done) override {
    run(std::move(executor), std::move(done), [&] { return _space.hold(ino, session); });
  }
  void release(meta::Ino ino, meta::SessionId session, Deadline, Executor executor, meta::Answer<Nothing> done) override {
    run(std::move(executor), std::move(done), [&] { return _space.release(ino, session); });
  }
  void end_session(meta::SessionId session, Deadline, Executor executor, meta::Answer<Nothing> done) override {
    run(std::move(executor), std::move(done), [&] { return _space.end_session(session); });
  }
  void statfs(Deadline, Executor executor, meta::Answer<meta::StatFs> done) override {
    run(std::move(executor), std::move(done), [&] { return meta::Reply<meta::StatFs>::success(_space.statfs()); });
  }

  // The next `count` calls fail with `fault` and change nothing.
  void fail_next(dannan::contract::Fault fault, int count = 1) {
    _failure = fault;
    _failures = count;
  }
  // While held, answers wait in order until release_answers().
  void hold_answers(bool on) { _holding = on; }
  void release_answers() {
    while (!_held.empty()) {
      auto [executor, answer] = std::move(_held.front());
      _held.pop_front();
      boost::asio::post(executor, std::move(answer));
    }
  }
  size_t held() const { return _held.size(); }
  const meta::Namespace& space() const { return _space; }

  int calls = 0;

 private:
  template <typename T, typename Op>
  void run(Executor executor, meta::Answer<T> done, Op op) {
    ++calls;
    dannan::contract::Outcome<meta::Reply<T>> answer;
    if (_failures > 0) {
      --_failures;
      answer = dannan::contract::Outcome<meta::Reply<T>>::failure(_failure, "the fake was told to fail");
    } else {
      answer = dannan::contract::Outcome<meta::Reply<T>>::success(op());
    }
    std::function<void()> deliver = [done = std::move(done), answer = std::move(answer)]() mutable { done(std::move(answer)); };
    if (_holding) {
      _held.emplace_back(std::move(executor), std::move(deliver));
      return;
    }
    boost::asio::post(executor, std::move(deliver));
  }

  meta::Namespace _space;
  dannan::contract::Fault _failure = dannan::contract::Fault::none;
  int _failures = 0;
  bool _holding = false;
  std::deque<std::pair<Executor, std::function<void()>>> _held;
};

}  // namespace ath::test
