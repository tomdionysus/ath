//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// The metadata port (design 4.4): what libath asks of a filesystem's metadata engine, at the level
// of inodes. Both engines give it, the agreed one (design 4.5) and the merged one (design 4.11), so
// libath and the FUSE adapter above it take one path whichever engine a filesystem was created on.
//
// An engine decides every rule that depends on the namespace's state, atomically with the change it
// makes: a name that exists (K.1), a directory that is not empty (R.3), a move below itself (R.4), a
// link count (K.5, K.7), the sticky directory (K.8), ownership (T.2 to T.5) and the extended
// attribute namespaces (X.1 to X.3). Mode-bit checks against the caller are the mount's (C.4).
//
// An answer has two layers. The Outcome's fault says whether the engine decided at all: unavailable,
// timed_out or cancelled when it did not, and then nothing is known to have changed (C.5, C.7). The
// Reply inside says what it decided: done, or refused with a POSIX error, which the FUSE adapter turns
// into an errno.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "ath/data/extent_map.h"
#include "ath/data/ports.h"
#include "dagda/heads/record.h"
#include "dannan/contract/completion.h"

namespace ath::meta {

using data::Bytes;
using Ino = uint64_t;
using SessionId = uint64_t;
// Which file an inode number names: a number may later name another file (a renumbering at the
// merged engine's merge, decision 51), whose generation differs. An engine never gives a file 0.
using Generation = uint64_t;
// The changes of a volume that whoever holds this had seen: the clock of the head it was answered from.
using Seen = dagda::heads::HeadClock;

// An inode as a caller names it (decision 52): its number, and the generation it was given, or 0
// for a caller holding none, which accepts any. An engine refuses a ref whose generation is not the
// file's with stale, deciding it with the change it asks for. Made from a bare number.
struct InodeRef {
  Ino ino = 0;
  Generation generation = 0;

  constexpr InodeRef() noexcept = default;
  constexpr InodeRef(Ino number, Generation expected = 0) noexcept : ino(number), generation(expected) {}  // NOLINT(google-explicit-constructor)

  // Whether a file of generation `file` is the one named.
  constexpr bool names(Generation file) const noexcept { return generation == 0 || generation == file; }
  bool operator==(const InodeRef&) const = default;
};

// The root directory's inode number; numbers are never reused (C.2).
inline constexpr Ino root_ino = 1;

// The limits of docs/operations.md, Part 1: the defaults, and for a name, a link target and an
// attribute value also the most a filesystem may set, the kernel's own (a parser bounds by these).
inline constexpr size_t name_max = 255;
inline constexpr size_t symlink_max = 4095;
inline constexpr size_t xattr_name_max = 255;
inline constexpr size_t xattr_value_max = 65536;
inline constexpr uint32_t link_max = 65000;
// The most one attribute listing returns, each name and its NUL (the kernel's XATTR_LIST_MAX).
inline constexpr size_t xattr_list_max = 65536;
// The least each settable limit may be (POSIX's _POSIX_NAME_MAX, _POSIX_SYMLINK_MAX and
// _POSIX_LINK_MAX), and the most links (XFS's).
inline constexpr size_t name_max_least = 14;
inline constexpr size_t symlink_max_least = 255;
inline constexpr size_t xattr_value_max_least = 1;
inline constexpr uint32_t link_max_least = 8;
inline constexpr uint32_t link_max_most = 0xffffffff;

// A filesystem's limits, set at its creation (M.26); limits_fault (rules.h) says which are allowed.
struct Limits {
  size_t name_max = meta::name_max;
  size_t symlink_max = meta::symlink_max;
  size_t xattr_value_max = meta::xattr_value_max;
  uint32_t link_max = meta::link_max;

