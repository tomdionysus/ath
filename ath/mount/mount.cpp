//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "ath/mount/mount.h"

#include <fcntl.h>
#include <sys/stat.h>

#include <algorithm>
#include <boost/asio/post.hpp>
#include <cerrno>
#include <utility>

#include "ath/mount/errno.h"

namespace ath::mount {

using dannan::contract::Deadline;
using dannan::contract::Executor;
using dannan::contract::Fault;
using dannan::contract::Nothing;
using dannan::contract::Outcome;
using dannan::contract::Schedule;

namespace {

fs::OpenFlags open_flags(int flags) {
  const int access = flags & O_ACCMODE;
  fs::OpenFlags out;
  out.read = access == O_RDONLY || access == O_RDWR;
  out.write = access == O_WRONLY || access == O_RDWR;
  out.append = (flags & O_APPEND) != 0;
  out.truncate = (flags & O_TRUNC) != 0;
#ifdef O_NOATIME
  out.noatime = (flags & O_NOATIME) != 0;
#endif
  return out;
}

// What a listxattr answer carries: each name followed by a NUL.
data::Bytes name_list(const std::vector<std::string>& names) {
  data::Bytes out;
  for (const auto& name : names) {
    out.insert(out.end(), name.begin(), name.end());
    out.push_back(0);
  }
  return out;
}

// X.4: the length for a size of 0, ERANGE for a short buffer, else the bytes.
void answer_sized(Reply& reply, const data::Bytes& value, size_t size) {
  if (size == 0) return reply.xattr_size(value.size());
  if (value.size() > size) return reply.error(ERANGE);
  reply.data(value);
}

// Linux's numbers, which the protocol carries on every platform.
constexpr uint32_t falloc_keep_size = 0x01;
constexpr uint32_t falloc_punch_hole = 0x02;
constexpr uint32_t falloc_zero_range = 0x10;
constexpr uint32_t rename_noreplace = 1u << 0;
constexpr uint32_t rename_exchange = 1u << 1;
constexpr uint32_t rename_whiteout = 1u << 2;

}  // namespace

std::optional<Allocate> allocate_of_mode(uint32_t mode) noexcept {
  switch (mode) {
    case 0:
    case falloc_keep_size:
      return Allocate::reserve;
    case falloc_punch_hole | falloc_keep_size:
      return Allocate::punch;
    case falloc_zero_range:
      return Allocate::zero;
    case falloc_zero_range | falloc_keep_size:
      return Allocate::zero_keep_size;
    default:
      return std::nullopt;
  }
}

std::optional<meta::RenameFlag> rename_flag_of(uint32_t flags) noexcept {
  switch (flags) {
    case 0:
      return meta::RenameFlag::none;
    case rename_noreplace:
      return meta::RenameFlag::noreplace;
    case rename_exchange:
      return meta::RenameFlag::exchange;
    case rename_whiteout:
      return meta::RenameFlag::whiteout;
    default:
      return std::nullopt;
  }
}

std::optional<meta::Type> type_of_mode(uint32_t mode) noexcept {
  switch (mode & S_IFMT) {
    case S_IFREG:
      return meta::Type::regular;
    case S_IFDIR:
      return meta::Type::directory;
    case S_IFLNK:
      return meta::Type::symlink;
    case S_IFIFO:
      return meta::Type::fifo;
    case S_IFSOCK:
      return meta::Type::socket;
    case S_IFCHR:
      return meta::Type::char_device;
    case S_IFBLK:
      return meta::Type::block_device;
    default:
      return std::nullopt;
  }
}

// One kernel request, from admission until it is answered and every call holding it has ended. Its
// end lowers the count it was admitted against.
struct Mount::Pending {
  Pending(ReplyPtr reply_, bool change_, std::atomic<size_t>& counted_) : reply(std::move(reply_)), change(change_), counted(counted_) {}
  ~Pending() { --counted; }
  Pending(const Pending&) = delete;
  Pending& operator=(const Pending&) = delete;

  // The reply, marked answered: the caller answers through it now.
  Reply& answer() {
    answered = true;
    return *reply;
  }
  void fail(int errnum) {
    if (answered) return;
    answered = true;
    reply->error(errnum);
  }

