//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// The mount (design 4.12): the kernel's requests, as values, translated onto one session's
// Filesystem, and answered through each request's Reply. It is plain code; the FUSE adapter
// (ath/adapters/fuse_session.h) turns libfuse's low-level calls into these members and its replies
// into Reply, and a test drives it with a fake reply.
//
// What the mount decides itself:
// - The errno of every refusal (ath/mount/errno.h).
// - Inode numbers pass through as the engine gives them: the kernel's root, 1, is meta::root_ino.
// - Lookup counts (N.1, N.3, L.3): an entry answered raises the inode's count, except for "." and
//   ".." in a readdirplus; forget lowers it. The session holds the inode while its count is above 0,
//   one hold whatever the count, settled by one call at a time per inode.
// - Another founding of the volume's cluster (decision 109): its inodes are others, whatever their numbers.
//   One the kernel was told of before, but the root, answers ESTALE until an entry of this founding names
//   it, on which the kernel looks the name up again. The holds there were are let go, and the entries that
//   come since take their own. The FUSE session has the kernel cache nothing, so there is no more to drop.
// - Extended attribute sizes (X.4): a size of 0 is answered with the length, a short buffer with ERANGE.
// - The bound (C.8): at most Options::in_flight requests are answered at once; past it, EAGAIN at once.
//   One that gives something up (close, release, an unlock) is never refused: the kernel does not ask
//   again, and what it was to give up would stay, a lock for the whole cluster. There is one for each
//   thing taken, and its caller waits for it.
// - Locks (P.1 to P.5, M.16): a lock in the way of a request that does not wait answers EAGAIN. One that
//   waits may do so for ever, so it counts against Options::lock_waits and not in_flight, or enough of
//   them would keep out the requests they wait for; past it, ENOLCK at once.
// - The cluster out of reach (C.7): a request the engine did not decide waits until the cluster is
//   reachable again, then tries again; one subscription serves every waiting request. It waits for
//   Options::cluster_wait in all, however often it is tried, and then answers EIO; a call with the engine
//   when that passes is left to end. A request that waits for a lock has no such bound: POSIX has it wait
//   until it is granted or interrupted (P.4, M.16). A change that timed out may have
//   committed and is not tried again: it answers EIO. An interrupt answers EINTR only while the
//   request waits, for the cluster or for a lock; a call already made to the engine is left to end
//   (C.5), and if the request would then wait it answers EINTR instead.
// - Mode bits and ACLs are checked by the kernel (the session mounts with default_permissions, C.4).
//   The umask is the caller's, handed on: whether it is taken is the engine's to decide (K.3).
//
// Thread safety: every member may be called from any thread. The engine answers on the strand given,
// where the lookup counts and the waiting requests live; no lock is held. stop() answers every waiting
// request with EIO and refuses later ones; the owner destroys a Mount only after stop() and once the
// strand has stopped running.

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "ath/fs/filesystem.h"
#include "ath/mount/reply.h"
#include "dannan/contract/completion.h"
#include "dannan/status/log.h"

namespace ath::mount {

struct Options {
  // What each engine call is given; the kernel's request may take several.
  dannan::contract::Deadline deadline{std::chrono::seconds(30)};
  // C.7: how long a request waits in all for a cluster out of reach before it answers EIO. Nought answers at once.
  // One that waits for a lock is not bounded.
  std::chrono::milliseconds cluster_wait{std::chrono::seconds(30)};
  // C.8: requests answered at once.
  size_t in_flight = 1024;
  // Requests waiting for a lock at once.
  size_t lock_waits = 4096;
  // M.15: O_EXCL and RENAME_NOREPLACE are decided by the cluster, under a lock on the name, and not by
  // this node alone. Each then takes several round trips, and EIO when no majority answers by the deadline.
  bool cluster_exclusive = false;
};

// Calls `reachable` once, from any thread, when the cluster can next be reached; the mount asks again
// for each wait. A real one is told by the node's membership; a test's when it is told to.
using WhenReachable = std::function<void(std::function<void()> reachable)>;
// The bytes the filesystem may hold in all, for statfs (F.1): the cluster's capacity, or a quota.
using Capacity = std::function<uint64_t()>;

// fallocate, as the adapter reads its mode.
enum class Allocate : uint8_t {
  // PUNCH_HOLE with KEEP_SIZE.
  punch,
  // ZERO_RANGE: the range reads as zeros and the size covers it.
  zero,
  // ZERO_RANGE with KEEP_SIZE.
  zero_keep_size,
  // Mode 0, or KEEP_SIZE alone: space reserved. Not supported until the store reserves space.
  reserve,
};

// A mode's file type (S_IFMT), or none for one Ath does not keep.
std::optional<meta::Type> type_of_mode(uint32_t mode) noexcept;
// fallocate's mode as the FUSE protocol carries it, Linux's FALLOC_FL_* numbers on every platform; none
// for a mode Ath does not give, which answers EOPNOTSUPP.
std::optional<Allocate> allocate_of_mode(uint32_t mode) noexcept;
// rename's flags as the protocol carries them (RENAME_NOREPLACE, RENAME_EXCHANGE, RENAME_WHITEOUT);
// none for anything but no flag or one of them, which answers EINVAL.
std::optional<meta::RenameFlag> rename_flag_of(uint32_t flags) noexcept;

class Mount {
 public:
  using ReplyPtr = std::shared_ptr<Reply>;

