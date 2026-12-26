//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// Fakes for the metadata port (ath/meta/ports.h): an engine that decides on one in-memory Namespace,
// so the rules it gives are the real ones, a count of a quota's usage, and a wall clock a test moves. Single-threaded: a test
// drives them and its io_context from one thread. Every answer is posted to the executor given.

#include <boost/asio/post.hpp>
#include <cstdint>
#include <deque>
#include <functional>
#include <initializer_list>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "ath/meta/namespace.h"
#include "ath/meta/ports.h"
#include "ath/meta/usage.h"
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

  void getattr(meta::InodeRef ino, Deadline, Executor executor, meta::Answer<meta::Attr> done) override {
    run(std::move(executor), std::move(done), [&] { return checked({ino}, [&] { return _space.getattr(ino.ino); }); });
  }
  void lookup(meta::InodeRef parent, std::string name, Deadline, Executor executor, meta::Answer<meta::Attr> done) override {
    run(std::move(executor), std::move(done), [&] { return checked({parent}, [&] { return _space.lookup(parent.ino, name); }); });
  }
  void readdir(meta::InodeRef dir, uint64_t after, size_t max, Deadline, Executor executor, meta::Answer<meta::DirPage> done) override {
    run(std::move(executor), std::move(done), [&] { return checked({dir}, [&] { return _space.readdir(dir.ino, after, max); }); });
  }
  void readlink(meta::InodeRef ino, Deadline, Executor executor, meta::Answer<std::string> done) override {
    run(std::move(executor), std::move(done), [&] { return checked({ino}, [&] { return _space.readlink(ino.ino); }); });
  }
  void make(meta::InodeRef parent, std::string name, meta::NewNode node, meta::Caller caller, Deadline, Executor executor,
            meta::Answer<meta::Attr> done) override {
    run(std::move(executor), std::move(done), [&] { return checked({parent}, [&] { return _space.make(parent.ino, name, node, caller); }); });
  }
  void link(meta::InodeRef ino, meta::InodeRef parent, std::string name, meta::Caller caller, Deadline, Executor executor,
            meta::Answer<meta::Attr> done) override {
    run(std::move(executor), std::move(done), [&] { return checked({ino, parent}, [&] { return _space.link(ino.ino, parent.ino, name, caller); }); });
  }
  void unlink(meta::InodeRef parent, std::string name, meta::Caller caller, Deadline, Executor executor, meta::Answer<Nothing> done) override {
    run(std::move(executor), std::move(done), [&] { return checked({parent}, [&] { return _space.unlink(parent.ino, name, caller); }); });
  }
  void rmdir(meta::InodeRef parent, std::string name, meta::Caller caller, Deadline, Executor executor, meta::Answer<Nothing> done) override {
    run(std::move(executor), std::move(done), [&] { return checked({parent}, [&] { return _space.rmdir(parent.ino, name, caller); }); });
  }
  void rename(meta::InodeRef parent, std::string name, meta::InodeRef new_parent, std::string new_name, meta::RenameFlag flag, meta::Caller caller, Deadline,
              Executor executor, meta::Answer<Nothing> done) override {
    run(std::move(executor), std::move(done),
        [&] { return checked({parent, new_parent}, [&] { return _space.rename(parent.ino, name, new_parent.ino, new_name, flag, caller); }); });
  }
  void setattr(meta::InodeRef ino, meta::SetAttr set, meta::Caller caller, Deadline, Executor executor, meta::Answer<meta::Attr> done) override {
    run(std::move(executor), std::move(done), [&] { return checked({ino}, [&] { return _space.setattr(ino.ino, set, caller); }); });
  }
  void note_read(meta::InodeRef ino, Deadline, Executor executor, meta::Answer<Nothing> done) override {
    reads_noted.push_back(ino.ino);
    run(std::move(executor), std::move(done), [&] { return checked({ino}, [&] { return _space.note_read(ino.ino); }); });
  }
  void getxattr(meta::InodeRef ino, std::string name, meta::Caller caller, Deadline, Executor executor, meta::Answer<meta::Bytes> done) override {
    run(std::move(executor), std::move(done), [&] { return checked({ino}, [&] { return _space.getxattr(ino.ino, name, caller); }); });
  }
  void listxattr(meta::InodeRef ino, meta::Caller caller, Deadline, Executor executor, meta::Answer<std::vector<std::string>> done) override {
    run(std::move(executor), std::move(done), [&] { return checked({ino}, [&] { return _space.listxattr(ino.ino, caller); }); });
  }
  void setxattr(meta::InodeRef ino, std::string name, meta::Bytes value, meta::XattrFlag flag, meta::Caller caller, Deadline, Executor executor,
                meta::Answer<Nothing> done) override {
    run(std::move(executor), std::move(done), [&] { return checked({ino}, [&] { return _space.setxattr(ino.ino, name, value, flag, caller); }); });
  }
  void removexattr(meta::InodeRef ino, std::string name, meta::Caller caller, Deadline, Executor executor, meta::Answer<Nothing> done) override {
    run(std::move(executor), std::move(done), [&] { return checked({ino}, [&] { return _space.removexattr(ino.ino, name, caller); }); });
  }
  void extents(meta::InodeRef ino, uint64_t offset, uint64_t length, Deadline, Executor executor, meta::Answer<data::ExtentRange> done) override {
    run(std::move(executor), std::move(done), [&] { return checked({ino}, [&] { return _space.extents(ino.ino, offset, length); }); });
  }
  // Looks through seek_step bytes at a time when that is set, as an engine does through its most extents.
  void seek(meta::InodeRef ino, uint64_t offset, meta::Seek what, Deadline, Executor executor, meta::Answer<meta::Sought> done) override {
    seeks.push_back(offset);
    run(std::move(executor), std::move(done), [&] {
      return checked({ino}, [&]() -> meta::Reply<meta::Sought> {
        const auto found = _space.seek(ino.ino, offset, what);
        if (seek_step != 0 && found.ok() && found.value.offset > offset + seek_step) return meta::Reply<meta::Sought>::success({offset + seek_step, false});
        return found;
      });
    });
  }
  void write(meta::InodeRef ino, uint64_t offset, data::PieceRef piece, uint64_t piece_offset, uint64_t length, meta::Caller caller,
             std::optional<meta::Seen> first_sent, Deadline, Executor executor, meta::Answer<meta::Attr> done) override {
    run(std::move(executor), std::move(done), [&] {
      return checked({ino}, [&]() -> meta::Reply<meta::Attr> {
        writes_first_sent.push_back(first_sent);
        if (const auto error = std::exchange(_refusal, std::nullopt)) return meta::refuse(*error);
        return _space.write(ino.ino, offset, piece, piece_offset, length, caller);
      });
    });
  }
  void append(meta::InodeRef ino, meta::AppendId id, meta::Bytes group, data::PieceRef piece, uint64_t piece_offset, uint64_t length, meta::Caller caller,
              Deadline, Executor executor, meta::Answer<meta::Appended> done) override {
    run(std::move(executor), std::move(done), [&] {
      return checked({ino}, [&]() -> meta::Reply<meta::Appended> {
        appends.push_back(Append{id, group, length});
        if (const auto error = std::exchange(_refusal, std::nullopt)) return meta::refuse(*error);
        const auto key = std::make_pair(id.session, ino.ino);
        const auto held = _laid.find(key);
        if (held != _laid.end() && held->second.first == id.sequence) return meta::Reply<meta::Appended>::success(held->second.second);
        auto laid = _space.append(ino.ino, piece, piece_offset, length, caller);
        if (!laid.ok()) return meta::refuse(laid.error);
        meta::Appended out{std::move(laid.value), group.empty() ? meta::Bytes{++_groups} : group};
        _laid.insert_or_assign(key, std::make_pair(id.sequence, out));
        return meta::Reply<meta::Appended>::success(std::move(out));
      });
    });
  }
  void punch(meta::InodeRef ino, uint64_t offset, uint64_t length, meta::Caller caller, Deadline, Executor executor, meta::Answer<meta::Attr> done) override {
    run(std::move(executor), std::move(done), [&] { return checked({ino}, [&] { return _space.punch(ino.ino, offset, length, caller); }); });
  }
  void hold(meta::InodeRef ino, meta::SessionId session, Deadline, Executor executor, meta::Answer<Nothing> done) override {
    run(std::move(executor), std::move(done), [&] { return checked({ino}, [&] { return _space.hold(ino.ino, session); }); });
  }
  void release(meta::InodeRef ino, meta::SessionId session, Deadline, Executor executor, meta::Answer<Nothing> done) override {
    run(std::move(executor), std::move(done), [&] { return checked({ino}, [&] { return _space.release(ino.ino, session); }); });
  }
  void end_session(meta::SessionId session, Deadline, Executor executor, meta::Answer<Nothing> done) override {
    run(std::move(executor), std::move(done), [&] { return _space.end_session(session); });
  }
  void statfs(Deadline, Executor executor, meta::Answer<meta::StatFs> done) override {
    run(std::move(executor), std::move(done), [&] {
      meta::StatFs stat = _space.statfs();
      stat.quota = quota;
      return meta::Reply<meta::StatFs>::success(stat);
    });
  }
  std::optional<meta::Seen> seen() const override { return seen_now; }

  // The next `count` calls fail with `fault` and change nothing.
  void fail_next(dannan::contract::Fault fault, int count = 1) {
    _failure = fault;
    _failures = count;
  }
  // The next `count` calls are decided and kept, and their answers lost: the caller is told timed_out.
  void lose_next(int count = 1) { _losses = count; }
  // The next write or append is refused with `error` and lays nothing.
  void refuse_bytes(meta::Error error) { _refusal = error; }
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
  // Another file now stands under `ino`, as after a renumbering at a merge (decision 51): its
  // answers carry a new generation and a ref of the old one is stale.
  void rebirth(meta::Ino ino) { _reborn[ino] = generation(ino) + 1; }

  int calls = 0;
  // Every append asked for that named a file, in order, a repeat too.
  struct Append {
    meta::AppendId id;
    meta::Bytes group;
    uint64_t length = 0;
  };
  std::vector<Append> appends;
  // The inode of each note_read, in order.
  std::vector<meta::Ino> reads_noted;
  // Where each seek began, in order, and the most bytes one looks through (0: no bound).
  std::vector<uint64_t> seeks;
  uint64_t seek_step = 0;
  // What each write that named a file gave as first_sent, in order. The fake lays them all.
  std::vector<std::optional<meta::Seen>> writes_first_sent;
  // What seen() answers.
  std::optional<meta::Seen> seen_now;
  // What statfs gives as the quota, as a store node does for a client that has one.
  meta::Quota quota;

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
      if (_losses > 0) {
        --_losses;
        answer = dannan::contract::Outcome<meta::Reply<T>>::failure(dannan::contract::Fault::timed_out, "the fake was told to lose the answer");
      }
    }
    std::function<void()> deliver = [done = std::move(done), answer = std::move(answer)]() mutable { done(std::move(answer)); };
    if (_holding) {
      _held.emplace_back(std::move(executor), std::move(deliver));
      return;
    }
    boost::asio::post(executor, std::move(deliver));
  }

  meta::Generation generation(meta::Ino ino) const {
    const auto it = _reborn.find(ino);
    return it == _reborn.end() ? meta::Namespace::generation : it->second;
  }
  void restamp(meta::Attr& attr) const { attr.generation = generation(attr.ino); }
  void restamp(meta::Appended& appended) const { restamp(appended.attr); }
  void restamp(meta::DirPage& page) const {
    for (auto& entry : page.entries) restamp(entry.attr);
  }
  template <typename T>
  void restamp(T&) const {}
  // Stale when a ref names another generation than its inode's (decision 52), else `op`'s answer.
  template <typename Op>
  auto checked(std::initializer_list<meta::InodeRef> refs, Op op) -> decltype(op()) {
    for (const meta::InodeRef& ref : refs) {
      if (!ref.names(generation(ref.ino))) return meta::refuse(meta::Error::stale);
    }
    auto reply = op();
    restamp(reply.value);
    return reply;
  }

  meta::Namespace _space;
  std::map<meta::Ino, meta::Generation> _reborn;
  dannan::contract::Fault _failure = dannan::contract::Fault::none;
  int _failures = 0;
  int _losses = 0;
  std::optional<meta::Error> _refusal;
  // The last append each session laid on each file, by its sequence, and the groups begun.
  std::map<std::pair<meta::SessionId, meta::Ino>, std::pair<uint64_t, meta::Appended>> _laid;
  uint8_t _groups = 0;
  bool _holding = false;
  std::deque<std::pair<Executor, std::function<void()>>> _held;
};

