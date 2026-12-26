//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// One client's session on a store node (design 4.2, decision 84): it is given each request the client
// sends, already read, and answers it from this node's engine, pieces and locks.
//
// The client is not trusted. Each request is refused unless the capability allows it, every inode it
// names was given to it under that capability (stale otherwise, before the engine is asked), and every
// directory it names still lies in the capability's subtree. A file is not looked for there: it may
// have several names, and a client that reached it keeps it until the capability ends. A piece is laid
// in a file only when this session put it here, and read only as the bytes a file has.
//
// Nothing is served until Begin has succeeded, once this node's head covers all the client had seen,
// nor after the end. Two answers tell the client what to do next: not_found for a Write or an Append is
// a piece not staged here, to be put again; conflict for a Get or a Spread is a file that no longer has
// the piece there, whose extents are to be asked for again.
//
// Under a quota, a change that would take the subtree past it is refused with EDQUOT before the engine
// is asked, by the growth it can bring: what it writes over is read, and taken off, only where the whole
// does not fit. What frees or adds nothing is never refused, nor is a change that was sent before and
// may have been made.
//
// Thread safety: every member may be called from any thread; the state is the strand's alone. Each
// request waits until its own deadline at most, and never longer than within_most, but a lock waited for
// for ever, which waits until it is interrupted. Answers are sent on the strand. The owner destroys this only after end() has answered
// and the strand's executor has stopped running.

#include <chrono>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <vector>

#include "ath/client/capability.h"
#include "ath/client/handles.h"
#include "ath/client/message.h"
#include "ath/client/requests.h"
#include "ath/data/ports.h"
#include "ath/fs/ports.h"
#include "ath/lock/locks.h"
#include "ath/lock/ports.h"
#include "ath/lock/register_locks.h"
#include "ath/meta/ports.h"
#include "ath/meta/usage.h"
#include "dannan/contract/completion.h"
#include "dannan/contract/time_source.h"

namespace ath::client {

// The longest a request may keep this node at it, whatever the client asks: the end waits for it. One
// that takes longer is answered timed_out, and may be asked again.
inline constexpr std::chrono::minutes within_most{5};
// How long finding the directories of a lock waited for for ever may take.
inline constexpr std::chrono::seconds confirm_within{30};
// The files whose last append's answer was lost that a session under a quota remembers; the oldest goes
// first.
inline constexpr size_t lost_appends_max = 1024;

class Session {
 public:
  using Deadline = dannan::contract::Deadline;
  using Executor = dannan::contract::Executor;
  using Done = dannan::contract::Done<dannan::contract::Outcome<>>;

  // What a session is served from. Each outlives the session.
  struct Services {
    meta::Metadata& metadata;
    // Asked only under a capability with a quota.
    meta::Usage& usage;
    data::PieceStore& pieces;
    const data::Hash& hash;
    fs::StagePins& pins;
    // This session's own, whose owner stops them once the session has ended.
    lock::Locks& locks;
    // Keeps the lease of those locks (lock::RegisterLocks::keep).
    std::function<void(Deadline, Executor, Done)> keep;
    // That lease, and what puts a holder's locks under it that are under another node's
    // (lock::RegisterLocks::lease and take_over).
    std::function<void(Executor, dannan::contract::Done<dannan::contract::Outcome<lock::LeaseId>>)> lease;
    std::function<void(const TakeOver&, Deadline, Executor, dannan::contract::Done<dannan::contract::Outcome<lock::RegisterLocks::Moved>>)> take_over;
    lock::Fence& fence;
    // The clock of this node's head: all that is committed here. Waits on nothing.
    std::function<HeadClock()> head;
    const Handles& handles;
    const dannan::contract::WallClock& wall;
    const dannan::contract::TimeSource& time;
  };

  // `strand` runs one task at a time. `id` is this session's alone, in the engine and the pins.
  Session(meta::SessionId id, Capability capability, Services services, Executor strand);
  Session(const Session&) = delete;
  Session& operator=(const Session&) = delete;

  // Answers `request` by `send`, once, or by the `send` it was last sent again with. A request whose
  // slot has gone on to a later one is not answered.
  void ask(Request request, Requests::Send send);

  // The client has gone, or is to: refuses what is asked from now on, ends the waits for ever, and once
  // all that is under way has been answered lets go of the session's pieces and holds. A fault when
  // some could not be; asked again, it goes on with those.
  void end(Deadline deadline, Executor executor, Done done);