  Mount(fs::Filesystem& filesystem, dannan::contract::Schedule schedule, dannan::contract::Executor strand, WhenReachable when_reachable, Capacity capacity,
        Options options, dannan::status::ScopedLogger log);
  Mount(const Mount&) = delete;
  Mount& operator=(const Mount&) = delete;

  void lookup(meta::Ino parent, std::string name, ReplyPtr reply);
  // The kernel forgets `count` lookups of the inode; nothing is answered.
  void forget(meta::Ino ino, uint64_t count);
  void getattr(meta::Ino ino, ReplyPtr reply);
  // `through` is the open file it was asked through, if any: one whose lock was lost fails (P.5).
  void setattr(meta::Ino ino, meta::SetAttr set, meta::Caller caller, ReplyPtr reply, std::optional<fs::Handle> through = std::nullopt);
  void readlink(meta::Ino ino, ReplyPtr reply);
  // mknod, mkdir and symlink.
  void make(meta::Ino parent, std::string name, meta::NewNode node, meta::Caller caller, ReplyPtr reply);
  void link(meta::Ino ino, meta::Ino parent, std::string name, meta::Caller caller, ReplyPtr reply);
  void unlink(meta::Ino parent, std::string name, meta::Caller caller, ReplyPtr reply);
  void rmdir(meta::Ino parent, std::string name, meta::Caller caller, ReplyPtr reply);
  void rename(meta::Ino parent, std::string name, meta::Ino new_parent, std::string new_name, meta::RenameFlag flag, meta::Caller caller, ReplyPtr reply);

  // `flags` as open(2) gives them: O_ACCMODE, O_APPEND, O_TRUNC.
  void open(meta::Ino ino, int flags, meta::Caller caller, ReplyPtr reply);
  void create(meta::Ino parent, std::string name, uint32_t mode, uint32_t umask, int flags, meta::Caller caller, ReplyPtr reply);
  void read(fs::Handle handle, uint64_t offset, uint64_t size, ReplyPtr reply);
  // lseek's SEEK_DATA and SEEK_HOLE.
  void seek(fs::Handle handle, uint64_t offset, meta::Seek what, ReplyPtr reply);
  void write(fs::Handle handle, uint64_t offset, data::Bytes bytes, ReplyPtr reply);
  // fsync and fdatasync: the file's buffer is committed.
  void flush(fs::Handle handle, ReplyPtr reply);
  // One close of the file by the process the kernel calls `owner`: flushes, and gives up that process's
  // record locks on the file (P.2). Interrupted while the cluster is out of reach, it leaves them to
  // release: made later, it could give up a lock the process had taken since.
  void close(fs::Handle handle, uint64_t owner, ReplyPtr reply);
  // The last descriptor closed: every lock taken through the handle goes with it (P.2).
  void release(fs::Handle handle, ReplyPtr reply);
  void fallocate(meta::Ino ino, Allocate mode, uint64_t offset, uint64_t length, meta::Caller caller, ReplyPtr reply,
                 std::optional<fs::Handle> through = std::nullopt);

  // F_GETLK.
  void test_lock(fs::Handle handle, fs::LockAsk ask, ReplyPtr reply);
  // F_SETLK and flock with LOCK_NB, or with `wait` F_SETLKW and flock without it.
  void set_lock(fs::Handle handle, fs::LockAsk ask, bool wait, ReplyPtr reply);
  // F_UNLCK and LOCK_UN, of bytes `first` to `last`.
  void drop_lock(fs::Handle handle, lock::Holder holder, uint64_t first, uint64_t last, ReplyPtr reply);

