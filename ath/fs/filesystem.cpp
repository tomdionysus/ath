//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "ath/fs/filesystem.h"

#include <algorithm>
#include <boost/asio/post.hpp>
#include <chrono>
#include <cstddef>
#include <span>
#include <stdexcept>
#include <utility>

#include "ath/meta/rules.h"

namespace ath::fs {

using dannan::contract::Fault;
using dannan::contract::Nothing;
using dannan::contract::Outcome;
using meta::Error;
using meta::Reply;

namespace {

template <typename T>
Outcome<Reply<T>> failed(Fault fault, std::string message) {
  return Outcome<Reply<T>>::failure(fault, std::move(message));
}

template <typename T>
Outcome<Reply<T>> refused(Error error) {
  return Outcome<Reply<T>>::success(Reply<T>::refusal(error));
}

template <typename T>
Outcome<Reply<T>> stopped() {
  return failed<T>(Fault::cancelled, "the filesystem is stopped");
}

template <typename T>
Outcome<Reply<T>> expired() {
  return failed<T>(Fault::timed_out, "the deadline passed");
}

// The same failure or refusal, as an answer of another type.
template <typename T, typename U>
Outcome<Reply<T>> carry(const Outcome<Reply<U>>& other) {
  if (!other.ok()) return Outcome<Reply<T>>::from(other);
  return refused<T>(other.value.error);
}

Outcome<Reply<Nothing>> succeeded() { return Outcome<Reply<Nothing>>::success(Reply<Nothing>::success()); }

template <typename T>
bool went_well(const Outcome<Reply<T>>& out) {
  return out.ok() && out.value.ok();
}

// Whether the cluster did not decide, so that the same call may be made again.
bool undecided(const Outcome<Reply<Nothing>>& out) { return out.fault == Fault::unavailable || out.fault == Fault::timed_out; }

// Whether bytes may not be laid by asking again: their first asking may have laid them, or others were
// laid there that their writer had not seen (M.36).
template <typename T>
bool refused_for_good(const Outcome<Reply<T>>& out) {
  return out.ok() && out.value.error == Error::io;
}

Outcome<Reply<Nothing>> lock_lost() { return failed<Nothing>(Fault::failed, "a lock taken through the file was lost"); }

// For a handle that fails until it is released.
Outcome<Reply<Nothing>> handle_lost() { return failed<Nothing>(Fault::failed, "a lock taken through the file, or the founding it was opened in, has gone"); }
Outcome<Reply<Nothing>> founded_again() { return failed<Nothing>(Fault::failed, "the cluster was founded again"); }

bool writes(const lock::Ranges& ranges) {
  return std::any_of(ranges.begin(), ranges.end(), [](const lock::Range& range) { return range.mode == lock::Mode::write; });
}

std::string hex(const data::Bytes& bytes) {
  static constexpr char digits[] = "0123456789abcdef";
  std::string out;
  out.reserve(bytes.size() * 2);
  for (const uint8_t byte : bytes) {
    out.push_back(digits[byte >> 4]);
    out.push_back(digits[byte & 15]);
  }
  return out;
}

// For an answer nobody waits for.
constexpr std::chrono::seconds aside{5};

}  // namespace

struct Filesystem::Round {
  struct Piece {
    uint64_t offset = 0;
    data::Bytes bytes;
  };
  meta::Ino ino = 0;
  // The earliest deadline among the round's waiters, so each is answered by its own: a waiter
  // that joins with an earlier one brings the round's in.
  Due due;
  meta::Caller writer;
  std::vector<Piece> pieces;
  size_t at = 0;
  // Only a write-back waits for it, so the first caller to join gives it that caller's deadline.
  bool by_age = false;
  // Its pieces are the write in doubt; what is buffered is taken once they are laid.
  bool repeats = false;
  // What had been seen before the piece at `at` was sent, and whether its answer was then lost.
  std::optional<meta::Seen> seen;
  bool unanswered = false;
  // Write locks that went while the round ran: it commits nothing more, and what it holds of these is
  // dropped at its end.
  lock::Ranges gone;
  // The cluster was founded again while it ran: its file is no longer kept, and its waiters were told.
  bool left_behind = false;
};

struct Filesystem::Spreading {
  // A run of the file's extents being asked after: where it ends, or none when the file ends in it.
  struct Page {
    std::optional<uint64_t> next;
    uint64_t resets = 0;
  };
  meta::InodeRef ref;
  uint64_t founding = 0;
  Due due;
  Ready ready;
  std::vector<data::LaidPiece> pieces;
  size_t at = 0;
  // Set while `pieces` are a page's.
  std::optional<Page> page;
};

struct Filesystem::Take {
  Handle handle = 0;
  LockAsk ask;
  bool waits = false;
  Ticket ticket = 0;
  Due due;
  Executor executor;
  Answer<Nothing> done;
  // The wait in lock::Locks, once asked for.
  std::optional<lock::Locks::Ticket> asked;
  bool interrupted = false;
};

template <typename T>
struct Filesystem::Naming {
  meta::InodeRef directory;
  std::string name;
  lock::Holder holder;
  bool locked = false;
  Due due;
  // Asks the engine for the change, answered on the strand.
  std::function<void(meta::InodeRef directory, Deadline rest, Answer<T> made)> change;
  Executor executor;
  Answer<T> done;