  bool operator==(const Limits&) const = default;
};
// The longest range one extents answer covers; an engine cuts a longer one to it. Each extent holds
// a byte or more, so this bounds the answer too.
inline constexpr uint64_t extents_range_max = uint64_t{1} << 20;
// The most entries one readdir page carries.
inline constexpr size_t readdir_page_max = 1024;

// Permission bits as POSIX numbers them; a mode here never carries the type.
inline constexpr uint32_t mode_suid = 04000;
inline constexpr uint32_t mode_sgid = 02000;
inline constexpr uint32_t mode_sticky = 01000;
inline constexpr uint32_t mode_group_exec = 00010;
inline constexpr uint32_t mode_bits = 07777;

// What an engine refused, as POSIX names it. The numbers are stable: a new kind is added last.
enum class Error : uint8_t {
  none,
  no_entry,        // ENOENT
  exists,          // EEXIST
  not_directory,   // ENOTDIR
  is_directory,    // EISDIR
  not_empty,       // ENOTEMPTY
  invalid,         // EINVAL
  too_many_links,  // EMLINK
  name_too_long,   // ENAMETOOLONG
  no_data,         // ENODATA
  range,           // ERANGE
  too_big,         // E2BIG
  file_too_big,    // EFBIG
  stale,           // ESTALE
  not_permitted,   // EPERM
  access,          // EACCES
  busy,            // EBUSY
  not_supported,   // EOPNOTSUPP
  cross_device,    // EXDEV
  no_space,        // ENOSPC
  quota,           // EDQUOT
  read_only,       // EROFS
  again,           // EAGAIN: the file must be compacted before it takes more extents
  too_many_files,  // ENFILE: the mount's open-file bound is reached
  bad_handle,      // EBADF: no such open file, or not open for the access asked
  io,              // EIO: a write sent again, and whether it was ever there cannot be told
  no_address,      // ENXIO: a seek at or past the end, or for data with none after it
};
// The last of them, for a reader of stored or sent bytes to bound by.
inline constexpr Error error_last = Error::no_address;

// "none", "no_entry", "exists", and so on: the enumerator's name.
const char* error_name(Error error) noexcept;

enum class Type : uint8_t { regular = 1, directory, symlink, fifo, socket, char_device, block_device };

// Times are nanoseconds since the Unix epoch (C.3), signed, so a time before 1970 is kept.
struct Attr {
  Ino ino = 0;
  Generation generation = 0;
  Type type = Type::regular;
  uint32_t mode = 0;
  uint32_t uid = 0;
  uint32_t gid = 0;
  // Names (T.1): for a directory, 2 plus its subdirectories while it has a name, else 0.
  uint32_t nlink = 0;
  uint64_t size = 0;
  // 512-byte units of stored data (T.1).
  uint64_t blocks = 0;
  uint64_t rdev = 0;
  int64_t atime = 0;
  int64_t mtime = 0;
  int64_t ctime = 0;

  bool operator==(const Attr&) const = default;
};

// Who asks, as the kernel gives it. Privilege is uid 0.
struct Caller {
  uint32_t uid = 0;
  uint32_t gid = 0;
  std::vector<uint32_t> groups;

  bool privileged() const noexcept { return uid == 0; }
  bool in_group(uint32_t group) const noexcept {
    if (group == gid) return true;
    for (const uint32_t g : groups) {
      if (g == group) return true;
    }
    return false;
  }
};

// An inode to create: create, mknod, mkdir or symlink. The mode is as the caller asked, and the
// engine takes the umask from it or gives it the parent's default ACL (K.3); a symbolic link's is
// ignored (K.6).
struct NewNode {
  Type type = Type::regular;
  uint32_t mode = 0644;
  uint64_t rdev = 0;
  std::string target;
  uint32_t umask = 0;
};

// One time of a setattr (T.5): left alone, now on the engine's clock, or as given.
struct TimeSet {
  enum class Kind : uint8_t { omit, now, given };
  Kind kind = Kind::omit;
  int64_t ns = 0;
};

// What a setattr changes; an empty field is left alone.
struct SetAttr {
  std::optional<uint32_t> mode;
  std::optional<uint32_t> uid;
  std::optional<uint32_t> gid;
  std::optional<uint64_t> size;
  TimeSet atime;
  TimeSet mtime;
};

enum class RenameFlag : uint8_t { none, noreplace, exchange, whiteout };

// setxattr's XATTR_CREATE and XATTR_REPLACE (X.3).
enum class XattrFlag : uint8_t { either, create, replace };

// One entry of a listing (L.1 to L.3). `cookie` resumes the listing after it, and stays valid for
// as long as the entry has its name. "." is cookie 1 and ".." cookie 2.
struct DirEntry {
  std::string name;
  Attr attr;
  uint64_t cookie = 0;
};

struct DirPage {
  std::vector<DirEntry> entries;
  // No entry follows the last one given.
  bool end = false;
};

// The most a subtree may hold, counted as StatFs counts; 0 for no bound.
struct Quota {
  uint64_t bytes = 0;
  uint64_t inodes = 0;

