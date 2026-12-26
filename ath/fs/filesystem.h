//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// libath's filesystem (design 4.9, 4.12): one session's view of one filesystem, at the level of
// inodes and open files, over the metadata port and the data layer's ports. The FUSE adapter and a
// program linking libath both take this path.
//
// Namespace operations go to the metadata engine as they are, but for a name the cluster is to decide,
// which is made under a lock on it (M.15, decision 76). File data is the session's own work:
// a write is buffered per inode and answered at once (decision 22); a read lays the buffered bytes,
// those of a flush under way and then those newer, over what the file holds (read-your-writes); a
// flush cuts each buffered range into pieces, names each by its hash, stores it, stages it
// (StagePins), lays it over the file with the engine's write (the commit), and unstages it. What a
// flush could not commit goes back beneath newer writes and the flush answers why.
//
// fsync (M.4, decision 117) is a flush, which covers every acknowledged write, and then a wait for the
// copies of the pieces the file was given: a piece is committed once one node has it, so that a node cut
// off goes on. What is not yet known to have its copies is kept for each file, and stays when a wait falls
// short, so the next fsync asks again. The memory is bounded (Limits::owed). A file it has nothing on, or
// too much, is asked after by its own extents instead, page by page, and how far that came is kept.
//
// Appends (decision 71) are buffered apart, with no offset: where they go is the engine's to say when
// each is committed, since another node may append meanwhile. A flush commits the buffered ranges, then
// the appends in order. Bytes once cut into a piece keep the piece and its sequence until it is
// committed, so an append whose answer was lost is asked for again under its name and lands once. What
// this session sees of them is at the file's end: a look at the file (a read's plan, getattr) waits for
// an append being committed, asks again if one was sent meanwhile, and first settles one whose answer
// was lost, so appended bytes are never seen twice or missed. A write at an offset commits the file's
// appends first, as it may lie over them.
//
// A write whose answer was lost is in doubt (M.36, decision 95). It stays beneath what is written over it
// since, and the next flush sends it first, alone, with what had been seen when it was first sent, so that
// it is laid only where nothing newer stands.
//
// Bytes refused with `io` are not asked for again (M.36): they are dropped, an append's with the pieces
// after it in its group, and every descriptor open on the file is told once.
//
// The bound (decision 15): the session buffers at most Limits::dirty_bytes. A write that would pass
// it flushes every buffered file first, and waits for that within its deadline.
//
// Write-back by age (M.4): a file is flushed unasked once its oldest buffered byte is Limits::dirty_age
// old, so that bytes never synced are not kept from the cluster for ever. A write-back that fails is tried
// again after a wait that doubles up to Limits::dirty_retry_longest. One timer serves every file, set only
// while something is buffered and never further ahead than dirty_age, so no newer byte is due before it.
//
// Reads noted (T.6, M.19): with Limits::relatime a read, a listing and a readlink that succeeded are told to
// the metadata once answered, which moves the atime if it is due. No caller waits for that or hears of its
// failure. An inode has one such note at a time, and past Limits::notes a read is not noted: the next is.
//
// Locks (docs/operations.md P.1 to P.6, M.16; decision 73) are lock::Locks's; what is here ties them to
// the file's bytes. No byte written in a range under a write lock is committed once that lock has gone:
// giving one up flushes the file first, and what is still buffered in its range when the lease is found
// ended, or when the file is let go and cannot be flushed, is dropped, since the next holder may have
// written there. Every descriptor open on the file is then told once, by its next flush. While the lease
// is in doubt nothing written under it is committed, and an operation on a descriptor holding a lock
// answers unavailable at its deadline, having changed nothing, so that the mount may wait (C.7).
//
// Pieces that cannot be read (C.11): a piece the store does not hold may have been replaced since the read
// was planned, so the part is planned again. Named still and missing still, it is gone: the read is
// refused `io`, and one event names it. Any other failure is the read's answer, and nothing is remembered.
//
// Deadlines: an operation's deadline runs from its call, on the injected TimeSource; each port call
// is given what is left of it, so the answer comes by the deadline without a timer for it. An answer is posted to the executor the caller passed, never made
// inline.
//
// Thread safety: every member may be called from any thread. All state lives on the strand given,
// which serialises it; no lock is held. stop() flushes every file, ends the session's holds and
// refuses later calls; the owner destroys a Filesystem only after stop() has answered and the
// strand's executor has stopped running, and stops the locks after it, so that they cover the flush.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "ath/data/extent_map.h"
#include "ath/data/ports.h"
#include "ath/fs/ports.h"
#include "ath/fs/write_buffer.h"
#include "ath/lock/locks.h"
#include "ath/meta/ports.h"
#include "dannan/contract/completion.h"
#include "dannan/contract/time_source.h"
#include "dannan/status/log.h"

