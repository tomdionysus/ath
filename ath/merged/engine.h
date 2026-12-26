//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// The merged engine (docs/operations.md Part 3): a filesystem's metadata (meta::Metadata) over its
// namespace, a Dagda Heads space of Ath's own (decision 28). A read runs on this node's own head, so
// a node reads its own writes (M.1); a change is one commit of an EditMutation, acknowledged when
// this node has committed it (M.1), and reaches the other nodes by Dagda's exchange and the merge
// (ath/merged/merge.h).
//
// The space's blocking calls run on the work executor the engine is given, never on the caller's:
// each operation posts its work there and its answer to the caller's executor, by the deadline,
// on the schedule given (the executor rule). A deadline that passes first answers timed_out; a
// change may yet land, as Fault::timed_out says.
//
// Holds are this node's (K.9): a session holds an inode it has open or looked up, and a file whose
// last name goes in a change made here while it is held here is kept here, whole, until its last
// hold goes. The copy is taken inside the change, before the head without the file can be read.
// Where this node's head no longer has the file, getattr, readlink, the extended attributes,
// extents, setattr, write, append and punch run on that copy, with no names (nlink 0); nothing else names
// it. A hold on another node does not keep a file this node removes, nor one removed elsewhere: the
// mount's adoption of a moved head (step 3d) answers stale for it.
//
// An append whose answer was lost to its deadline may have landed, and landing twice would lay it twice
// (decision 71). The engine keeps the attempt, in memory, under the file and session: the same append
// asked again joins it while it runs, and is given what it committed once it has. An answer delivered,
// the session's next append to the file or the session's end forgets it: so one is kept only for an append
// the session still has buffered, and its buffer bounds them. The engine outlives the
// answers it owes.
//
// Every member is thread-safe. The holds are bounded by Limits, and so the kept files, each held;
// past the bound a hold is refused with too_many_files.

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "ath/merged/edit.h"
#include "ath/merged/format.h"
#include "ath/merged/joining.h"
#include "ath/meta/ports.h"
#include "dagda/heads/space.h"
#include "dannan/contract/completion.h"
#include "dannan/contract/thread_safety.h"
#include "dannan/contract/time_source.h"

namespace ath::merged {

// The head a space of these founders starts from (SpaceSpec::founding, decision 29): the root
// directory, owned as `root` says, with its times at `time_ns`, the volume's record (decision 45),
// and prefixes 1..N to the founders in NodeId order. A function of its arguments alone, so founders
// configured alike build one head. Throws std::invalid_argument for no founder, a founder named
// twice, more than prefix_max, or a volume record that cannot be stored.
dagda::heads::State founding(const Tree& tree, dagda::heads::TreeNodeStore& nodes, std::vector<NodeId> founders, const Edit::Root& root, const Volume& volume,
                             int64_t time_ns);

// The namespace's Heads space, as the engine uses it: the port, so a test runs the engine on a fake.
class Heads {
 public:
  virtual ~Heads() = default;
  // Runs `use` on this node's own head (dagda::heads::Space::local()) and a store its tree is read
  // through, which asks a peer for a node not held here. Blocking: the state device and the network.
  virtual void read(const std::function<void(const dagda::heads::State& head, const dagda::heads::TreeNodeStore& reader)>& use) = 0;
  // One commit (dagda::heads::Space::mutate_delta): throws what it throws, and what the mutation
  // throws. Blocking: the state device and the network.
  virtual void commit(const dagda::heads::MutationFactory& mutation) = 0;
};

class Engine final : public meta::Metadata {
 public:
  struct Limits {
    // The holds on this node, of every session on every inode.
    size_t holds_max = 1 << 20;
  };

  // `tree`, `heads`, `joining`, `wall` and `schedule` outlive the engine; `work` runs the space's
  // blocking calls. `joining` claims this node's prefix before its first make when its head gives it
  // none (decision 48). `draw` numbers a made file (decision 50), called on the work executor's
  // threads, so it is safe from any thread. `wall` stamps a change to a file kept for its holds.
  Engine(const Tree& tree, Heads& heads, Joining& joining, Edit::Draw draw, Executor work, const dannan::contract::Schedule& schedule,
         const dannan::contract::WallClock& wall, Limits limits);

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

  void getxattr(meta::InodeRef ino, std::string name, meta::Caller caller, Deadline deadline, Executor executor, meta::Answer<Bytes> done) override;
  void listxattr(meta::InodeRef ino, meta::Caller caller, Deadline deadline, Executor executor, meta::Answer<std::vector<std::string>> done) override;
  void setxattr(meta::InodeRef ino, std::string name, Bytes value, meta::XattrFlag flag, meta::Caller caller, Deadline deadline, Executor executor,
                meta::Answer<Nothing> done) override;
  void removexattr(meta::InodeRef ino, std::string name, meta::Caller caller, Deadline deadline, Executor executor, meta::Answer<Nothing> done) override;

