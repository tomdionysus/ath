//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "ath/adapters/agreed_lock_registers.h"

#include <algorithm>
#include <boost/asio/post.hpp>
#include <optional>
#include <utility>

#include "ath/lock/register_form.h"

namespace ath::adapters {
namespace {

using dannan::agree::Bytes;
using dannan::contract::Fault;
using lock::Outcome;
using lock::Stands;

// A register's bytes as its value, and back. The outer none of `read` is bytes that do not read back.
struct TableForm {
  using Value = lock::Table;
  static std::optional<Value> read(const std::optional<Bytes>& held) { return held ? lock::Table::decode(*held) : std::optional<Value>(std::in_place); }
  static std::optional<Bytes> write(const Value& table) { return table == Value() ? std::nullopt : std::optional<Bytes>(table.encode()); }
};

struct LeaseForm {
  using Value = lock::LeaseCount;
  static std::optional<Value> read(const std::optional<Bytes>& held) {
    if (!held) return std::optional<Value>(std::in_place, std::nullopt);
    const auto count = lock::decode_lease(*held);
    return count ? std::optional<Value>(std::in_place, *count) : std::nullopt;
  }
  static std::optional<Bytes> write(const Value& count) { return count ? std::optional<Bytes>(lock::encode_lease(*count)) : std::nullopt; }
};

struct FloorForm {
  using Value = dagda::heads::HeadClock;
  static std::optional<Value> read(const std::optional<Bytes>& held) { return held ? lock::decode_floor(*held) : std::optional<Value>(std::in_place); }
  static std::optional<Bytes> write(const Value& floor) { return lock::encode_floor(floor); }
};

// The value a majority was read to hold, or made to.
template <typename Form>
Outcome<typename Form::Value> value_of(const dannan::agree::Outcome& outcome) {
  using Answer = Outcome<typename Form::Value>;
  auto value = outcome.values.empty() ? std::nullopt : Form::read(outcome.values.front());
  if (!value) return Answer::failure(Fault::invalid, "the register holds what this version does not read");
  return Answer::success(std::move(*value));
}

template <typename Form, typename Edit>
dannan::agree::Registers::Fn changing(Edit edit) {
  return [edit = std::move(edit)](std::optional<Bytes> current) {
    dannan::agree::Changed out;
    // Bytes that do not read back are declined here, and refused by the answer, which is given them.
    const auto now = Form::read(current);
    const auto next = now ? edit(*now) : std::nullopt;
    if (next) {
      out.values = {Form::write(*next)};
    } else {
      out.decline = true;
    }
    return out;
  };
}

template <typename Form>
Outcome<Stands<typename Form::Value>> changed(const dannan::agree::Outcome& outcome) {
  using Answer = Outcome<Stands<typename Form::Value>>;
  if (!outcome.committed && !outcome.declined) return Answer::failure(outcome.unknown ? Fault::failed : Fault::unavailable, outcome.why);
  auto value = value_of<Form>(outcome);
  if (!value.ok()) return Answer::from(value);
  return Answer::success({outcome.committed, std::move(value.value)});
}

template <typename Form>
dannan::contract::Done<dannan::agree::Outcome> reading(lock::Done<Outcome<typename Form::Value>> done) {
  return [done = std::move(done)](const dannan::agree::Outcome& outcome) {
    if (!outcome.committed) return done(Outcome<typename Form::Value>::failure(Fault::unavailable, outcome.why));
    done(value_of<Form>(outcome));
  };
}

}  // namespace

void AgreedLockRegisters::change(const lock::Place& place, TableEdit edit, lock::Deadline deadline, lock::Executor executor,
                                 lock::Done<Outcome<Stands<lock::Table>>> done) {
  _registers.change(lock::table_name(place), changing<TableForm>(std::move(edit)), deadline, std::move(executor),
                    [done = std::move(done)](const dannan::agree::Outcome& outcome) { done(changed<TableForm>(outcome)); });
}

void AgreedLockRegisters::read(const lock::Place& place, lock::Deadline deadline, lock::Executor executor, lock::Done<Outcome<lock::Table>> done) {
  _registers.read(lock::table_name(place), deadline, std::move(executor), reading<TableForm>(std::move(done)));
}

void AgreedLockRegisters::read_floor(lock::Deadline deadline, lock::Executor executor, lock::Done<Outcome<dagda::heads::HeadClock>> done) {
  _registers.read(lock::floor_name(), deadline, std::move(executor), reading<FloorForm>(std::move(done)));
}

void AgreedLockRegisters::raise_floor(dagda::heads::HeadClock by, lock::Deadline deadline, lock::Executor executor,
                                      lock::Done<Outcome<dagda::heads::HeadClock>> done) {
  using dagda::heads::HeadClock;
  auto join = [by = std::move(by)](const HeadClock& now) -> std::optional<HeadClock> {
    HeadClock next = now;
    for (const auto& [author, sequence] : by) {
      uint64_t& held = next[author];
      held = std::max(held, sequence);
    }
    // Covered already: nothing to write.
    if (next == now) return std::nullopt;
    return next;
  };
  _registers.change(lock::floor_name(), changing<FloorForm>(std::move(join)), deadline, std::move(executor),
                    [done = std::move(done)](const dannan::agree::Outcome& outcome) {
                      auto answer = changed<FloorForm>(outcome);
                      if (!answer.ok()) return done(Outcome<HeadClock>::from(answer));
                      done(Outcome<HeadClock>::success(std::move(answer.value.value)));
                    });
}

void AgreedLockRegisters::change_lease(const lock::LeaseId& lease, LeaseEdit edit, lock::Deadline deadline, lock::Executor executor,
                                       lock::Done<Outcome<Stands<lock::LeaseCount>>> done) {
  _registers.change(lock::lease_name(lease), changing<LeaseForm>(std::move(edit)), deadline, executor,
                    [&registers = _registers, lease, deadline, executor, done = std::move(done)](const dannan::agree::Outcome& outcome) {
                      auto answer = changed<LeaseForm>(outcome);
                      // Made or declined, a lease that is not there has ended: only its beginning writes one.
                      if (answer.ok() && !answer.value.value) registers.forget(lock::lease_name(lease), deadline, executor, [](const auto&) {});
                      done(std::move(answer));
                    });
}

void AgreedLockRegisters::read_lease(const lock::LeaseId& lease, lock::Deadline deadline, lock::Executor executor, lock::Done<Outcome<lock::LeaseCount>> done) {
  _registers.read(lock::lease_name(lease), deadline, std::move(executor), reading<LeaseForm>(std::move(done)));
}

uint64_t AgreedLockRegisters::watch(lock::Executor executor, std::function<void(const lock::Place& place)> changed) {
  dannan::contract::Lock lock(_mutex);
  const uint64_t token = _next_token++;
  _watchers.emplace(token, Watcher{std::move(executor), std::move(changed)});
  return token;
}

void AgreedLockRegisters::unwatch(uint64_t token) {
  dannan::contract::Lock lock(_mutex);
  _watchers.erase(token);
}

void AgreedLockRegisters::on_committed(const dannan::agree::Notice& notice) {
  const auto place = lock::place_named(notice.name);
  if (!place) return;
  dannan::contract::Lock lock(_mutex);
  for (const auto& [token, watcher] : _watchers) {
    boost::asio::post(watcher.executor, [changed = watcher.changed, place = *place] { changed(place); });
  }
}

}  // namespace ath::adapters