namespace ath::fs {

using Handle = uint64_t;

// The ports a Filesystem works through, owned by the root.
struct Ports {
  meta::Metadata& metadata;
  data::PieceStore& pieces;
  const data::Hash& hash;
  const Cutter& cutter;
  StagePins& pins;
  // This mount's alone: every lock it holds is taken through this Filesystem.
  lock::Locks& locks;
};

// A lock asked for through an open file.
struct LockAsk {
  lock::Holder holder;
  uint32_t pid = 0;
  lock::Range range;
};

// What fsync waits for: the data on one node's disk, or on a majority of its copies (M.4).
enum class Level : uint8_t { one_node, spread };

struct Limits {
  Level level = Level::spread;
  // The pieces and files remembered as not known to have their copies.
  size_t owed = 16384;
  // The gone pieces remembered as told of. At least one.
  size_t gone = 1024;
  // Bytes the session buffers before a write must wait for a flush. At least io_max.
  uint64_t dirty_bytes = uint64_t{64} << 20;
  // Files open at once (ENFILE past it).
  size_t handles = 4096;
  // The most bytes one write moves, and one read's plan: a read plans each part of at most this
  // (and meta::extents_range_max) from one extents answer, one snapshot (M.23).
  uint64_t io_max = uint64_t{1} << 20;
  // The most bytes one read moves, in as many parts as it takes: Linux's MAX_RW_COUNT (M.23).
  uint64_t read_max = uint64_t{0x7ffff000};
  // How long a file's oldest buffered byte waits before it is written back unasked: Linux's
  // dirty_expire_centisecs (M.4).
  std::chrono::milliseconds dirty_age = std::chrono::seconds(30);
  // The longest wait after write-backs that failed; the wait doubles up to it, from dirty_age.
  std::chrono::milliseconds dirty_retry_longest = std::chrono::minutes(5);
  // The deadline of one write-back begun by age.
  std::chrono::milliseconds write_back_call = std::chrono::seconds(60);
  // Whether a read, a listing or a readlink moves the atime by T.6 (M.19).
  bool relatime = false;
  // The reads being noted at once, one for an inode; one past it is not noted.
  size_t notes = 1024;
};

// How a file is opened.
struct OpenFlags {
  bool read = true;
  bool write = false;
  bool append = false;
  bool truncate = false;
  // O_NOATIME: a read through it leaves the atime alone.
  bool noatime = false;
};

// Who settles whether a name is free to be made: this node, by what it has seen, or the cluster, by
// the lock on the name (M.15).
enum class Decided : uint8_t { here, by_cluster };

class Filesystem {
 public:
  using Deadline = dannan::contract::Deadline;
  using Executor = dannan::contract::Executor;
  using Nothing = dannan::contract::Nothing;
  template <typename T>
  using Answer = meta::Answer<T>;

  // Throws std::invalid_argument for a dirty_age, dirty_retry_longest or write_back_call not above zero.
  Filesystem(Ports ports, const dannan::contract::TimeSource& time, dannan::contract::Schedule schedule, Executor strand, meta::SessionId session,
             Limits limits, dannan::status::ScopedLogger log);
  Filesystem(const Filesystem&) = delete;
  Filesystem& operator=(const Filesystem&) = delete;

