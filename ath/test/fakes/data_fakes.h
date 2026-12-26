//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// Fakes for the data layer's ports (ath/data/ports.h). Single-threaded: a test drives them and its
// io_context from one thread. Every answer is posted to the executor given, as the real ones are.

#include <boost/asio/post.hpp>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "ath/data/ports.h"

namespace ath::test {

using dannan::contract::Fault;
using dannan::contract::Outcome;
using data::Bytes;

// A deterministic 32-byte digest, not a cryptographic one: four FNV-1a runs with different bases.
class HashFake final : public data::Hash {
 public:
  size_t size() const noexcept override { return data::piece_name_size; }
  Bytes digest(std::span<const uint8_t> data) const override {
    Bytes out;
    out.reserve(data::piece_name_size);
    for (uint64_t lane = 0; lane < 4; ++lane) {
      uint64_t h = 0xcbf29ce484222325ull ^ (lane * 0x9e3779b97f4a7c15ull);
      for (const uint8_t byte : data) h = (h ^ byte) * 0x100000001b3ull;
      for (int shift = 56; shift >= 0; shift -= 8) out.push_back(static_cast<uint8_t>(h >> shift));
    }
    return out;
  }
};

// Pieces in memory. Object ids are nine bytes, a tag and a counter, so nothing may assume they are
// a hash or of a hash's length. A test may fail the next calls, hold answers back until it
// releases them, or cut the store off, so that what is put has no copy until they come.
class PieceStoreFake final : public data::PieceStore {
 public:
  void put(Bytes bytes, dannan::sched::WorkClass work, dannan::contract::Deadline, dannan::contract::Executor executor,
           dannan::contract::Done<Outcome<Bytes>> done) override {
    ++puts;
    last_work = work;
    Outcome<Bytes> answer;
    if (auto failure = take_failure()) {
      answer = Outcome<Bytes>::failure(*failure, "the fake was told to fail");
    } else if (bytes.empty()) {
      answer = Outcome<Bytes>::failure(Fault::invalid, "an empty piece");
    } else {
      auto [it, added] = _ids.try_emplace(bytes, Bytes{});
      if (added) {
        it->second = next_id();
        if (_cut_off) _short.insert(it->second);
        _objects.emplace(it->second, std::move(bytes));
      }
      answer = Outcome<Bytes>::success(it->second);
    }
    deliver(std::move(executor), [done = std::move(done), answer = std::move(answer)]() mutable { done(std::move(answer)); });
  }

  void get(const data::FilePlace& place, const Bytes& object, uint64_t offset, uint64_t length, dannan::sched::WorkClass work, dannan::contract::Deadline,
           dannan::contract::Executor executor, dannan::contract::Done<Outcome<Bytes>> done) override {
    ++gets;
    places.push_back(place);
    last_work = work;
    Outcome<Bytes> answer;
    const auto it = _objects.find(object);
    if (auto failure = take_failure()) {
      answer = Outcome<Bytes>::failure(*failure, "the fake was told to fail");
    } else if (it == _objects.end()) {
      answer = Outcome<Bytes>::failure(Fault::not_found, "no such piece");
    } else if (offset > it->second.size() || length > it->second.size() - offset) {
      answer = Outcome<Bytes>::failure(Fault::invalid, "past the piece's end");
    } else {
      const auto from = it->second.begin() + static_cast<std::ptrdiff_t>(offset);
      answer = Outcome<Bytes>::success(Bytes(from, from + static_cast<std::ptrdiff_t>(length)));
    }
    deliver(std::move(executor), [done = std::move(done), answer = std::move(answer)]() mutable { done(std::move(answer)); });
  }

  void spread(std::vector<data::LaidPiece> asked, dannan::sched::WorkClass work, dannan::contract::Deadline, dannan::contract::Executor executor,
              dannan::contract::Done<Outcome<>> done) override {
    last_work = work;
    Outcome<> answer = Outcome<>::success();
    for (const data::LaidPiece& piece : asked) {
      if (_objects.count(piece.object) == 0) {
        answer = Outcome<>::failure(Fault::not_found, "no such piece");
        break;
      }
      if (_short.count(piece.object) != 0) answer = Outcome<>::failure(Fault::timed_out, "a piece is short of its copies");
    }
    if (auto failure = take_failure()) answer = Outcome<>::failure(*failure, "the fake was told to fail");
    spreads.push_back(std::move(asked));
    deliver(std::move(executor), [done = std::move(done), answer = std::move(answer)]() mutable { done(std::move(answer)); });
  }

  // Cut off, what is put lands here and has no other copy.
  void cut_off() { _cut_off = true; }
  void copies_come() {
    _cut_off = false;
    _short.clear();
  }
  // Every node loses the object.
  void lose(const Bytes& object) {
    _objects.erase(object);
    std::erase_if(_ids, [&](const auto& held) { return held.second == object; });
  }
  // The next `count` calls fail with `fault`.
  void fail_next(Fault fault, int count = 1) {
    _failure = fault;
    _failures = count;
  }
  // While held, answers wait in order until release().
  void hold(bool on) { _holding = on; }
  void release() {
    while (!_held.empty()) {
      auto [executor, answer] = std::move(_held.front());
      _held.pop_front();
      boost::asio::post(executor, std::move(answer));
    }
  }
  size_t held() const { return _held.size(); }
  bool holds(const Bytes& object) const { return _objects.count(object) != 0; }
  size_t objects() const { return _objects.size(); }

  int puts = 0;
  int gets = 0;
  std::optional<dannan::sched::WorkClass> last_work;
  // The place each get named, in order.
  std::vector<data::FilePlace> places;
  // What each spread asked after, in order.
  std::vector<std::vector<data::LaidPiece>> spreads;

 private:
  std::optional<Fault> take_failure() {
    if (_failures <= 0) return std::nullopt;
    --_failures;
    return _failure;
  }
  Bytes next_id() {
    Bytes id{0xa7};
    const uint64_t n = ++_counter;
    for (int shift = 56; shift >= 0; shift -= 8) id.push_back(static_cast<uint8_t>(n >> shift));
    return id;
  }
  void deliver(dannan::contract::Executor executor, std::function<void()> answer) {
    if (_holding) {
      _held.emplace_back(std::move(executor), std::move(answer));
      return;
    }
    boost::asio::post(executor, std::move(answer));
  }

  std::map<Bytes, Bytes, data::BytesLess> _ids;
  std::map<Bytes, Bytes, data::BytesLess> _objects;
  std::set<Bytes, data::BytesLess> _short;
  bool _cut_off = false;
  uint64_t _counter = 0;
  Fault _failure = Fault::none;
  int _failures = 0;
  bool _holding = false;
  std::deque<std::pair<dannan::contract::Executor, std::function<void()>>> _held;
};

}  // namespace ath::test