  bool operator==(const Quota&) const = default;
};

struct StatFs {
  uint64_t inodes = 0;
  // Bytes of stored data.
  uint64_t bytes = 0;
  // The filesystem's name limit (F.1's f_namemax).
  uint32_t max_name = static_cast<uint32_t>(name_max);
  // What bounds who asked. An engine gives none: a client's session does.
  Quota quota;
};

// Names one append, so that asking again after a timed_out answer lays it once. A session's sequence
// rises with each append it names, and an append is asked again only before the next on that file.
struct AppendId {
  SessionId session = 0;
  uint64_t sequence = 0;
};

// What an append answers: the file after it, and the group the same write's next piece gives, which is
// the engine's own and opaque to a caller.
struct Appended {
  Attr attr;
  Bytes group;
};

// What a seek looks for (D.10): SEEK_DATA and SEEK_HOLE.
enum class Seek : uint8_t { data, hole };

// What a seek answers: where what it looks for begins, or, when it is not `found`, how far the file was
// looked through, past the offset asked from. The caller asks again from there.
struct Sought {
  uint64_t offset = 0;
  bool found = false;

  bool operator==(const Sought&) const = default;
};
// The most extents one seek looks through.
inline constexpr size_t seek_extents_max = 4096;

// An engine's decision: done, with a value, or refused with an error.
template <typename T = dannan::contract::Nothing>
struct Reply {
  Error error = Error::none;
  T value{};

  bool ok() const noexcept { return error == Error::none; }
  static Reply success(T result = T{}) { return Reply{Error::none, std::move(result)}; }
  static Reply refusal(Error why) { return Reply{why, T{}}; }
};

// A refusal of any Reply type: `return refuse(Error::stale);`.
struct Refusal {
  Error error;
  template <typename T>
  operator Reply<T>() const {
    return Reply<T>::refusal(error);
  }
};
inline Refusal refuse(Error error) noexcept { return Refusal{error}; }

template <typename T>
using Answer = dannan::contract::Done<dannan::contract::Outcome<Reply<T>>>;

// A filesystem's metadata. Every member is thread-safe, waits on the engine (its agreement or its
// spool) and on nothing else, and posts its answer to the executor given, never inline, by the
// deadline. A change is committed when it is answered (A.5; M.1 in the merged engine). An inode
// the filesystem no longer has, or a ref of another generation, is refused with stale (C.6).
class Metadata {
 public:
  using Deadline = dannan::contract::Deadline;
  using Executor = dannan::contract::Executor;
  using Nothing = dannan::contract::Nothing;

  virtual ~Metadata() = default;

  virtual void getattr(InodeRef ino, Deadline deadline, Executor executor, Answer<Attr> done) = 0;
  // N.1, N.2. The lookup count is the mount's; a held inode is hold()'s.
  virtual void lookup(InodeRef parent, std::string name, Deadline deadline, Executor executor, Answer<Attr> done) = 0;
  // Up to `max` entries (at most readdir_page_max) after the entry whose cookie is `after`; 0
  // starts the listing.
  virtual void readdir(InodeRef dir, uint64_t after, size_t max, Deadline deadline, Executor executor, Answer<DirPage> done) = 0;
  // N.4.
  virtual void readlink(InodeRef ino, Deadline deadline, Executor executor, Answer<std::string> done) = 0;

  // create, mknod, mkdir, symlink: K.1, K.2, K.4 to K.6.
  virtual void make(InodeRef parent, std::string name, NewNode node, Caller caller, Deadline deadline, Executor executor, Answer<Attr> done) = 0;
  // K.7.
  virtual void link(InodeRef ino, InodeRef parent, std::string name, Caller caller, Deadline deadline, Executor executor, Answer<Attr> done) = 0;
  // K.8, K.9.
  virtual void unlink(InodeRef parent, std::string name, Caller caller, Deadline deadline, Executor executor, Answer<Nothing> done) = 0;
  // K.10.
  virtual void rmdir(InodeRef parent, std::string name, Caller caller, Deadline deadline, Executor executor, Answer<Nothing> done) = 0;
  // R.1 to R.9.
  virtual void rename(InodeRef parent, std::string name, InodeRef new_parent, std::string new_name, RenameFlag flag, Caller caller, Deadline deadline,
                      Executor executor, Answer<Nothing> done) = 0;
  // T.2 to T.5.
  virtual void setattr(InodeRef ino, SetAttr set, Caller caller, Deadline deadline, Executor executor, Answer<Attr> done) = 0;
  // The inode was read now: its atime moves if T.6 says so, and nothing else does (M.19). A success
  // that moved nothing commits nothing.
  virtual void note_read(InodeRef ino, Deadline deadline, Executor executor, Answer<Nothing> done) = 0;

