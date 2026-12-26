//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// The client protocol's messages (design 4.2, decision 84), version 1: what a machine that mounts a
// volume and stores nothing asks of a store node, and what it is answered. Plain values and their one
// stored form; the connection, the session and every permission are others' work.
//
// A client is not trusted, and what it cannot be trusted with has no place in a message. It names no
// session but its own, which the connection has, so neither a hold nor an append says whose it is. It
// sees no lock register and no other mount's lease: a lock in its way is told as a process and a range.
// It reads a piece as part of a file, which it names, never by the piece's id alone.
//
// It names an inode only with the proof a store node gave it of that inode (ath/client/handles.h). The
// proofs of a message follow its operation or result, one for each inode that names, in order; how many
// there are follows from what they prove, so no count is carried.
//
// Every answer carries the clock of the store node's head, which is what the client has seen. A client
// that moves to another store node begins there with it, and is served once that node has seen as much.
// A write sent again after its answer was lost carries the clock the client had when it first sent it.
//
// The form is a version byte, the message's number, then its fields in the order declared, each
// variant by its index; a new operation or answer is added last. The readers are parsers of untrusted
// bytes: each takes only what its writer makes, and allocates nothing a length merely claims. Rules
// that have a POSIX error, such as a name's, are the engine's: a name longer than any filesystem's is
// carried, so that it is refused as POSIX says.

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <variant>
#include <vector>

#include "ath/data/extent_map.h"
#include "ath/data/ports.h"
#include "ath/lock/locks.h"
#include "ath/lock/ports.h"
#include "ath/meta/ports.h"
#include "dagda/heads/record.h"
#include "dannan/contract/completion.h"

