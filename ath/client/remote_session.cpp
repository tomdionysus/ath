//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//
#include "ath/client/remote_session.h"

#include <algorithm>
#include <boost/asio/post.hpp>
#include <iterator>
#include <limits>
#include <utility>
#include <variant>

namespace ath::client {
namespace {

// The store node could not decide in time, as told from its verdict.
bool undecided(const Response& response) { return response.fault == Fault::timed_out || response.fault == Fault::unavailable; }

Response fault_of(Fault fault) {
  Response out;
  out.fault = fault;
  return out;
}

uint32_t milliseconds_of(std::chrono::milliseconds within) {
  return static_cast<uint32_t>(std::clamp<int64_t>(within.count(), 1, std::numeric_limits<uint32_t>::max()));
}

bool for_ever(const Operation& operation) {
  const auto* take = std::get_if<TakeLock>(&operation);
  return take != nullptr && take->waits == Waits::for_ever;
}

// What gives up something the client has.
bool lets_go(const Operation& operation) {
  return std::holds_alternative<Release>(operation) || std::holds_alternative<Unlock>(operation) || std::holds_alternative<ForgetHolder>(operation);
}

// What is right to send again though its caller has its answer: the record counts holds by the answers.
bool sent_again_unasked(const Operation& operation) {
  return std::holds_alternative<InterruptLock>(operation) || std::holds_alternative<Hold>(operation) || std::holds_alternative<Release>(operation);
}

}  // namespace

// A change that a second making would make twice, or undo a newer one with, is lost. Hold and Release
// go again, since what was made of them on the last store node is not counted here.
struct RemoteSession::Sorting {
  AtMove operator()(const Begin&) const { return AtMove::lost; }
  AtMove operator()(const Renew&) const { return AtMove::again; }
  AtMove operator()(const End&) const { return AtMove::lost; }
  AtMove operator()(const Getattr&) const { return AtMove::again; }
  AtMove operator()(const Lookup&) const { return AtMove::again; }
  AtMove operator()(const Readdir&) const { return AtMove::again; }
  AtMove operator()(const Readlink&) const { return AtMove::again; }
  AtMove operator()(const Make&) const { return AtMove::lost; }
  AtMove operator()(const Link&) const { return AtMove::lost; }
  AtMove operator()(const Unlink&) const { return AtMove::lost; }
  AtMove operator()(const Rmdir&) const { return AtMove::lost; }
  AtMove operator()(const Rename&) const { return AtMove::lost; }
  AtMove operator()(const Setattr&) const { return AtMove::lost; }
  AtMove operator()(const Getxattr&) const { return AtMove::again; }
  AtMove operator()(const Listxattr&) const { return AtMove::again; }
  AtMove operator()(const Setxattr&) const { return AtMove::lost; }
  AtMove operator()(const Removexattr&) const { return AtMove::lost; }
  AtMove operator()(const Hold&) const { return AtMove::again; }
  AtMove operator()(const Release&) const { return AtMove::again; }
  AtMove operator()(const Statfs&) const { return AtMove::again; }
  AtMove operator()(const Extents&) const { return AtMove::again; }
  AtMove operator()(const Get&) const { return AtMove::again; }
  AtMove operator()(const Put&) const { return AtMove::again; }
  AtMove operator()(const Unstage&) const { return AtMove::again; }
  AtMove operator()(const Write&) const { return AtMove::again_with_clock; }
  AtMove operator()(const Append&) const { return AtMove::lost; }
  AtMove operator()(const Punch&) const { return AtMove::lost; }
  AtMove operator()(const TakeLock&) const { return AtMove::again; }
  AtMove operator()(const InterruptLock&) const { return AtMove::lost; }
  AtMove operator()(const Unlock&) const { return AtMove::again; }
  AtMove operator()(const ForgetHolder&) const { return AtMove::again; }
  AtMove operator()(const TestLock&) const { return AtMove::again; }
  AtMove operator()(const RecordFlush&) const { return AtMove::again; }
  AtMove operator()(const ConfirmChange&) const { return AtMove::again; }
  AtMove operator()(const LockStands&) const { return AtMove::again; }
  AtMove operator()(const TakeOver&) const { return AtMove::lost; }
  AtMove operator()(const NoteRead&) const { return AtMove::again; }
  AtMove operator()(const Seek&) const { return AtMove::again; }
  AtMove operator()(const Spread&) const { return AtMove::again; }
};

RemoteSession::RemoteSession(Connection& connection, SessionToken token, const dannan::contract::TimeSource& time, dannan::contract::Schedule schedule,
                             Draw draw, Limits limits, Timing timing, Executor strand)
    : _connection(connection),
      _token(token),
      _time(time),
      _schedule(std::move(schedule)),
      _draw(std::move(draw)),
      _limits(limits),
      _timing(timing),
      _strand(std::move(strand)) {}

void RemoteSession::on_strand(std::function<void()> task) {
  boost::asio::post(_strand, [alive = std::weak_ptr<bool>(_alive), task = std::move(task)] {
    if (alive.lock()) task();
  });
}

void RemoteSession::later(std::chrono::milliseconds after, std::function<void()> task) {
  _schedule(after, [this, alive = std::weak_ptr<bool>(_alive), task = std::move(task)] {
    if (alive.lock()) on_strand(task);
  });
}

void RemoteSession::start(Deadline deadline, Executor executor, Done<Response> done) {
  on_strand([this, deadline, executor = std::move(executor), done = std::move(done)] {
    if (_state != State::idle) return dannan::contract::answer_now<Response>(executor, done, fault_of(Fault::cancelled));
    _started = [executor, done](Response response) { dannan::contract::answer_now<Response>(executor, done, std::move(response)); };
    later(deadline, [this] {
      if (_started) std::exchange(_started, nullptr)(fault_of(Fault::timed_out));
    });
    connect();
  });
}

void RemoteSession::watch(Founded founded) {
  on_strand([this, founded = std::move(founded)] {
    _founded = founded;
    if (_refounded) _founded(*_refounded, _foundings);
  });
}

RemoteSession::Ticket RemoteSession::ask(Operation operation, Proven proven, std::optional<Deadline> deadline, Executor executor, Done<Answer> done,
                                         Over over) {
  const auto call = std::make_shared<Call>();
  call->over = std::move(over);
  const Ticket ticket = ++_tickets;
  call->ticket = ticket;
  call->request.operation = std::move(operation);
  call->request.proofs = std::move(proven.proofs);
  call->founding = proven.founding;
  if (deadline) call->due = _time.now() + *deadline;
  call->executor = std::move(executor);
  call->done = std::move(done);
  on_strand([this, call] { admit(call); });
  return ticket;
}

void RemoteSession::interrupt(Ticket ticket) {
  on_strand([this, ticket] {
    const auto found = _calls.find(ticket);
    if (found == _calls.end()) return;
    const CallPtr call = found->second;
    if (call->request.number == 0) {
      unqueue(call);
      return fail(call, Fault::cancelled);
    }
    if (!for_ever(call->request.operation) || call->interrupted) return;
    call->interrupted = true;
    // With no store node to ask, the caller does not wait for one: resend() ends the wait there.
    if (_state != State::serving) return fail(call, Fault::cancelled);
    end_wait(call->request.number);
    pump();
  });
}

void RemoteSession::stop(Deadline deadline, Executor executor, Done<Outcome<Nothing>> done) {
  on_strand([this, deadline, executor = std::move(executor), done = std::move(done)] {
    _stopped = [executor, done](Outcome<Nothing> got) { dannan::contract::answer_now<Outcome<Nothing>>(executor, done, std::move(got)); };
    const bool has_node = _state == State::serving || _state == State::restoring;
    _state = State::stopping;
    if (_started) std::exchange(_started, nullptr)(fault_of(Fault::cancelled));
    for (auto* queue : {&_others, &_waits}) {
      for (const CallPtr& call : std::exchange(*queue, {})) end_doubt(call, std::nullopt);
    }
    const auto calls = _calls;
    for (const auto& [ticket, call] : calls) fail(call, Fault::cancelled);
    for (auto& each : _own) each.reset();
    if (!has_node) return ended(Outcome<Nothing>::failure(Fault::unavailable, "no store node is connected to end the session on"));
    later(deadline, [this] { ended(Outcome<Nothing>::failure(Fault::timed_out, "the store node did not end the session in time")); });
    own(Own::ending, End{}, {}, [this](const Response& response, TimePoint) {
      ended(response.fault == Fault::none ? Outcome<Nothing>::success() : Outcome<Nothing>::failure(response.fault, "the store node did not end the session"));
    });
    _own[Own::ending]->request.within_ms = milliseconds_of(deadline);
    send_own(Own::ending);
  });
}

void RemoteSession::ended(Outcome<Nothing> got) {
  if (!_stopped) return;
  ++_connections;
  _state = State::stopped;
  for (const auto& [slot, call] : std::exchange(_under_way, {})) end_doubt(call, std::nullopt);
  std::exchange(_stopped, nullptr)(std::move(got));
}

void RemoteSession::connect() {
  _state = State::connecting;
  const uint64_t connection = ++_connections;
  _server %= _connection.servers();
  _connection.connect(
      _server, _token, _timing.call, _strand,
      [this, connection](const Outcome<std::string>& got) {
        if (connection != _connections) return;
        got.ok() ? connected(got.value) : next_server();
      },
      [this, connection] {
        if (connection == _connections) lose_connection();
      });
}

void RemoteSession::connected(const std::string& founding) {
  _joining = founding;
  // Only the store node it was last begun on can still have the session, and not once it was founded again.
  _home == _server && !another_founding() ? probe() : begin();
}

void RemoteSession::next_server() {
  ++_connections;
  ++_server;
  if (++_tried < _connection.servers()) return connect();
  back_off();
}

void RemoteSession::back_off() {
  _state = State::waiting;
  _tried = 0;
  const auto longest = std::max(_timing.first_wait, _timing.longest_wait);
  auto wait = _timing.first_wait;
  for (uint32_t round = 0; round < _rounds && wait < longest; ++round) wait *= 2;
  wait = std::min(wait, longest);
  if (wait < longest) ++_rounds;
  // From half of it to all of it, so that the clients of a store node that failed do not all come to the
  // next one at once.
  const auto half = wait / 2;
  const std::chrono::milliseconds jitter(static_cast<int64_t>(_draw() % static_cast<uint64_t>((wait - half).count() + 1)));
  const uint64_t connection = ++_connections;
  later(half + jitter, [this, connection] {
    if (connection == _connections) connect();
  });
}

void RemoteSession::lose_connection() {
  if (_state == State::stopping) return ended(Outcome<Nothing>::failure(Fault::unavailable, "the connection was lost before the session ended"));
  // A server that did not take the session yet is one tried.
  if (_state == State::connecting || _state == State::probing || _state == State::beginning) return next_server();
  _tried = 0;
  if (std::exchange(_at_once, false)) return connect();
  back_off();
}

void RemoteSession::probe() {
  _state = State::probing;
  const auto follow = [this](const Response& response, TimePoint asked) {
    if (response.fault == Fault::refused) return forgotten();
    renewed(response, asked);
    renew_later();
    _state = State::restoring;
    // Not answered before the connection was lost: under its own number it is done once.
    if (_own[Own::settling]) return send_own(Own::settling);
    restore();
  };
  // So is a Renew, which may still run there: a later number in its slot would be refused.
  if (_own[Own::renewing]) {
    _own[Own::renewing]->done = follow;
  } else {
    own(Own::renewing, Renew{}, {}, follow);
  }
  send_own(Own::renewing);
}

void RemoteSession::forgotten() {
  _home.reset();
  _own[Own::settling].reset();
  _own[Own::renewing].reset();
  begin();
}

void RemoteSession::begin() {
  _state = State::beginning;
  // What was seen in one founding never comes in another, and a store node would wait for it.
  own(Own::beginning, Begin{_token, another_founding() ? HeadClock{} : _seen}, {}, [this](const Response& response, TimePoint asked) {
    const bool rooted = std::holds_alternative<meta::Attr>(response.result) && response.proofs.size() == 1;
    if (succeeded(response) && rooted) return begun(response, asked);
    if (response.fault == Fault::none && !succeeded(response)) refused(response);
    next_server();
  });
  send_own(Own::beginning);
}

void RemoteSession::begun(const Response& response, TimePoint asked) {
  // What is still under the last store node's lease is so for no longer than it was renewed for.
  for (auto& [key, leased] : _leases) {
    if (leased.session == _session && _renewed) leased.until = *_renewed + _timing.period;
  }
  const bool another = another_founding();
  if (another) leave_founding();
  _founding = _joining;
  ++_session;
  _home = _server;
  _renewed = asked;
  _own[Own::settling].reset();
  _own[Own::renewing].reset();
  move_calls();
  if (another) {
    ++_foundings;
    _seen = response.seen;
    _refounded = response;
    if (_founded) _founded(response, _foundings);
  }
  renew_later();
  if (_started) std::exchange(_started, nullptr)(response);
  _state = State::restoring;
  restore();
}

void RemoteSession::refused(const Response& why) {
  if (_started) std::exchange(_started, nullptr)(why);
  for (auto* queue : {&_others, &_waits}) {
    for (const CallPtr& call : std::exchange(*queue, {})) answer(call, why);
  }
}

void RemoteSession::leave_founding() {
  _holds.clear();
  _leases.clear();
  _undecided.clear();
  const auto proven = [](const CallPtr& call) { return !call->request.proofs.empty(); };
  std::vector<CallPtr> calls;
  for (const auto& [slot, call] : _under_way) {
    if (proven(call)) calls.push_back(call);
  }
  std::ranges::sort(calls, {}, [](const CallPtr& call) { return call->request.number; });
  std::erase_if(_under_way, [&](const auto& each) { return proven(each.second); });
  for (auto* queue : {&_others, &_waits}) {
    std::ranges::copy_if(*queue, std::back_inserter(calls), proven);
    std::erase_if(*queue, proven);
  }
  for (const CallPtr& call : calls) {
    call->request.number = 0;
    leave_behind(call);
  }
}

void RemoteSession::leave_behind(const CallPtr& call) {
  if (call->interrupted) fail(call, Fault::cancelled);
  if (!call->answered) {
    Response out;
    if (!lets_go(call->request.operation)) {
      out.error = meta::Error::io;
      call->in_doubt = call->sent;
    }
    answer(call, std::move(out));
  }
  end_doubt(call, lets_go(call->request.operation) ? std::optional(Response{}) : std::nullopt);
}

void RemoteSession::move_calls() {
  std::vector<CallPtr> calls;
  for (const auto& [slot, call] : _under_way) calls.push_back(call);
  std::ranges::sort(calls, {}, [](const CallPtr& call) { return call->request.number; });
  _under_way.clear();
  _free.clear();
  _next_slot = own_slots;
  _waits_under_way = 0;
  // A number names a wait on the last store node only.
  std::erase_if(_others, [](const CallPtr& call) { return std::holds_alternative<InterruptLock>(call->request.operation); });

  std::vector<CallPtr> waiting;
  std::vector<CallPtr> others;
  for (const CallPtr& call : calls) {
    const uint64_t number = std::exchange(call->request.number, 0);
    if (call->answered) {
      const auto gave_up = [this, number](const lock::Place& place, const lock::Holder& holder, uint64_t from, uint64_t to) {
        const auto leased = _leases.find({place, holder});
        if (leased != _leases.end() && leased->second.taken < number) leased->second.given_up.emplace_back(from, to);
      };
      if (const auto* unlock = std::get_if<Unlock>(&call->request.operation)) {
        gave_up(unlock->place, unlock->holder, unlock->first, unlock->last);
      } else if (const auto* forget = std::get_if<ForgetHolder>(&call->request.operation)) {
        gave_up(forget->place, forget->holder, 0, lock::last_byte);
      } else if (std::holds_alternative<Release>(call->request.operation)) {
        // Its hold goes along, and is still to be let go.
        others.push_back(call);
        continue;
      }
      end_doubt(call, std::nullopt);
      continue;
    }
    if (call->interrupted) {
      fail(call, Fault::cancelled);
      continue;
    }
    const AtMove at_move = std::visit(Sorting{}, call->request.operation);
    if (at_move == AtMove::lost) {
      fail(call, Fault::timed_out);
      continue;
    }
    if (at_move == AtMove::again_with_clock) std::get<Write>(call->request.operation).first_sent = call->first_sent;
    (waits(*call) ? waiting : others).push_back(call);
  }
  _waits.insert(_waits.begin(), waiting.begin(), waiting.end());
  _others.insert(_others.begin(), others.begin(), others.end());
}

void RemoteSession::restore() {
  for (auto& [key, held] : _holds) {
    if (held.session != _session) {
      held.session = _session;
      held.restored = 0;
    }
    if (held.restored < held.count) return restore_hold(key);
  }
  for (auto it = _leases.begin(); it != _leases.end();) {
    // Before it may be erased.
    const auto at = it++;
    if (at->second.lost || at->second.session == _session) continue;
    if (_time.now() < at->second.until) return restore_lease(at->first);
    lose_lease(LeasedKey(at->first));
  }
  _state = State::serving;
  resend();
  pump();
}

void RemoteSession::restore_later() {
  later(_timing.first_wait, [this, connection = _connections] {
    // On the same connection the session may have been begun anew meanwhile, with a request under way.
    if (connection == _connections && _state == State::restoring && !_own[Own::settling]) restore();
  });
}

void RemoteSession::restore_hold(const HeldKey& key) {
  own(Own::settling, Hold{{key.first, key.second}}, _holds.at(key).proofs, [this, key](const Response& response, TimePoint) {
    if (response.fault != Fault::none) return restore_later();
    // An inode that has gone meanwhile is no longer held.
    if (succeeded(response)) {
      ++_holds.at(key).restored;
    } else {
      _holds.erase(key);
    }
    restore();
  });
  send_own(Own::settling);
}

void RemoteSession::restore_lease(const LeasedKey& key) {
  const Leased& leased = _leases.at(key);
  own(Own::settling, TakeOver{key.first, key.second, leased.pid, leased.under}, leased.proofs, [this, key](const Response& response, TimePoint) {
    if (undecided(response)) return restore_later();
    const auto* over = std::get_if<TakenOver>(&response.result);
    if (!succeeded(response) || over == nullptr) {
      lose_lease(key);
    } else if (over->ranges.empty()) {
      _leases.erase(key);
    } else {
      Leased& now = _leases.at(key);
      now.under = over->under;
      now.ranges = over->ranges;
      now.session = _session;
      now.given_up.clear();
    }
    restore();
  });
  send_own(Own::settling);
}

void RemoteSession::lose_lease(const LeasedKey& key) {
  Leased& leased = _leases.at(key);
  // An unlock that may have been made already and is sent again is taken as made.
  lock::Ranges left = leased.ranges;
  for (const auto& [from, to] : leased.given_up) left = lock::lay(left, from, to, std::nullopt);
  for (const CallPtr& call : _others) {
    if (const auto* unlock = std::get_if<Unlock>(&call->request.operation); unlock != nullptr && LeasedKey(unlock->place, unlock->holder) == key) {
      left = lock::lay(left, unlock->first, unlock->last, std::nullopt);
    }
    if (const auto* forget = std::get_if<ForgetHolder>(&call->request.operation); forget != nullptr && LeasedKey(forget->place, forget->holder) == key) {
      left.clear();
    }
  }
  if (left.empty()) {
    _leases.erase(key);
  } else {
    leased.lost = true;
  }
}

void RemoteSession::resend() {
  std::vector<CallPtr> calls;
  for (const auto& [slot, call] : _under_way) calls.push_back(call);
  std::ranges::sort(calls, {}, [](const CallPtr& call) { return call->request.number; });
  for (const CallPtr& call : calls) {
    if (call->answered && !sent_again_unasked(call->request.operation)) {
      call->voided = true;
      if (for_ever(call->request.operation)) end_wait(call->request.number);
    }
    transmit(call);
  }
}

void RemoteSession::renew_later() {
  later(_timing.renew, [this, connection = _connections] {
    if (connection != _connections || _state == State::stopping) return;
    own(Own::renewing, Renew{}, {}, [this](const Response& response, TimePoint asked) {
      if (response.fault == Fault::refused) return forgotten();
      renewed(response, asked);
      // The connection lasts.
      _at_once = true;
      _rounds = 0;
      renew_later();
    });
    send_own(Own::renewing);
  });
}

void RemoteSession::renewed(const Response& response, TimePoint asked) {
  if (!undecided(response)) _renewed = asked;
}

void RemoteSession::own(Own slot, Operation operation, std::vector<Proof> proofs, std::function<void(const Response&, TimePoint)> done) {
  _own[slot] = OwnCall{Request{++_number, slot, milliseconds_of(_timing.call), std::move(operation), std::move(proofs)}, _time.now(), std::move(done)};
}

void RemoteSession::send_own(Own slot) {
  const Request& request = _own[slot]->request;
  const auto outstanding = [this, slot, connection = _connections, number = request.number] {
    return connection == _connections && _own[slot] && _own[slot]->request.number == number;
  };
  _connection.send(request, _strand, [this, slot, outstanding](const Outcome<Response>& got) {
    if (!outstanding()) return;
    if (!got.ok()) return lose_connection();
    // Until the session has begun there, the client may yet go back to the founding it is in.
    if (!another_founding()) see(got.value.seen);
    const OwnCall call = std::move(*_own[slot]);
    _own[slot].reset();
    call.done(got.value, call.asked);
  });
  later(_timing.silent, [this, outstanding] {
    if (outstanding()) lose_connection();
  });
}

void RemoteSession::admit(const CallPtr& call) {
  if (_state == State::stopping || _state == State::stopped) return fail(call, Fault::cancelled);
  if (call->founding != _foundings && !call->request.proofs.empty()) return leave_behind(call);
  auto& queue = waits(*call) ? _waits : _others;
  if (queue.size() >= _limits.queue) {
    Response full;
    full.error = meta::Error::again;
    return answer(call, std::move(full));
  }
  _calls.emplace(call->ticket, call);
  queue.push_back(call);
  if (call->due) {
    const auto left = std::chrono::ceil<std::chrono::milliseconds>(*call->due - _time.now());
    later(std::max(left, std::chrono::milliseconds(0)), [this, call] {
      if (call->answered) return;
      if (call->request.number == 0) unqueue(call);
      fail(call, Fault::timed_out);
    });
  }
  pump();
}

void RemoteSession::pump() {
  if (_state != State::serving) return;
  const auto take = [this](std::deque<CallPtr>& queue) {
    const CallPtr call = queue.front();
    queue.pop_front();
    if (auto told = told_lost(call->request.operation)) return answer(call, std::move(*told));
    if (may_be_laid(call->request.operation)) {
      Response lost;
      lost.error = meta::Error::io;
      return answer(call, std::move(lost));
    }
    send(call);
  };
  while (!_others.empty() && _under_way.size() < _limits.slots) take(_others);
  while (!_waits.empty() && _under_way.size() < _limits.slots && _waits_under_way + _limits.kept < _limits.slots) take(_waits);
}

void RemoteSession::send(const CallPtr& call) {
  call->sent = true;
  call->request.number = ++_number;
  if (_free.empty()) {
    call->request.slot = _next_slot++;
  } else {
    call->request.slot = _free.extract(_free.begin()).value();
  }
  if (const auto* write = std::get_if<Write>(&call->request.operation); write != nullptr && !call->first_sent) {
    call->first_sent = write->first_sent ? *write->first_sent : _seen;
  }
  if (const auto* append = std::get_if<Append>(&call->request.operation)) {
    Undecided& last = _undecided[{append->ino.ino, append->ino.generation}];
    last = {append->sequence, _session, last.session != 0 && last.sequence == append->sequence};
  }
  _under_way.emplace(call->request.slot, call);
  if (waits(*call)) ++_waits_under_way;
  transmit(call);
}

void RemoteSession::transmit(const CallPtr& call) {
  Request& request = call->request;
  if (call->answered) {
    request.within_ms = milliseconds_of(_timing.call);
  } else {
    request.within_ms = call->due ? milliseconds_of(std::chrono::ceil<std::chrono::milliseconds>(*call->due - _time.now())) : 0;
  }
  auto done = [this, call, connection = _connections, number = request.number](const Outcome<Response>& got) {
    if (connection != _connections || call->request.number != number) return;
    if (!got.ok()) return lose_connection();
    see(got.value.seen);
    settle(call, got.value);
  };
  if (call->voided) return _connection.send(Request{request.number, request.slot, request.within_ms, InterruptLock{}, {}}, _strand, std::move(done));
  _connection.send(request, _strand, std::move(done));
}

void RemoteSession::settle(const CallPtr& call, const Response& response) {
  _under_way.erase(call->request.slot);
  _free.insert(call->request.slot);
  if (waits(*call)) --_waits_under_way;
  if (succeeded(response)) record(*call, response);
  // One answered already was told that it may have been laid, and may be asked again.
  if (const auto* append = std::get_if<Append>(&call->request.operation); append != nullptr && !call->answered) decide(*append, response);
  if (!call->answered) {
    answer(call, response);
  } else if (!call->voided || std::holds_alternative<ProvenLease>(response.result)) {
    end_doubt(call, response);
  } else {
    // It may be the answer of the InterruptLock it was sent again as.
    end_doubt(call, std::nullopt);
  }
  pump();
}

void RemoteSession::record(const Call& call, const Response& response) {
  const Operation& operation = call.request.operation;
  if (const auto* take = std::get_if<TakeLock>(&operation)) {
    const auto* under = std::get_if<ProvenLease>(&response.result);
    if (under == nullptr) return;
    Leased& leased = _leases[{take->want.place, take->want.holder}];
    leased.pid = take->want.pid;
    leased.proofs = call.request.proofs;
    leased.under = *under;
    leased.session = _session;
    leased.taken = call.request.number;
    leased.ranges = lock::lay(leased.ranges, take->want.range.first, take->want.range.last, take->want.range.mode);
    return;
  }
  // Answered as the InterruptLock it was sent as, or as itself: which, the answer does not say.
  if (call.voided) return;
  if (const auto* hold = std::get_if<Hold>(&operation)) {
    Held& held = _holds[{hold->ino.ino, hold->ino.generation}];
    held.proofs = call.request.proofs;
    held.session = _session;
    ++held.count;
    ++held.restored;
  } else if (const auto* release = std::get_if<Release>(&operation)) {
    const auto held = _holds.find({release->ino.ino, release->ino.generation});
    if (held == _holds.end()) return;
    --held->second.restored;
    if (--held->second.count > 0) return;
    _undecided.erase(held->first);
    _holds.erase(held);
  } else if (const auto* unlock = std::get_if<Unlock>(&operation)) {
    const auto leased = _leases.find({unlock->place, unlock->holder});
    if (leased == _leases.end()) return;
    leased->second.ranges = lock::lay(leased->second.ranges, unlock->first, unlock->last, std::nullopt);
    if (leased->second.ranges.empty()) _leases.erase(leased);
  } else if (const auto* forget = std::get_if<ForgetHolder>(&operation)) {
    _leases.erase({forget->place, forget->holder});
  }
}

std::optional<Response> RemoteSession::told_lost(const Operation& operation) {
  const auto lost = [this](const lock::Place& place, const lock::Holder& holder) {
    const auto at = _leases.find({place, holder});
    return at != _leases.end() && at->second.lost;
  };
  if (const auto* take = std::get_if<TakeLock>(&operation)) {
    if (lost(take->want.place, take->want.holder)) return fault_of(Fault::failed);
  } else if (const auto* change = std::get_if<ConfirmChange>(&operation)) {
    if (lost(change->place, change->holder)) return fault_of(Fault::failed);
  } else if (const auto* stands = std::get_if<LockStands>(&operation)) {
    if (lost(lock::Place(stands->file), stands->holder)) return fault_of(Fault::failed);
  } else if (const auto* unlock = std::get_if<Unlock>(&operation)) {
    if (lost(unlock->place, unlock->holder)) return Response{};
  } else if (const auto* forget = std::get_if<ForgetHolder>(&operation)) {
    if (!lost(forget->place, forget->holder)) return std::nullopt;
    _leases.erase({forget->place, forget->holder});
    return Response{};
  }
  return std::nullopt;
}

bool RemoteSession::may_be_laid(const Operation& operation) const {
  const auto* append = std::get_if<Append>(&operation);
  if (append == nullptr) return false;
  const auto last = _undecided.find({append->ino.ino, append->ino.generation});
  return last != _undecided.end() && last->second.sequence == append->sequence && last->second.session != _session;
}

void RemoteSession::decide(const Append& append, const Response& response) {
  const auto last = _undecided.find({append.ino.ino, append.ino.generation});
  if (last == _undecided.end() || last->second.sequence != append.sequence) return;
  // These three faults are told before anything is laid.
  const bool refused =
      response.fault == Fault::none || response.fault == Fault::not_found || response.fault == Fault::refused || response.fault == Fault::invalid;
  if (succeeded(response) || (refused && !last->second.repeated)) _undecided.erase(last);
}

void RemoteSession::answer(const CallPtr& call, Response response) {
  if (call->answered) return;
  call->answered = true;
  _calls.erase(call->ticket);
  if (!call->in_doubt) call->over = nullptr;
  Answer out{std::move(response), std::nullopt, call->in_doubt};
  if (const auto* write = std::get_if<Write>(&call->request.operation)) out.first_sent = write->first_sent;
  dannan::contract::answer_now<Answer>(call->executor, std::exchange(call->done, nullptr), std::move(out));
}

void RemoteSession::fail(const CallPtr& call, Fault fault) {
  if (call->answered) return;
  call->in_doubt = call->sent;
  answer(call, fault_of(fault));
  // Not under way: no answer to it can come.
  if (call->request.number == 0) end_doubt(call, std::nullopt);
}

void RemoteSession::end_doubt(const CallPtr& call, std::optional<Response> late) {
  if (!call->answered || !call->over) return;
  dannan::contract::answer_now<std::optional<Response>>(call->executor, std::exchange(call->over, nullptr), std::move(late));
}

void RemoteSession::unqueue(const CallPtr& call) { std::erase(waits(*call) ? _waits : _others, call); }

void RemoteSession::end_wait(uint64_t number) {
  const auto call = std::make_shared<Call>();
  call->request.operation = InterruptLock{number};
  // Nobody asked for it.
  call->answered = true;
  _others.push_front(call);
}

void RemoteSession::see(const HeadClock& clock) {
  for (const auto& [node, sequence] : clock) {
    uint64_t& seen = _seen[node];
    seen = std::max(seen, sequence);
  }
}

bool RemoteSession::waits(const Call& call) {
  const auto* take = std::get_if<TakeLock>(&call.request.operation);
  return take != nullptr && take->waits != Waits::no;
}

}  // namespace ath::client
