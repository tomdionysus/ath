//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//
#pragma once

// A filesystem's metadata as a client has it: each operation asked of the store node the session is on.
//
// Three answers are not passed on as they came. A write or an append whose piece the store node has not
// staged, as after a move, has the piece put again and is asked once more. A hold granted after its
// caller was told that it was not is released. A release that a store node may have made, or may make
// yet, is answered as done, since asking it again would let go of another hold.
//
// The session a caller names is not sent: a store node counts the holds and the appends of a client
// under its own session for it.
//
// Thread-safe; waits on the store node. Answers are posted to the executor given. The owner destroys
// this only after the session has stopped and those executors have run what was posted.

#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "ath/client/remote_volume.h"
#include "ath/meta/ports.h"
#include "dannan/contract/completion.h"
#include "dannan/contract/thread_safety.h"
#include "dannan/contract/time_source.h"

namespace ath::client {

class RemoteMetadata final : public meta::Metadata {
 public:
  template <typename T>
  using Outcome = dannan::contract::Outcome<T>;
  // Puts a piece the client still has the bytes of again, and answers with the piece as the store node
  // the session is on now names it. Posts its answer to the executor given.
  using PutAgain = std::function<void(const data::PieceRef& piece, Deadline deadline, Executor executor, dannan::contract::Done<Outcome<data::PieceRef>> done)>;

  // How long the release of a hold granted late is given each time it is asked.
  static constexpr std::chrono::milliseconds release_within{30'000};

  // `volume` and `time` outlive this. `executor` runs what this asks for itself.
  RemoteMetadata(RemoteVolume& volume, PutAgain put_again, const dannan::contract::TimeSource& time, Executor executor);

  void getattr(meta::InodeRef ino, Deadline deadline, Executor executor, meta::Answer<meta::Attr> done) override;
  void lookup(meta::InodeRef parent, std::string name, Deadline deadline, Executor executor, meta::Answer<meta::Attr> done) override;
  void readdir(meta::InodeRef dir, uint64_t after, size_t max, Deadline deadline, Executor executor, meta::Answer<meta::DirPage> done) override;
  void readlink(meta::InodeRef ino, Deadline deadline, Executor executor, meta::Answer<std::string> done) override;
  void make(meta::InodeRef parent, std::string name, meta::NewNode node, meta::Caller caller, Deadline deadline, Executor executor,
            meta::Answer<meta::Attr> done) override;
  void link(meta::InodeRef ino, meta::InodeRef parent, std::string name, meta::Caller caller, Deadline deadline, Executor executor,
            meta::Answer<meta::Attr> done) override;
  void unlink(meta::InodeRef parent, std::string name, meta::Caller caller, Deadline deadline, Executor executor, meta::Answer<Nothing> done) override;
  void rmdir(meta::InodeRef parent, std::string name, meta::Caller caller, Deadline deadline, Executor executor, meta::Answer<Nothing> done) override;
  void rename(meta::InodeRef parent, std::string name, meta::InodeRef new_parent, std::string new_name, meta::RenameFlag flag, meta::Caller caller,
              Deadline deadline, Executor executor, meta::Answer<Nothing> done) override;
  void setattr(meta::InodeRef ino, meta::SetAttr set, meta::Caller caller, Deadline deadline, Executor executor, meta::Answer<meta::Attr> done) override;
  void note_read(meta::InodeRef ino, Deadline deadline, Executor executor, meta::Answer<Nothing> done) override;
  void getxattr(meta::InodeRef ino, std::string name, meta::Caller caller, Deadline deadline, Executor executor, meta::Answer<data::Bytes> done) override;
  void listxattr(meta::InodeRef ino, meta::Caller caller, Deadline deadline, Executor executor, meta::Answer<std::vector<std::string>> done) override;
  void setxattr(meta::InodeRef ino, std::string name, data::Bytes value, meta::XattrFlag flag, meta::Caller caller, Deadline deadline, Executor executor,
                meta::Answer<Nothing> done) override;
  void removexattr(meta::InodeRef ino, std::string name, meta::Caller caller, Deadline deadline, Executor executor, meta::Answer<Nothing> done) override;
  void extents(meta::InodeRef ino, uint64_t offset, uint64_t length, Deadline deadline, Executor executor, meta::Answer<data::ExtentRange> done) override;
  void seek(meta::InodeRef ino, uint64_t offset, meta::Seek what, Deadline deadline, Executor executor, meta::Answer<meta::Sought> done) override;
  void write(meta::InodeRef ino, uint64_t offset, data::PieceRef piece, uint64_t piece_offset, uint64_t length, meta::Caller caller,
             std::optional<meta::Seen> first_sent, Deadline deadline, Executor executor, meta::Answer<meta::Attr> done) override;
  void append(meta::InodeRef ino, meta::AppendId id, data::Bytes group, data::PieceRef piece, uint64_t piece_offset, uint64_t length, meta::Caller caller,
              Deadline deadline, Executor executor, meta::Answer<meta::Appended> done) override;
  void punch(meta::InodeRef ino, uint64_t offset, uint64_t length, meta::Caller caller, Deadline deadline, Executor executor,
             meta::Answer<meta::Attr> done) override;
  void hold(meta::InodeRef ino, meta::SessionId session, Deadline deadline, Executor executor, meta::Answer<Nothing> done) override;
  void release(meta::InodeRef ino, meta::SessionId session, Deadline deadline, Executor executor, meta::Answer<Nothing> done) override;
  // Sends nothing: stopping the RemoteSession ends it on the store node, with every hold.
  void end_session(meta::SessionId session, Deadline deadline, Executor executor, meta::Answer<Nothing> done) override;
  void statfs(Deadline deadline, Executor executor, meta::Answer<meta::StatFs> done) override;
  std::optional<meta::Seen> seen() const override { return _volume.seen(); }

 private:
  using TimePoint = dannan::contract::TimePoint;

  // Asks `operation` and answers with the T its answer holds.
  template <typename T>
  void ask(Operation operation, Deadline deadline, Executor executor, meta::Answer<T> done);
  // A Write or an Append, by `due`; `again` once its piece was put again.
  template <typename T, typename Change>
  void lay(Change change, TimePoint due, Executor executor, meta::Answer<T> done, bool again = false);
  // The time until `due`, none once it has passed.
  Deadline left(TimePoint due) const;
  // The release of a hold its caller does not know it had.
  void let_go(meta::InodeRef ino) DANNAN_EXCLUDES(_mutex);
  // Asks the releases still owed, if `response` is a store node's.
  void look_at(const Response& response) DANNAN_EXCLUDES(_mutex);

  RemoteVolume& _volume;
  const PutAgain _put_again;
  const dannan::contract::TimeSource& _time;
  const Executor _executor;

  dannan::contract::Mutex _mutex;
  // Holds granted late whose release was not sent, one for each: asked again when a store node answers.
  std::vector<meta::InodeRef> _owed DANNAN_GUARDED_BY(_mutex);
};

}  // namespace ath::client
