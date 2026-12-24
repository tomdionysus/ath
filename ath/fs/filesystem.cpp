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
#include <utility>

namespace ath::fs {

using dannan::contract::Fault;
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
};

uint64_t Filesystem::Inode::appended() const noexcept {
  uint64_t bytes = tail.size();
  for (const AppendPiece& piece : appends) bytes += piece.bytes.size();
  return bytes;
}

Filesystem::Filesystem(Ports ports, const dannan::contract::TimeSource& time, Executor strand, meta::SessionId session, Limits limits,
                       dannan::status::ScopedLogger log)
    : _metadata(ports.metadata),
      _pieces(ports.pieces),
      _hash(ports.hash),
      _cutter(ports.cutter),
      _pins(ports.pins),
      _time(time),
      _strand(std::move(strand)),
      _session(session),
      _limits(limits),
      _log(std::move(log)) {}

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
  _metadata.readdir(dir, after, max, deadline, std::move(executor), std::move(done));
}

void Filesystem::readlink(meta::InodeRef ino, Deadline deadline, Executor executor, Answer<std::string> done) {
  if (_stopped) return answer(executor, std::move(done), stopped<std::string>());
  _metadata.readlink(ino, deadline, std::move(executor), std::move(done));
}

void Filesystem::make(meta::InodeRef parent, std::string name, meta::NewNode node, meta::Caller caller, Deadline deadline, Executor executor,
                      Answer<meta::Attr> done) {
  if (_stopped) return answer(executor, std::move(done), stopped<meta::Attr>());
  _metadata.make(parent, std::move(name), std::move(node), std::move(caller), deadline, std::move(executor), std::move(done));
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
                        Deadline deadline, Executor executor, Answer<Nothing> done) {
  if (_stopped) return answer(executor, std::move(done), stopped<Nothing>());
  _metadata.rename(parent, std::move(name), new_parent, std::move(new_name), flag, std::move(caller), deadline, std::move(executor), std::move(done));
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
    _metadata.getattr(
        ino, *rest, _strand,
        [this, ino, flags, caller = std::move(caller), due, executor = std::move(executor), done = std::move(done)](Outcome<Reply<meta::Attr>> attr) mutable {
          if (!attr.ok() || !attr.value.ok()) return answer(executor, std::move(done), carry<Handle>(attr));
          if (attr.value.value.type == meta::Type::directory) return answer(executor, std::move(done), refused<Handle>(Error::is_directory));
          if (attr.value.value.type != meta::Type::regular) return answer(executor, std::move(done), refused<Handle>(Error::invalid));
          const meta::Generation generation = attr.value.value.generation;
          const auto to_hold = left(due);
          if (!to_hold) return answer(executor, std::move(done), expired<Handle>());
          _metadata.hold(ino, _session, *to_hold, _strand,
                         [this, ino, generation, size = attr.value.value.size, flags, caller = std::move(caller), due, executor = std::move(executor),
                          done = std::move(done)](Outcome<Reply<Nothing>> held) mutable {
                           if (!held.ok() || !held.value.ok()) return answer(executor, std::move(done), carry<Handle>(held));
                           if (_stopped || _open.size() >= _limits.handles) {
                             _metadata.release(ino, _session, std::chrono::seconds(5), _strand, [](Outcome<Reply<Nothing>>) {});
                             return answer(executor, std::move(done), _stopped ? stopped<Handle>() : refused<Handle>(Error::too_many_files));
                           }
                           const Handle handle = _next_handle++;
                           _open.emplace(handle, Open{ino.ino, generation, flags, caller});
                           Inode& inode = _inodes[ino.ino];
                           if (inode.handles == 0 && !inode.busy && inode.buffered() == 0) inode.generation = generation;
                           inode.size_seen = size;
                           ++inode.handles;
                           if (!(flags.truncate && flags.write))
                             return answer(executor, std::move(done), Outcome<Reply<Handle>>::success(Reply<Handle>::success(handle)));
                           meta::SetAttr zero;
                           zero.size = 0;
                           size_change(meta::InodeRef{ino.ino, generation}, zero, caller, due, _strand,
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
    const meta::InodeRef ref{open->second.ino, open->second.generation};
    length = std::min(length, _limits.read_max);
    if (offset >= data::max_file_size) length = 0;
    length = std::min(length, data::max_file_size - std::min(offset, data::max_file_size));
    read_parts(ref, offset, length, {}, due, std::move(executor), std::move(done));
  });
}

void Filesystem::read_parts(meta::InodeRef ref, uint64_t offset, uint64_t length, data::Bytes got, Due due, Executor executor, Answer<data::Bytes> done) {
  if (_stopped) return answer(executor, std::move(done), stopped<data::Bytes>());
  // A part's plan is one extents answer, one snapshot (POSIX read atomicity, M.23).
  const uint64_t part = std::min({length, _limits.io_max, meta::extents_range_max});
  settle(ref.ino, due,
         [this, ref, offset, length, part, got = std::move(got), due, executor = std::move(executor),
          done = std::move(done)](Outcome<Reply<Nothing>> settled) mutable {
           if (settled.ok() && settled.value.ok()) return read_part(ref, offset, length, part, std::move(got), due, std::move(executor), std::move(done));
           // After others read, what was read, as below.
           if (got.empty()) return answer(executor, std::move(done), carry<data::Bytes>(settled));
           answer(executor, std::move(done), Outcome<Reply<data::Bytes>>::success(Reply<data::Bytes>::success(std::move(got))));
         });
}

void Filesystem::read_part(meta::InodeRef ref, uint64_t offset, uint64_t length, uint64_t part, data::Bytes got, Due due, Executor executor,
                           Answer<data::Bytes> done) {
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
                    [this, ref, offset, length, part, got = std::move(got), flushing = std::move(flushing), dirty = std::move(dirty), buffered_end, appended,
                     due, sent = append_sent(ref.ino), executor = std::move(executor), done = std::move(done)](Outcome<Reply<data::ExtentRange>> map) mutable {
                      if (!map.ok() || !map.value.ok()) return answer(executor, std::move(done), carry<data::Bytes>(map));
                      // An append sent since may be in the plan or not: plan again.
                      if (append_sent(ref.ino) != sent) return read_parts(ref, offset, length, std::move(got), due, std::move(executor), std::move(done));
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
                      read_planned(
                          map.value.value, offset, part, std::move(flushing), std::move(dirty), buffered_end, due, _strand,
                          [this, ref, offset, length, part, got = std::move(got), due, executor = std::move(executor),
                           done = std::move(done)](Outcome<Reply<data::Bytes>> read) mutable {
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
                            read_parts(ref, offset + part, length - part, std::move(got), due, std::move(executor), std::move(done));
                          });
                    });
}

void Filesystem::read_planned(const data::ExtentRange& map, uint64_t offset, uint64_t length, WriteBuffer flushing, WriteBuffer dirty, uint64_t buffered_end,
                              Due due, Executor executor, Answer<data::Bytes> done) {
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
    _pieces.get(segment.piece->object, segment.piece_offset, segment.length, dannan::sched::WorkClass::loader, *rest, _strand,
                [gather, finish, at = segment.offset - offset](Outcome<data::Bytes> got) {
                  if (!got.ok()) {
                    if (gather->first.ok()) gather->first = std::move(got);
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

void Filesystem::write(Handle handle, uint64_t offset, data::Bytes bytes, Deadline deadline, Executor executor, Answer<uint64_t> done) {
  if (_stopped) return answer(executor, std::move(done), stopped<uint64_t>());
  const Due due = due_in(deadline);
  boost::asio::post(_strand, [this, handle, offset, bytes = std::move(bytes), due, executor = std::move(executor), done = std::move(done)]() mutable {
    const auto open = _open.find(handle);
    if (open == _open.end() || !open->second.flags.write) return answer(executor, std::move(done), refused<uint64_t>(Error::bad_handle));
    if (bytes.size() > _limits.io_max) return answer(executor, std::move(done), refused<uint64_t>(Error::invalid));
    if (!open->second.flags.append) return write_when_room(handle, offset, std::move(bytes), due, std::move(executor), std::move(done));
    // D.4: the engine says where the end is when the bytes are committed. They must fit after the end
    // last seen; when they do not, it may have come down since, so the file is looked at.
    const Inode& inode = _inodes[open->second.ino];
    const uint64_t end = std::max(inode.size_seen, inode.ranges_end()) + inode.appended();
    if (end <= data::max_file_size && bytes.size() <= data::max_file_size - end)
      return write_when_room(handle, std::nullopt, std::move(bytes), due, std::move(executor), std::move(done));
    look_attr(meta::InodeRef{open->second.ino, open->second.generation}, due, _strand,
              [this, handle, bytes = std::move(bytes), due, executor = std::move(executor), done = std::move(done)](Outcome<Reply<meta::Attr>> attr) mutable {
                if (!attr.ok() || !attr.value.ok()) return answer(executor, std::move(done), carry<uint64_t>(attr));
                if (attr.value.value.size > data::max_file_size || bytes.size() > data::max_file_size - attr.value.value.size)
                  return answer(executor, std::move(done), refused<uint64_t>(Error::file_too_big));
                write_when_room(handle, std::nullopt, std::move(bytes), due, std::move(executor), std::move(done));
              });
  });
}

void Filesystem::write_when_room(Handle handle, std::optional<uint64_t> offset, data::Bytes bytes, Due due, Executor executor, Answer<uint64_t> done) {
  const auto open = _open.find(handle);
  if (open == _open.end()) return answer(executor, std::move(done), refused<uint64_t>(Error::bad_handle));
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
  answer(executor, std::move(done), Outcome<Reply<uint64_t>>::success(Reply<uint64_t>::success(taken)));
}

void Filesystem::flush(Handle handle, Deadline deadline, Executor executor, Answer<Nothing> done) {
  if (_stopped) return answer(executor, std::move(done), stopped<Nothing>());
  const Due due = due_in(deadline);
  boost::asio::post(_strand, [this, handle, due, executor = std::move(executor), done = std::move(done)]() mutable {
    const auto open = _open.find(handle);
    if (open == _open.end()) return answer(executor, std::move(done), refused<Nothing>(Error::bad_handle));
    flush_inode(open->second.ino, due, [this, executor = std::move(executor), done = std::move(done)](Outcome<Reply<Nothing>> out) mutable {
      answer(executor, std::move(done), std::move(out));
    });
  });
}

void Filesystem::release(Handle handle, Deadline deadline, Executor executor, Answer<Nothing> done) {
  const Due due = due_in(deadline);
  boost::asio::post(_strand, [this, handle, due, executor = std::move(executor), done = std::move(done)]() mutable {
    const auto open = _open.find(handle);
    if (open == _open.end()) return answer(executor, std::move(done), refused<Nothing>(Error::bad_handle));
    const meta::Ino ino = open->second.ino;
    _open.erase(open);
    --_inodes[ino].handles;
    flush_inode(ino, due, [this, ino, due, executor = std::move(executor), done = std::move(done)](Outcome<Reply<Nothing>> flushed) mutable {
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

// Flushing, on the strand.

void Filesystem::flush_inode(meta::Ino ino, Due due, Answer<Nothing> done) {
  const auto it = _inodes.find(ino);
  const auto succeeded = Outcome<Reply<Nothing>>::success(Reply<Nothing>::success());
  if (it == _inodes.end() || (!it->second.busy && it->second.buffered() == 0)) return answer(_strand, std::move(done), succeeded);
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
  if (inode.current) inode.current->due = std::min(inode.current->due, due);
}

void Filesystem::start_round(meta::Ino ino) {
  Inode& inode = _inodes[ino];
  inode.busy = true;
  auto round = std::make_shared<Round>();
  round->ino = ino;
  round->writer = inode.writer;
  round->due = inode.round.front().first;
  for (const auto& waiter : inode.round) round->due = std::min(round->due, waiter.first);
  // All of it moves first, so a failure below gives every byte back.
  const WriteBuffer::Ranges taken = inode.dirty.take();
  for (const auto& [offset, bytes] : taken) inode.flushing.add(offset, bytes);
  inode.current = round;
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
  if (ranges_done && inode.appends.empty()) return end_round(round, Outcome<Reply<Nothing>>::success(Reply<Nothing>::success()));
  const auto rest = left(round->due);
  if (!rest) return end_round(round, expired<Nothing>());
  const data::Bytes& bytes = ranges_done ? inode.appends.front().bytes : round->pieces[round->at].bytes;
  data::PieceRef ref{_hash.digest(bytes), {}, bytes.size()};
  _pieces.put(bytes, dannan::sched::WorkClass::foreground, *rest, _strand, [this, round, ref = std::move(ref)](Outcome<data::Bytes> put) mutable {
    if (!put.ok()) return end_round(round, Outcome<Reply<Nothing>>::failure(put.fault, "storing a piece: " + put.message));
    ref.object = std::move(put.value);
    const auto to_stage = left(round->due);
    if (!to_stage) return end_round(round, expired<Nothing>());
    // A copy: the callback below takes `ref`, and argument order is unspecified.
    const data::Bytes to_hold_object = ref.object;
    _pins.stage(_session, to_hold_object, *to_stage, _strand, [this, round, ref = std::move(ref)](Outcome<Nothing> staged) mutable {
      if (!staged.ok()) return end_round(round, Outcome<Reply<Nothing>>::failure(staged.fault, "staging a piece: " + staged.message));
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
  _metadata.write(meta::InodeRef{round->ino, _inodes[round->ino].generation}, offset, piece, 0, size, round->writer, *rest, _strand,
                  [this, round, object = piece.object, offset, size](Outcome<Reply<meta::Attr>> committed) {
                    if (!committed.ok() || !committed.value.ok()) return end_round(round, carry<Nothing>(committed));
                    Inode& inode = _inodes[round->ino];
                    const uint64_t before = inode.flushing.bytes();
                    inode.flushing.drop(offset, size);
                    _dirty -= before - inode.flushing.bytes();
                    unstage(round, object);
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
  // Committed: the hold has done its work. A failed unstage leaves it to the session's end.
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
    // What was not committed goes back beneath what was written since.
    inode.dirty.restore(inode.flushing.take());
  }
  _dirty = _dirty + inode.buffered() - before;
  if (!result.ok() || !result.value.ok())
    _log.debug(std::string("a flush ended without committing everything: ") + result.message + meta::error_name(result.value.error));
  auto waiters = std::exchange(inode.round, {});
  inode.busy = false;
  inode.current.reset();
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
  if (inode.handles == 0 && !inode.busy && inode.buffered() == 0 && inode.next.empty()) _inodes.erase(it);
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