  const ReplyPtr reply;
  // A change that timed out may have committed, so it is not tried again.
  const bool change;
  std::atomic<size_t>& counted;
  // On the strand, once the first engine call is made.
  bool answered = false;
  bool waiting = false;
  // Waits for a lock, and so for the cluster, until it is granted or interrupted.
  bool endless = false;
  // Its bound on waiting for the cluster is booked, and has passed.
  bool bounded = false;
  bool lapsed = false;
  // The kernel says so once, so it is kept for a wait that begins later.
  bool interrupted = false;
  // Takes a lock: a conflict is another holder's, not a failure.
  bool takes_lock = false;
  // The wait for a lock under way.
  std::optional<fs::Filesystem::Ticket> ticket;
  // The inodes it names, as the kernel knows them.
  std::vector<meta::Ino> names;
  // The founding its last call was made in, and the only one its next may be made in.
  uint64_t founding = 0;
  std::optional<uint64_t> only_in;
  // The next attempt, while waiting; it holds the request only weakly.
  std::function<void()> retry;
};

Mount::Mount(fs::Filesystem& filesystem, Schedule schedule, Executor strand, WhenReachable when_reachable, Capacity capacity, Options options,
             dannan::status::ScopedLogger log)
    : _filesystem(filesystem),
      _schedule(std::move(schedule)),
      _strand(std::move(strand)),
      _when_reachable(std::move(when_reachable)),
      _capacity(std::move(capacity)),
      _options(options),
      _log(std::move(log)) {}

Mount::PendingPtr Mount::admit(ReplyPtr reply, bool change, Admission admission) {
  if (_stopped) {
    reply->error(EIO);
    return nullptr;
  }
  const bool waits = admission == Admission::waits_for_lock;
  std::atomic<size_t>& counted = waits ? _lock_waits : _in_flight;
  const size_t bound = waits ? _options.lock_waits : _options.in_flight;
  if (counted.fetch_add(1) >= bound && admission != Admission::gives_up) {
    --counted;
    reply->error(waits ? ENOLCK : EAGAIN);
    return nullptr;
  }
  auto pending = std::make_shared<Pending>(std::move(reply), change, counted);
  std::weak_ptr<Pending> weak = pending;
  pending->reply->on_interrupt([this, weak] {
    boost::asio::post(_strand, [this, weak] {
      if (auto held = weak.lock()) interrupted(held);
    });
  });
  return pending;
}

template <typename T, typename Call, typename Decided>
void Mount::attempt(PendingPtr pending, Call call, Decided decided) {
  // Each try is made on the strand: a call names its inodes by what the kernel was told (known_ref),
  // which is kept there.
  boost::asio::post(_strand, [this, pending = std::move(pending), call = std::move(call), decided = std::move(decided)]() mutable {
    try_once<T>(std::move(pending), std::move(call), std::move(decided));
  });
}

template <typename T, typename Call, typename Decided>
void Mount::try_once(PendingPtr pending, Call call, Decided decided) {
  if (pending->answered) return;
  if (pending->only_in && *pending->only_in != _founding) return pending->fail(EIO);
  if (std::any_of(pending->names.begin(), pending->names.end(), [this](meta::Ino ino) { return left_behind(ino); })) return pending->fail(ESTALE);
  pending->founding = _founding;
  call(_options.deadline, _strand, [this, pending, call, decided](Outcome<meta::Reply<T>> out) mutable {
    pending->ticket.reset();
    if (pending->answered) return;
    if (out.ok()) {
      if (!out.value.ok()) return pending->fail(errno_of(out.value.error));
      return decided(pending, std::move(out.value.value));
    }
    if (pending->takes_lock && out.fault == Fault::conflict) return pending->fail(EAGAIN);
    if (pending->interrupted && out.fault == Fault::cancelled) return pending->fail(EINTR);
    // The engine did not decide. Unreached, it changed nothing; timed out, a change may have committed.
    const bool again = out.fault == Fault::unavailable || (out.fault == Fault::timed_out && !pending->change);
    const bool may_wait = pending->endless || (!pending->lapsed && _options.cluster_wait.count() > 0);
    if (!again || !may_wait || _stopped) {
      if (out.fault == Fault::timed_out && pending->change) _log.warn("a change timed out and may have committed; answered EIO: " + out.message);
      return pending->fail(EIO);
    }
    std::weak_ptr<Pending> weak = pending;
    pending->retry = [this, weak, call, decided]() mutable {
      if (auto held = weak.lock()) attempt<T>(std::move(held), call, decided);
    };
    wait(std::move(pending));
  });
}

void Mount::wait(PendingPtr pending) {
  if (pending->interrupted) return pending->fail(EINTR);
  pending->waiting = true;
  if (!pending->bounded && !pending->endless) {
    pending->bounded = true;
    std::weak_ptr<Pending> weak = pending;
    _schedule(_options.cluster_wait, [this, strand = _strand, weak] {
      if (weak.expired()) return;
      boost::asio::post(strand, [this, weak] {
        if (auto held = weak.lock()) lapse(held);
      });
    });
  }
  _waiting.push_back(std::move(pending));
  if (_subscribed) return;
  _subscribed = true;
  _when_reachable([this] { boost::asio::post(_strand, [this] { reachable(); }); });
}

void Mount::lapse(const PendingPtr& pending) {
  if (pending->answered) return;
  if (pending->waiting) return give_up(pending, EIO);
  pending->lapsed = true;
}

void Mount::give_up(const PendingPtr& pending, int errnum) {
  pending->waiting = false;
  pending->retry = nullptr;
  _waiting.erase(std::remove(_waiting.begin(), _waiting.end(), pending), _waiting.end());
  pending->fail(errnum);
}

void Mount::reachable() {
  _subscribed = false;
  auto waiting = std::move(_waiting);
  _waiting.clear();
  for (auto& pending : waiting) {
    pending->waiting = false;
    auto retry = std::move(pending->retry);
    pending->retry = nullptr;
    if (_stopped) {
      pending->fail(EIO);
    } else if (retry) {
      retry();
    }
  }
  auto unsettled = std::move(_unsettled);
  _unsettled.clear();
  for (const meta::Ino ino : unsettled) settle(ino);
}

void Mount::interrupted(const PendingPtr& pending) {
  pending->interrupted = true;
  if (pending->ticket) return _filesystem.interrupt_lock(*pending->ticket);
  if (pending->waiting) give_up(pending, EINTR);
}

void Mount::stop() {
  _stopped = true;
  boost::asio::post(_strand, [this] {
    auto waiting = std::move(_waiting);
    _waiting.clear();
    for (auto& pending : waiting) {
      pending->waiting = false;
      pending->retry = nullptr;
      pending->fail(EIO);
    }
  });
}

// Lookup counts.

void Mount::raise(const meta::Attr& attr, uint64_t count, uint64_t founding) {
  Known& known = _known[attr.ino];
  known.count += count;
  // The kernel's entry names this file from now on (decision 52), unless it came late from an earlier founding.
  if (founding >= known.founding) {
    known.founding = founding;
    known.generation = attr.generation;
  }
  settle(attr.ino);
}

bool Mount::left_behind(meta::Ino ino) const {
  const auto it = _known.find(ino);
  return ino != meta::root_ino && it != _known.end() && it->second.founding != _founding;
}

void Mount::founded() {
  boost::asio::post(_strand, [this] {
    ++_founding;
    std::vector<meta::Ino> held;
    for (const auto& [ino, known] : _known) {
      if (known.held) held.push_back(ino);
    }
    for (const meta::Ino ino : held) settle(ino);
  });
}

meta::InodeRef Mount::known_ref(meta::Ino ino) const {
  const auto it = _known.find(ino);
  return {ino, it == _known.end() ? meta::Generation{0} : it->second.generation};
}

void Mount::forget(meta::Ino ino, uint64_t count) {
  boost::asio::post(_strand, [this, ino, count] {
    const auto it = _known.find(ino);
    if (it == _known.end()) return;
    it->second.count -= std::min(count, it->second.count);
    settle(ino);
  });
}

void Mount::settle(meta::Ino ino) {
  const auto it = _known.find(ino);
  if (it == _known.end() || it->second.busy) return;
  Known& known = it->second;
  // A hold of an earlier founding is let go before one of this is taken.
  const bool want = known.count > 0 && !left_behind(ino) && (!known.held || known.held_in == _founding);
  if (want == known.held) {
    if (known.count == 0) _known.erase(it);
    return;
  }
  if (_stopped) return;
  known.busy = true;
  if (want) known.held_as = known.generation;
  auto settled = [this, ino, want, founding = _founding](Outcome<meta::Reply<Nothing>> out) {
    auto& entry = _known[ino];
    entry.busy = false;
    if (!out.ok()) {
      // Tried again when the cluster is reachable; the count may have moved by then.
      _unsettled.insert(ino);
      if (!_subscribed) {
        _subscribed = true;
        _when_reachable([this] { boost::asio::post(_strand, [this] { reachable(); }); });
      }
      return;
    }
    // A refused hold is an inode the filesystem no longer has (stale), and a refused let-go one the
    // session did not hold: either way, the session holds nothing.
    entry.held = want && out.value.ok();
    entry.held_in = founding;
    if (want && !entry.held && founding == _founding) {
      _log.debug("the kernel knows an inode the filesystem no longer has: " + std::to_string(ino));
      return;
    }
    settle(ino);
  };
  if (want) {
    _filesystem.hold(known_ref(ino), _options.deadline, _strand, std::move(settled));
  } else {
    _filesystem.let_go({ino, known.held_as}, _options.deadline, _strand, std::move(settled));
  }
}

uint64_t Mount::lookups(meta::Ino ino) const {
  const auto it = _known.find(ino);
  return it == _known.end() ? 0 : it->second.count;
}

bool Mount::held(meta::Ino ino) const {
  const auto it = _known.find(ino);
  return it != _known.end() && it->second.held;
}

// The namespace.

void Mount::lookup(meta::Ino parent, std::string name, ReplyPtr reply) {
  auto request = admit(std::move(reply), false);
  if (!request) return;
  request->names = {parent};
  attempt<meta::Attr>(
      std::move(request),
      [this, parent, name](Deadline deadline, Executor executor, auto done) {
        _filesystem.lookup(known_ref(parent), name, deadline, executor, std::move(done));
      },
      [this](const PendingPtr& pending, meta::Attr attr) {
        raise(attr, 1, pending->founding);
        pending->answer().entry(attr);
      });
}

void Mount::getattr(meta::Ino ino, ReplyPtr reply) {
  auto request = admit(std::move(reply), false);
  if (!request) return;
  request->names = {ino};
  attempt<meta::Attr>(
      std::move(request),
      [this, ino](Deadline deadline, Executor executor, auto done) { _filesystem.getattr(known_ref(ino), deadline, executor, std::move(done)); },
      [](const PendingPtr& pending, meta::Attr attr) { pending->answer().attr(attr); });
}

void Mount::setattr(meta::Ino ino, meta::SetAttr set, meta::Caller caller, ReplyPtr reply, std::optional<fs::Handle> through) {
  auto request = admit(std::move(reply), true);
  if (!request) return;
  request->names = {ino};
  auto change = [this, ino, set, caller](PendingPtr pending) {
    attempt<meta::Attr>(
        std::move(pending),
        [this, ino, set, caller](Deadline deadline, Executor executor, auto done) {
          _filesystem.setattr(known_ref(ino), set, caller, deadline, executor, std::move(done));
        },
        [](const PendingPtr& changed, meta::Attr attr) { changed->answer().attr(attr); });
  };
  if (!through) return change(std::move(request));
  attempt<Nothing>(
      std::move(request),
      [this, handle = *through](Deadline deadline, Executor executor, auto done) { _filesystem.stands(handle, deadline, executor, std::move(done)); },
      [change](const PendingPtr& pending, Nothing) { change(pending); });
}

void Mount::readlink(meta::Ino ino, ReplyPtr reply) {
  auto request = admit(std::move(reply), false);
  if (!request) return;
  request->names = {ino};
  attempt<std::string>(
      std::move(request),
      [this, ino](Deadline deadline, Executor executor, auto done) { _filesystem.readlink(known_ref(ino), deadline, executor, std::move(done)); },
      [](const PendingPtr& pending, std::string target) { pending->answer().link_target(target); });
}

void Mount::make(meta::Ino parent, std::string name, meta::NewNode node, meta::Caller caller, ReplyPtr reply) {
  auto request = admit(std::move(reply), true);
  if (!request) return;
  request->names = {parent};
  attempt<meta::Attr>(
      std::move(request),
      [this, parent, name, node, caller](Deadline deadline, Executor executor, auto done) {
        _filesystem.make(known_ref(parent), name, node, caller, deadline, executor, std::move(done));
      },
      [this](const PendingPtr& pending, meta::Attr attr) {
        raise(attr, 1, pending->founding);
        pending->answer().entry(attr);
      });
}

void Mount::link(meta::Ino ino, meta::Ino parent, std::string name, meta::Caller caller, ReplyPtr reply) {
  auto request = admit(std::move(reply), true);
  if (!request) return;
  request->names = {ino, parent};
  attempt<meta::Attr>(
      std::move(request),
      [this, ino, parent, name, caller](Deadline deadline, Executor executor, auto done) {
        _filesystem.link(known_ref(ino), known_ref(parent), name, caller, deadline, executor, std::move(done));
      },
      [this](const PendingPtr& pending, meta::Attr attr) {
        raise(attr, 1, pending->founding);
        pending->answer().entry(attr);
      });
}

void Mount::unlink(meta::Ino parent, std::string name, meta::Caller caller, ReplyPtr reply) {
  auto request = admit(std::move(reply), true);
  if (!request) return;
  request->names = {parent};
  attempt<Nothing>(
      std::move(request),
      [this, parent, name, caller](Deadline deadline, Executor executor, auto done) {
        _filesystem.unlink(known_ref(parent), name, caller, deadline, executor, std::move(done));
      },
      [](const PendingPtr& pending, Nothing) { pending->answer().error(0); });
}

void Mount::rmdir(meta::Ino parent, std::string name, meta::Caller caller, ReplyPtr reply) {
  auto request = admit(std::move(reply), true);
  if (!request) return;
  request->names = {parent};
  attempt<Nothing>(
      std::move(request),
      [this, parent, name, caller](Deadline deadline, Executor executor, auto done) {
        _filesystem.rmdir(known_ref(parent), name, caller, deadline, executor, std::move(done));
      },
      [](const PendingPtr& pending, Nothing) { pending->answer().error(0); });
}

void Mount::rename(meta::Ino parent, std::string name, meta::Ino new_parent, std::string new_name, meta::RenameFlag flag, meta::Caller caller, ReplyPtr reply) {
  auto request = admit(std::move(reply), true);
  if (!request) return;
  request->names = {parent, new_parent};
  const fs::Decided decided = _options.cluster_exclusive && flag == meta::RenameFlag::noreplace ? fs::Decided::by_cluster : fs::Decided::here;
  attempt<Nothing>(
      std::move(request),
      [this, parent, name, new_parent, new_name, flag, caller, decided](Deadline deadline, Executor executor, auto done) {
        _filesystem.rename(known_ref(parent), name, known_ref(new_parent), new_name, flag, caller, deadline, executor, std::move(done), decided);
      },
      [](const PendingPtr& pending, Nothing) { pending->answer().error(0); });
}

// Open files.

void Mount::open(meta::Ino ino, int flags, meta::Caller caller, ReplyPtr reply) {
  auto request = admit(std::move(reply), true);
  if (!request) return;
  request->names = {ino};
  const fs::OpenFlags how = open_flags(flags);
  attempt<fs::Handle>(
      std::move(request),
      [this, ino, how, caller](Deadline deadline, Executor executor, auto done) {
        _filesystem.open(known_ref(ino), how, caller, deadline, executor, std::move(done));
      },
      [](const PendingPtr& pending, fs::Handle handle) { pending->answer().open(handle); });
}

void Mount::create(meta::Ino parent, std::string name, uint32_t mode, uint32_t umask, int flags, meta::Caller caller, ReplyPtr reply) {
  auto request = admit(std::move(reply), true);
  if (!request) return;
  request->names = {parent};
  const meta::NewNode node{meta::Type::regular, mode & meta::mode_bits, 0, {}, umask};
  const fs::OpenFlags how = open_flags(flags);
  const fs::Decided decided = _options.cluster_exclusive && (flags & O_EXCL) != 0 ? fs::Decided::by_cluster : fs::Decided::here;
  attempt<meta::Attr>(
      std::move(request),
      [this, parent, name, node, caller, decided](Deadline deadline, Executor executor, auto done) {
        _filesystem.make(known_ref(parent), name, node, caller, deadline, executor, std::move(done), decided);
      },
      [this, how, caller](const PendingPtr& pending, meta::Attr attr) {
        pending->names.clear();
        pending->only_in = pending->founding;
        attempt<fs::Handle>(
            pending,
            [this, ino = meta::InodeRef{attr.ino, attr.generation}, how, caller](Deadline deadline, Executor executor, auto done) {
              _filesystem.open(ino, how, caller, deadline, executor, std::move(done));
            },
            [this, attr](const PendingPtr& opened, fs::Handle handle) {
              raise(attr, 1, opened->founding);
              opened->answer().create(attr, handle);
            });
      });
}

void Mount::read(fs::Handle handle, uint64_t offset, uint64_t size, ReplyPtr reply) {
  auto request = admit(std::move(reply), false);
  if (!request) return;
  attempt<data::Bytes>(
      std::move(request),
      [this, handle, offset, size](Deadline deadline, Executor executor, auto done) {
        _filesystem.read(handle, offset, size, deadline, executor, std::move(done));
      },
      [](const PendingPtr& pending, data::Bytes bytes) { pending->answer().data(bytes); });
}

void Mount::seek(fs::Handle handle, uint64_t offset, meta::Seek what, ReplyPtr reply) {
  auto request = admit(std::move(reply), false);
  if (!request) return;
  attempt<uint64_t>(
      std::move(request),
      [this, handle, offset, what](Deadline deadline, Executor executor, auto done) {
        _filesystem.seek(handle, offset, what, deadline, executor, std::move(done));
      },
      [](const PendingPtr& pending, uint64_t found) { pending->answer().position(found); });
}

void Mount::write(fs::Handle handle, uint64_t offset, data::Bytes bytes, ReplyPtr reply) {
  auto request = admit(std::move(reply), true);
  if (!request) return;
  attempt<uint64_t>(
      std::move(request),
      [this, handle, offset, bytes = std::move(bytes)](Deadline deadline, Executor executor, auto done) {
        _filesystem.write(handle, offset, bytes, deadline, executor, std::move(done));
      },
      [](const PendingPtr& pending, uint64_t count) { pending->answer().written(count); });
}

void Mount::flush(fs::Handle handle, ReplyPtr reply) {
  auto request = admit(std::move(reply), false);
  if (!request) return;
  attempt<Nothing>(
      std::move(request), [this, handle](Deadline deadline, Executor executor, auto done) { _filesystem.flush(handle, deadline, executor, std::move(done)); },
      [](const PendingPtr& pending, Nothing) { pending->answer().error(0); });
}

void Mount::close(fs::Handle handle, uint64_t owner, ReplyPtr reply) {
  auto request = admit(std::move(reply), false, Admission::gives_up);
  if (!request) return;
  const lock::Holder holder{lock::Kind::record, owner};
  attempt<Nothing>(
      std::move(request),
      [this, handle, holder](Deadline deadline, Executor executor, auto done) { _filesystem.close(handle, holder, deadline, executor, std::move(done)); },
      [](const PendingPtr& pending, Nothing) { pending->answer().error(0); });
}

void Mount::release(fs::Handle handle, ReplyPtr reply) {
  auto request = admit(std::move(reply), true, Admission::gives_up);
  if (!request) return;
  attempt<Nothing>(
      std::move(request), [this, handle](Deadline deadline, Executor executor, auto done) { _filesystem.release(handle, deadline, executor, std::move(done)); },
      [](const PendingPtr& pending, Nothing) { pending->answer().error(0); });
}

void Mount::fallocate(meta::Ino ino, Allocate mode, uint64_t offset, uint64_t length, meta::Caller caller, ReplyPtr reply, std::optional<fs::Handle> through) {
  if (mode == Allocate::reserve) return reply->error(EOPNOTSUPP);
  if (length == 0) return reply->error(EINVAL);
  if (offset > data::max_file_size || length > data::max_file_size - offset) return reply->error(EFBIG);
  auto request = admit(std::move(reply), true);
  if (!request) return;
  request->names = {ino};
  auto change = [this, ino, mode, offset, length, caller](PendingPtr allowed) {
    attempt<meta::Attr>(
        std::move(allowed),
        [this, ino, offset, length, caller](Deadline deadline, Executor executor, auto done) {
          _filesystem.punch(known_ref(ino), offset, length, caller, deadline, executor, std::move(done));
        },
        [this, ino, mode, offset, length, caller](const PendingPtr& pending, meta::Attr attr) {
          const uint64_t end = offset + length;
          if (mode != Allocate::zero || attr.size >= end) return pending->answer().error(0);
          meta::SetAttr grow;
          grow.size = end;
          attempt<meta::Attr>(
              pending,
              [this, ino, grow, caller](Deadline deadline, Executor executor, auto done) {
                _filesystem.setattr(known_ref(ino), grow, caller, deadline, executor, std::move(done));
              },
              [](const PendingPtr& grown, meta::Attr) { grown->answer().error(0); });
        });
  };
  if (!through) return change(std::move(request));
  attempt<Nothing>(
      std::move(request),
      [this, handle = *through](Deadline deadline, Executor executor, auto done) { _filesystem.stands(handle, deadline, executor, std::move(done)); },
      [change](const PendingPtr& pending, Nothing) { change(pending); });
}

// Locks. Each may be asked again after a timeout: taking or giving up twice is the same as once.

void Mount::test_lock(fs::Handle handle, fs::LockAsk ask, ReplyPtr reply) {
  using Found = std::optional<lock::Table::Conflict>;
  auto request = admit(std::move(reply), false);
  if (!request) return;
  attempt<Found>(
      std::move(request),
      [this, handle, ask](Deadline deadline, Executor executor, auto done) { _filesystem.test_lock(handle, ask, deadline, executor, std::move(done)); },
      [](const PendingPtr& pending, Found found) { pending->answer().lock(found); });
}

void Mount::set_lock(fs::Handle handle, fs::LockAsk ask, bool wait, ReplyPtr reply) {
  auto request = admit(std::move(reply), false, wait ? Admission::waits_for_lock : Admission::bounded);
  if (!request) return;
  request->takes_lock = true;
  request->endless = wait;
  std::weak_ptr<Pending> weak = request;
  attempt<Nothing>(
      std::move(request),
      [this, handle, ask, wait, weak](Deadline deadline, Executor executor, auto done) {
        if (!wait) return _filesystem.set_lock(handle, ask, deadline, executor, std::move(done));
        const auto ticket = _filesystem.wait_lock(handle, ask, deadline, executor, std::move(done));
        // The answer is posted to the strand this runs on, so the request is still there.
        const auto pending = weak.lock();
        if (!pending) return;
        pending->ticket = ticket;
        if (pending->interrupted) _filesystem.interrupt_lock(ticket);
      },
      [](const PendingPtr& pending, Nothing) { pending->answer().error(0); });
}

void Mount::drop_lock(fs::Handle handle, lock::Holder holder, uint64_t first, uint64_t last, ReplyPtr reply) {
  auto request = admit(std::move(reply), false, Admission::gives_up);
  if (!request) return;
  attempt<Nothing>(
      std::move(request),
      [this, handle, holder, first, last](Deadline deadline, Executor executor, auto done) {
        _filesystem.drop_lock(handle, holder, first, last, deadline, executor, std::move(done));
      },
      [](const PendingPtr& pending, Nothing) { pending->answer().error(0); });
}

// Directories.

void Mount::opendir(meta::Ino ino, ReplyPtr reply) {
  auto request = admit(std::move(reply), false);
  if (!request) return;
  request->names = {ino};
  attempt<meta::Attr>(
      std::move(request),
      [this, ino](Deadline deadline, Executor executor, auto done) { _filesystem.getattr(known_ref(ino), deadline, executor, std::move(done)); },
      [](const PendingPtr& pending, meta::Attr attr) {
        if (attr.type != meta::Type::directory) return pending->fail(ENOTDIR);
        pending->answer().open(0);
      });
}

void Mount::readdir(meta::Ino ino, uint64_t offset, size_t size, bool plus, ReplyPtr reply) {
  auto request = admit(std::move(reply), false);
  if (!request) return;
  request->names = {ino};
  // An entry takes at least 32 bytes of the kernel's buffer; the reply sends as many as fit.
  const size_t max = std::clamp<size_t>(size / 32, 1, meta::readdir_page_max);
  attempt<meta::DirPage>(
      std::move(request),
      [this, ino, offset, max](Deadline deadline, Executor executor, auto done) {
        _filesystem.readdir(known_ref(ino), offset, max, deadline, executor, std::move(done));
      },
      [this, plus](const PendingPtr& pending, meta::DirPage page) {
        const size_t sent = pending->answer().directory(page.entries, plus);
        if (!plus) return;
        for (size_t i = 0; i < sent && i < page.entries.size(); ++i) {
          const auto& entry = page.entries[i];
          if (entry.name != "." && entry.name != "..") raise(entry.attr, 1, pending->founding);
        }
      });
}

void Mount::directory_done(ReplyPtr reply) { reply->error(0); }

// The filesystem and extended attributes.

void Mount::statfs(ReplyPtr reply) {
  auto request = admit(std::move(reply), false);
  if (!request) return;
  attempt<meta::StatFs>(
      std::move(request), [this](Deadline deadline, Executor executor, auto done) { _filesystem.statfs(deadline, executor, std::move(done)); },
      [this](const PendingPtr& pending, meta::StatFs stat) {
        Usage usage;
        const uint64_t used = (stat.bytes + usage.block_size - 1) / usage.block_size;
        const uint64_t capacity = stat.quota.bytes > 0 ? stat.quota.bytes : _capacity();
        usage.blocks = std::max(capacity / usage.block_size, used);
        usage.blocks_free = usage.blocks - used;
        // No inode table to fill: a file needs at least a block.
        usage.files_free = usage.blocks_free;
        if (stat.quota.inodes > 0) usage.files_free = stat.quota.inodes - std::min(stat.quota.inodes, stat.inodes);
        usage.files = stat.inodes + usage.files_free;
        usage.max_name = stat.max_name;
        pending->answer().usage(usage);
      });
}

void Mount::setxattr(meta::Ino ino, std::string name, data::Bytes value, meta::XattrFlag flag, meta::Caller caller, ReplyPtr reply) {
  auto request = admit(std::move(reply), true);
  if (!request) return;
  request->names = {ino};
  attempt<Nothing>(
      std::move(request),
      [this, ino, name, value = std::move(value), flag, caller](Deadline deadline, Executor executor, auto done) {
        _filesystem.setxattr(known_ref(ino), name, value, flag, caller, deadline, executor, std::move(done));
      },
      [](const PendingPtr& pending, Nothing) { pending->answer().error(0); });
}

void Mount::getxattr(meta::Ino ino, std::string name, size_t size, meta::Caller caller, ReplyPtr reply) {
  auto request = admit(std::move(reply), false);
  if (!request) return;
  request->names = {ino};
  attempt<data::Bytes>(
      std::move(request),
      [this, ino, name, caller](Deadline deadline, Executor executor, auto done) {
        _filesystem.getxattr(known_ref(ino), name, caller, deadline, executor, std::move(done));
      },
      [size](const PendingPtr& pending, data::Bytes value) { answer_sized(pending->answer(), value, size); });
}

void Mount::listxattr(meta::Ino ino, size_t size, meta::Caller caller, ReplyPtr reply) {
  auto request = admit(std::move(reply), false);
  if (!request) return;
  request->names = {ino};
  attempt<std::vector<std::string>>(
      std::move(request),
      [this, ino, caller](Deadline deadline, Executor executor, auto done) {
        _filesystem.listxattr(known_ref(ino), caller, deadline, executor, std::move(done));
      },
      [size](const PendingPtr& pending, std::vector<std::string> names) { answer_sized(pending->answer(), name_list(names), size); });
}

void Mount::removexattr(meta::Ino ino, std::string name, meta::Caller caller, ReplyPtr reply) {
  auto request = admit(std::move(reply), true);
  if (!request) return;
  request->names = {ino};
  attempt<Nothing>(
      std::move(request),
      [this, ino, name, caller](Deadline deadline, Executor executor, auto done) {
        _filesystem.removexattr(known_ref(ino), name, caller, deadline, executor, std::move(done));
      },
      [](const PendingPtr& pending, Nothing) { pending->answer().error(0); });
}

}  // namespace ath::mount