 private:
  struct Asked;
  using AskedPtr = std::shared_ptr<Asked>;
  using Then = std::function<void()>;
  // Runs one operation; each kind is named, so that a new one does not compile until it is served.
  struct Run;
  // A piece the pins hold for the session, or may. They may take calls under way together in either
  // order, so a piece is usable only once a stage has succeeded that no unstage was under way with, and
  // is forgotten only once an unstage has that no stage was.
  struct Staged {
    data::PieceRef piece;
    bool usable = false;
    size_t staging = 0;
    size_t unstaging = 0;
    // How many of each were ever asked.
    uint64_t stages = 0;
    uint64_t unstages = 0;
  };
  // A lock waited for for ever: its ticket once the locks were asked, and whether it is to end.
  struct Wait {
    std::optional<lock::Locks::Ticket> ticket;
    bool interrupted = false;
  };
  // The growth let through for a change; none where nothing is held for it.
  using Growth = std::optional<meta::Usage::Hold>;
  // Asks the engine for a change that was let through.
  using Change = std::function<void(Deadline within, Growth growth)>;

  void start(const AskedPtr& asked);
  // Runs `then` once each of `inodes` that is a directory is found to lie in the subtree.
  void confirm(const AskedPtr& asked, std::vector<meta::InodeRef> inodes, Then then);
  // `named` when the client named `at`, and not met on the way up from another.
  void climb(const AskedPtr& asked, const meta::InodeRef& at, bool named, Then then);
  bool is_root(const meta::InodeRef& ino) const;

  // The time `asked` has left, or none when it has been answered here, being late or the session over.
  std::optional<Deadline> left(const AskedPtr& asked);
  void fail(const AskedPtr& asked, Fault fault);
  void refuse(const AskedPtr& asked, meta::Error error);
  void succeed(const AskedPtr& asked, Result result);
  void answer(const AskedPtr& asked, Response response);

  // Each answers `asked` with what a port answers, and says of `growth` whether it came about.
  template <typename T>
  meta::Answer<T> relay(const AskedPtr& asked, Growth growth = {});
  Done relay_done(const AskedPtr& asked);

  void begin(const AskedPtr& asked, Deadline within);
  void list(const AskedPtr& asked, const Readdir& readdir, Deadline within);
  void read_piece(const AskedPtr& asked, const Get& get, Deadline within);
  // Looks for the pieces from `next` on, the bytes of that one before `from` having been looked through,
  // and waits for the copies of them all once the file is seen to have some of each where it is said.
  void spread(const AskedPtr& asked, const Spread& wanted, size_t next, uint64_t from, Deadline within);
  void put_piece(const AskedPtr& asked, Put& put, Deadline within);
  void stage(const AskedPtr& asked, data::PieceRef piece, Deadline within);
  void unstage(const data::Bytes& object, Deadline within, Done done);
  bool staged(const data::PieceRef& piece) const;
  void take_lock(const AskedPtr& asked, const TakeLock& take, Deadline within);
  void interrupt(uint64_t request);
  void take_over(const AskedPtr& asked, const TakeOver& over, Deadline within);

  bool bounded() const { return _capability.quota != meta::Quota{}; }
  // Runs `change` when `added` fits the quota, or there is none, and `full` when it does not.
  void take(const meta::Used& added, Deadline within, const Change& change, const Then& full);
  void make(const AskedPtr& asked, const Make& make, Deadline within);
  void write(const AskedPtr& asked, const Write& write, Deadline within);
  // Finds what `write` lays its bytes over from `done` of them on, `freed` being that of those before,
  // and takes only the rest.
  void write_over(const AskedPtr& asked, const Write& write, uint64_t done, uint64_t freed, const Change& change);
  void append(const AskedPtr& asked, const Append& append, Deadline within);
  void setxattr(const AskedPtr& asked, const Setxattr& set, Deadline within);
  void statfs(const AskedPtr& asked, Deadline within);

  void finish(Deadline deadline, Done done);
  void clear(dannan::contract::TimePoint due, Done done);
  void settle_ends();

  const meta::SessionId _id;
  const Capability _capability;
  const Services _services;
  const Executor _strand;

  Requests _requests;
  // The client's name for its session on every store node, from its first Begin, which the proofs of its
  // locks cover.
  std::optional<SessionToken> _token;
  bool _begun = false;
  bool _ended = false;
  // The requests under way, but for End's.
  size_t _under_way = 0;
  std::map<data::Bytes, Staged, data::BytesLess> _staged;
  // By the request's number.
  std::map<uint64_t, Wait> _waits;
  // Whether the subtree is open in the usage.
  bool _counted = false;
  // The appends let through that may have landed though their answer was lost, one for each file: such a
  // one may have filled the quota itself, and is not refused for that when it is sent again.
  struct Lost {
    meta::InodeRef ino;
    uint64_t sequence = 0;
  };
  std::deque<Lost> _lost;
  // What ends the session once nothing is under way, one at a time.
  std::deque<Then> _ends;
  bool _clearing = false;
};

}  // namespace ath::client
