//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "ath/client/session.h"

#include <algorithm>
#include <boost/asio/post.hpp>
#include <type_traits>
#include <utility>

namespace ath::client {

using dannan::contract::Outcome;
using dannan::contract::TimePoint;
using dannan::sched::WorkClass;
using meta::Error;

namespace {

// These only give up what the session has, or ask after it, wherever the directory now lies.
bool gives_up(const Operation& operation) {
  return std::visit(
      [](const auto& asked) {
        using T = std::decay_t<decltype(asked)>;
        return std::is_same_v<T, Release> || std::is_same_v<T, Unlock> || std::is_same_v<T, ForgetHolder> || std::is_same_v<T, RecordFlush> ||
               std::is_same_v<T, ConfirmChange> || std::is_same_v<T, LockStands>;
      },
      operation);
}

bool waits_for_ever(const Operation& operation) {
  const auto* take = std::get_if<TakeLock>(&operation);
  return take != nullptr && take->waits == Waits::for_ever;
}

}  // namespace

struct Session::Asked {
  Request request;
  TimePoint due;
  bool ending() const { return std::holds_alternative<End>(request.operation); }
};

struct Session::Run {
  Session& to;
  const AskedPtr& asked;
  const Deadline within;

  meta::Metadata& metadata() const { return to._services.metadata; }
  lock::Locks& locks() const { return to._services.locks; }
  template <typename T>
  meta::Answer<T> relay() const {
    return to.relay<T>(asked);
  }

  void operator()(const Begin& o) const {
    if (!to._token) to._token = o.session;
    if (*to._token != o.session) return to.fail(asked, Fault::refused);
    to._services.fence.reach(o.seen, within, to._strand, [&to = to, asked = asked](Outcome<> got) {
      if (!got.ok()) return to.fail(asked, got.fault);
      const auto more = to.left(asked);
      if (!more) return;
      to.begin(asked, *more);
    });
  }
  void operator()(const Renew&) const { to._services.keep(within, to._strand, to.relay_done(asked)); }
  void operator()(const End&) const { to.finish(within, to.relay_done(asked)); }

  void operator()(const Getattr& o) const { metadata().getattr(o.ino, within, to._strand, relay<meta::Attr>()); }
  void operator()(const Lookup& o) const { metadata().lookup(o.parent, o.name, within, to._strand, relay<meta::Attr>()); }
  void operator()(const Readdir& o) const { to.list(asked, o, within); }
  void operator()(const Readlink& o) const { metadata().readlink(o.ino, within, to._strand, relay<std::string>()); }
  void operator()(const Make& o) const { metadata().make(o.parent, o.name, o.node, o.caller, within, to._strand, relay<meta::Attr>()); }
  void operator()(const Link& o) const { metadata().link(o.ino, o.parent, o.name, o.caller, within, to._strand, relay<meta::Attr>()); }
  void operator()(const Unlink& o) const { metadata().unlink(o.parent, o.name, o.caller, within, to._strand, relay<Nothing>()); }
  void operator()(const Rmdir& o) const { metadata().rmdir(o.parent, o.name, o.caller, within, to._strand, relay<Nothing>()); }
  void operator()(const Rename& o) const {
    metadata().rename(o.parent, o.name, o.new_parent, o.new_name, o.flag, o.caller, within, to._strand, relay<Nothing>());
  }
  void operator()(const Setattr& o) const { metadata().setattr(o.ino, o.set, o.caller, within, to._strand, relay<meta::Attr>()); }
  void operator()(const Getxattr& o) const { metadata().getxattr(o.ino, o.name, o.caller, within, to._strand, relay<data::Bytes>()); }
  void operator()(const Listxattr& o) const { metadata().listxattr(o.ino, o.caller, within, to._strand, relay<std::vector<std::string>>()); }
  void operator()(const Setxattr& o) const { metadata().setxattr(o.ino, o.name, o.value, o.flag, o.caller, within, to._strand, relay<Nothing>()); }
  void operator()(const Removexattr& o) const { metadata().removexattr(o.ino, o.name, o.caller, within, to._strand, relay<Nothing>()); }
  void operator()(const Hold& o) const { metadata().hold(o.ino, to._id, within, to._strand, relay<Nothing>()); }
  void operator()(const Release& o) const { metadata().release(o.ino, to._id, within, to._strand, relay<Nothing>()); }
  void operator()(const Statfs&) const { metadata().statfs(within, to._strand, relay<meta::StatFs>()); }