// The count of one directory's usage, which follows only when a test says: until then what was let
// through and not given back stays held, as while the head has yet to be counted.
class UsageFake final : public meta::Usage {
 public:
  void open(meta::InodeRef root) override {
    ++opens;
    ++users[root.ino];
  }
  void close(meta::InodeRef root) override {
    ++closes;
    --users[root.ino];
  }
  std::optional<Hold> take(meta::InodeRef root, const meta::Quota& quota, const meta::Used& growth) override {
    ++takes;
    if (users[root.ino] <= 0) return std::nullopt;
    meta::Used after = counted;
    for (const auto& [hold, held_growth] : held) {
      after.bytes += held_growth.bytes;
      after.inodes += held_growth.inodes;
    }
    if (growth.bytes > 0 && quota.bytes > 0 && after.bytes + growth.bytes > quota.bytes) return std::nullopt;
    if (growth.inodes > 0 && quota.inodes > 0 && after.inodes + growth.inodes > quota.inodes) return std::nullopt;
    held.emplace(++_last, growth);
    unsettled.insert(_last);
    return _last;
  }
  void settle(meta::InodeRef, Hold hold, bool failed) override {
    settled_twice = settled_twice || unsettled.erase(hold) == 0;
    if (failed) held.erase(hold);
  }
  void used(meta::InodeRef, Deadline, Executor executor, dannan::contract::Done<dannan::contract::Outcome<meta::Used>> done) override {
    using Answer = dannan::contract::Outcome<meta::Used>;
    Answer answer = failure == dannan::contract::Fault::none ? Answer::success(counted) : Answer::failure(failure, "the fake was told to fail");
    boost::asio::post(executor, [done = std::move(done), answer = std::move(answer)]() mutable { done(std::move(answer)); });
  }

  // The count now has all that was answered: `now` lies under the directory.
  void follow(const meta::Used& now) {
    counted = now;
    std::erase_if(held, [this](const auto& each) { return !unsettled.contains(each.first); });
  }

  meta::Used counted;
  std::map<Hold, meta::Used> held;
  std::set<Hold> unsettled;
  std::map<meta::Ino, int> users;
  int opens = 0;
  int closes = 0;
  int takes = 0;
  bool settled_twice = false;
  // What used() fails with, if anything.
  dannan::contract::Fault failure = dannan::contract::Fault::none;

 private:
  Hold _last = 0;
};

}  // namespace ath::test
