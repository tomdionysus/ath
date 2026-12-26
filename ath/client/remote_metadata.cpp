//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//
#include "ath/client/remote_metadata.h"

#include <algorithm>
#include <type_traits>
#include <utility>
#include <variant>

namespace ath::client {

using dannan::contract::Lock;
using meta::InodeRef;

namespace {

// What a port's caller is told of an answer.
template <typename T>
dannan::contract::Outcome<meta::Reply<T>> told(Response response) {
  using Told = dannan::contract::Outcome<meta::Reply<T>>;
  if (response.fault != Fault::none) return Told::failure(response.fault, "the store node or the client's session");
  if (response.error != meta::Error::none) return Told::success(meta::refuse(response.error));
  T* value = std::get_if<T>(&response.result);
  if (value == nullptr) return Told::failure(Fault::failed, "an answer of another kind");
  return Told::success(meta::Reply<T>::success(std::move(*value)));
}

}  // namespace

RemoteMetadata::RemoteMetadata(RemoteVolume& volume, PutAgain put_again, const dannan::contract::TimeSource& time, Executor executor)
    : _volume(volume), _put_again(std::move(put_again)), _time(time), _executor(std::move(executor)) {}

template <typename T>
void RemoteMetadata::ask(Operation operation, Deadline deadline, Executor executor, meta::Answer<T> done) {
  _volume.ask(std::move(operation), deadline, std::move(executor), [this, done = std::move(done)](RemoteVolume::Answer answer) {
    look_at(answer.response);
    done(told<T>(std::move(answer.response)));
  });
}

template <typename T, typename Change>
void RemoteMetadata::lay(Change change, TimePoint due, Executor executor, meta::Answer<T> done, bool again) {
  _volume.ask(change, left(due), executor, [this, change, due, executor, done = std::move(done), again](RemoteVolume::Answer answer) mutable {
    look_at(answer.response);
    if (again || answer.in_doubt || answer.response.fault != Fault::not_found) return done(told<T>(std::move(answer.response)));
    if constexpr (std::is_same_v<Change, Write>) {
      if (answer.first_sent) change.first_sent = answer.first_sent;
    }
    const data::PieceRef lacking = change.piece;
    _put_again(lacking, left(due), executor, [this, change = std::move(change), due, executor, done = std::move(done)](Outcome<data::PieceRef> put) mutable {
      if (!put.ok()) return done(Outcome<meta::Reply<T>>::failure(put.fault, std::move(put.message)));
      change.piece = std::move(put.value);
      lay<T>(std::move(change), due, std::move(executor), std::move(done), true);
    });
  });
}

RemoteMetadata::Deadline RemoteMetadata::left(TimePoint due) const {
  return std::max(Deadline::zero(), std::chrono::duration_cast<Deadline>(due - _time.now()));
}

void RemoteMetadata::let_go(InodeRef ino) {
  _volume.ask(Release{ino}, release_within, _executor, [this, ino](const RemoteVolume::Answer& answer) {
    // One in doubt may have been made: asked again, it would let go of another hold.
    if (answer.response.fault != Fault::none && !answer.in_doubt) {
      const Lock lock(_mutex);
      _owed.push_back(ino);
      return;
    }
    look_at(answer.response);
  });
}

void RemoteMetadata::look_at(const Response& response) {
  if (response.fault != Fault::none) return;
  std::vector<InodeRef> owed;
  {
    const Lock lock(_mutex);
    owed.swap(_owed);
  }
  for (const InodeRef& ino : owed) let_go(ino);
}

void RemoteMetadata::getattr(InodeRef ino, Deadline deadline, Executor executor, meta::Answer<meta::Attr> done) {
  ask<meta::Attr>(Getattr{ino}, deadline, std::move(executor), std::move(done));
}

void RemoteMetadata::lookup(InodeRef parent, std::string name, Deadline deadline, Executor executor, meta::Answer<meta::Attr> done) {
  ask<meta::Attr>(Lookup{parent, std::move(name)}, deadline, std::move(executor), std::move(done));
}

void RemoteMetadata::readdir(InodeRef dir, uint64_t after, size_t max, Deadline deadline, Executor executor, meta::Answer<meta::DirPage> done) {
  const auto most = static_cast<uint32_t>(std::min<size_t>(max, meta::readdir_page_max));
  ask<meta::DirPage>(Readdir{dir, after, most}, deadline, std::move(executor), std::move(done));
}

void RemoteMetadata::readlink(InodeRef ino, Deadline deadline, Executor executor, meta::Answer<std::string> done) {
  ask<std::string>(Readlink{ino}, deadline, std::move(executor), std::move(done));
}

void RemoteMetadata::make(InodeRef parent, std::string name, meta::NewNode node, meta::Caller caller, Deadline deadline, Executor executor,
                          meta::Answer<meta::Attr> done) {
  ask<meta::Attr>(Make{parent, std::move(name), std::move(node), std::move(caller)}, deadline, std::move(executor), std::move(done));
}

void RemoteMetadata::link(InodeRef ino, InodeRef parent, std::string name, meta::Caller caller, Deadline deadline, Executor executor,
                          meta::Answer<meta::Attr> done) {
  ask<meta::Attr>(Link{ino, parent, std::move(name), std::move(caller)}, deadline, std::move(executor), std::move(done));
}

void RemoteMetadata::unlink(InodeRef parent, std::string name, meta::Caller caller, Deadline deadline, Executor executor, meta::Answer<Nothing> done) {
  ask<Nothing>(Unlink{parent, std::move(name), std::move(caller)}, deadline, std::move(executor), std::move(done));
}

void RemoteMetadata::rmdir(InodeRef parent, std::string name, meta::Caller caller, Deadline deadline, Executor executor, meta::Answer<Nothing> done) {
  ask<Nothing>(Rmdir{parent, std::move(name), std::move(caller)}, deadline, std::move(executor), std::move(done));
}

void RemoteMetadata::rename(InodeRef parent, std::string name, InodeRef new_parent, std::string new_name, meta::RenameFlag flag, meta::Caller caller,
                            Deadline deadline, Executor executor, meta::Answer<Nothing> done) {
  ask<Nothing>(Rename{parent, std::move(name), new_parent, std::move(new_name), flag, std::move(caller)}, deadline, std::move(executor), std::move(done));
}

void RemoteMetadata::setattr(InodeRef ino, meta::SetAttr set, meta::Caller caller, Deadline deadline, Executor executor, meta::Answer<meta::Attr> done) {
  ask<meta::Attr>(Setattr{ino, std::move(set), std::move(caller)}, deadline, std::move(executor), std::move(done));
}

void RemoteMetadata::note_read(InodeRef ino, Deadline deadline, Executor executor, meta::Answer<Nothing> done) {
  ask<Nothing>(NoteRead{ino}, deadline, std::move(executor), std::move(done));
}

void RemoteMetadata::getxattr(InodeRef ino, std::string name, meta::Caller caller, Deadline deadline, Executor executor, meta::Answer<data::Bytes> done) {
  ask<data::Bytes>(Getxattr{ino, std::move(name), std::move(caller)}, deadline, std::move(executor), std::move(done));
}

void RemoteMetadata::listxattr(InodeRef ino, meta::Caller caller, Deadline deadline, Executor executor, meta::Answer<std::vector<std::string>> done) {
  ask<std::vector<std::string>>(Listxattr{ino, std::move(caller)}, deadline, std::move(executor), std::move(done));
}

void RemoteMetadata::setxattr(InodeRef ino, std::string name, data::Bytes value, meta::XattrFlag flag, meta::Caller caller, Deadline deadline,
                              Executor executor, meta::Answer<Nothing> done) {
  ask<Nothing>(Setxattr{ino, std::move(name), std::move(value), flag, std::move(caller)}, deadline, std::move(executor), std::move(done));
}

void RemoteMetadata::removexattr(InodeRef ino, std::string name, meta::Caller caller, Deadline deadline, Executor executor, meta::Answer<Nothing> done) {
  ask<Nothing>(Removexattr{ino, std::move(name), std::move(caller)}, deadline, std::move(executor), std::move(done));
}

void RemoteMetadata::extents(InodeRef ino, uint64_t offset, uint64_t length, Deadline deadline, Executor executor, meta::Answer<data::ExtentRange> done) {
  ask<data::ExtentRange>(Extents{ino, offset, length}, deadline, std::move(executor), std::move(done));
}

void RemoteMetadata::seek(InodeRef ino, uint64_t offset, meta::Seek what, Deadline deadline, Executor executor, meta::Answer<meta::Sought> done) {
  ask<meta::Sought>(Seek{ino, offset, what}, deadline, std::move(executor), std::move(done));
}

void RemoteMetadata::write(InodeRef ino, uint64_t offset, data::PieceRef piece, uint64_t piece_offset, uint64_t length, meta::Caller caller,
                           std::optional<meta::Seen> first_sent, Deadline deadline, Executor executor, meta::Answer<meta::Attr> done) {
  lay<meta::Attr>(Write{ino, offset, std::move(piece), piece_offset, length, std::move(caller), std::move(first_sent)}, _time.now() + deadline,
                  std::move(executor), std::move(done));
}

void RemoteMetadata::append(InodeRef ino, meta::AppendId id, data::Bytes group, data::PieceRef piece, uint64_t piece_offset, uint64_t length,
                            meta::Caller caller, Deadline deadline, Executor executor, meta::Answer<meta::Appended> done) {
  lay<meta::Appended>(Append{ino, id.sequence, std::move(group), std::move(piece), piece_offset, length, std::move(caller)}, _time.now() + deadline,
                      std::move(executor), std::move(done));
}

void RemoteMetadata::punch(InodeRef ino, uint64_t offset, uint64_t length, meta::Caller caller, Deadline deadline, Executor executor,
                           meta::Answer<meta::Attr> done) {
  ask<meta::Attr>(Punch{ino, offset, length, std::move(caller)}, deadline, std::move(executor), std::move(done));
}

void RemoteMetadata::hold(InodeRef ino, meta::SessionId, Deadline deadline, Executor executor, meta::Answer<Nothing> done) {
  _volume.ask(
      Hold{ino}, deadline, std::move(executor),
      [this, done = std::move(done)](RemoteVolume::Answer answer) {
        look_at(answer.response);
        done(told<Nothing>(std::move(answer.response)));
      },
      [this, ino](const std::optional<Response>& late) {
        if (late && succeeded(*late)) let_go(ino);
      });
}

void RemoteMetadata::release(InodeRef ino, meta::SessionId, Deadline deadline, Executor executor, meta::Answer<Nothing> done) {
  _volume.ask(Release{ino}, deadline, std::move(executor), [this, done = std::move(done)](RemoteVolume::Answer answer) {
    look_at(answer.response);
    if (answer.in_doubt) return done(Outcome<meta::Reply<Nothing>>::success(meta::Reply<Nothing>::success({})));
    done(told<Nothing>(std::move(answer.response)));
  });
}

void RemoteMetadata::end_session(meta::SessionId, Deadline, Executor executor, meta::Answer<Nothing> done) {
  using Told = Outcome<meta::Reply<Nothing>>;
  dannan::contract::answer_now<Told>(executor, std::move(done), Told::success(meta::Reply<Nothing>::success({})));
}

void RemoteMetadata::statfs(Deadline deadline, Executor executor, meta::Answer<meta::StatFs> done) {
  ask<meta::StatFs>(Statfs{}, deadline, std::move(executor), std::move(done));
}

}  // namespace ath::client