  void operator()(const Extents& o) const { metadata().extents(o.ino, o.offset, o.length, within, to._strand, relay<data::ExtentRange>()); }
  void operator()(const Get& o) const { to.read_piece(asked, o, within); }
  void operator()(Put& o) const { to.put_piece(asked, o, within); }
  void operator()(const Unstage& o) const { to.unstage(o.object, within, to.relay_done(asked)); }
  void operator()(const Write& o) const {
    if (!to.staged(o.piece)) return to.fail(asked, Fault::not_found);
    metadata().write(o.ino, o.offset, o.piece, o.piece_offset, o.length, o.caller, o.first_sent, within, to._strand, relay<meta::Attr>());
  }
  void operator()(const Append& o) const {
    if (!to.staged(o.piece)) return to.fail(asked, Fault::not_found);
    metadata().append(o.ino, {to._id, o.sequence}, o.group, o.piece, o.piece_offset, o.length, o.caller, within, to._strand, relay<meta::Appended>());
  }
  void operator()(const Punch& o) const { metadata().punch(o.ino, o.offset, o.length, o.caller, within, to._strand, relay<meta::Attr>()); }

  void operator()(const TakeLock& o) const { to.take_lock(asked, o, within); }
  void operator()(const TakeOver& o) const { to.take_over(asked, o, within); }
  void operator()(const InterruptLock& o) const {
    to.interrupt(o.request);
    to.succeed(asked, Nothing{});
  }
  void operator()(const Unlock& o) const { locks().unlock(o.place, o.holder, o.first, o.last, within, to._strand, to.relay_done(asked)); }
  void operator()(const ForgetHolder& o) const { locks().forget(o.place, o.holder, within, to._strand, to.relay_done(asked)); }
  void operator()(const TestLock& o) const {
    locks().test(o.want, within, to._strand, [&to = to, asked = asked](Outcome<std::optional<lock::Table::Conflict>> got) {
      if (!got.ok()) return to.fail(asked, got.fault);
      Tested tested;
      if (got.value) tested.blocking = Blocking{got.value->pid, got.value->range};
      to.succeed(asked, tested);
    });
  }
  void operator()(const RecordFlush& o) const { locks().record(o.file, within, to._strand, to.relay_done(asked)); }
  void operator()(const ConfirmChange& o) const { locks().confirm(o.place, o.holder, within, to._strand, to.relay_done(asked)); }
  void operator()(const LockStands& o) const { locks().stands(o.file, o.holder, within, to._strand, to.relay_done(asked)); }
};

Session::Session(meta::SessionId id, Capability capability, Services services, Executor strand)
    : _id(id), _capability(std::move(capability)), _services(std::move(services)), _strand(std::move(strand)) {}

void Session::ask(Request request, Requests::Send send) {
  boost::asio::post(_strand, [this, request = std::move(request), send = std::move(send)]() mutable {
    const Requests::Admitted admitted = _requests.admit(request, send);
    switch (admitted.turn) {
      case Requests::Turn::run: {
        const auto within = waits_for_ever(request.operation) ? Deadline(confirm_within) : std::min<Deadline>(Deadline(request.within_ms), within_most);
        const auto due = _services.time.now() + within;
        return start(std::make_shared<Asked>(Asked{std::move(request), due}));
      }
      case Requests::Turn::answered:
        return send(*admitted.answer);
      case Requests::Turn::busy:
        return send(Response{request.number, Fault::refused, Error::none, {}, {}, {}});
      case Requests::Turn::running:
      case Requests::Turn::past:
        return;
    }
  });
}

void Session::end(Deadline deadline, Executor executor, Done done) {
  boost::asio::post(_strand, [this, deadline, executor = std::move(executor), done = std::move(done)]() mutable {
    finish(deadline, [executor = std::move(executor), done = std::move(done)](Outcome<> got) { dannan::contract::answer_now(executor, done, std::move(got)); });
  });
}

void Session::start(const AskedPtr& asked) {
  const Operation& operation = asked->request.operation;
  if (!asked->ending()) {
    ++_under_way;
    if (_ended || (!_begun && !std::holds_alternative<Begin>(operation))) return fail(asked, Fault::refused);
  }
  if (const Error error = refusal(_capability, operation, _services.wall.unix_ms()); error != Error::none) return refuse(asked, error);
  if (!_services.handles.proven(_capability.id, asked->request)) return refuse(asked, Error::stale);
  const auto* over = std::get_if<TakeOver>(&operation);
  if (over != nullptr && !_services.handles.proven(_capability.id, *_token, over->holder, over->under)) return refuse(asked, Error::stale);
  if (waits_for_ever(operation)) _waits.try_emplace(asked->request.number);
  confirm(asked, gives_up(operation) ? std::vector<meta::InodeRef>{} : inodes_of(operation), [this, asked] {
    const auto within = left(asked);
    if (within) std::visit(Run{*this, asked, *within}, asked->request.operation);
  });
}

bool Session::is_root(const meta::InodeRef& ino) const { return ino.ino == _capability.root.ino && _capability.root.names(ino.generation); }

void Session::confirm(const AskedPtr& asked, std::vector<meta::InodeRef> inodes, Then then) {
  // Every directory lies in the volume.
  if (_capability.root.ino == meta::root_ino) return then();
  while (!inodes.empty() && is_root(inodes.back())) inodes.pop_back();
  if (inodes.empty()) return then();
  const meta::InodeRef ino = inodes.back();
  std::erase(inodes, ino);
  climb(asked, ino, true, [this, asked, inodes = std::move(inodes), then = std::move(then)] { confirm(asked, inodes, then); });
}

void Session::climb(const AskedPtr& asked, const meta::InodeRef& at, bool named, Then then) {
  const auto within = left(asked);
  if (!within) return;
  // One entry after the first is the directory above.
  _services.metadata.readdir(at, 1, 1, *within, _strand, [this, asked, at, named, then = std::move(then)](Outcome<meta::Reply<meta::DirPage>> got) {
    if (!got.ok()) return fail(asked, got.fault);
    if (named && got.value.error == Error::not_directory) return then();
    if (!got.value.ok()) return refuse(asked, got.value.error);
    if (got.value.value.entries.empty()) return fail(asked, Fault::failed);
    const meta::Attr& above = got.value.value.entries.front().attr;
    const meta::InodeRef next(above.ino, above.generation);
    if (is_root(next)) return then();
    // Its own parent: removed and still held, which lies nowhere and holds nothing, or the volume's root.
    if (next.ino == at.ino) return named && above.nlink == 0 ? then() : refuse(asked, Error::stale);
    climb(asked, next, false, then);
  });
}

std::optional<Session::Deadline> Session::left(const AskedPtr& asked) {
  if (_ended && !asked->ending()) {
    fail(asked, Fault::cancelled);
    return std::nullopt;
  }
  const auto left = std::chrono::duration_cast<Deadline>(asked->due - _services.time.now());
  if (left <= Deadline::zero()) {
    fail(asked, Fault::timed_out);
    return std::nullopt;
  }
  return left;
}

void Session::fail(const AskedPtr& asked, Fault fault) { answer(asked, Response{0, fault, Error::none, {}, {}, {}}); }

void Session::refuse(const AskedPtr& asked, Error error) { answer(asked, Response{0, Fault::none, error, {}, {}, {}}); }

void Session::succeed(const AskedPtr& asked, Result result) { answer(asked, Response{0, Fault::none, Error::none, {}, std::move(result), {}}); }

void Session::answer(const AskedPtr& asked, Response response) {
  response.number = asked->request.number;
  // Taken once the answer is known, so that it covers the change.
  response.seen = _services.head();
  _services.handles.prove(_capability.id, response);
  _waits.erase(asked->request.number);
  if (!asked->ending()) --_under_way;
  if (const Requests::Send send = _requests.finish(asked->request.slot, response)) send(response);
  settle_ends();
}

template <typename T>
meta::Answer<T> Session::relay(const AskedPtr& asked) {
  return [this, asked](Outcome<meta::Reply<T>> got) {
    if (!got.ok()) return fail(asked, got.fault);
    if (!got.value.ok()) return refuse(asked, got.value.error);
    succeed(asked, Result(std::in_place_type<T>, std::move(got.value.value)));
  };
}

Session::Done Session::relay_done(const AskedPtr& asked) {
  return [this, asked](Outcome<> got) { got.ok() ? succeed(asked, Nothing{}) : fail(asked, got.fault); };
}

void Session::begin(const AskedPtr& asked, Deadline within) {
  _services.metadata.getattr(_capability.root, within, _strand, [this, answer = relay<meta::Attr>(asked)](Outcome<meta::Reply<meta::Attr>> got) {
    if (got.ok() && got.value.ok()) _begun = true;
    answer(std::move(got));
  });
}

void Session::list(const AskedPtr& asked, const Readdir& readdir, Deadline within) {
  meta::Answer<meta::DirPage> answer = relay<meta::DirPage>(asked);
  if (is_root(readdir.dir) && _capability.root.ino != meta::root_ino) {
    // What is above the client's root is not the client's to see.
    answer = [this, asked, answer = std::move(answer)](Outcome<meta::Reply<meta::DirPage>> got) {
      auto& entries = got.value.value.entries;
      const auto above = std::find_if(entries.begin(), entries.end(), [](const meta::DirEntry& entry) { return entry.name == ".."; });
      if (!got.ok() || !got.value.ok() || above == entries.end()) return answer(std::move(got));
      const auto more = left(asked);
      if (!more) return;
      const size_t place = static_cast<size_t>(above - entries.begin());
      _services.metadata.getattr(_capability.root, *more, _strand,
                                 [this, asked, page = std::move(got.value.value), place](Outcome<meta::Reply<meta::Attr>> root) mutable {
                                   if (!root.ok()) return fail(asked, root.fault);
                                   if (!root.value.ok()) return refuse(asked, root.value.error);
                                   page.entries[place].attr = root.value.value;
                                   succeed(asked, std::move(page));
                                 });
    };
  }
  _services.metadata.readdir(readdir.dir, readdir.after, readdir.max, within, _strand, std::move(answer));
}

void Session::read_piece(const AskedPtr& asked, const Get& get, Deadline within) {
  if (get.length == 0) return fail(asked, Fault::invalid);
  _services.metadata.extents(get.file, get.at, 1, within, _strand, [this, asked, &get](Outcome<meta::Reply<data::ExtentRange>> got) {
    if (!got.ok()) return fail(asked, got.fault);
    if (!got.value.ok()) return refuse(asked, got.value.error);
    const auto& extents = got.value.value.extents;
    const bool has = std::any_of(extents.begin(), extents.end(), [&get](const data::Extent& extent) {
      if (extent.piece.object != get.object || get.at < extent.offset) return false;
      const uint64_t skipped = get.at - extent.offset;
      return skipped < extent.length && get.length <= extent.length - skipped && get.offset == extent.piece_offset + skipped;
    });
    if (!has) return fail(asked, Fault::conflict);
    const auto more = left(asked);
    if (!more) return;
    _services.pieces.get({get.file.ino, get.file.generation, get.at}, get.object, get.offset, get.length, WorkClass::loader, *more, _strand,
                         [this, asked](Outcome<data::Bytes> bytes) {
                           if (!bytes.ok()) return fail(asked, bytes.fault);
                           succeed(asked, std::move(bytes.value));
                         });
  });
}

void Session::put_piece(const AskedPtr& asked, Put& put, Deadline within) {
  data::PieceRef piece{_services.hash.digest(put.bytes), {}, put.bytes.size()};
  _services.pieces.put(std::move(put.bytes), WorkClass::foreground, within, _strand, [this, asked, piece = std::move(piece)](Outcome<data::Bytes> got) mutable {
    if (!got.ok()) return fail(asked, got.fault);
    const auto more = left(asked);
    if (!more) return;
    piece.object = std::move(got.value);
    stage(asked, std::move(piece), *more);
  });
}

void Session::stage(const AskedPtr& asked, data::PieceRef piece, Deadline within) {
  const data::Bytes object = piece.object;
  Staged& now = _staged[object];
  now.piece = std::move(piece);
  ++now.staging;
  ++now.stages;
  const bool alone = now.unstaging == 0;
  _services.pins.stage(_id, object, within, _strand, [this, asked, object, alone, unstages = now.unstages](Outcome<> got) {
    Staged& staged = _staged.at(object);
    --staged.staging;
    if (got.ok()) {
      if (alone && staged.unstages == unstages) staged.usable = true;
      return succeed(asked, staged.piece);
    }
    // Refused, it is not held, unless by another stage or as it was.
    const bool not_held = got.fault == Fault::refused || got.fault == Fault::not_found;
    if (not_held && staged.stages == 1 && staged.unstaging == 0) _staged.erase(object);
    fail(asked, got.fault);
  });
}

void Session::unstage(const data::Bytes& object, Deadline within, Done done) {
  const auto it = _staged.find(object);
  if (it == _staged.end()) return done(Outcome<>::success());
  Staged& now = it->second;
  now.usable = false;
  ++now.unstaging;
  ++now.unstages;
  const bool alone = now.staging == 0;
  _services.pins.unstage(_id, object, within, _strand, [this, object, alone, stages = now.stages, done = std::move(done)](Outcome<> got) {
    Staged& staged = _staged.at(object);
    --staged.unstaging;
    if (got.ok() && alone && staged.stages == stages && staged.unstaging == 0) _staged.erase(object);
    done(std::move(got));
  });
}

bool Session::staged(const data::PieceRef& piece) const {
  const auto it = _staged.find(piece.object);
  return it != _staged.end() && it->second.usable && it->second.piece == piece;
}

void Session::take_lock(const AskedPtr& asked, const TakeLock& take, Deadline within) {
  Done done = [this, asked, holder = take.want.holder](Outcome<> got) {
    if (!got.ok()) return fail(asked, got.fault);
    // Should that lease have ended by now and another begun, the register has nothing of the holder under
    // the one named, and a takeover by this proof finds nothing.
    _services.lease(_strand, [this, asked, holder](Outcome<lock::LeaseId> lease) {
      if (!lease.ok()) return fail(asked, lease.fault);
      succeed(asked, _services.handles.prove(_capability.id, *_token, holder, lease.value));
    });
  };
  switch (take.waits) {
    case Waits::no:
      return _services.locks.try_lock(take.want, within, _strand, std::move(done));
    case Waits::until_deadline:
      return _services.locks.lock_by(take.want, within, _strand, std::move(done));
    case Waits::for_ever: {
      Wait& wait = _waits.at(asked->request.number);
      if (wait.interrupted) return fail(asked, Fault::cancelled);
      wait.ticket = _services.locks.lock(take.want, _strand, std::move(done));
      return;
    }
  }
}

void Session::take_over(const AskedPtr& asked, const TakeOver& over, Deadline within) {
  _services.take_over(over, within, _strand, [this, asked, holder = over.holder](Outcome<lock::RegisterLocks::Moved> got) {
    if (!got.ok()) return fail(asked, got.fault);
    succeed(asked, TakenOver{_services.handles.prove(_capability.id, *_token, holder, got.value.lease), std::move(got.value.ranges)});
  });
}

void Session::interrupt(uint64_t request) {
  const auto it = _waits.find(request);
  if (it == _waits.end()) return;
  it->second.interrupted = true;
  if (it->second.ticket) _services.locks.interrupt(*it->second.ticket);
}

void Session::finish(Deadline deadline, Done done) {
  _ended = true;
  for (auto& [request, wait] : _waits) {
    wait.interrupted = true;
    if (wait.ticket) _services.locks.interrupt(*wait.ticket);
  }
  const TimePoint due = _services.time.now() + deadline;
  _ends.push_back([this, due, done = std::move(done)] {
    clear(due, [this, done](Outcome<> got) {
      _clearing = false;
      done(std::move(got));
      settle_ends();
    });
  });
  settle_ends();
}

void Session::settle_ends() {
  if (_under_way > 0 || _clearing || _ends.empty()) return;
  _clearing = true;
  const Then next = std::move(_ends.front());
  _ends.pop_front();
  next();
}

void Session::clear(TimePoint due, Done done) {
  const auto within = std::chrono::duration_cast<Deadline>(due - _services.time.now());
  if (within <= Deadline::zero()) return done(Outcome<>::failure(Fault::timed_out, "the session's pieces and holds were not all let go in time"));
  if (_staged.empty()) {
    return _services.metadata.end_session(_id, within, _strand, [done = std::move(done)](Outcome<meta::Reply<>> got) {
      if (!got.ok()) return done(Outcome<>::from(got));
      done(got.value.ok() ? Outcome<>::success() : Outcome<>::failure(Fault::failed, meta::error_name(got.value.error)));
    });
  }
  const data::Bytes object = _staged.begin()->first;
  unstage(object, within, [this, due, done = std::move(done)](Outcome<> got) { got.ok() ? clear(due, done) : done(std::move(got)); });
}

}  // namespace ath::client
