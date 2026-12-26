//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//
#pragma once

// What a client's ports share of the volume they are ports of (design 4.2, decisions 87 and 89): the
// proofs of the inodes the client was given, and the name of its root. It asks the session each
// operation with the proofs of the inodes that names, and keeps those that come with the answers.
//
// The kernel's root is inode 1, of any generation. The client's root on the store nodes is the one Begin
// answered, which is another inode for a client of a subtree. This turns the one into the other in every
// operation, and back in every attribute.
//
// A proof is kept for as long as its inode is held, from when the hold is asked for, or is pinned by
// pin(); and otherwise until as many others as the bound were given or used since. An inode with no
// proof kept is answered stale, as a store node would answer it.
//
// When the session has begun in another founding of the volume's cluster (decision 109), every proof is
// dropped, the pins with them, and the root is that founding's. A number of the earlier one may be given
// again there while the kernel still holds it, so what was held is owed: as many releases of that inode
// are answered as made, and not sent. Which of its releases those are does not matter: a hold may last
// longer for it, and never shorter.
//
// Thread-safe; nothing waits. Answers are posted to the executor given. The owner destroys this only
// after the session has stopped and those executors have run what was posted.

#include <cstddef>
#include <cstdint>
#include <list>
#include <map>
#include <optional>
#include <utility>
#include <vector>

#include "ath/client/message.h"
#include "ath/client/remote_session.h"
#include "dannan/contract/thread_safety.h"

namespace ath::client {

class RemoteVolume {
 public:
  using Answer = RemoteSession::Answer;
  using Deadline = RemoteSession::Deadline;
  using Executor = RemoteSession::Executor;
  using Over = RemoteSession::Over;
  using Ticket = RemoteSession::Ticket;
  template <typename T>
  using Done = RemoteSession::Done<T>;

  static constexpr size_t kept_default = 65536;

  // `session` outlives this. `begun` is what its start was answered, a success; anything else throws.
  // `kept` is how many proofs are kept of inodes neither held nor pinned.
  RemoteVolume(RemoteSession& session, const Response& begun, size_t kept = kept_default);
  RemoteVolume(const RemoteVolume&) = delete;
  RemoteVolume& operator=(const RemoteVolume&) = delete;

  // RemoteSession::ask, without the proofs and with the kernel's root. The ticket is 0, which names no
  // request, for one answered stale here.
  Ticket ask(Operation operation, std::optional<Deadline> deadline, Executor executor, Done<Answer> done, Over over = nullptr) DANNAN_EXCLUDES(_mutex);
  // RemoteSession::interrupt.
  void interrupt(Ticket ticket) { _session.interrupt(ticket); }

  // What the client has seen of the volume: every change that an answer given here was told after.
  meta::Seen seen() const DANNAN_EXCLUDES(_mutex);

  // The session has begun in another founding: RemoteSession::Founded, on its strand.
  void founded(const Response& begun, uint64_t founding) DANNAN_EXCLUDES(_mutex);
  // How many foundings the session had left when the proofs kept now were given.
  uint64_t founding() const DANNAN_EXCLUDES(_mutex);

  // Keeps the proof of `ino` until unpin was called as often, with the founding() this answers; none, and
  // nothing to undo, when there is no proof. An unpin of an earlier founding does nothing.
  std::optional<uint64_t> pin(meta::InodeRef ino) DANNAN_EXCLUDES(_mutex);
  void unpin(meta::InodeRef ino, uint64_t founding) DANNAN_EXCLUDES(_mutex);

 private:
  using Key = std::pair<meta::Ino, meta::Generation>;
  struct Kept {
    Proof proof{};
    uint64_t pins = 0;
    // Those of the pins that are holds.
    uint64_t holds = 0;
    // Its place in _recent, unless it is pinned.
    std::list<Key>::iterator recent;
  };
  static Key key_of(const meta::InodeRef& ino) { return {ino.ino, ino.generation}; }

  // What a request was asked under.
  struct Under {
    uint64_t founding = 0;
    meta::InodeRef root;
  };
  // An inode as the kernel names it, whatever inode the root is.
  static Key name_of(const meta::InodeRef& ino) { return ino.ino == meta::root_ino ? Key{meta::root_ino, 0} : key_of(ino); }

  // The store nodes' name of an inode as the kernel names it.
  meta::InodeRef outward(const meta::InodeRef& ino) const DANNAN_REQUIRES(_mutex) { return ino.ino == meta::root_ino ? _root : ino; }
  void root_at(const Response& begun) DANNAN_REQUIRES(_mutex);
  // Keeps the clock and the proofs of an answer, unless they are an earlier founding's, and turns the root back in it.
  void take(Response& response, const Under& under) DANNAN_EXCLUDES(_mutex);
  // A hold asked for under `under`, of the inode the kernel names `name`, is no more.
  void let_go(const Key& name, const Under& under) DANNAN_EXCLUDES(_mutex);
  // Takes one from what is owed of `name`; false when nothing is.
  bool pay(const Key& name) DANNAN_REQUIRES(_mutex);

  // `ino` by its outward name, from here on.
  std::optional<Proof> use(const meta::InodeRef& ino) DANNAN_REQUIRES(_mutex);
  void keep(const meta::InodeRef& ino, const Proof& proof) DANNAN_REQUIRES(_mutex);
  bool add_pin(const meta::InodeRef& ino) DANNAN_REQUIRES(_mutex);
  void drop_pin(const meta::InodeRef& ino) DANNAN_REQUIRES(_mutex);
  void shed() DANNAN_REQUIRES(_mutex);

  RemoteSession& _session;
  const size_t _bound;

  mutable dannan::contract::Mutex _mutex;
  meta::InodeRef _root DANNAN_GUARDED_BY(_mutex);
  uint64_t _founding DANNAN_GUARDED_BY(_mutex) = 0;
  // By name_of: the holds of earlier foundings not let go yet.
  std::map<Key, uint64_t> _owed DANNAN_GUARDED_BY(_mutex);
  meta::Seen _seen DANNAN_GUARDED_BY(_mutex);
  std::map<Key, Kept> _proofs DANNAN_GUARDED_BY(_mutex);
  // Those not pinned, the last given or used first.
  std::list<Key> _recent DANNAN_GUARDED_BY(_mutex);
};

}  // namespace ath::client