  // The namespace, as the engine decides it (ath/meta/ports.h). getattr gives a size that counts
  // what this session has buffered.
  void getattr(meta::InodeRef ino, Deadline deadline, Executor executor, Answer<meta::Attr> done);
  void lookup(meta::InodeRef parent, std::string name, Deadline deadline, Executor executor, Answer<meta::Attr> done);
  void readdir(meta::InodeRef dir, uint64_t after, size_t max, Deadline deadline, Executor executor, Answer<meta::DirPage> done);
  void readlink(meta::InodeRef ino, Deadline deadline, Executor executor, Answer<std::string> done);
  // `decided` says who settles whether the name is free (M.15). By the cluster, at most one node is
  // told it made the name: a success that cannot be confirmed answers failed or timed_out, and the
  // name may then exist; timed_out also when the name's lock was not granted, and nothing was made.
  void make(meta::InodeRef parent, std::string name, meta::NewNode node, meta::Caller caller, Deadline deadline, Executor executor, Answer<meta::Attr> done,
            Decided decided = Decided::here);
  void link(meta::InodeRef ino, meta::InodeRef parent, std::string name, meta::Caller caller, Deadline deadline, Executor executor, Answer<meta::Attr> done);
  void unlink(meta::InodeRef parent, std::string name, meta::Caller caller, Deadline deadline, Executor executor, Answer<Nothing> done);
  void rmdir(meta::InodeRef parent, std::string name, meta::Caller caller, Deadline deadline, Executor executor, Answer<Nothing> done);
  void rename(meta::InodeRef parent, std::string name, meta::InodeRef new_parent, std::string new_name, meta::RenameFlag flag, meta::Caller caller,
              Deadline deadline, Executor executor, Answer<Nothing> done, Decided decided = Decided::here);
  void getxattr(meta::InodeRef ino, std::string name, meta::Caller caller, Deadline deadline, Executor executor, Answer<data::Bytes> done);
  void listxattr(meta::InodeRef ino, meta::Caller caller, Deadline deadline, Executor executor, Answer<std::vector<std::string>> done);
  void setxattr(meta::InodeRef ino, std::string name, data::Bytes value, meta::XattrFlag flag, meta::Caller caller, Deadline deadline, Executor executor,
                Answer<Nothing> done);
  void removexattr(meta::InodeRef ino, std::string name, meta::Caller caller, Deadline deadline, Executor executor, Answer<Nothing> done);
  void statfs(Deadline deadline, Executor executor, Answer<meta::StatFs> done);

  // The session holds an inode while the kernel knows it (N.1, N.3, K.9): the mount holds it when its
  // lookup count leaves 0 and lets it go when the count returns to 0. Holds count, apart from open's.
  void hold(meta::InodeRef ino, Deadline deadline, Executor executor, Answer<Nothing> done);
  void let_go(meta::InodeRef ino, Deadline deadline, Executor executor, Answer<Nothing> done);

  // T.2 to T.5. A size flushes the file first, then drops what is buffered past it, then commits
  // (D.7, D.8).
  void setattr(meta::InodeRef ino, meta::SetAttr set, meta::Caller caller, Deadline deadline, Executor executor, Answer<meta::Attr> done);
  // fallocate's punch (D.9): flushes the file, drops what is buffered in the range, then commits.
  void punch(meta::InodeRef ino, uint64_t offset, uint64_t length, meta::Caller caller, Deadline deadline, Executor executor, Answer<meta::Attr> done);

  // Opens a regular file (is_directory for a directory, invalid for any other type), holding its
  // inode for the session (K.9) until release(); with truncate, then sets its size to 0.
  void open(meta::InodeRef ino, OpenFlags flags, meta::Caller caller, Deadline deadline, Executor executor, Answer<Handle> done);
  // Up to `length` bytes (at most read_max) from `offset`, fewer only at the end of the file; holes
  // read as zeros (D.2, D.3). Each part of at most io_max sees a change whole or not at all (M.23).
  void read(Handle handle, uint64_t offset, uint64_t length, Deadline deadline, Executor executor, Answer<data::Bytes> done);
  // The first byte at `offset` or after it that is data, or that is a hole, the file's end being one
  // (D.10); no_address at or past the end, and for data when none follows. What the file has buffered is
  // committed first. A long search is several looks at the file, not one snapshot.
  void seek(Handle handle, uint64_t offset, meta::Seek what, Deadline deadline, Executor executor, Answer<uint64_t> done);
  // Buffers `bytes` (at most io_max) at `offset`, or with append to go at the end the file has when they
  // are committed (D.4, M.7b); answers the bytes taken. bad_handle unless open for writing; file_too_big past the largest size.
  void write(Handle handle, uint64_t offset, data::Bytes bytes, Deadline deadline, Executor executor, Answer<uint64_t> done);
  // Commits what the file has buffered and waits for its copies by Limits::level (fsync, fdatasync: D.11,
  // D.12, M.4), and under a write lock of this
  // mount records how far that goes, for the next holder (M.16).
  void flush(Handle handle, Deadline deadline, Executor executor, Answer<Nothing> done);
  // One close of the file by `holder`, a process: flushes, then gives up its record locks on the file
  // (P.2), a flush refused or failed notwithstanding. One the cluster did not decide (unavailable,
  // timed_out) leaves the locks, to be asked again.
  void close(Handle handle, lock::Holder holder, Deadline deadline, Executor executor, Answer<Nothing> done);
  // Flushes, then lets the file go; the hold, and the locks taken through the handle and not given up,
  // go even when the flush fails, which then answers.
  void release(Handle handle, Deadline deadline, Executor executor, Answer<Nothing> done);