  void extents(meta::InodeRef ino, uint64_t offset, uint64_t length, Deadline deadline, Executor executor, meta::Answer<data::ExtentRange> done) override;
  void seek(meta::InodeRef ino, uint64_t offset, meta::Seek what, Deadline deadline, Executor executor, meta::Answer<meta::Sought> done) override;
  void write(meta::InodeRef ino, uint64_t offset, data::PieceRef piece, uint64_t piece_offset, uint64_t length, meta::Caller caller,
             std::optional<meta::Seen> first_sent, Deadline deadline, Executor executor, meta::Answer<meta::Attr> done) override;
  void append(meta::InodeRef ino, meta::AppendId id, Bytes group, data::PieceRef piece, uint64_t piece_offset, uint64_t length, meta::Caller caller,
              Deadline deadline, Executor executor, meta::Answer<meta::Appended> done) override;
  void punch(meta::InodeRef ino, uint64_t offset, uint64_t length, meta::Caller caller, Deadline deadline, Executor executor,
             meta::Answer<meta::Attr> done) override;

  void hold(meta::InodeRef ino, meta::SessionId session, Deadline deadline, Executor executor, meta::Answer<Nothing> done) override;
  void release(meta::InodeRef ino, meta::SessionId session, Deadline deadline, Executor executor, meta::Answer<Nothing> done) override;
  void end_session(meta::SessionId session, Deadline deadline, Executor executor, meta::Answer<Nothing> done) override;

  void statfs(Deadline deadline, Executor executor, meta::Answer<meta::StatFs> done) override;
  // None: a write of this node's own mount that timed out is laid again as a new one.
  std::optional<meta::Seen> seen() const override { return std::nullopt; }

  // The volume's record on this node's head (decision 45), which the root compares with its
  // configuration before it mounts: no_entry when the head has none.
  void volume(Deadline deadline, Executor executor, meta::Answer<Volume> done);

  // A client's capability (M.41), as Edit has it. One issued or revoked here is so on this node when
  // the answer comes, and on another once that node has the change.
  void issue_capability(CapabilityKey id, CapabilityEntry entry, Deadline deadline, Executor executor, meta::Answer<Nothing> done);
  void revoke_capability(CapabilityKey id, Deadline deadline, Executor executor, meta::Answer<Nothing> done);
  void capability(CapabilityKey id, Deadline deadline, Executor executor, meta::Answer<CapabilityEntry> done);

 private:
  using AppendAnswer = dannan::contract::Outcome<meta::Reply<meta::Appended>>;
  // An append asked for and not yet known to be answered (decision 71). Every member is guarded by _mutex.
  struct Attempt {
    uint64_t sequence = 0;
    // What it committed, once it has; none while it runs.
    std::optional<AppendAnswer> result;
    // Who waits for it: the first call, and each that asked again.
    std::vector<std::shared_ptr<dannan::contract::Completion<AppendAnswer>>> waiters;
  };
  using AttemptKey = std::pair<meta::SessionId, meta::Ino>;

  // Drops the attempt under `key`, if it is still this one.
  void forget(const AttemptKey& key, const std::shared_ptr<Attempt>& attempt) DANNAN_REQUIRES(_mutex);

  // A file kept for its holds: a tree of its record and content entries alone, in memory.
  struct Kept {
    std::unique_ptr<dagda::heads::MemoryTreeNodeStore> store;
    ObjectId root;
  };

  // Runs `work` on the work executor and answers its reply by the deadline.
  template <typename T>
  void run(Deadline deadline, Executor executor, meta::Answer<T> done, std::function<meta::Reply<T>()> work);
  // A read of this node's own head.
  template <typename T>
  meta::Reply<T> read(const std::function<meta::Reply<T>(Edit&)>& operation);
  // One commit of `operation`; its reply is the last attempt's, a refusal committing nothing.
  template <typename T>
  meta::Reply<T> change(const std::function<meta::Reply<T>(Edit&)>& operation);
  // An operation on one inode: on the head, and where the head no longer has it, on the copy kept
  // for its holds. `changes` says whether it changes the file.
  template <typename T>
  meta::Reply<T> on_inode(meta::Ino ino, bool changes, const std::function<meta::Reply<T>(Edit&)>& operation);
  // Keeps a copy of each file the change removes that this node holds (K.9), whole: its record and its
  // content entries, in memory. Reads the head's tree, so outside the mutex.
  void keep_held(const Edit& edit) DANNAN_EXCLUDES(_mutex);
  // Drops the copy of a file no longer held.
  void settle(meta::Ino ino) DANNAN_REQUIRES(_mutex);

  // Claims this node's prefix when it holds none; a claim that fails leaves it none, and the make
  // read_only.
  void join();
  // Claims one more prefix, this node's newest being full (decision 64).
  enum class Extended { claimed, spent, unreachable };
  Extended extend();

  const Tree& _tree;
  Heads& _heads;
  Joining& _joining;
  const Edit::Draw _draw;
  const Executor _work;
  const dannan::contract::Schedule& _schedule;
  const dannan::contract::WallClock& _wall;
  const Limits _limits;

  mutable dannan::contract::Mutex _mutex;
  std::map<meta::Ino, std::map<meta::SessionId, uint64_t>> _holds DANNAN_GUARDED_BY(_mutex);
  size_t _hold_count DANNAN_GUARDED_BY(_mutex) = 0;
  std::map<meta::Ino, Kept> _kept DANNAN_GUARDED_BY(_mutex);
  // One for each file and session with an append running or in doubt.
  std::map<AttemptKey, std::shared_ptr<Attempt>> _attempts DANNAN_GUARDED_BY(_mutex);
};

}  // namespace ath::merged