  lock::Place place() const { return {directory, name}; }
};

uint64_t Filesystem::Inode::appended() const noexcept {
  uint64_t bytes = tail.size();
  for (const AppendPiece& piece : appends) bytes += piece.bytes.size();
  return bytes;
}

Filesystem::Filesystem(Ports ports, const dannan::contract::TimeSource& time, dannan::contract::Schedule schedule, Executor strand, meta::SessionId session,
                       Limits limits, dannan::status::ScopedLogger log)
    : _metadata(ports.metadata),
      _pieces(ports.pieces),
      _hash(ports.hash),
      _cutter(ports.cutter),
      _pins(ports.pins),
      _locks(ports.locks),
      _time(time),
      _schedule(std::move(schedule)),
      _strand(std::move(strand)),
      _session(session),
      _limits(limits),
      _log(std::move(log)) {
  if (limits.dirty_age.count() <= 0) throw std::invalid_argument("dirty_age must be above zero");
  if (limits.dirty_retry_longest.count() <= 0) throw std::invalid_argument("dirty_retry_longest must be above zero");
  if (limits.write_back_call.count() <= 0) throw std::invalid_argument("write_back_call must be above zero");
}

template <typename T>
void Filesystem::answer(const Executor& executor, Answer<T> done, Outcome<Reply<T>> value) {
  dannan::contract::answer_now(executor, std::move(done), std::move(value));
}

Filesystem::Due Filesystem::due_in(Deadline deadline) const noexcept { return _time.now() + deadline; }

std::optional<Filesystem::Deadline> Filesystem::left(Due due) const noexcept {
  const auto now = _time.now();
  if (now >= due) return std::nullopt;
  const auto rest = std::chrono::duration_cast<Deadline>(due - now);
  if (rest.count() <= 0) return std::nullopt;
  return rest;
}

// The namespace, forwarded.

void Filesystem::getattr(meta::InodeRef ino, Deadline deadline, Executor executor, Answer<meta::Attr> done) {
  if (_stopped) return answer(executor, std::move(done), stopped<meta::Attr>());
  boost::asio::post(_strand, [this, ino, due = due_in(deadline), executor = std::move(executor), done = std::move(done)]() mutable {
    look_attr(ino, due, std::move(executor), std::move(done));
  });
}

void Filesystem::look_attr(meta::InodeRef ino, Due due, Executor executor, Answer<meta::Attr> done) {
  settle(ino.ino, due, [this, ino, due, executor = std::move(executor), done = std::move(done)](Outcome<Reply<Nothing>> settled) mutable {
    if (!settled.ok() || !settled.value.ok()) return answer(executor, std::move(done), carry<meta::Attr>(settled));
    const auto rest = left(due);
    if (!rest) return answer(executor, std::move(done), expired<meta::Attr>());
    // A range buffered now may be committed before the answer comes, and not be in it.
    const auto asked = _inodes.find(ino.ino);
    const uint64_t ranges_end = asked == _inodes.end() ? 0 : asked->second.ranges_end();
    _metadata.getattr(ino, *rest, _strand,
                      [this, ino, due, ranges_end, sent = append_sent(ino.ino), executor = std::move(executor),
                       done = std::move(done)](Outcome<Reply<meta::Attr>> out) mutable {
                        if (!out.ok() || !out.value.ok()) return answer(executor, std::move(done), std::move(out));
                        if (append_sent(ino.ino) != sent) return look_attr(ino, due, std::move(executor), std::move(done));
                        const auto it = _inodes.find(ino.ino);
                        if (it != _inodes.end()) {
                          it->second.size_seen = out.value.value.size;
                          out.value.value.size = std::max({out.value.value.size, ranges_end, it->second.ranges_end()}) + it->second.appended();
                        } else {
                          out.value.value.size = std::max(out.value.value.size, ranges_end);
                        }
                        answer(executor, std::move(done), std::move(out));
                      });
  });
}

uint64_t Filesystem::append_sent(meta::Ino ino) const {
  const auto it = _inodes.find(ino);
  return it == _inodes.end() ? 0 : it->second.append_sent;
}

void Filesystem::settle(meta::Ino ino, Due due, Ready ready) {
  const auto it = _inodes.find(ino);
  if (it != _inodes.end() && it->second.appending) {
    it->second.looks.emplace_back(due, std::move(ready));
    return;
  }
  if (it == _inodes.end() || !it->second.in_doubt) return ready(Outcome<Reply<Nothing>>::success(Reply<Nothing>::success()));
  // A flush asks for the append in doubt first. What else fails in it is not the look's concern.
  flush_inode(ino, due, [this, ino, due, ready = std::move(ready)](Outcome<Reply<Nothing>> flushed) mutable {
    const auto now = _inodes.find(ino);
    if (now != _inodes.end() && now->second.in_doubt && !now->second.appending && (!flushed.ok() || !flushed.value.ok())) return ready(std::move(flushed));
    settle(ino, due, std::move(ready));
  });
}

void Filesystem::lookup(meta::InodeRef parent, std::string name, Deadline deadline, Executor executor, Answer<meta::Attr> done) {
  if (_stopped) return answer(executor, std::move(done), stopped<meta::Attr>());
  _metadata.lookup(parent, std::move(name), deadline, std::move(executor), std::move(done));
}

void Filesystem::readdir(meta::InodeRef dir, uint64_t after, size_t max, Deadline deadline, Executor executor, Answer<meta::DirPage> done) {
  if (_stopped) return answer(executor, std::move(done), stopped<meta::DirPage>());
  if (_limits.relatime) return _metadata.readdir(dir, after, max, deadline, _strand, noting(dir, std::move(executor), std::move(done)));
  _metadata.readdir(dir, after, max, deadline, std::move(executor), std::move(done));
}

void Filesystem::readlink(meta::InodeRef ino, Deadline deadline, Executor executor, Answer<std::string> done) {
  if (_stopped) return answer(executor, std::move(done), stopped<std::string>());
  if (_limits.relatime) return _metadata.readlink(ino, deadline, _strand, noting(ino, std::move(executor), std::move(done)));
  _metadata.readlink(ino, deadline, std::move(executor), std::move(done));
}

template <typename T>
Filesystem::Answer<T> Filesystem::noting(meta::InodeRef ino, Executor executor, Answer<T> done) {
  return [this, ino, executor = std::move(executor), done = std::move(done)](Outcome<Reply<T>> out) mutable {
    const bool read = went_well(out);
    answer(executor, std::move(done), std::move(out));
    if (read) note_read(ino);
  };
}

void Filesystem::note_read(meta::InodeRef ino) {
  if (_stopped || _noting.size() >= _limits.notes || !_noting.insert(ino.ino).second) return;
  _metadata.note_read(ino, aside, _strand, [this, ino](Outcome<Reply<Nothing>>) { _noting.erase(ino.ino); });
}

void Filesystem::make(meta::InodeRef parent, std::string name, meta::NewNode node, meta::Caller caller, Deadline deadline, Executor executor,
                      Answer<meta::Attr> done, Decided decided) {
  if (_stopped) return answer(executor, std::move(done), stopped<meta::Attr>());
  // A name the engine refuses has no lock.
  if (decided == Decided::here || meta::check_name(name, meta::Limits{}) != Error::none) {
    return _metadata.make(parent, std::move(name), std::move(node), std::move(caller), deadline, std::move(executor), std::move(done));
  }
  auto naming = std::make_shared<Naming<meta::Attr>>();
  naming->directory = parent;
  naming->name = name;
  naming->due = due_in(deadline);
  naming->change = [this, name, node = std::move(node), caller = std::move(caller)](meta::InodeRef directory, Deadline rest, Answer<meta::Attr> made) {
    _metadata.make(directory, name, node, caller, rest, _strand, std::move(made));
  };
  naming->executor = std::move(executor);
  naming->done = std::move(done);
  boost::asio::post(_strand, [this, naming] { find_directory(naming); });
}

void Filesystem::link(meta::InodeRef ino, meta::InodeRef parent, std::string name, meta::Caller caller, Deadline deadline, Executor executor,
                      Answer<meta::Attr> done) {
  if (_stopped) return answer(executor, std::move(done), stopped<meta::Attr>());
  _metadata.link(ino, parent, std::move(name), std::move(caller), deadline, std::move(executor), std::move(done));
}

void Filesystem::unlink(meta::InodeRef parent, std::string name, meta::Caller caller, Deadline deadline, Executor executor, Answer<Nothing> done) {
  if (_stopped) return answer(executor, std::move(done), stopped<Nothing>());
  _metadata.unlink(parent, std::move(name), std::move(caller), deadline, std::move(executor), std::move(done));
}

void Filesystem::rmdir(meta::InodeRef parent, std::string name, meta::Caller caller, Deadline deadline, Executor executor, Answer<Nothing> done) {
  if (_stopped) return answer(executor, std::move(done), stopped<Nothing>());
  _metadata.rmdir(parent, std::move(name), std::move(caller), deadline, std::move(executor), std::move(done));
}

void Filesystem::rename(meta::InodeRef parent, std::string name, meta::InodeRef new_parent, std::string new_name, meta::RenameFlag flag, meta::Caller caller,
                        Deadline deadline, Executor executor, Answer<Nothing> done, Decided decided) {
  if (_stopped) return answer(executor, std::move(done), stopped<Nothing>());
  if (decided == Decided::here || meta::check_name(new_name, meta::Limits{}) != Error::none) {
    return _metadata.rename(parent, std::move(name), new_parent, std::move(new_name), flag, std::move(caller), deadline, std::move(executor), std::move(done));
  }
  auto naming = std::make_shared<Naming<Nothing>>();
  naming->directory = new_parent;
  naming->name = new_name;
  naming->due = due_in(deadline);
  naming->change = [this, parent, name = std::move(name), new_name, flag, caller = std::move(caller)](meta::InodeRef directory, Deadline rest,
                                                                                                      Answer<Nothing> made) {
    _metadata.rename(parent, name, directory, new_name, flag, caller, rest, _strand, std::move(made));
  };
  naming->executor = std::move(executor);
  naming->done = std::move(done);
  boost::asio::post(_strand, [this, naming] { find_directory(naming); });
}

template <typename T>
void Filesystem::find_directory(const std::shared_ptr<Naming<T>>& naming) {
  // Every node must name the lock alike, so the generation is never left unknown.
  if (naming->directory.generation != 0) return take_name(naming);
  const auto rest = left(naming->due);
  if (!rest) return end_naming(naming, expired<T>());
  _metadata.getattr(naming->directory, *rest, _strand, [this, naming](Outcome<Reply<meta::Attr>> found) {
    if (!went_well(found)) return end_naming(naming, carry<T>(found));
    naming->directory.generation = found.value.value.generation;
    take_name(naming);
  });
}

template <typename T>
void Filesystem::take_name(const std::shared_ptr<Naming<T>>& naming) {
  const auto rest = left(naming->due);
  if (!rest) return end_naming(naming, expired<T>());
  naming->holder = {lock::Kind::record, ++_namings};
  const lock::Want want{naming->place(), naming->holder, 0, {0, lock::last_byte, lock::Mode::write}};
  _locks.lock_by(want, *rest, _strand, [this, naming](Outcome<> granted) {
    if (!granted.ok()) return end_naming(naming, failed<T>(granted.fault, granted.message));
    naming->locked = true;
    change_name(naming);
  });
}

template <typename T>
void Filesystem::change_name(const std::shared_ptr<Naming<T>>& naming) {
  if (_stopped) return end_naming(naming, stopped<T>());
  const auto rest = left(naming->due);
  if (!rest) return end_naming(naming, expired<T>());
  naming->change(naming->directory, *rest, [this, naming](Outcome<Reply<T>> made) {
    if (!went_well(made)) return end_naming(naming, std::move(made));
    confirm_name(naming, std::move(made));
  });
}

template <typename T>
void Filesystem::confirm_name(const std::shared_ptr<Naming<T>>& naming, Outcome<Reply<T>> made) {
  const auto rest = left(naming->due);
  if (!rest) return end_naming(naming, expired<T>());
  _locks.confirm(naming->place(), naming->holder, *rest, _strand, [this, naming, made = std::move(made)](Outcome<> confirmed) mutable {
    if (confirmed.ok()) return end_naming(naming, std::move(made));
    // The name was made here, so nothing may read this as a call that changed nothing.
    const Fault fault = confirmed.fault == Fault::timed_out ? Fault::timed_out : Fault::failed;
    _log.warn("the name made in directory " + std::to_string(naming->directory.ino) + " could not be confirmed: " + confirmed.message);
    end_naming(naming, failed<T>(fault, confirmed.message));
  });
}

template <typename T>
void Filesystem::end_naming(const std::shared_ptr<Naming<T>>& naming, Outcome<Reply<T>> out) {
  answer(naming->executor, std::move(naming->done), std::move(out));
  if (naming->locked) _locks.forget(naming->place(), naming->holder, aside, _strand, [](Outcome<>) {});
}

void Filesystem::getxattr(meta::InodeRef ino, std::string name, meta::Caller caller, Deadline deadline, Executor executor, Answer<data::Bytes> done) {
  if (_stopped) return answer(executor, std::move(done), stopped<data::Bytes>());
  _metadata.getxattr(ino, std::move(name), std::move(caller), deadline, std::move(executor), std::move(done));
}

void Filesystem::listxattr(meta::InodeRef ino, meta::Caller caller, Deadline deadline, Executor executor, Answer<std::vector<std::string>> done) {
  if (_stopped) return answer(executor, std::move(done), stopped<std::vector<std::string>>());
  _metadata.listxattr(ino, std::move(caller), deadline, std::move(executor), std::move(done));
}

void Filesystem::setxattr(meta::InodeRef ino, std::string name, data::Bytes value, meta::XattrFlag flag, meta::Caller caller, Deadline deadline,
                          Executor executor, Answer<Nothing> done) {
  if (_stopped) return answer(executor, std::move(done), stopped<Nothing>());
  _metadata.setxattr(ino, std::move(name), std::move(value), flag, std::move(caller), deadline, std::move(executor), std::move(done));
}

void Filesystem::removexattr(meta::InodeRef ino, std::string name, meta::Caller caller, Deadline deadline, Executor executor, Answer<Nothing> done) {
  if (_stopped) return answer(executor, std::move(done), stopped<Nothing>());
  _metadata.removexattr(ino, std::move(name), std::move(caller), deadline, std::move(executor), std::move(done));
}

void Filesystem::statfs(Deadline deadline, Executor executor, Answer<meta::StatFs> done) {
  if (_stopped) return answer(executor, std::move(done), stopped<meta::StatFs>());
  _metadata.statfs(deadline, std::move(executor), std::move(done));
}

void Filesystem::hold(meta::InodeRef ino, Deadline deadline, Executor executor, Answer<Nothing> done) {
  if (_stopped) return answer(executor, std::move(done), stopped<Nothing>());
  _metadata.hold(ino, _session, deadline, std::move(executor), std::move(done));
}

void Filesystem::let_go(meta::InodeRef ino, Deadline deadline, Executor executor, Answer<Nothing> done) {
  if (_stopped) return answer(executor, std::move(done), stopped<Nothing>());
  _metadata.release(ino, _session, deadline, std::move(executor), std::move(done));
}

// Size changes and punches: the file's buffer is committed first, so the change lands after every
// write made before it.

void Filesystem::setattr(meta::InodeRef ino, meta::SetAttr set, meta::Caller caller, Deadline deadline, Executor executor, Answer<meta::Attr> done) {
  if (_stopped) return answer(executor, std::move(done), stopped<meta::Attr>());
  if (!set.size) return _metadata.setattr(ino, std::move(set), std::move(caller), deadline, std::move(executor), std::move(done));
  boost::asio::post(_strand,
                    [this, ino, set = std::move(set), caller = std::move(caller), due = due_in(deadline), executor = std::move(executor),
                     done = std::move(done)]() mutable { size_change(ino, std::move(set), std::move(caller), due, std::move(executor), std::move(done)); });
}

void Filesystem::size_change(meta::InodeRef ino, meta::SetAttr set, meta::Caller caller, Due due, Executor executor, Answer<meta::Attr> done) {
  flush_inode(ino.ino, due,
              [this, ino, set = std::move(set), caller = std::move(caller), due, executor = std::move(executor),
               done = std::move(done)](Outcome<Reply<Nothing>> flushed) mutable {
                if (!flushed.ok() || !flushed.value.ok()) return answer(executor, std::move(done), carry<meta::Attr>(flushed));
                const auto rest = left(due);
                if (!rest) return answer(executor, std::move(done), expired<meta::Attr>());
                const auto it = _inodes.find(ino.ino);
                if (it != _inodes.end()) {
                  const uint64_t before = it->second.dirty.bytes();
                  it->second.dirty.truncate(*set.size);
                  _dirty -= before - it->second.dirty.bytes();
                }
                _metadata.setattr(ino, std::move(set), std::move(caller), *rest, std::move(executor), std::move(done));
              });
}

void Filesystem::punch(meta::InodeRef ino, uint64_t offset, uint64_t length, meta::Caller caller, Deadline deadline, Executor executor,
                       Answer<meta::Attr> done) {
  if (_stopped) return answer(executor, std::move(done), stopped<meta::Attr>());
  boost::asio::post(_strand, [this, ino, offset, length, caller = std::move(caller), due = due_in(deadline), executor = std::move(executor),
                              done = std::move(done)]() mutable {
    flush_inode(ino.ino, due,
                [this, ino, offset, length, caller = std::move(caller), due, executor = std::move(executor),
                 done = std::move(done)](Outcome<Reply<Nothing>> flushed) mutable {
                  if (!flushed.ok() || !flushed.value.ok()) return answer(executor, std::move(done), carry<meta::Attr>(flushed));
                  const auto rest = left(due);
                  if (!rest) return answer(executor, std::move(done), expired<meta::Attr>());
                  const auto it = _inodes.find(ino.ino);
                  if (it != _inodes.end()) {
                    const uint64_t before = it->second.dirty.bytes();
                    it->second.dirty.drop(offset, length);
                    _dirty -= before - it->second.dirty.bytes();
                  }
                  _metadata.punch(ino, offset, length, std::move(caller), *rest, std::move(executor), std::move(done));
                });
  });
}

// Open files.

void Filesystem::open(meta::InodeRef ino, OpenFlags flags, meta::Caller caller, Deadline deadline, Executor executor, Answer<Handle> done) {
  if (_stopped) return answer(executor, std::move(done), stopped<Handle>());
  const Due due = due_in(deadline);
  boost::asio::post(_strand, [this, ino, flags, caller = std::move(caller), due, executor = std::move(executor), done = std::move(done)]() mutable {
    if (_open.size() >= _limits.handles) return answer(executor, std::move(done), refused<Handle>(Error::too_many_files));
    const auto rest = left(due);
    if (!rest) return answer(executor, std::move(done), expired<Handle>());
    _metadata.getattr(ino, *rest, _strand,
                      [this, ino, flags, founding = _founding, caller = std::move(caller), due, executor = std::move(executor),
                       done = std::move(done)](Outcome<Reply<meta::Attr>> attr) mutable {
                        if (!attr.ok() || !attr.value.ok()) return answer(executor, std::move(done), carry<Handle>(attr));
                        if (attr.value.value.type == meta::Type::directory) return answer(executor, std::move(done), refused<Handle>(Error::is_directory));
                        if (attr.value.value.type != meta::Type::regular) return answer(executor, std::move(done), refused<Handle>(Error::invalid));
                        const meta::Generation generation = attr.value.value.generation;
                        const auto to_hold = left(due);
                        if (!to_hold) return answer(executor, std::move(done), expired<Handle>());
                        _metadata.hold(ino, _session, *to_hold, _strand,
                                       [this, ino, generation, size = attr.value.value.size, flags, founding, caller = std::move(caller), due,
                                        executor = std::move(executor), done = std::move(done)](Outcome<Reply<Nothing>> held) mutable {
                                         if (!held.ok() || !held.value.ok()) return answer(executor, std::move(done), carry<Handle>(held));
                                         if (_stopped || founding != _founding || _open.size() >= _limits.handles) {
                                           _metadata.release(ino, _session, std::chrono::seconds(5), _strand, [](Outcome<Reply<Nothing>>) {});
                                           if (!_stopped && founding != _founding) return answer(executor, std::move(done), carry<Handle>(founded_again()));
                                           return answer(executor, std::move(done), _stopped ? stopped<Handle>() : refused<Handle>(Error::too_many_files));
                                         }
                                         const Handle handle = _next_handle++;
                                         _open.emplace(handle, Open{ino.ino, generation, _founding, flags, caller, {}});
                                         Inode& inode = _inodes[ino.ino];
                                         if (inode.handles == 0 && !inode.busy && inode.buffered() == 0) inode.generation = generation;
                                         inode.size_seen = size;
                                         ++inode.handles;
                                         if (_limits.level == Level::spread) {
                                           const meta::InodeRef opened{ino.ino, generation};
                                           owed_of(opened, size == 0);
                                           trim_owed(opened);
                                         }
                                         if (!(flags.truncate && flags.write))
                                           return answer(executor, std::move(done), Outcome<Reply<Handle>>::success(Reply<Handle>::success(handle)));
                                         meta::SetAttr zero;
                                         zero.size = 0;
                                         size_change(
                                             meta::InodeRef{ino.ino, generation}, zero, caller, due, _strand,
                                             [this, handle, executor = std::move(executor), done = std::move(done)](Outcome<Reply<meta::Attr>> cut) mutable {
                                               if (cut.ok() && cut.value.ok())
                                                 return answer(executor, std::move(done), Outcome<Reply<Handle>>::success(Reply<Handle>::success(handle)));
                                               // The open fails as a whole: the file is let go again.
                                               release(handle, std::chrono::seconds(5), _strand, [](Outcome<Reply<Nothing>>) {});
                                               answer(executor, std::move(done), carry<Handle>(cut));
                                             });
                                       });
                      });
  });
}

void Filesystem::read(Handle handle, uint64_t offset, uint64_t length, Deadline deadline, Executor executor, Answer<data::Bytes> done) {
  if (_stopped) return answer(executor, std::move(done), stopped<data::Bytes>());
  const Due due = due_in(deadline);
  boost::asio::post(_strand, [this, handle, offset, length, due, executor = std::move(executor), done = std::move(done)]() mutable {
    const auto open = _open.find(handle);
    if (open == _open.end() || !open->second.flags.read) return answer(executor, std::move(done), refused<data::Bytes>(Error::bad_handle));
    const meta::InodeRef ref = open->second.ref();
    if (_limits.relatime && length > 0 && !open->second.flags.noatime) {
      done = noting(ref, std::move(executor), std::move(done));
      executor = _strand;
    }
    length = std::min(length, _limits.read_max);
    if (offset >= data::max_file_size) length = 0;
    length = std::min(length, data::max_file_size - std::min(offset, data::max_file_size));
    stand(handle, due, [this, ref, offset, length, due, executor = std::move(executor), done = std::move(done)](Outcome<Reply<Nothing>> stands) mutable {
      if (!went_well(stands)) return answer(executor, std::move(done), carry<data::Bytes>(stands));
      read_parts(ref, _founding, offset, length, {}, {}, due, std::move(executor), std::move(done));
    });
  });
}

void Filesystem::seek(Handle handle, uint64_t offset, meta::Seek what, Deadline deadline, Executor executor, Answer<uint64_t> done) {
  if (_stopped) return answer(executor, std::move(done), stopped<uint64_t>());
  const Due due = due_in(deadline);
  boost::asio::post(_strand, [this, handle, offset, what, due, executor = std::move(executor), done = std::move(done)]() mutable {
    const auto open = _open.find(handle);
    if (open == _open.end()) return answer(executor, std::move(done), refused<uint64_t>(Error::bad_handle));
    const meta::InodeRef ref = open->second.ref();
    stand(handle, due, [this, ref, offset, what, due, executor = std::move(executor), done = std::move(done)](Outcome<Reply<Nothing>> stands) mutable {
      if (!went_well(stands)) return answer(executor, std::move(done), carry<uint64_t>(stands));
      flush_inode(ref.ino, due,
                  [this, ref, founding = _founding, offset, what, due, executor = std::move(executor),
                   done = std::move(done)](Outcome<Reply<Nothing>> flushed) mutable {
                    if (!went_well(flushed)) return answer(executor, std::move(done), carry<uint64_t>(flushed));
                    seek_on(ref, founding, offset, offset, what, due, std::move(executor), std::move(done));
                  });
    });
  });
}

void Filesystem::seek_on(meta::InodeRef ref, uint64_t founding, uint64_t from, uint64_t at, meta::Seek what, Due due, Executor executor,
                         Answer<uint64_t> done) {
  if (_stopped) return answer(executor, std::move(done), stopped<uint64_t>());
  if (founding != _founding) return answer(executor, std::move(done), carry<uint64_t>(founded_again()));
  const auto rest = left(due);
  if (!rest) return answer(executor, std::move(done), expired<uint64_t>());
  _metadata.seek(ref, at, what, *rest, _strand,
                 [this, ref, founding, from, at, what, due, executor = std::move(executor), done = std::move(done)](Outcome<Reply<meta::Sought>> step) mutable {
                   // The file was cut below what was looked through, so its end, a hole, may lie there.
                   if (step.ok() && step.value.error == Error::no_address && at != from && what == meta::Seek::hole) {
                     return seek_on(ref, founding, from, from, what, due, std::move(executor), std::move(done));
                   }
                   if (!step.ok() || !step.value.ok()) return answer(executor, std::move(done), carry<uint64_t>(step));
                   const meta::Sought& reached = step.value.value;
                   if (reached.found) return answer(executor, std::move(done), Outcome<Reply<uint64_t>>::success(Reply<uint64_t>::success(reached.offset)));
                   // An engine's step always moves on; one that did not would be asked for ever.
                   if (reached.offset <= at) return answer(executor, std::move(done), refused<uint64_t>(Error::io));
                   seek_on(ref, founding, from, reached.offset, what, due, std::move(executor), std::move(done));
                 });
}

void Filesystem::read_parts(meta::InodeRef ref, uint64_t founding, uint64_t offset, uint64_t length, data::Bytes got, Missing missed, Due due,
                            Executor executor, Answer<data::Bytes> done) {
  if (_stopped) return answer(executor, std::move(done), stopped<data::Bytes>());
  if (founding != _founding) return answer(executor, std::move(done), carry<data::Bytes>(founded_again()));
  // A part's plan is one extents answer, one snapshot (POSIX read atomicity, M.23).
  const uint64_t part = std::min({length, _limits.io_max, meta::extents_range_max});
  settle(ref.ino, due,
         [this, ref, founding, offset, length, part, got = std::move(got), missed = std::move(missed), due, executor = std::move(executor),
          done = std::move(done)](Outcome<Reply<Nothing>> settled) mutable {
           if (settled.ok() && settled.value.ok())
             return read_part(ref, founding, offset, length, part, std::move(got), std::move(missed), due, std::move(executor), std::move(done));
           // After others read, what was read, as below.
           if (got.empty()) return answer(executor, std::move(done), carry<data::Bytes>(settled));
           answer(executor, std::move(done), Outcome<Reply<data::Bytes>>::success(Reply<data::Bytes>::success(std::move(got))));
         });
}

void Filesystem::read_part(meta::InodeRef ref, uint64_t founding, uint64_t offset, uint64_t length, uint64_t part, data::Bytes got, Missing missed, Due due,
                           Executor executor, Answer<data::Bytes> done) {
  // What this session has written is taken now: the part sees every write answered before it.
  WriteBuffer flushing;
  WriteBuffer dirty;
  uint64_t buffered_end = 0;
  uint64_t appended = 0;
  const auto it = _inodes.find(ref.ino);
  if (it != _inodes.end()) {
    flushing = it->second.flushing.slice(offset, part);
    dirty = it->second.dirty.slice(offset, part);
    buffered_end = it->second.ranges_end();
    appended = it->second.appended();
  }
  const auto rest = left(due);
  if (!rest) return answer(executor, std::move(done), expired<data::Bytes>());
  _metadata.extents(ref, offset, part, *rest, _strand,
                    [this, ref, founding, offset, length, part, got = std::move(got), missed = std::move(missed), flushing = std::move(flushing),
                     dirty = std::move(dirty), buffered_end, appended, due, sent = append_sent(ref.ino), executor = std::move(executor),
                     done = std::move(done)](Outcome<Reply<data::ExtentRange>> map) mutable {
                      if (!map.ok() || !map.value.ok()) return answer(executor, std::move(done), carry<data::Bytes>(map));
                      if (founding != _founding) return answer(executor, std::move(done), carry<data::Bytes>(founded_again()));
                      // An append sent since may be in the plan or not: plan again.
                      if (append_sent(ref.ino) != sent)
                        return read_parts(ref, founding, offset, length, std::move(got), std::move(missed), due, std::move(executor), std::move(done));
                      // The appends stand at the end, after the ranges buffered. Those made since the part was
                      // asked for are left out: they may follow a range it does not have.
                      if (const auto now = _inodes.find(ref.ino); now != _inodes.end()) {
                        uint64_t at = std::max(map.value.value.size, buffered_end);
                        const auto lay = [&](const data::Bytes& bytes) {
                          const uint64_t length_laid = std::min<uint64_t>(bytes.size(), appended);
                          const uint64_t from = std::max(at, offset);
                          const uint64_t to = std::min(at + length_laid, offset + part);
                          if (from < to) dirty.add(from, std::span(bytes).subspan(from - at, to - from));
                          at += length_laid;
                          appended -= length_laid;
                        };
                        for (const AppendPiece& piece : now->second.appends) lay(piece.bytes);
                        lay(now->second.tail);
                        buffered_end = std::max(buffered_end, at);
                      }
                      // The part answers on the strand; the caller is answered on its own executor.
                      const auto missing = std::make_shared<Missing>();
                      read_planned(
                          ref, map.value.value, offset, part, std::move(flushing), std::move(dirty), buffered_end, missing, due, _strand,
                          [this, ref, founding, offset, length, part, got = std::move(got), missed = std::move(missed), missing, due,
                           executor = std::move(executor), done = std::move(done)](Outcome<Reply<data::Bytes>> read) mutable {
                            // A piece found missing by an earlier plan and by this one, which still names it, is gone.
                            bool gone = false;
                            for (const auto& [object, at] : *missing) {
                              if (missed.count(object) == 0) continue;
                              gone = true;
                              tell_gone(ref, at, object);
                            }
                            if (gone) {
                              read = refused<data::Bytes>(Error::io);
                            } else if (read.fault == Fault::conflict || read.fault == Fault::not_found) {
                              // The extents planned from were replaced since, or may have been: plan the part again.
                              missed.merge(*missing);
                              if (left(due))
                                return read_parts(ref, founding, offset, length, std::move(got), std::move(missed), due, std::move(executor), std::move(done));
                              read = expired<data::Bytes>();
                            }
                            // A part that fails after others read answers what was read, as read(2) does.
                            if (!read.ok() || !read.value.ok()) {
                              if (got.empty()) return answer(executor, std::move(done), std::move(read));
                              return answer(executor, std::move(done), Outcome<Reply<data::Bytes>>::success(Reply<data::Bytes>::success(std::move(got))));
                            }
                            const data::Bytes& bytes = read.value.value;
                            const bool whole = bytes.size() == part;
                            if (got.empty() && (!whole || part == length)) return answer(executor, std::move(done), std::move(read));
                            got.insert(got.end(), bytes.begin(), bytes.end());
                            // A short part is the end of the file.
                            if (!whole || part == length)
                              return answer(executor, std::move(done), Outcome<Reply<data::Bytes>>::success(Reply<data::Bytes>::success(std::move(got))));
                            read_parts(ref, founding, offset + part, length - part, std::move(got), {}, due, std::move(executor), std::move(done));
                          });
                    });
}

void Filesystem::read_planned(meta::InodeRef ref, const data::ExtentRange& map, uint64_t offset, uint64_t length, WriteBuffer flushing, WriteBuffer dirty,
                              uint64_t buffered_end, std::shared_ptr<Missing> missing, Due due, Executor executor, Answer<data::Bytes> done) {
  const uint64_t size = std::max(map.size, buffered_end);
  if (offset >= size || length == 0) return answer(executor, std::move(done), Outcome<Reply<data::Bytes>>::success(Reply<data::Bytes>::success({})));
  length = std::min(length, size - offset);
  struct Gather {
    data::Bytes out;
    WriteBuffer flushing;
    WriteBuffer dirty;
    size_t pending = 1;
    Outcome<data::Bytes> first = Outcome<data::Bytes>::success({});
    Executor executor;
    Answer<data::Bytes> done;
  };
  auto gather = std::make_shared<Gather>();
  // Holes and what lies past the committed size read as zeros.
  gather->out.assign(length, 0);
  gather->flushing = std::move(flushing);
  gather->dirty = std::move(dirty);
  gather->executor = std::move(executor);
  gather->done = std::move(done);
  const auto finish = [this, offset](const std::shared_ptr<Gather>& g) {
    if (--g->pending != 0) return;
    if (!g->first.ok())
      return answer(g->executor, std::move(g->done), Outcome<Reply<data::Bytes>>::failure(g->first.fault, "reading a piece: " + g->first.message));
    // Older first: the flush under way, then what was written since.
    g->flushing.overlay(offset, g->out);
    g->dirty.overlay(offset, g->out);
    answer(g->executor, std::move(g->done), Outcome<Reply<data::Bytes>>::success(Reply<data::Bytes>::success(std::move(g->out))));
  };
  const auto rest = left(due);
  for (const data::Segment& segment : map.read(offset, length)) {
    if (segment.hole()) continue;
    if (!rest) {
      gather->first = Outcome<data::Bytes>::failure(Fault::timed_out, "the deadline passed");
      break;
    }
    ++gather->pending;
    // Decision 15: a cold fetch is loader work, waited on with the request's deadline.
    _pieces.get({ref.ino, ref.generation, segment.offset}, segment.piece->object, segment.piece_offset, segment.length, dannan::sched::WorkClass::loader, *rest,
                _strand,
                [gather, finish, missing, from = segment.offset, object = segment.piece->object, at = segment.offset - offset](Outcome<data::Bytes> got) {
                  if (!got.ok()) {
                    // A missing piece is told of before any other failure: it alone may be for good.
                    const bool lost = got.fault == Fault::not_found;
                    if (lost) missing->emplace(object, from);
                    if (gather->first.ok() || (lost && gather->first.fault != Fault::not_found)) gather->first = std::move(got);
                  } else if (got.value.size() <= gather->out.size() - at) {
                    std::copy(got.value.begin(), got.value.end(), gather->out.begin() + static_cast<std::ptrdiff_t>(at));
                  } else if (gather->first.ok()) {
                    gather->first = Outcome<data::Bytes>::failure(Fault::invalid, "a piece answered more bytes than asked");
                  }
                  finish(gather);
                });
  }
  finish(gather);
}

void Filesystem::tell_gone(meta::InodeRef ref, uint64_t offset, const data::Bytes& object) {
  const std::string what = "inode " + std::to_string(ref.ino) + " generation " + std::to_string(ref.generation) + " names object " + hex(object);
  if (_gone.count(what) != 0) return;
  // Forgetting tells of a piece again, no more.
  if (_gone.size() >= _limits.gone) _gone.clear();
  _gone.insert(what);
  _log.error("a piece is gone: " + what + " at offset " + std::to_string(offset) + ", and no node holds it; reading it fails, and the rest of the file stays");
}

void Filesystem::write(Handle handle, uint64_t offset, data::Bytes bytes, Deadline deadline, Executor executor, Answer<uint64_t> done) {
  if (_stopped) return answer(executor, std::move(done), stopped<uint64_t>());
  const Due due = due_in(deadline);
  boost::asio::post(_strand, [this, handle, offset, bytes = std::move(bytes), due, executor = std::move(executor), done = std::move(done)]() mutable {
    const auto open = _open.find(handle);
    if (open == _open.end() || !open->second.flags.write) return answer(executor, std::move(done), refused<uint64_t>(Error::bad_handle));
    if (bytes.size() > _limits.io_max) return answer(executor, std::move(done), refused<uint64_t>(Error::invalid));
    stand(
        handle, due,
        [this, handle, offset, bytes = std::move(bytes), due, executor = std::move(executor), done = std::move(done)](Outcome<Reply<Nothing>> stands) mutable {
          if (!went_well(stands)) return answer(executor, std::move(done), carry<uint64_t>(stands));
          const Open& file = _open.at(handle);
          if (!file.flags.append) return write_when_room(handle, offset, std::move(bytes), due, std::move(executor), std::move(done));
          // D.4: the engine says where the end is when the bytes are committed. They must fit after the end
          // last seen; when they do not, it may have come down since, so the file is looked at.
          const Inode& inode = _inodes[file.ino];
          const uint64_t end = std::max(inode.size_seen, inode.ranges_end()) + inode.appended();
          if (end <= data::max_file_size && bytes.size() <= data::max_file_size - end)
            return write_when_room(handle, std::nullopt, std::move(bytes), due, std::move(executor), std::move(done));
          look_attr(
              file.ref(), due, _strand,
              [this, handle, bytes = std::move(bytes), due, executor = std::move(executor), done = std::move(done)](Outcome<Reply<meta::Attr>> attr) mutable {
                if (!attr.ok() || !attr.value.ok()) return answer(executor, std::move(done), carry<uint64_t>(attr));
                if (attr.value.value.size > data::max_file_size || bytes.size() > data::max_file_size - attr.value.value.size)
                  return answer(executor, std::move(done), refused<uint64_t>(Error::file_too_big));
                write_when_room(handle, std::nullopt, std::move(bytes), due, std::move(executor), std::move(done));
              });
        });
  });
}

void Filesystem::write_when_room(Handle handle, std::optional<uint64_t> offset, data::Bytes bytes, Due due, Executor executor, Answer<uint64_t> done) {
  const auto open = _open.find(handle);
  if (open == _open.end()) return answer(executor, std::move(done), refused<uint64_t>(Error::bad_handle));
  // Lost while the write waited for room.
  if (open->second.lost) return answer(executor, std::move(done), carry<uint64_t>(handle_lost()));
  if (offset && (*offset > data::max_file_size || bytes.size() > data::max_file_size - *offset))
    return answer(executor, std::move(done), refused<uint64_t>(Error::file_too_big));
  // A write at an offset may lie over bytes appended before it, whose place is known once committed.
  const bool over_appends = offset && _inodes[open->second.ino].appended() != 0;
  // With nothing buffered there is nothing to wait for, whatever the bound.
  const bool room = _dirty == 0 || _dirty + bytes.size() <= _limits.dirty_bytes;
  if (room && !over_appends) return place(open->second, offset, bytes, std::move(executor), std::move(done));
  if (!left(due)) return answer(executor, std::move(done), expired<uint64_t>());
  auto again = [this, handle, offset, bytes = std::move(bytes), due, executor = std::move(executor),
                done = std::move(done)](Outcome<Reply<Nothing>> flushed) mutable {
    if (!flushed.ok() || !flushed.value.ok()) return answer(executor, std::move(done), carry<uint64_t>(flushed));
    write_when_room(handle, offset, std::move(bytes), due, std::move(executor), std::move(done));
  };
  if (!room) return flush_all(due, std::move(again));
  flush_inode(open->second.ino, due, std::move(again));
}

void Filesystem::place(Open& open, std::optional<uint64_t> offset, const data::Bytes& bytes, Executor executor, Answer<uint64_t> done) {
  Inode& inode = _inodes[open.ino];
  // One left from bytes since dropped, as by a truncation, is not these bytes'.
  if (!inode.write_back_at || inode.buffered() == 0) inode.write_back_at = due_in(_limits.dirty_age);
  const uint64_t taken = bytes.size();
  const uint64_t before = inode.dirty.bytes();
  if (offset) {
    inode.dirty.add(*offset, bytes);
    _dirty = _dirty + inode.dirty.bytes() - before;
  } else {
    inode.tail.insert(inode.tail.end(), bytes.begin(), bytes.end());
    _dirty += taken;
  }
  inode.writer = open.caller;
  set_timer();
  answer(executor, std::move(done), Outcome<Reply<uint64_t>>::success(Reply<uint64_t>::success(taken)));
}

void Filesystem::flush(Handle handle, Deadline deadline, Executor executor, Answer<Nothing> done) {
  if (_stopped) return answer(executor, std::move(done), stopped<Nothing>());
  const Due due = due_in(deadline);
  boost::asio::post(_strand, [this, handle, due, executor = std::move(executor), done = std::move(done)]() mutable {
    const auto open = _open.find(handle);
    if (open == _open.end()) return answer(executor, std::move(done), refused<Nothing>(Error::bad_handle));
    const meta::InodeRef ref = open->second.ref();
    auto finish = [this, handle, executor = std::move(executor), done = std::move(done)](Outcome<Reply<Nothing>> out) mutable {
      answer(executor, std::move(done), told(handle, std::move(out)));
    };
    stand(handle, due, [this, handle, ref, due, finish = std::move(finish)](Outcome<Reply<Nothing>> stands) mutable {
      if (!went_well(stands)) return finish(std::move(stands));
      flush_inode(ref.ino, due, [this, handle, ref, due, finish = std::move(finish)](Outcome<Reply<Nothing>> flushed) mutable {
        if (!went_well(flushed)) return finish(std::move(flushed));
        spread(ref, due, [this, handle, ref, due, finish = std::move(finish)](Outcome<Reply<Nothing>> out) mutable {
          const auto inode = _inodes.find(ref.ino);
          const bool locked = inode != _inodes.end() &&
                              std::any_of(inode->second.locks.begin(), inode->second.locks.end(), [](const auto& held) { return writes(held.second); });
          if (!went_well(out) || !locked) return finish(std::move(out));
          const auto rest = left(due);
          if (!rest) return finish(expired<Nothing>());
          _locks.record(ref, *rest, _strand, [this, handle, due, finish = std::move(finish)](Outcome<> recorded) mutable {
            if (!recorded.ok()) return finish(failed<Nothing>(recorded.fault, recorded.message));
            // A lock lost meanwhile was not recorded.
            stand(handle, due, std::move(finish));
          });
        });
      });
    });
  });
}

void Filesystem::close(Handle handle, lock::Holder holder, Deadline deadline, Executor executor, Answer<Nothing> done) {
  if (_stopped) return answer(executor, std::move(done), stopped<Nothing>());
  const Due due = due_in(deadline);
  boost::asio::post(_strand, [this, handle, holder, due, executor = std::move(executor), done = std::move(done)]() mutable {
    const auto open = _open.find(handle);
    if (open == _open.end()) return answer(executor, std::move(done), refused<Nothing>(Error::bad_handle));
    // Nothing is left of what it wrote, nor of its locks.
    if (open->second.founding != _founding) return answer(executor, std::move(done), handle_lost());
    const meta::InodeRef ref = open->second.ref();
    const LockKey key{_founding, ref.generation, holder};
    auto finish = [this, handle, executor = std::move(executor), done = std::move(done)](Outcome<Reply<Nothing>> out) mutable {
      answer(executor, std::move(done), told(handle, std::move(out)));
    };
    // Known first, since the holder is forgotten below: its other descriptors must still learn of a loss.
    check_locks(ref.ino, {key}, due, [this, ref, key, due, finish = std::move(finish)](Outcome<Reply<Nothing>> known) mutable {
      if (!went_well(known)) return finish(std::move(known));
      flush_inode(ref.ino, due, [this, ref, key, due, finish = std::move(finish)](Outcome<Reply<Nothing>> flushed) mutable {
        const auto inode = _inodes.find(ref.ino);
        if (undecided(flushed) || inode == _inodes.end()) return finish(std::move(flushed));
        const auto held = inode->second.locks.find(key);
        if (held == inode->second.locks.end()) return finish(std::move(flushed));
        if (!went_well(flushed)) drop_under(ref.ino, lock::Ranges(held->second));
        _locks.forget(ref, key.holder, left(due).value_or(Deadline{1}), _strand,
                      [this, ref, key, flushed = std::move(flushed), finish = std::move(finish)](Outcome<> gone) mutable {
                        // Past its deadline it is still given up, as soon as it can be.
                        clear_holder(ref.ino, key);
                        if (!went_well(flushed) || gone.ok()) return finish(std::move(flushed));
                        finish(failed<Nothing>(gone.fault, gone.message));
                      });
      });
    });
  });
}

void Filesystem::release(Handle handle, Deadline deadline, Executor executor, Answer<Nothing> done) {
  const Due due = due_in(deadline);
  boost::asio::post(_strand, [this, handle, due, executor = std::move(executor), done = std::move(done)]() mutable {
    const auto open = _open.find(handle);
    if (open == _open.end()) return answer(executor, std::move(done), refused<Nothing>(Error::bad_handle));
    const meta::InodeRef ref = open->second.ref();
    const meta::Ino ino = ref.ino;
    const std::set<lock::Holder> holders = std::move(open->second.holders);
    const uint64_t founding = open->second.founding;
    _open.erase(open);
    // Of an earlier founding only its hold is left, which the engine counts.
    if (founding != _founding) return _metadata.release(ino, _session, left(due).value_or(Deadline{1}), std::move(executor), std::move(done));
    --_inodes[ino].handles;
    flush_inode(
        ino, due, [this, ino, ref, founding, holders, due, executor = std::move(executor), done = std::move(done)](Outcome<Reply<Nothing>> flushed) mutable {
          for (const lock::Holder& holder : holders) {
            const LockKey key{founding, ref.generation, holder};
            const auto inode = _inodes.find(ino);
            if (inode == _inodes.end()) break;
            const auto held = inode->second.locks.find(key);
            if (held == inode->second.locks.end()) continue;
            if (!went_well(flushed)) drop_under(ino, lock::Ranges(held->second));
            clear_holder(ino, key);
            _locks.forget(ref, holder, aside, _strand, [](Outcome<>) {});
          }
          const auto rest = left(due);
          if (!rest) {
            forget_if_idle(ino);
            return answer(executor, std::move(done), flushed.ok() && flushed.value.ok() ? expired<Nothing>() : std::move(flushed));
          }
          _metadata.release(
              ino, _session, *rest, _strand,
              [this, ino, flushed = std::move(flushed), executor = std::move(executor), done = std::move(done)](Outcome<Reply<Nothing>> let_go) mutable {
                forget_if_idle(ino);
                if (!flushed.ok() || !flushed.value.ok()) return answer(executor, std::move(done), std::move(flushed));
                answer(executor, std::move(done), std::move(let_go));
              });
        });
  });
}

void Filesystem::stop(Deadline deadline, Executor executor, Answer<Nothing> done) {
  const Due due = due_in(deadline);
  boost::asio::post(_strand, [this, due, executor = std::move(executor), done = std::move(done)]() mutable {
    if (_stopped) return answer(executor, std::move(done), stopped<Nothing>());
    _stopped = true;
    const auto takes = _takes;
    for (const auto& [ticket, take] : takes) interrupt_take(take);
    flush_all(due, [this, due, executor = std::move(executor), done = std::move(done)](Outcome<Reply<Nothing>> flushed) mutable {
      if (!flushed.ok() || !flushed.value.ok())
        _log.warn("stop: buffered writes were not all committed: " + flushed.message + meta::error_name(flushed.value.error));
      _open.clear();
      const auto rest = left(due);
      if (!rest) return answer(executor, std::move(done), flushed.ok() && flushed.value.ok() ? expired<Nothing>() : std::move(flushed));
      _metadata.end_session(
          _session, *rest, _strand,
          [this, flushed = std::move(flushed), executor = std::move(executor), done = std::move(done)](Outcome<Reply<Nothing>> ended) mutable {
            if (!flushed.ok() || !flushed.value.ok()) return answer(executor, std::move(done), std::move(flushed));
            answer(executor, std::move(done), std::move(ended));
          });
    });
  });
}

// Locks.

void Filesystem::set_lock(Handle handle, LockAsk ask, Deadline deadline, Executor executor, Answer<Nothing> done) {
  if (_stopped) return answer(executor, std::move(done), stopped<Nothing>());
  auto take = std::make_shared<Take>();
  take->handle = handle;
  take->ask = ask;
  take->due = due_in(deadline);
  take->executor = std::move(executor);
  take->done = std::move(done);
  boost::asio::post(_strand, [this, take] { take_lock(take); });
}

Filesystem::Ticket Filesystem::wait_lock(Handle handle, LockAsk ask, Deadline deadline, Executor executor, Answer<Nothing> done) {
  auto take = std::make_shared<Take>();
  take->handle = handle;
  take->ask = ask;
  take->waits = true;
  take->ticket = _next_ticket.fetch_add(1);
  take->due = due_in(deadline);
  take->executor = std::move(executor);
  take->done = std::move(done);
  boost::asio::post(_strand, [this, take] {
    if (_stopped) return end_take(take, stopped<Nothing>());
    _takes.emplace(take->ticket, take);
    take_lock(take);
  });
  return take->ticket;
}

void Filesystem::interrupt_lock(Ticket ticket) {
  boost::asio::post(_strand, [this, ticket] {
    const auto found = _takes.find(ticket);
    if (found != _takes.end()) interrupt_take(TakePtr(found->second));
  });
}

void Filesystem::interrupt_take(const TakePtr& take) {
  take->interrupted = true;
  if (take->asked) _locks.interrupt(*take->asked);
}

void Filesystem::end_take(const TakePtr& take, Outcome<Reply<Nothing>> out) {
  _takes.erase(take->ticket);
  answer(take->executor, std::move(take->done), std::move(out));
}

void Filesystem::take_lock(const TakePtr& take) {
  const auto open = _open.find(take->handle);
  if (open == _open.end()) return end_take(take, refused<Nothing>(Error::bad_handle));
  const bool record = take->ask.holder.kind == lock::Kind::record;
  const bool allowed = take->ask.range.mode == lock::Mode::write ? open->second.flags.write : open->second.flags.read;
  if (record && !allowed) return end_take(take, refused<Nothing>(Error::bad_handle));
  const meta::InodeRef ref = open->second.ref();
  const LockKey key{_founding, ref.generation, take->ask.holder};
  stand(take->handle, take->due, [this, take, ref, key](Outcome<Reply<Nothing>> stands) {
    if (!went_well(stands)) return end_take(take, std::move(stands));
    // A loss through another handle is that handle's: this one takes its lock afresh.
    check_locks(ref.ino, {key}, take->due, [this, take, ref, key](Outcome<Reply<Nothing>> known) {
      if (!went_well(known)) return end_take(take, std::move(known));
      const lock::Range& range = take->ask.range;
      const auto inode = _inodes.find(ref.ino);
      // Released, or left behind by a founding, meanwhile.
      if (inode == _inodes.end()) return ask_lock(take);
      const auto held = inode->second.locks.find(key);
      if (held == inode->second.locks.end() || !lock::gives_up_write(held->second, lock::lay(held->second, range.first, range.last, range.mode)))
        return ask_lock(take);
      flush_inode(ref.ino, take->due, [this, take](Outcome<Reply<Nothing>> flushed) {
        if (!went_well(flushed)) return end_take(take, std::move(flushed));
        ask_lock(take);
      });
    });
  });
}

void Filesystem::ask_lock(const TakePtr& take) {
  const auto open = _open.find(take->handle);
  if (open == _open.end()) return end_take(take, refused<Nothing>(Error::bad_handle));
  if (open->second.lost) return end_take(take, handle_lost());
  if (take->interrupted) return end_take(take, failed<Nothing>(Fault::cancelled, "interrupted"));
  const meta::InodeRef ref = open->second.ref();
  const lock::Want want{ref, take->ask.holder, take->ask.pid, take->ask.range};
  auto granted = [this, take, ref, founding = _founding](Outcome<> out) {
    if (founding != _founding) {
      if (out.ok()) _locks.forget(ref, take->ask.holder, aside, _strand, [](Outcome<>) {});
      return end_take(take, handle_lost());
    }
    if (!out.ok()) return end_take(take, failed<Nothing>(out.fault, out.message));
    const lock::Holder& holder = take->ask.holder;
    const auto still = _open.find(take->handle);
    if (still == _open.end()) {
      // Let go while the lock was waited for: nothing is left to hold it by.
      _locks.forget(ref, holder, aside, _strand, [](Outcome<>) {});
      return end_take(take, refused<Nothing>(Error::bad_handle));
    }
    lock::Ranges& held = _inodes[ref.ino].locks[{_founding, ref.generation, holder}];
    held = lock::lay(held, take->ask.range.first, take->ask.range.last, take->ask.range.mode);
    still->second.holders.insert(holder);
    end_take(take, succeeded());
  };
  if (take->waits) {
    take->asked = _locks.lock(want, _strand, std::move(granted));
    return;
  }
  const auto rest = left(take->due);
  if (!rest) return end_take(take, expired<Nothing>());
  _locks.try_lock(want, *rest, _strand, std::move(granted));
}

void Filesystem::drop_lock(Handle handle, lock::Holder holder, uint64_t first, uint64_t last, Deadline deadline, Executor executor, Answer<Nothing> done) {
  if (_stopped) return answer(executor, std::move(done), stopped<Nothing>());
  const Due due = due_in(deadline);
  boost::asio::post(_strand, [this, handle, holder, first, last, due, executor = std::move(executor), done = std::move(done)]() mutable {
    auto finish = [this, executor = std::move(executor), done = std::move(done)](Outcome<Reply<Nothing>> out) mutable {
      answer(executor, std::move(done), std::move(out));
    };
    stand(handle, due, [this, handle, holder, first, last, due, finish = std::move(finish)](Outcome<Reply<Nothing>> stands) mutable {
      if (!went_well(stands)) return finish(std::move(stands));
      const meta::InodeRef ref = _open.at(handle).ref();
      const LockKey key{_founding, ref.generation, holder};
      auto give = [this, handle, ref, key, first, last, due, finish = std::move(finish)](Outcome<Reply<Nothing>> flushed) mutable {
        if (!went_well(flushed)) return finish(std::move(flushed));
        const auto open = _open.find(handle);
        if (open != _open.end() && open->second.lost) return finish(handle_lost());
        const auto rest = left(due);
        if (!rest) return finish(expired<Nothing>());
        _locks.unlock(ref, key.holder, first, last, *rest, _strand, [this, ref, key, first, last, finish = std::move(finish)](Outcome<> out) mutable {
          // Past its deadline it is still given up, as soon as it can be.
          const auto inode = _inodes.find(ref.ino);
          if (inode != _inodes.end()) {
            const auto held = inode->second.locks.find(key);
            if (held != inode->second.locks.end()) {
              held->second = lock::lay(held->second, first, last, std::nullopt);
              if (held->second.empty()) clear_holder(ref.ino, key);
            }
          }
          finish(out.ok() ? succeeded() : failed<Nothing>(out.fault, out.message));
        });
      };
      const Inode& inode = _inodes[ref.ino];
      const auto held = inode.locks.find(key);
      if (held == inode.locks.end() || !lock::gives_up_write(held->second, lock::lay(held->second, first, last, std::nullopt))) return give(succeeded());
      flush_inode(ref.ino, due, std::move(give));
    });
  });
}

void Filesystem::test_lock(Handle handle, LockAsk ask, Deadline deadline, Executor executor, Answer<std::optional<lock::Table::Conflict>> done) {
  using Found = std::optional<lock::Table::Conflict>;
  if (_stopped) return answer(executor, std::move(done), stopped<Found>());
  const Due due = due_in(deadline);
  boost::asio::post(_strand, [this, handle, ask, due, executor = std::move(executor), done = std::move(done)]() mutable {
    stand(handle, due, [this, handle, ask, due, executor = std::move(executor), done = std::move(done)](Outcome<Reply<Nothing>> stands) mutable {
      if (!went_well(stands)) return answer(executor, std::move(done), carry<Found>(stands));
      const auto rest = left(due);
      if (!rest) return answer(executor, std::move(done), expired<Found>());
      _locks.test({_open.at(handle).ref(), ask.holder, ask.pid, ask.range}, *rest, _strand,
                  [this, executor = std::move(executor), done = std::move(done)](Outcome<Found> found) mutable {
                    if (!found.ok()) return answer(executor, std::move(done), failed<Found>(found.fault, found.message));
                    answer(executor, std::move(done), Outcome<Reply<Found>>::success(Reply<Found>::success(std::move(found.value))));
                  });
    });
  });
}

void Filesystem::stands(Handle handle, Deadline deadline, Executor executor, Answer<Nothing> done) {
  if (_stopped) return answer(executor, std::move(done), stopped<Nothing>());
  boost::asio::post(_strand, [this, handle, due = due_in(deadline), executor = std::move(executor), done = std::move(done)]() mutable {
    stand(handle, due, [this, executor = std::move(executor), done = std::move(done)](Outcome<Reply<Nothing>> out) mutable {
      answer(executor, std::move(done), std::move(out));
    });
  });
}

void Filesystem::stand(Handle handle, Due due, Ready ready) {
  const auto open = _open.find(handle);
  if (open == _open.end()) return ready(refused<Nothing>(Error::bad_handle));
  if (open->second.lost) return ready(handle_lost());
  if (open->second.holders.empty()) return ready(succeeded());
  std::vector<LockKey> keys;
  for (const lock::Holder& holder : open->second.holders) keys.push_back({open->second.founding, open->second.generation, holder});
  check_locks(open->second.ino, keys, due, [this, handle, ready = std::move(ready)](Outcome<Reply<Nothing>> known) {
    if (!went_well(known)) return ready(std::move(known));
    const auto now = _open.find(handle);
    if (now == _open.end()) return ready(refused<Nothing>(Error::bad_handle));
    ready(now->second.lost ? handle_lost() : succeeded());
  });
}

void Filesystem::check_locks(meta::Ino ino, const std::vector<LockKey>& keys, Due due, Ready ready) {
  const auto inode = _inodes.find(ino);
  std::vector<LockKey> held;
  if (inode != _inodes.end()) {
    std::copy_if(keys.begin(), keys.end(), std::back_inserter(held), [&](const LockKey& key) { return inode->second.locks.count(key) != 0; });
  }
  if (held.empty()) return ready(succeeded());
  struct Gather {
    size_t pending = 0;
    bool in_doubt = false;
    Ready ready;
  };
  auto gather = std::make_shared<Gather>();
  gather->pending = held.size();
  gather->ready = std::move(ready);
  for (const LockKey& key : held) {
    _locks.stands({ino, key.generation}, key.holder, left(due).value_or(Deadline{1}), _strand, [this, ino, key, gather](Outcome<> out) {
      if (out.fault == Fault::failed) {
        note_lost(ino, key);
      } else if (!out.ok()) {
        gather->in_doubt = true;
      }
      if (--gather->pending != 0) return;
      gather->ready(gather->in_doubt ? failed<Nothing>(Fault::unavailable, "it is not known whether the file's locks stand") : succeeded());
    });
  }
}

void Filesystem::note_lost(meta::Ino ino, const LockKey& key) {
  const auto inode = _inodes.find(ino);
  if (inode == _inodes.end()) return;
  const auto held = inode->second.locks.find(key);
  // Noted already, by another that asked.
  if (held == inode->second.locks.end()) return;
  const lock::Ranges ranges = held->second;
  _log.warn("a lock on inode " + std::to_string(ino) + " was lost; its descriptors fail until they are closed");
  for (auto& [handle, open] : _open) {
    if (open.ino == ino && open.generation == key.generation && open.holders.count(key.holder) != 0) open.lost = true;
  }
  drop_under(ino, ranges);
  clear_holder(ino, key);
  // The loss is kept here, by handle, so that the holder may lock again through another.
  _locks.forget(meta::InodeRef{ino, key.generation}, key.holder, aside, _strand, [](Outcome<>) {});
}

void Filesystem::drop_under(meta::Ino ino, const lock::Ranges& ranges) {
  const auto it = _inodes.find(ino);
  if (it == _inodes.end()) return;
  Inode& inode = it->second;
  const uint64_t before = inode.buffered();
  for (const lock::Range& range : ranges) {
    if (range.mode != lock::Mode::write) continue;
    inode.dirty.drop(range.first, range.last - range.first + 1);
    if (inode.current) {
      inode.current->gone.push_back(range);
    } else {
      inode.flushing.drop(range.first, range.last - range.first + 1);
    }
    // Appended bytes go at the file's end, which only a lock without an end is sure to cover.
    if (range.last != lock::last_byte) continue;
    inode.tail.clear();
    if (inode.busy) continue;
    inode.appends.clear();
    inode.in_doubt = false;
  }
  if (inode.buffered() == before) return;
  _dirty -= before - inode.buffered();
  tell_dropped(ino, "under a lock that has gone");
}

void Filesystem::tell_dropped(meta::Ino ino, const char* why) {
  _log.warn("bytes written to inode " + std::to_string(ino) + " were dropped: " + why);
  for (auto& [handle, open] : _open) {
    if (open.ino == ino) open.dropped = true;
  }
}

void Filesystem::clear_holder(meta::Ino ino, const LockKey& key) {
  const auto inode = _inodes.find(ino);
  if (inode != _inodes.end()) inode->second.locks.erase(key);
  for (auto& [handle, open] : _open) {
    if (open.ino == ino && open.founding == key.founding && open.generation == key.generation) open.holders.erase(key.holder);
  }
}

Outcome<Reply<Nothing>> Filesystem::told(Handle handle, Outcome<Reply<Nothing>> out) {
  const auto open = _open.find(handle);
  if (open == _open.end() || undecided(out)) return out;
  // A failure of its own tells it too.
  const bool dropped = std::exchange(open->second.dropped, false);
  if (!went_well(out)) return out;
  if (open->second.lost) return handle_lost();
  if (dropped) return failed<Nothing>(Fault::failed, "bytes written to the file were dropped");
  return out;
}

void Filesystem::founded() {
  boost::asio::post(_strand, [this] {
    ++_founding;
    if (!_open.empty()) _log.warn("the cluster was founded again; " + std::to_string(_open.size()) + " open files fail until they are closed");
    for (const auto& [ino, inode] : _inodes) {
      if (inode.buffered() != 0) tell_dropped(ino, "the cluster was founded again");
    }
    for (auto& [handle, open] : _open) {
      open.lost = true;
      open.holders.clear();
    }
    // The same number may be another file's from here on.
    auto gone = std::exchange(_inodes, {});
    _owed.clear();
    _owed_pieces = 0;
    _dirty = 0;
    const auto takes = _takes;
    for (const auto& [ticket, take] : takes) interrupt_take(take);
    for (auto& [ino, inode] : gone) {
      if (inode.current) inode.current->left_behind = true;
      for (auto& waiter : inode.round) answer(_strand, std::move(waiter.second), founded_again());
      for (auto& waiter : inode.next) answer(_strand, std::move(waiter.second), founded_again());
      for (auto& look : inode.looks) look.second(founded_again());
    }
  });
}

// Flushing, on the strand.

void Filesystem::flush_inode(meta::Ino ino, Due due, Answer<Nothing> done) {
  const auto it = _inodes.find(ino);
  if (it == _inodes.end() || (!it->second.busy && it->second.buffered() == 0)) return answer(_strand, std::move(done), succeeded());
  std::vector<LockKey> keys;
  for (const auto& [key, ranges] : it->second.locks) {
    if (writes(ranges)) keys.push_back(key);
  }
  if (keys.empty()) return join_round(ino, due, std::move(done));
  check_locks(ino, keys, due, [this, ino, due, done = std::move(done)](Outcome<Reply<Nothing>> known) mutable {
    if (!went_well(known)) return done(std::move(known));
    join_round(ino, due, std::move(done));
  });
}

void Filesystem::join_round(meta::Ino ino, Due due, Answer<Nothing> done) {
  const auto it = _inodes.find(ino);
  if (it == _inodes.end() || (!it->second.busy && it->second.buffered() == 0)) return answer(_strand, std::move(done), succeeded());
  Inode& inode = it->second;
  if (!inode.busy) {
    inode.round.emplace_back(due, std::move(done));
    return start_round(ino);
  }
  // A round is under way: it carries this caller's writes only when nothing was written since it began.
  if (inode.untaken()) {
    inode.next.emplace_back(due, std::move(done));
    return;
  }
  inode.round.emplace_back(due, std::move(done));
  if (!inode.current) return;
  inode.current->due = std::exchange(inode.current->by_age, false) ? due : std::min(inode.current->due, due);
}

void Filesystem::start_round(meta::Ino ino, bool by_age) {
  Inode& inode = _inodes[ino];
  inode.busy = true;
  auto round = std::make_shared<Round>();
  round->ino = ino;
  round->by_age = by_age;
  round->writer = inode.writer;
  round->due = inode.round.front().first;
  for (const auto& waiter : inode.round) round->due = std::min(round->due, waiter.first);
  inode.current = round;
  if (inode.flushing.empty()) return take_buffered(round);
  // A write in doubt, which was one piece; less what a lock that went took out of it.
  round->repeats = true;
  for (const auto& [offset, bytes] : inode.flushing.ranges()) round->pieces.push_back({offset, bytes});
  step_round(round);
}

void Filesystem::take_buffered(const std::shared_ptr<Round>& round) {
  Inode& inode = _inodes[round->ino];
  round->repeats = false;
  round->pieces.clear();
  round->at = 0;
  inode.first_sent.reset();
  inode.write_back_at.reset();
  // All of it moves first, so a failure below gives every byte back.
  const WriteBuffer::Ranges taken = inode.dirty.take();
  for (const auto& [offset, bytes] : taken) inode.flushing.add(offset, bytes);
  // The bytes' pieces, in order; none when the cutter's lengths do not cover them.
  const auto cut = [this](const data::Bytes& bytes) {
    std::vector<data::Bytes> pieces;
    uint64_t at = 0;
    for (const uint64_t length : _cutter.cut(bytes)) {
      if (length == 0 || length > bytes.size() - at) break;
      const auto begin = bytes.begin() + static_cast<std::ptrdiff_t>(at);
      pieces.emplace_back(begin, begin + static_cast<std::ptrdiff_t>(length));
      at += length;
    }
    if (at != bytes.size()) pieces.clear();
    return pieces;
  };
  const auto uncovered = [this, &round] {
    _log.error("the cutter's lengths do not cover the bytes given");
    end_round(round, failed<Nothing>(Fault::failed, "the cutter's lengths do not cover the bytes given"));
  };
  for (const auto& [offset, bytes] : taken) {
    auto pieces = cut(bytes);
    if (pieces.empty()) return uncovered();
    uint64_t at = offset;
    for (data::Bytes& piece : pieces) {
      const uint64_t length = piece.size();
      round->pieces.push_back({at, std::move(piece)});
      at += length;
    }
  }
  if (!inode.tail.empty()) {
    auto pieces = cut(inode.tail);
    if (pieces.empty()) return uncovered();
    inode.tail.clear();
    bool begins = true;
    for (data::Bytes& piece : pieces) inode.appends.push_back({++_append_sequence, std::move(piece), std::exchange(begins, false)});
  }
  step_round(round);
}

void Filesystem::step_round(const std::shared_ptr<Round>& round) {
  const Inode& inode = _inodes[round->ino];
  const bool ranges_done = round->at == round->pieces.size();
  if (ranges_done && round->repeats) {
    // What is buffered now may lie where a lock went, under a lock taken since.
    if (!round->gone.empty() && inode.untaken()) return end_round(round, lock_lost());
    return take_buffered(round);
  }
  if (ranges_done && inode.appends.empty()) return end_round(round, succeeded());
  const auto rest = left(round->due);
  if (!rest) return end_round(round, expired<Nothing>());
  const data::Bytes& bytes = ranges_done ? inode.appends.front().bytes : round->pieces[round->at].bytes;
  data::PieceRef ref{_hash.digest(bytes), {}, bytes.size()};
  _pieces.put(bytes, dannan::sched::WorkClass::foreground, *rest, _strand, [this, round, ref = std::move(ref)](Outcome<data::Bytes> put) mutable {
    if (round->left_behind) return;
    if (!put.ok()) return end_round(round, Outcome<Reply<Nothing>>::failure(put.fault, "storing a piece: " + put.message));
    ref.object = std::move(put.value);
    const auto to_stage = left(round->due);
    if (!to_stage) return end_round(round, expired<Nothing>());
    // A copy: the callback below takes `ref`, and argument order is unspecified.
    const data::Bytes to_hold_object = ref.object;
    _pins.stage(_session, to_hold_object, *to_stage, _strand, [this, round, ref = std::move(ref)](Outcome<Nothing> staged) mutable {
      if (round->left_behind) {
        if (staged.ok()) unstage(round, ref.object);
        return;
      }
      if (!staged.ok()) return end_round(round, Outcome<Reply<Nothing>>::failure(staged.fault, "staging a piece: " + staged.message));
      if (!round->gone.empty()) {
        unstage(round, ref.object);
        return end_round(round, lock_lost());
      }
      if (round->at == round->pieces.size()) return commit_append(round, std::move(ref));
      commit_range(round, std::move(ref));
    });
  });
}

void Filesystem::commit_range(const std::shared_ptr<Round>& round, data::PieceRef piece) {
  const auto rest = left(round->due);
  if (!rest) return end_round(round, expired<Nothing>());
  const uint64_t offset = round->pieces[round->at].offset;
  const uint64_t size = piece.size;
  const Inode& file = _inodes[round->ino];
  round->seen = _metadata.seen();
  _metadata.write(meta::InodeRef{round->ino, file.generation}, offset, piece, 0, size, round->writer, round->repeats ? file.first_sent : std::nullopt, *rest,
                  _strand, [this, round, object = piece.object, offset, size](Outcome<Reply<meta::Attr>> committed) {
                    if (round->left_behind) return unstage(round, object);
                    const bool laid = committed.ok() && committed.value.ok();
                    const bool lost = refused_for_good(committed);
                    round->unanswered = committed.fault == Fault::timed_out;
                    if (!laid && !lost) return end_round(round, carry<Nothing>(committed));
                    Inode& inode = _inodes[round->ino];
                    const uint64_t before = inode.flushing.bytes();
                    inode.flushing.drop(offset, size);
                    _dirty -= before - inode.flushing.bytes();
                    unstage(round, object);
                    if (laid) owe({round->ino, inode.generation}, offset, size, object, false, !round->repeats);
                    if (lost) {
                      tell_dropped(round->ino, "refused for good");
                      return end_round(round, carry<Nothing>(committed));
                    }
                    ++round->at;
                    step_round(round);
                  });
}

void Filesystem::commit_append(const std::shared_ptr<Round>& round, data::PieceRef piece) {
  const auto rest = left(round->due);
  if (!rest) return end_round(round, expired<Nothing>());
  Inode& file = _inodes[round->ino];
  const AppendPiece& front = file.appends.front();
  const uint64_t size = piece.size;
  file.appending = true;
  file.append_sent = ++_appends_sent;
  _metadata.append(meta::InodeRef{round->ino, file.generation}, meta::AppendId{_session, front.sequence}, front.begins ? data::Bytes{} : file.group, piece, 0,
                   size, round->writer, *rest, _strand, [this, round, object = piece.object, size](Outcome<Reply<meta::Appended>> committed) {
                     if (round->left_behind) return unstage(round, object);
                     Inode& inode = _inodes[round->ino];
                     const bool laid = committed.ok() && committed.value.ok();
                     inode.appending = false;
                     // Not answered: it may have landed, or may yet.
                     inode.in_doubt = !committed.ok();
                     if (laid) {
                       inode.group = std::move(committed.value.value.group);
                       inode.size_seen = committed.value.value.attr.size;
                       inode.appends.pop_front();
                       _dirty -= size;
                       unstage(round, object);
                       owe({round->ino, inode.generation}, inode.size_seen - std::min(size, inode.size_seen), size, object, true, false);
                     } else if (refused_for_good(committed)) {
                       // The pieces after it were to follow it in its group, so they go too.
                       do {
                         _dirty -= inode.appends.front().bytes.size();
                         inode.appends.pop_front();
                       } while (!inode.appends.empty() && !inode.appends.front().begins);
                       unstage(round, object);
                       tell_dropped(round->ino, "refused for good");
                     }
                     // Before the next is sent, so each sees the file between the two.
                     auto looks = std::exchange(inode.looks, {});
                     if (laid) {
                       for (auto& [due, ready] : looks) settle(round->ino, due, std::move(ready));
                       return step_round(round);
                     }
                     end_round(round, carry<Nothing>(committed));
                     for (auto& [due, ready] : looks) settle(round->ino, due, std::move(ready));
                   });
}

void Filesystem::unstage(const std::shared_ptr<Round>& round, const data::Bytes& object) {
  // Committed, or left behind: the hold has done its work. A failed unstage leaves it to the session's end.
  const auto rest = left(round->due);
  _pins.unstage(_session, object, rest.value_or(Deadline{1}), _strand, [this](Outcome<Nothing> unstaged) {
    if (!unstaged.ok()) _log.warn("unstaging a committed piece: " + unstaged.message);
  });
}

void Filesystem::end_round(const std::shared_ptr<Round>& round, Outcome<Reply<Nothing>> result) {
  Inode& inode = _inodes[round->ino];
  const uint64_t before = inode.buffered();
  if (result.ok() && result.value.error == Error::stale) {
    // The file is gone: nothing written to it can be committed.
    inode.flushing.take();
    inode.dirty.take();
    inode.appends.clear();
    inode.tail.clear();
    inode.in_doubt = false;
  } else {
    // What was written under a lock that went meanwhile goes with it. The appends in pieces were all
    // there before it went.
    for (const lock::Range& range : round->gone) {
      inode.flushing.drop(range.first, range.last - range.first + 1);
      if (range.last != lock::last_byte) continue;
      inode.appends.clear();
      inode.in_doubt = false;
    }
    if (inode.buffered() != before) tell_dropped(round->ino, "under a lock that has gone");
    // What else was not committed goes back beneath what was written since; but a write in doubt stays
    // apart, for what was written since is new and it is not.
    if (!round->repeats) {
      WriteBuffer in_doubt;
      if (round->unanswered && round->seen) {
        const Round::Piece& sent = round->pieces[round->at];
        in_doubt = inode.flushing.slice(sent.offset, sent.bytes.size());
        inode.flushing.drop(sent.offset, sent.bytes.size());
        inode.first_sent = std::move(round->seen);
      }
      inode.dirty.restore(inode.flushing.take());
      inode.flushing = std::move(in_doubt);
    }
  }
  _dirty = _dirty + inode.buffered() - before;
  if (!result.ok() || !result.value.ok())
    _log.debug(std::string("a flush ended without committing everything: ") + result.message + meta::error_name(result.value.error));
  auto waiters = std::exchange(inode.round, {});
  inode.busy = false;
  inode.current.reset();
  if (inode.buffered() == 0) inode.write_back_at.reset();
  if (went_well(result)) {
    inode.retry_wait.reset();
  } else if (inode.buffered() != 0) {
    if (round->by_age)
      retry_later(inode);
    else if (!inode.write_back_at)
      inode.write_back_at = due_in(inode.retry_wait.value_or(_limits.dirty_age));
  }
  set_timer();
  for (auto& waiter : waiters) answer(_strand, std::move(waiter.second), result);
  if (!inode.next.empty()) {
    inode.round = std::exchange(inode.next, {});
    return start_round(round->ino);
  }
  forget_if_idle(round->ino);
}

void Filesystem::forget_if_idle(meta::Ino ino) {
  const auto it = _inodes.find(ino);
  if (it == _inodes.end()) return;
  const Inode& inode = it->second;
  // The last release still has to give up the locks.
  if (inode.handles == 0 && !inode.busy && inode.buffered() == 0 && inode.next.empty() && inode.locks.empty()) _inodes.erase(it);
}

// The copies of what was committed, on the strand.

Filesystem::Owed& Filesystem::owed_of(meta::InodeRef ref, bool empty) {
  const auto [at, added] = _owed.try_emplace({ref.ino, ref.generation});
  if (added && !empty) at->second.unasked_from = 0;
  return at->second;
}

void Filesystem::owe(meta::InodeRef ref, uint64_t offset, uint64_t size, const data::Bytes& object, bool appended, bool over) {
  if (_limits.level != Level::spread) return;
  Owed& owed = owed_of(ref);
  if (over) {
    // What it replaced is no longer the file's.
    for (auto at = owed.pieces.lower_bound({offset, {}}); at != owed.pieces.end() && at->first.offset - offset < size;) {
      const bool replaced = !at->second.appended && at->second.size <= size - (at->first.offset - offset);
      if (!replaced) {
        ++at;
        continue;
      }
      at = owed.pieces.erase(at);
      --_owed_pieces;
    }
  }
  if (owed.pieces.insert_or_assign({offset, object}, Owed::Piece{size, appended}).second) ++_owed_pieces;
  trim_owed(ref);
}

void Filesystem::trim_owed(meta::InodeRef keep) {
  if (_owed.size() + _owed_pieces <= _limits.owed) return;
  // One forgotten is asked after by its extents when it is next synced.
  for (auto at = _owed.begin(); at != _owed.end();) {
    const auto& [ino, generation] = at->first;
    const auto inode = _inodes.find(ino);
    const bool in_use = inode != _inodes.end() && inode->second.generation == generation && (inode->second.handles != 0 || inode->second.busy);
    if (in_use || (ino == keep.ino && generation == keep.generation)) {
      ++at;
      continue;
    }
    _owed_pieces -= at->second.pieces.size();
    at = _owed.erase(at);
  }
  if (_owed.size() + _owed_pieces <= _limits.owed) return;
  Owed& owed = owed_of(keep);
  _owed_pieces -= owed.pieces.size();
  owed.pieces.clear();
  ask_extents_from_start(owed);
}

void Filesystem::ask_extents_from_start(Owed& owed) {
  owed.unasked_from = 0;
  ++owed.resets;
}

void Filesystem::spread(meta::InodeRef ref, Due due, Ready ready) {
  if (_limits.level != Level::spread) return ready(succeeded());
  auto wait = std::make_shared<Spreading>();
  wait->ref = ref;
  wait->founding = _founding;
  wait->due = due;
  wait->ready = std::move(ready);
  // Those owed now: one committed later is a later sync's.
  for (const auto& [key, piece] : owed_of(ref).pieces) wait->pieces.push_back({{ref.ino, ref.generation, key.offset}, piece.size, key.object});
  step_spread(wait);
}

void Filesystem::step_spread(const std::shared_ptr<Spreading>& wait) {
  if (wait->founding != _founding) return wait->ready(founded_again());
  if (wait->at == wait->pieces.size()) {
    Owed& owed = owed_of(wait->ref);
    if (const auto page = std::exchange(wait->page, std::nullopt); page && page->resets == owed.resets) owed.unasked_from = page->next;
    if (!owed.unasked_from) return wait->ready(succeeded());
    return page_spread(wait, *owed.unasked_from);
  }
  const auto rest = left(wait->due);
  if (!rest) return wait->ready(expired<Nothing>());
  const auto from = wait->pieces.begin() + static_cast<std::ptrdiff_t>(wait->at);
  const size_t count = std::min(data::spread_pieces_max, wait->pieces.size() - wait->at);
  std::vector<data::LaidPiece> asked(from, from + static_cast<std::ptrdiff_t>(count));
  _pieces.spread(std::move(asked), dannan::sched::WorkClass::foreground, *rest, _strand, [this, wait, count](Outcome<> out) {
    if (wait->founding != _founding) return wait->ready(founded_again());
    const bool elsewhere = out.fault == Fault::conflict;
    const bool unknown = out.fault == Fault::not_found;
    if (!out.ok() && !elsewhere && !unknown) return wait->ready(failed<Nothing>(out.fault, "waiting for a piece's copies: " + out.message));
    if (wait->page && unknown) return wait->ready(failed<Nothing>(Fault::unavailable, "the store has nothing of a piece the file has"));
    Owed& owed = owed_of(wait->ref);
    if (wait->page && elsewhere) {
      // The file changed under the page: it is read again.
      wait->page.reset();
      wait->pieces.clear();
      wait->at = 0;
      if (!owed.unasked_from) ask_extents_from_start(owed);
      return step_spread(wait);
    }
    for (size_t i = wait->at; i < wait->at + count; ++i) _owed_pieces -= owed.pieces.erase({wait->pieces[i].place.offset, wait->pieces[i].object});
    // Where they are now, if the file still has them, is for its extents to say.
    if (!out.ok()) ask_extents_from_start(owed);
    wait->at += count;
    step_spread(wait);
  });
}

void Filesystem::page_spread(const std::shared_ptr<Spreading>& wait, uint64_t from) {
  const auto rest = left(wait->due);
  if (!rest) return wait->ready(expired<Nothing>());
  _metadata.extents(wait->ref, from, meta::extents_range_max, *rest, _strand,
                    [this, wait, from, resets = owed_of(wait->ref).resets](Outcome<Reply<data::ExtentRange>> got) {
                      if (!went_well(got)) return wait->ready(carry<Nothing>(got));
                      const data::ExtentRange& range = got.value.value;
                      // The last extent is given whole, and may reach past the page.
                      uint64_t next = from + meta::extents_range_max;
                      wait->pieces.clear();
                      wait->at = 0;
                      for (const data::Extent& extent : range.extents) {
                        next = std::max(next, extent.offset + extent.length);
                        wait->pieces.push_back({{wait->ref.ino, wait->ref.generation, extent.offset}, extent.length, extent.piece.object});
                      }
                      wait->page = Spreading::Page{next < range.size ? std::optional(next) : std::nullopt, resets};
                      if (range.extents.empty() && wait->page->next) return skip_hole(wait, next);
                      step_spread(wait);
                    });
}

void Filesystem::skip_hole(const std::shared_ptr<Spreading>& wait, uint64_t from) {
  const auto rest = left(wait->due);
  if (!rest) return wait->ready(expired<Nothing>());
  _metadata.seek(wait->ref, from, meta::Seek::data, *rest, _strand, [this, wait](Outcome<Reply<meta::Sought>> got) {
    const bool none = got.ok() && got.value.error == Error::no_address;
    if (!none && !went_well(got)) return wait->ready(carry<Nothing>(got));
    wait->page->next = none ? std::nullopt : std::optional(got.value.value.offset);
    step_spread(wait);
  });
}

// Write-back by age, on the strand.

void Filesystem::set_timer() {
  if (_timer_set || _stopped) return;
  std::optional<Due> first;
  for (const auto& [ino, inode] : _inodes) {
    // One being flushed is looked at again when that ends.
    if (!inode.busy && inode.write_back_at && (!first || *inode.write_back_at < *first)) first = inode.write_back_at;
  }
  if (!first) return;
  const auto wait = std::chrono::ceil<std::chrono::milliseconds>(*first - _time.now());
  _timer_set = true;
  _schedule(std::clamp(wait, std::chrono::milliseconds(1), _limits.dirty_age), [strand = _strand, alive = std::weak_ptr<int>(_alive), this] {
    boost::asio::post(strand, [alive, this] {
      if (alive.expired()) return;
      _timer_set = false;
      write_back_due();
    });
  });
}

void Filesystem::write_back_due() {
  if (_stopped) return;
  const auto now = _time.now();
  std::vector<meta::Ino> due;
  for (const auto& [ino, inode] : _inodes) {
    if (!inode.busy && inode.write_back_at && *inode.write_back_at <= now) due.push_back(ino);
  }
  for (const meta::Ino ino : due) write_back(ino);
  set_timer();
}

void Filesystem::write_back(meta::Ino ino) {
  const auto it = _inodes.find(ino);
  if (it == _inodes.end()) return;
  it->second.write_back_at.reset();
  const Due due = due_in(_limits.write_back_call);
  // Joins no round: a caller's would take this one's deadline.
  const auto begin = [this, ino, due] {
    const auto found = _inodes.find(ino);
    if (found == _inodes.end() || found->second.busy || found->second.buffered() == 0) return;
    found->second.round.emplace_back(due, [](const Outcome<Reply<Nothing>>&) {});
    start_round(ino, true);
  };
  std::vector<LockKey> keys;
  for (const auto& [key, ranges] : it->second.locks) {
    if (writes(ranges)) keys.push_back(key);
  }
  if (keys.empty()) return begin();
  check_locks(ino, keys, due, [this, ino, begin](Outcome<Reply<Nothing>> known) {
    if (went_well(known)) return begin();
    const auto found = _inodes.find(ino);
    // One being flushed settles it at that flush's end.
    if (found == _inodes.end() || found->second.busy || found->second.buffered() == 0) return;
    retry_later(found->second);
    set_timer();
  });
}

void Filesystem::retry_later(Inode& inode) {
  inode.retry_wait = inode.retry_wait ? std::min<Deadline>(*inode.retry_wait * 2, _limits.dirty_retry_longest) : Deadline(_limits.dirty_age);
  inode.write_back_at = due_in(*inode.retry_wait);
}

void Filesystem::flush_all(Due due, Answer<Nothing> done) {
  std::vector<meta::Ino> inos;
  for (const auto& [ino, inode] : _inodes) {
    if (inode.busy || inode.buffered() != 0) inos.push_back(ino);
  }
  if (inos.empty()) return answer(_strand, std::move(done), Outcome<Reply<Nothing>>::success(Reply<Nothing>::success()));
  struct Gather {
    size_t pending = 0;
    Outcome<Reply<Nothing>> first = Outcome<Reply<Nothing>>::success(Reply<Nothing>::success());
    Answer<Nothing> done;
  };
  auto gather = std::make_shared<Gather>();
  gather->pending = inos.size();
  gather->done = std::move(done);
  for (const meta::Ino ino : inos) {
    flush_inode(ino, due, [gather](Outcome<Reply<Nothing>> out) {
      if ((gather->first.ok() && gather->first.value.ok()) && (!out.ok() || !out.value.ok())) gather->first = std::move(out);
      if (--gather->pending == 0) gather->done(std::move(gather->first));
    });
  }
}

}  // namespace ath::fs