  // X.1 to X.5. The mount answers a size-0 or too-small buffer (X.4) from the value.
  virtual void getxattr(InodeRef ino, std::string name, Caller caller, Deadline deadline, Executor executor, Answer<Bytes> done) = 0;
  virtual void listxattr(InodeRef ino, Caller caller, Deadline deadline, Executor executor, Answer<std::vector<std::string>> done) = 0;
  virtual void setxattr(InodeRef ino, std::string name, Bytes value, XattrFlag flag, Caller caller, Deadline deadline, Executor executor,
                        Answer<Nothing> done) = 0;
  virtual void removexattr(InodeRef ino, std::string name, Caller caller, Deadline deadline, Executor executor, Answer<Nothing> done) = 0;

  // A regular file's size and its extents over [offset, offset + length), the length cut to
  // extents_range_max: a read's plan, in one snapshot however many extents the range holds.
  virtual void extents(InodeRef ino, uint64_t offset, uint64_t length, Deadline deadline, Executor executor, Answer<data::ExtentRange> done) = 0;
  // Where in a regular file data, or a hole, next begins at or after `offset` (D.10): a hole is a byte no
  // piece holds, and the end of the file is one. Looks through at most seek_extents_max extents, in one
  // snapshot. no_address at or past the end, and for data when none follows.
  virtual void seek(InodeRef ino, uint64_t offset, Seek what, Deadline deadline, Executor executor, Answer<Sought> done) = 0;
  // Lays bytes of a piece already stored over the file (D.5, D.6): the commit of a write.
  // `first_sent` is given for a write whose answer was lost: what its writer had seen when it first sent
  // it. The bytes are then laid only where no change it had not seen stands; where nothing is left to lay,
  // nothing changes and it is done. io, and nothing changed, when an append it had not seen stands in the
  // range, for that says nothing of whether the write was there, and laying it would lose the append; and
  // when what stands cannot be told seen or unseen.
  virtual void write(InodeRef ino, uint64_t offset, data::PieceRef piece, uint64_t piece_offset, uint64_t length, Caller caller, std::optional<Seen> first_sent,
                     Deadline deadline, Executor executor, Answer<Attr> done) = 0;
  // Lays bytes of a piece already stored at the file's end, wherever that is when it is committed (D.2;
  // M.7b in the merged engine). `group` is empty for a write's first piece, and what that answered for
  // the pieces after it, which stay together. After timed_out, the same append asked again under the
  // same id is laid once, whether or not the first landed, until the session ends. invalid for a group no
  // engine gave.
  virtual void append(InodeRef ino, AppendId id, Bytes group, data::PieceRef piece, uint64_t piece_offset, uint64_t length, Caller caller, Deadline deadline,
                      Executor executor, Answer<Appended> done) = 0;
  // fallocate's punch (D.9): the range reads as zeros; the size is kept.
  virtual void punch(InodeRef ino, uint64_t offset, uint64_t length, Caller caller, Deadline deadline, Executor executor, Answer<Attr> done) = 0;

  // A session holds an inode while it has it open or looked up, so its last name may go and it keeps
  // working (K.9). Holds of one session on one inode count.
  virtual void hold(InodeRef ino, SessionId session, Deadline deadline, Executor executor, Answer<Nothing> done) = 0;
  // One hold less; invalid when the session holds none. An inode with no names and no holds is freed.
  virtual void release(InodeRef ino, SessionId session, Deadline deadline, Executor executor, Answer<Nothing> done) = 0;
  // Every hold of the session goes, as when it ends, and what is kept of its appends.
  virtual void end_session(SessionId session, Deadline deadline, Executor executor, Answer<Nothing> done) = 0;

  // F.1: the filesystem's own usage; the mount adds quota and capacity.
  virtual void statfs(Deadline deadline, Executor executor, Answer<StatFs> done) = 0;

  // What this side has seen by now, for a writer to keep before it sends a write, and to give as
  // `first_sent` if it must send that again. It may be older than what the last answer was told after,
  // never newer. None when the engine does not say: a repeat is then laid as a new write. Any thread;
  // does not wait.
  virtual std::optional<Seen> seen() const = 0;
};

}  // namespace ath::meta