  void opendir(meta::Ino ino, ReplyPtr reply);
  // Entries after the one whose cookie is `offset`, as many as `size` bytes of the kernel's buffer may
  // take; with `plus`, with their attributes.
  void readdir(meta::Ino ino, uint64_t offset, size_t size, bool plus, ReplyPtr reply);
  // releasedir and fsyncdir: nothing is held, and a namespace change commits when answered.
  void directory_done(ReplyPtr reply);

  void statfs(ReplyPtr reply);
  void setxattr(meta::Ino ino, std::string name, data::Bytes value, meta::XattrFlag flag, meta::Caller caller, ReplyPtr reply);
  void getxattr(meta::Ino ino, std::string name, size_t size, meta::Caller caller, ReplyPtr reply);
  void listxattr(meta::Ino ino, size_t size, meta::Caller caller, ReplyPtr reply);
  void removexattr(meta::Ino ino, std::string name, meta::Caller caller, ReplyPtr reply);

  // The filesystem has moved into another founding. Called after Filesystem::founded.
  void founded();

  // Answers every request waiting for the cluster with EIO and refuses every later one (EIO). The
  // session's holds, and the waits for locks, end with the Filesystem's stop, which is its owner's.
  void stop();

  // For a test or a health report; on the strand only.
  uint64_t lookups(meta::Ino ino) const;
  bool held(meta::Ino ino) const;
  size_t waiting() const noexcept { return _waiting.size(); }
  size_t in_flight() const noexcept { return _in_flight.load(); }
  size_t lock_waits() const noexcept { return _lock_waits.load(); }

 private:
  struct Pending;
  using PendingPtr = std::shared_ptr<Pending>;

  // An inode the kernel knows.
  struct Known {
    uint64_t count = 0;
    bool held = false;
    // A hold or a let-go is under way.
    bool busy = false;
    // The generation of the file the kernel's last entry named (decision 52).
    meta::Generation generation = 0;
    // The founding of that entry, and of the hold, with the generation held.
    uint64_t founding = 0;
    uint64_t held_in = 0;
    meta::Generation held_as = 0;
  };

  // What a request counts against, and whether it is refused past the bound.
  enum class Admission : uint8_t { bounded, gives_up, waits_for_lock };
  // A new request, or none (answered EAGAIN, ENOLCK or EIO) when it may not start.
  PendingPtr admit(ReplyPtr reply, bool change, Admission admission = Admission::bounded);
  // Calls `call(deadline, executor, answer)` until the engine decides, then `decided(pending, value)`
  // on success or the errno of a refusal.
  template <typename T, typename Call, typename Decided>
  void attempt(PendingPtr pending, Call call, Decided decided);
  template <typename T, typename Call, typename Decided>
  void try_once(PendingPtr pending, Call call, Decided decided);
  void wait(PendingPtr pending);
  // The request's bound has passed.
  void lapse(const PendingPtr& pending);
  // Ends a request's wait with the errno.
  void give_up(const PendingPtr& pending, int errnum);
  void reachable();
  void interrupted(const PendingPtr& pending);

  // On the strand.
  void raise(const meta::Attr& attr, uint64_t count, uint64_t founding);
  // Whether the kernel's last entry of the inode is an earlier founding's.
  bool left_behind(meta::Ino ino) const;
  // The inode as the kernel knows it: its number and the generation its entry carried, or any.
  meta::InodeRef known_ref(meta::Ino ino) const;
  void settle(meta::Ino ino);

  fs::Filesystem& _filesystem;
  const dannan::contract::Schedule _schedule;
  const dannan::contract::Executor _strand;
  const WhenReachable _when_reachable;
  const Capacity _capacity;
  const Options _options;
  const dannan::status::ScopedLogger _log;

  std::atomic<size_t> _in_flight{0};
  std::atomic<size_t> _lock_waits{0};
  std::atomic<bool> _stopped{false};
  // On the strand.
  // How many foundings were left.
  uint64_t _founding = 0;
  std::map<meta::Ino, Known> _known;
  std::vector<PendingPtr> _waiting;
  // Inodes whose hold could not be settled; tried again when the cluster is reachable.
  std::set<meta::Ino> _unsettled;
  bool _subscribed = false;
};

}  // namespace ath::mount