  // Locks (P.1 to P.5). A record lock to read needs a handle open for reading, one to write one open for
  // writing (bad_handle). A write lock turned into a read lock, or given up, flushes the file first; when
  // that fails it answers so and the lock stays.
  using Ticket = uint64_t;
  // Takes a lock, or fails with conflict when another holder has one in its way.
  void set_lock(Handle handle, LockAsk ask, Deadline deadline, Executor executor, Answer<Nothing> done);
  // Takes a lock, waiting as long as it takes; fails with cancelled once interrupted. The deadline is
  // for what comes before the wait.
  Ticket wait_lock(Handle handle, LockAsk ask, Deadline deadline, Executor executor, Answer<Nothing> done);
  // Ends a wait. Nothing for one already answered.
  void interrupt_lock(Ticket ticket);
  // Gives up bytes `first` to `last` of what `holder` has on the file.
  void drop_lock(Handle handle, lock::Holder holder, uint64_t first, uint64_t last, Deadline deadline, Executor executor, Answer<Nothing> done);
  // F_GETLK: a lock in the way of `ask`, or none.
  void test_lock(Handle handle, LockAsk ask, Deadline deadline, Executor executor, Answer<std::optional<lock::Table::Conflict>> done);
  // Whether an operation on the handle may go on (P.5), for one this class is asked for by inode:
  // failed once a lock taken through it was lost, unavailable while that is not known.
  void stands(Handle handle, Deadline deadline, Executor executor, Answer<Nothing> done);

  // The cluster was founded again, and the ports now ask the new one, where a number may be another file's.
  // Every handle there is fails until it is released, with what was written and not committed, and its
  // locks are gone. Called once the ports have been told. On any thread.
  void founded();

  // Flushes every file, ends the waits for locks and the session's holds, and refuses every later call
  // (cancelled).
  void stop(Deadline deadline, Executor executor, Answer<Nothing> done);

  // Bytes buffered and not yet committed, for a test or a health report. On the strand only.
  uint64_t dirty_bytes() const noexcept { return _dirty; }

 private:
  using Due = dannan::contract::TimePoint;

  struct Open {
    meta::Ino ino = 0;
    // The file's generation when it was opened (decision 52): a file born since under the number is
    // not this one, and every call made through the handle names it.
    meta::Generation generation = 0;
    // The count of foundings when it was opened.
    uint64_t founding = 0;
    OpenFlags flags;
    meta::Caller caller;
    // Who took locks through this handle and has not given them up.
    std::set<lock::Holder> holders;
    // A lock taken through it was lost (P.5), or the founding it was opened in: it fails until released.
    bool lost = false;
    // Bytes of the file were dropped, and this handle's next flush is to say so.
    bool dropped = false;

    meta::InodeRef ref() const noexcept { return {ino, generation}; }
  };
  // A holder on one file: the inode's number is where the entry is kept.
  struct LockKey {
    uint64_t founding = 0;
    meta::Generation generation = 0;
    lock::Holder holder;

    bool operator<(const LockKey& other) const { return std::tie(founding, generation, holder) < std::tie(other.founding, other.generation, other.holder); }
  };
  // A lock being taken.
  struct Take;
  using TakePtr = std::shared_ptr<Take>;

  // One flush round's work, kept across its asynchronous steps.
  struct Round;

  // Appended bytes cut into a piece, and the name its append keeps until it is committed.
  struct AppendPiece {
    uint64_t sequence = 0;
    data::Bytes bytes;
    // The first of the bytes a flush took together: it begins their group.
    bool begins = false;
  };
  // Told whether the file may be looked at: a failure when an append's lost answer could not be had.
  using Ready = std::function<void(dannan::contract::Outcome<meta::Reply<Nothing>>)>;