namespace ath::client {

using dagda::heads::HeadClock;
using dannan::contract::Fault;
using dannan::contract::Nothing;

inline constexpr uint8_t protocol_version = 1;
// The largest piece, the largest extent size a volume may have (M.26).
inline constexpr size_t piece_max = size_t{64} << 20;
// The longest name, link target or attribute name carried, Linux's PATH_MAX.
inline constexpr size_t text_max = 4096;
// The longest name an engine gives a group of appends (meta::Appended).
inline constexpr size_t group_max = 64;
// The most supplementary groups a caller has, Linux's NGROUPS_MAX.
inline constexpr size_t groups_max = 65536;
// The most requests a session has under way: a process waiting for a lock holds one for as long as it
// waits, so there are as many as there may be such processes. A slot costs nothing until it is used.
inline constexpr uint32_t slots_max = 65536;
// The longest message each way, which a connection refuses to read past. An answer is longer: the
// extents of one range (meta::extents_range_max) may each be a byte.
inline constexpr size_t request_max = piece_max + (size_t{4} << 20);
inline constexpr size_t response_max = size_t{160} << 20;
// The most ranges a holder is answered with: as many as such an answer has room for.
inline constexpr size_t ranges_max = size_t{8} << 20;

// A session's name, drawn at random by the client. Whoever has it may go on with the session, under
// the same certificate, so it is never logged.
using SessionToken = std::array<uint8_t, 16>;

// What shows that a store node gave a client an inode: a tag of the suite's code (HMAC-SHA384).
using Proof = std::array<uint8_t, 48>;

// The session. Begin starts one, or goes on with one begun on another store node; `seen` is what the
// node must have seen before it serves it. Its answer is the attributes of the client's root, the first
// inode it is given. Renew keeps the session, and its locks' lease: a store node
// renews nothing of a client's by itself.
struct Begin {
  SessionToken session{};
  HeadClock seen;
};
struct Renew {};
struct End {};

// The namespace: meta::Metadata's operations.
struct Getattr {
  meta::InodeRef ino;
};
struct Lookup {
  meta::InodeRef parent;
  std::string name;
};
struct Readdir {
  meta::InodeRef dir;
  uint64_t after = 0;
  uint32_t max = 0;
};
struct Readlink {
  meta::InodeRef ino;
};
struct Make {
  meta::InodeRef parent;
  std::string name;
  meta::NewNode node;
  meta::Caller caller;
};
struct Link {
  meta::InodeRef ino;
  meta::InodeRef parent;
  std::string name;
  meta::Caller caller;
};
struct Unlink {
  meta::InodeRef parent;
  std::string name;
  meta::Caller caller;
};
struct Rmdir {
  meta::InodeRef parent;
  std::string name;
  meta::Caller caller;
};
struct Rename {
  meta::InodeRef parent;
  std::string name;
  meta::InodeRef new_parent;
  std::string new_name;
  meta::RenameFlag flag = meta::RenameFlag::none;
  meta::Caller caller;
};
struct Setattr {
  meta::InodeRef ino;
  meta::SetAttr set;
  meta::Caller caller;
};
struct Getxattr {
  meta::InodeRef ino;
  std::string name;
  meta::Caller caller;
};
struct Listxattr {
  meta::InodeRef ino;
  meta::Caller caller;
};
struct Setxattr {
  meta::InodeRef ino;
  std::string name;
  data::Bytes value;
  meta::XattrFlag flag = meta::XattrFlag::either;
  meta::Caller caller;
};
struct Removexattr {
  meta::InodeRef ino;
  std::string name;
  meta::Caller caller;
};
struct Hold {
  meta::InodeRef ino;
};
struct Release {
  meta::InodeRef ino;
};
struct Statfs {};

// A file's bytes. Put stores a piece and holds it for the session until a commit names it or Unstage
// lets it go; the store node names it by its own hash. Get reads `length` bytes from `offset` of the
// piece `object`, which lies in `file` at `at`.
struct Extents {
  meta::InodeRef ino;
  uint64_t offset = 0;
  uint64_t length = 0;
};
struct Get {
  meta::InodeRef file;
  uint64_t at = 0;
  data::Bytes object;
  uint64_t offset = 0;
  uint64_t length = 0;
};
struct Put {
  data::Bytes bytes;
};
struct Unstage {
  data::Bytes object;
};
struct Write {
  meta::InodeRef ino;
  uint64_t offset = 0;
  data::PieceRef piece;
  uint64_t piece_offset = 0;
  uint64_t length = 0;
  meta::Caller caller;
  // Sent before, and the answer lost: what the client had seen when it first sent it. The bytes are
  // laid only where nothing it had not seen then stands.
  std::optional<HeadClock> first_sent;
};
struct Append {
  meta::InodeRef ino;
  uint64_t sequence = 0;
  data::Bytes group;
  data::PieceRef piece;
  uint64_t piece_offset = 0;
  uint64_t length = 0;
  meta::Caller caller;
};
struct Punch {
  meta::InodeRef ino;
  uint64_t offset = 0;
  uint64_t length = 0;
  meta::Caller caller;
};

// The lease a holder's locks are under on the store node that granted them, and its proof that they
// are this session's and that holder's (ath/client/handles.h).
struct ProvenLease {
  lock::LeaseId lease{};
  Proof proof{};
  bool operator==(const ProvenLease&) const = default;
};

// Locks: lock::Locks's operations, asked of the one the store node runs for the session. TakeLock's
// answer is the lease the lock is under.
enum class Waits : uint8_t { no, until_deadline, for_ever };
struct TakeLock {
  lock::Want want;
  Waits waits = Waits::no;
};
// Ends the wait of the TakeLock sent under that number.
struct InterruptLock {
  uint64_t request = 0;
};
struct Unlock {
  lock::Place place;
  lock::Holder holder;
  uint64_t first = 0;
  uint64_t last = lock::last_byte;
};
struct ForgetHolder {
  lock::Place place;
  lock::Holder holder;
};
struct TestLock {
  lock::Want want;
};
struct RecordFlush {
  meta::InodeRef file;
};
struct ConfirmChange {
  lock::Place place;
  lock::Holder holder;
};
struct LockStands {
  meta::InodeRef file;
  lock::Holder holder;
};
// Sent after Begin on another store node: what `holder`, of process `pid`, holds at `place` is to go on
// there, under the lease that node runs for the session. Only while the lease named still stands.
struct TakeOver {
  lock::Place place;
  lock::Holder holder;
  uint32_t pid = 0;
  ProvenLease under;
};

// meta::Metadata's note_read. Made twice, it moves nothing the second time.
struct NoteRead {
  meta::InodeRef ino;
};
struct Seek {
  meta::InodeRef ino;
  uint64_t offset = 0;
  meta::Seek what = meta::Seek::data;
};
// data::PieceStore's spread, for pieces that lie in `file`: one to data::spread_pieces_max of them, each
// `size` bytes laid at `offset` of the file from `object`.
struct Spread {
  struct Piece {
    uint64_t offset = 0;
    uint64_t size = 0;
    data::Bytes object;
    bool operator==(const Piece&) const = default;
  };
  meta::InodeRef file;
  std::vector<Piece> pieces;
};

using Operation = std::variant<Begin, Renew, End, Getattr, Lookup, Readdir, Readlink, Make, Link, Unlink, Rmdir, Rename, Setattr, Getxattr, Listxattr, Setxattr,
                               Removexattr, Hold, Release, Statfs, Extents, Get, Put, Unstage, Write, Append, Punch, TakeLock, InterruptLock, Unlock,
                               ForgetHolder, TestLock, RecordFlush, ConfirmChange, LockStands, TakeOver, NoteRead, Seek, Spread>;
// The inodes `operation` names, in the order declared.
std::vector<meta::InodeRef> inodes_of(const Operation& operation);
// The same where they stand in it, to be changed there.
std::vector<meta::InodeRef*> inodes_in(Operation& operation);

struct Request {
  // The client's number for it, higher than any before it in the session, which its answer names. Sent
  // again to one store node under the same number, in the same slot, a change is done once.
  uint64_t number = 0;
  // Which of the session's slots it is sent in, below slots_max. A slot has one request at a time, and
  // its next one tells the store node that the last one's answer came (ath/client/requests.h).
  uint32_t slot = 0;
  // How long the store node has to answer, in milliseconds; nothing for a lock waited for for ever.
  uint32_t within_ms = 0;
  Operation operation;
  // One for each of inodes_of(operation).
  std::vector<Proof> proofs = {};
};

// A lock in the way: its process, 0 when it is another mount's, and its range.
struct Blocking {
  uint32_t pid = 0;
  lock::Range range;
  bool operator==(const Blocking&) const = default;
};
// TestLock's answer: none when the lock would be granted.
struct Tested {
  std::optional<Blocking> blocking;
};
// TakeOver's answer: the lease the holder's locks are under now, and all it was found to hold.
struct TakenOver {
  ProvenLease under;
  lock::Ranges ranges;
};

using Result = std::variant<Nothing, meta::Attr, meta::DirPage, std::string, data::Bytes, std::vector<std::string>, meta::StatFs, data::ExtentRange,
                            meta::Appended, data::PieceRef, Tested, ProvenLease, TakenOver, meta::Sought>;
// The inodes whose attributes `result` gives, in order.
std::vector<meta::InodeRef> inodes_of(const Result& result);
// Those attributes where they stand in it, to be changed there.
std::vector<meta::Attr*> attributes_in(Result& result);

struct Response {
  uint64_t number = 0;
  // Whether the request was decided at all, and then what was decided (ath/meta/ports.h), which is not
  // carried for one that was not.
  Fault fault = Fault::none;
  meta::Error error = meta::Error::none;
  HeadClock seen;
  // Nothing, and not carried, unless both above are none.
  Result result;
  // One for each of inodes_of(result), and not carried when it is not.
  std::vector<Proof> proofs = {};
};
inline bool succeeded(const Response& response) { return response.fault == Fault::none && response.error == meta::Error::none; }

data::Bytes encode(const Request& request);
data::Bytes encode(const Response& response);
// The message `bytes` hold, or none for anything encode did not make of a message within the bounds.
std::optional<Request> decode_request(std::span<const uint8_t> bytes);
std::optional<Response> decode_response(std::span<const uint8_t> bytes);

}  // namespace ath::client
