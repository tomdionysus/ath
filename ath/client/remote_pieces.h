//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//
#pragma once

// A volume's pieces as a client has them: put to and read from the store node the session is on, which
// stages a piece for the client as it answers its put.
//
// Another store node, after a move, has not staged it, and refuses a change that names it. So the bytes
// of a piece are kept until it was unstaged as often as it was put, and put_again() gives them to the
// node the session is on now. What is kept is bounded in bytes, the longest kept going first: a change
// whose piece is no longer kept fails with not_found, and its writer, which still has the bytes, puts
// them anew.
//
// Thread-safe; waits on the store node. Answers are posted to the executor given. The owner destroys
// this only after the session has stopped and those executors have run what was posted.

#include <cstdint>
#include <list>
#include <map>
#include <memory>
#include <vector>

#include "ath/client/remote_volume.h"
#include "ath/data/ports.h"
#include "ath/fs/ports.h"
#include "dannan/contract/completion.h"
#include "dannan/contract/thread_safety.h"

namespace ath::client {

class RemotePieces final : public data::PieceStore, public fs::StagePins {
 public:
  using Deadline = dannan::contract::Deadline;
  using Executor = dannan::contract::Executor;
  template <typename T>
  using Outcome = dannan::contract::Outcome<T>;
  template <typename T>
  using Answer = dannan::contract::Done<Outcome<T>>;

  // `volume` and `hash` outlive this. At most `kept_max` bytes of pieces are kept.
  RemotePieces(RemoteVolume& volume, const data::Hash& hash, uint64_t kept_max);

  // The work class is the store node's to choose, and is not sent. A store node that names the piece
  // otherwise than its bytes hash is a failure, as is one that refuses.
  void put(data::Bytes bytes, dannan::sched::WorkClass work, Deadline deadline, Executor executor, Answer<data::Bytes> done) override;
  void get(const data::FilePlace& place, const data::Bytes& object, uint64_t offset, uint64_t length, dannan::sched::WorkClass work, Deadline deadline,
           Executor executor, Answer<data::Bytes> done) override;
  // One request, so the pieces are of one file: invalid otherwise. No pieces send nothing.
  void spread(std::vector<data::LaidPiece> pieces, dannan::sched::WorkClass work, Deadline deadline, Executor executor, Answer<Nothing> done) override;

  // Sends nothing and succeeds: the put staged it, and a store node refuses a change naming a piece it
  // has not staged.
  void stage(meta::SessionId session, const data::Bytes& object, Deadline deadline, Executor executor, Answer<Nothing> done) override;
  void unstage(meta::SessionId session, const data::Bytes& object, Deadline deadline, Executor executor, Answer<Nothing> done) override;

  // Puts `piece`, as put() had it answered, to the store node the session is on now, and answers with
  // the piece as that names it. unstage() is still given the first name. not_found: no longer kept.
  void put_again(const data::PieceRef& piece, Deadline deadline, Executor executor, Answer<data::PieceRef> done);

 private:
  struct Kept {
    std::shared_ptr<const data::Bytes> bytes;
    // The object id the store node that last had it put gave it.
    data::Bytes now;
    // How often it was put and not unstaged.
    uint64_t puts = 0;
    // Its place in _order.
    std::list<data::Bytes>::iterator order;
  };
  using KeptMap = std::map<data::Bytes, Kept, data::BytesLess>;

  // Asks a Put of `bytes`, and answers with the piece if it is named as they hash.
  void send(std::shared_ptr<const data::Bytes> bytes, Deadline deadline, Executor executor, Answer<data::PieceRef> done);
  void keep(const data::Bytes& object, std::shared_ptr<const data::Bytes> bytes) DANNAN_EXCLUDES(_mutex);
  void forget(KeptMap::iterator at) DANNAN_REQUIRES(_mutex);

  RemoteVolume& _volume;
  const data::Hash& _hash;
  const uint64_t _kept_max;

  dannan::contract::Mutex _mutex;
  // By the object id put() answered.
  KeptMap _kept DANNAN_GUARDED_BY(_mutex);
  // The last put last.
  std::list<data::Bytes> _order DANNAN_GUARDED_BY(_mutex);
  uint64_t _kept_bytes DANNAN_GUARDED_BY(_mutex) = 0;
};

}  // namespace ath::client