  struct Inode {
    // Written and not yet taken by a flush.
    WriteBuffer dirty;
    // Taken by the flush under way and not yet committed. Between flushes, a write in doubt: its answer
    // was lost, so it may have landed or may yet.
    WriteBuffer flushing;
    // What had been seen when the write in doubt was first sent.
    std::optional<meta::Seen> first_sent;
    // Appended, after everything in the two above: pieces cut, then bytes no flush has taken.
    std::deque<AppendPiece> appends;
    data::Bytes tail;
    // The group the last piece's append answered, given with the pieces after it.
    data::Bytes group;
    // An append is with the engine; the last one's answer was lost, so it may have landed.
    bool appending = false;
    bool in_doubt = false;
    // The last append sent, by the session's count of them; 0 for none.
    uint64_t append_sent = 0;
    // Looks at the file waiting for the append with the engine.
    std::vector<std::pair<Due, Ready>> looks;
    // The file's committed size as last seen; another node may have changed it since.
    uint64_t size_seen = 0;
    // Whose writes the next commit carries.
    meta::Caller writer;
    bool busy = false;
    // Answered when the flush under way ends.
    std::vector<std::pair<Due, Answer<Nothing>>> round;
    // Answered when the flush after it ends: they asked after it took its bytes.
    std::vector<std::pair<Due, Answer<Nothing>>> next;
    size_t handles = 0;
    // The generation of the file the first open found; a commit names it, so bytes written to a file
    // that has left the number are refused stale rather than landing on the file born there.
    meta::Generation generation = 0;
    // The flush under way, while busy.
    std::shared_ptr<Round> current;
    // When what is buffered and not in a flush is to be written back; none when nothing is.
    std::optional<Due> write_back_at;
    // The wait after the last write-back, which failed; none after a success.
    std::optional<Deadline> retry_wait;
    // What this mount's holders were granted of the file.
    std::map<LockKey, lock::Ranges> locks;

    uint64_t appended() const noexcept;
    // Bytes buffered of every kind.
    uint64_t buffered() const noexcept { return dirty.bytes() + flushing.bytes() + appended(); }
    // The end of the ranges buffered; the appends come after it.
    uint64_t ranges_end() const noexcept { return std::max(dirty.end(), flushing.end()); }
    // Whether anything was written that no flush has taken.
    bool untaken() const noexcept { return !dirty.empty() || !tail.empty(); }
  };

  // What a file was given that is not known to have its copies.
  struct Owed {
    struct Key {
      uint64_t offset = 0;
      data::Bytes object;

      bool operator<(const Key& other) const { return offset != other.offset ? offset < other.offset : data::BytesLess{}(object, other.object); }
    };
    struct Piece {
      uint64_t size = 0;
      // A merge may move it, so nothing laid over its place is known to replace it.
      bool appended = false;
    };
    std::map<Key, Piece> pieces;
    // From here to the file's end its extents are to be asked after; none when `pieces` is all there is.
    std::optional<uint64_t> unasked_from;
    // Counts the times that went back to the beginning, for a wait that would move it on.
    uint64_t resets = 0;
  };
  using OwedMap = std::map<std::pair<meta::Ino, meta::Generation>, Owed>;
  // One wait for a file's copies, kept across its asynchronous steps.
  struct Spreading;

  template <typename T>
  void answer(const Executor& executor, Answer<T> done, dannan::contract::Outcome<meta::Reply<T>> value);
  // What is left of `due`, or none when it has passed.
  std::optional<Deadline> left(Due due) const noexcept;
  Due due_in(Deadline deadline) const noexcept;

  // Locks, on the strand.
  // Whether the handle may be used, as stands(); at once when no lock was taken through it.
  void stand(Handle handle, Due due, Ready ready);
  // Asks whether the locks named still stand, and notes those lost; unavailable when one is in doubt.
  void check_locks(meta::Ino ino, const std::vector<LockKey>& keys, Due due, Ready ready);
  void note_lost(meta::Ino ino, const LockKey& key);
  // The write locks among `ranges` have gone: drops what was written under them and is not committed.
  void drop_under(meta::Ino ino, const lock::Ranges& ranges);
  // Each descriptor open on the file is to be told that bytes of it were dropped; `why` is for the log.
  void tell_dropped(meta::Ino ino, const char* why);
  // The holder has nothing more of the file.
  void clear_holder(meta::Ino ino, const LockKey& key);
  // `out`, or a failure when the handle lost its lock or has dropped bytes to tell of.
  dannan::contract::Outcome<meta::Reply<Nothing>> told(Handle handle, dannan::contract::Outcome<meta::Reply<Nothing>> out);
  void take_lock(const TakePtr& take);
  void ask_lock(const TakePtr& take);
  void end_take(const TakePtr& take, dannan::contract::Outcome<meta::Reply<Nothing>> out);
  void interrupt_take(const TakePtr& take);

  // A name being made under its lock, on the strand: the directory's generation is found if it is not
  // known, the lock taken, the change made and confirmed, the caller answered, and the lock given up.
  template <typename T>
  struct Naming;
  template <typename T>
  void find_directory(const std::shared_ptr<Naming<T>>& naming);
  template <typename T>
  void take_name(const std::shared_ptr<Naming<T>>& naming);
  template <typename T>
  void change_name(const std::shared_ptr<Naming<T>>& naming);
  template <typename T>
  void confirm_name(const std::shared_ptr<Naming<T>>& naming, dannan::contract::Outcome<meta::Reply<T>> made);
  // Answers, and gives the name's lock up with nobody waiting for that.
  template <typename T>
  void end_naming(const std::shared_ptr<Naming<T>>& naming, dannan::contract::Outcome<meta::Reply<T>> out);

  // Commits what is buffered, once every write lock it may have been written under is known to stand.
  void flush_inode(meta::Ino ino, Due due, Answer<Nothing> done);
  void join_round(meta::Ino ino, Due due, Answer<Nothing> done);
  // `by_age` when only a write-back waits for it.
  void start_round(meta::Ino ino, bool by_age = false);
  // Takes what is buffered and cuts it into the round's pieces, once no write is in doubt.
  void take_buffered(const std::shared_ptr<Round>& round);
  void step_round(const std::shared_ptr<Round>& round);
  // Commits the round's piece now stored and staged: the range at the round's place, or, once those are
  // done, the first append.
  void commit_range(const std::shared_ptr<Round>& round, data::PieceRef piece);
  void commit_append(const std::shared_ptr<Round>& round, data::PieceRef piece);
  void unstage(const std::shared_ptr<Round>& round, const data::Bytes& object);
  void end_round(const std::shared_ptr<Round>& round, dannan::contract::Outcome<meta::Reply<Nothing>> result);
  void forget_if_idle(meta::Ino ino);

  // The copies of what was committed, on the strand.
  // The file's entry, made if there is none: with `empty`, the file is known to have no piece yet.
  Owed& owed_of(meta::InodeRef ref, bool empty = false);
  // `size` bytes from `object` were laid at `offset`; `over` when they replaced all that stood there.
  void owe(meta::InodeRef ref, uint64_t offset, uint64_t size, const data::Bytes& object, bool appended, bool over);
  // Keeps the memory within Limits::owed: files nobody has open are forgotten first, then `keep`'s pieces.
  void trim_owed(meta::InodeRef keep);
  void ask_extents_from_start(Owed& owed);
  // Waits until what the file was given has its copies.
  void spread(meta::InodeRef ref, Due due, Ready ready);
  void step_spread(const std::shared_ptr<Spreading>& wait);
  // Asks after the page of extents at `from`, or moves past the hole there.
  void page_spread(const std::shared_ptr<Spreading>& wait, uint64_t from);
  void skip_hole(const std::shared_ptr<Spreading>& wait, uint64_t from);
  // Sets the timer for the file due first, unless it is set already or nothing is due.
  void set_timer();
  // Writes back every file that is due.
  void write_back_due();
  void write_back(meta::Ino ino);
  // A write-back failed: the file is due again after a longer wait.
  void retry_later(Inode& inode);
  // Runs `ready` once no append's place in the file is unknown: at once when none is.
  void settle(meta::Ino ino, Due due, Ready ready);
  // The last append sent to the file, for a look to see whether one was sent since it asked.
  uint64_t append_sent(meta::Ino ino) const;
  void look_attr(meta::InodeRef ino, Due due, Executor executor, Answer<meta::Attr> done);
  // Flushes every buffered file; `done` gets the first failure, or success.
  void flush_all(Due due, Answer<Nothing> done);
  // At `offset`, or at the end with none.
  void write_when_room(Handle handle, std::optional<uint64_t> offset, data::Bytes bytes, Due due, Executor executor, Answer<uint64_t> done);
  void place(Open& open, std::optional<uint64_t> offset, const data::Bytes& bytes, Executor executor, Answer<uint64_t> done);
  // Asks the engine on from `at`, step by step, for a search that began at `from`. It, and a read, end
  // with the founding they began in.
  void seek_on(meta::InodeRef ref, uint64_t founding, uint64_t from, uint64_t at, meta::Seek what, Due due, Executor executor, Answer<uint64_t> done);
  // Pieces the store did not hold, by object, each with its place in the file.
  using Missing = std::map<data::Bytes, uint64_t, data::BytesLess>;
  // Reads [offset, offset + length) part by part onto `got`, answering when it is all read or the
  // file ends. `missed` is what earlier plans of the part at `offset` found missing.
  void read_parts(meta::InodeRef ref, uint64_t founding, uint64_t offset, uint64_t length, data::Bytes got, Missing missed, Due due, Executor executor,
                  Answer<data::Bytes> done);
  // The next `part` bytes of it, once no append's place is unknown.
  void read_part(meta::InodeRef ref, uint64_t founding, uint64_t offset, uint64_t length, uint64_t part, data::Bytes got, Missing missed, Due due,
                 Executor executor, Answer<data::Bytes> done);
  // Reads the pieces `map` names, `ref`'s extents. conflict when they are its extents no longer;
  // not_found when the store does not hold some, which are put in `missing`.
  void read_planned(meta::InodeRef ref, const data::ExtentRange& map, uint64_t offset, uint64_t length, WriteBuffer flushing, WriteBuffer dirty,
                    uint64_t buffered_end, std::shared_ptr<Missing> missing, Due due, Executor executor, Answer<data::Bytes> done);
  // Tells once that the piece the file has at `offset` is gone.
  void tell_gone(meta::InodeRef ref, uint64_t offset, const data::Bytes& object);
  void size_change(meta::InodeRef ino, meta::SetAttr set, meta::Caller caller, Due due, Executor executor, Answer<meta::Attr> done);
  // An answer to be given on the strand: it answers the caller on `executor`, then notes a read that succeeded.
  template <typename T>
  Answer<T> noting(meta::InodeRef ino, Executor executor, Answer<T> done);
  void note_read(meta::InodeRef ino);

  meta::Metadata& _metadata;
  data::PieceStore& _pieces;
  const data::Hash& _hash;
  const Cutter& _cutter;
  StagePins& _pins;
  lock::Locks& _locks;
  const dannan::contract::TimeSource& _time;
  const dannan::contract::Schedule _schedule;
  const Executor _strand;
  const meta::SessionId _session;
  const Limits _limits;
  const dannan::status::ScopedLogger _log;

  // All on the strand.
  std::map<Handle, Open> _open;
  std::map<meta::Ino, Inode> _inodes;
  // The inodes whose read is being noted, at most Limits::notes.
  std::set<meta::Ino> _noting;
  OwedMap _owed;
  // The pieces in it.
  size_t _owed_pieces = 0;
  // The gone pieces told of, at most Limits::gone.
  std::set<std::string> _gone;
  Handle _next_handle = 1;
  // How many times the cluster was founded again under this mount.
  uint64_t _founding = 0;
  uint64_t _dirty = 0;
  bool _timer_set = false;
  // Names the pieces appended, rising (meta::AppendId), and counts the appends sent.
  uint64_t _append_sequence = 0;
  uint64_t _appends_sent = 0;
  // The waits for a lock not yet answered.
  std::map<Ticket, TakePtr> _takes;
  // Numbers the holders of names' locks, one for each request, so that two of this mount's exclude
  // each other too.
  uint64_t _namings = 0;
  // Given out by wait_lock() on any thread.
  std::atomic<Ticket> _next_ticket{1};
  // Read by the forwarding calls on any thread.
  std::atomic<bool> _stopped{false};
  // Gone with this, so a timer that fires later does nothing.
  const std::shared_ptr<int> _alive = std::make_shared<int>(0);
};

}  // namespace ath::fs
