//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//
#include "ath/client/remote_pieces.h"

#include <string>
#include <utility>
#include <variant>

namespace ath::client {

using dannan::contract::Lock;

namespace {

// What a port's caller is told of an answer: the ports of pieces have faults only.
template <typename T>
dannan::contract::Outcome<T> told(Response response) {
  using Told = dannan::contract::Outcome<T>;
  if (response.fault != Fault::none) return Told::failure(response.fault, "the store node or the client's session");
  if (response.error != meta::Error::none) return Told::failure(Fault::failed, std::string("the store node refused: ") + meta::error_name(response.error));
  T* value = std::get_if<T>(&response.result);
  if (value == nullptr) return Told::failure(Fault::failed, "an answer of another kind");
  return Told::success(std::move(*value));
}

}  // namespace

RemotePieces::RemotePieces(RemoteVolume& volume, const data::Hash& hash, uint64_t kept_max) : _volume(volume), _hash(hash), _kept_max(kept_max) {}

void RemotePieces::put(data::Bytes bytes, dannan::sched::WorkClass, Deadline deadline, Executor executor, Answer<data::Bytes> done) {
  const auto kept = std::make_shared<const data::Bytes>(std::move(bytes));
  send(kept, deadline, std::move(executor), [this, kept, done = std::move(done)](Outcome<data::PieceRef> put) {
    if (!put.ok()) return done(Outcome<data::Bytes>::failure(put.fault, std::move(put.message)));
    keep(put.value.object, kept);
    done(Outcome<data::Bytes>::success(std::move(put.value.object)));
  });
}

void RemotePieces::get(const data::FilePlace& place, const data::Bytes& object, uint64_t offset, uint64_t length, dannan::sched::WorkClass, Deadline deadline,
                       Executor executor, Answer<data::Bytes> done) {
  _volume.ask(Get{{place.ino, place.generation}, place.offset, object, offset, length}, deadline, std::move(executor),
              [length, done = std::move(done)](RemoteVolume::Answer answer) {
                auto got = told<data::Bytes>(std::move(answer.response));
                if (got.ok() && got.value.size() != length) return done(Outcome<data::Bytes>::failure(Fault::failed, "bytes of another length than asked for"));
                done(std::move(got));
              });
}

void RemotePieces::spread(std::vector<data::LaidPiece> pieces, dannan::sched::WorkClass, Deadline deadline, Executor executor, Answer<Nothing> done) {
  using Told = Outcome<Nothing>;
  if (pieces.empty()) return dannan::contract::answer_now<Told>(executor, std::move(done), Told::success());
  Spread asked{{pieces.front().place.ino, pieces.front().place.generation}, {}};
  asked.pieces.reserve(pieces.size());
  for (data::LaidPiece& piece : pieces) {
    if (meta::InodeRef{piece.place.ino, piece.place.generation} != asked.file) {
      return dannan::contract::answer_now<Told>(executor, std::move(done), Told::failure(Fault::invalid, "pieces of more than one file"));
    }
    asked.pieces.push_back({piece.place.offset, piece.size, std::move(piece.object)});
  }
  _volume.ask(std::move(asked), deadline, std::move(executor),
              [done = std::move(done)](RemoteVolume::Answer answer) { done(told<Nothing>(std::move(answer.response))); });
}

void RemotePieces::stage(meta::SessionId, const data::Bytes&, Deadline, Executor executor, Answer<Nothing> done) {
  dannan::contract::answer_now<Outcome<Nothing>>(executor, std::move(done), Outcome<Nothing>::success());
}

void RemotePieces::unstage(meta::SessionId, const data::Bytes& object, Deadline deadline, Executor executor, Answer<Nothing> done) {
  data::Bytes now = object;
  {
    const Lock lock(_mutex);
    const auto at = _kept.find(object);
    if (at != _kept.end()) {
      now = at->second.now;
      if (--at->second.puts == 0) forget(at);
    }
  }
  _volume.ask(Unstage{std::move(now)}, deadline, std::move(executor),
              [done = std::move(done)](RemoteVolume::Answer answer) { done(told<Nothing>(std::move(answer.response))); });
}

void RemotePieces::put_again(const data::PieceRef& piece, Deadline deadline, Executor executor, Answer<data::PieceRef> done) {
  std::shared_ptr<const data::Bytes> bytes;
  {
    const Lock lock(_mutex);
    const auto at = _kept.find(piece.object);
    if (at != _kept.end()) bytes = at->second.bytes;
  }
  if (!bytes) {
    using Told = Outcome<data::PieceRef>;
    return dannan::contract::answer_now<Told>(executor, std::move(done), Told::failure(Fault::not_found, "the piece's bytes are no longer kept"));
  }
  send(std::move(bytes), deadline, std::move(executor), [this, first = piece.object, done = std::move(done)](Outcome<data::PieceRef> put) {
    if (put.ok()) {
      const Lock lock(_mutex);
      const auto at = _kept.find(first);
      if (at != _kept.end()) at->second.now = put.value.object;
    }
    done(std::move(put));
  });
}

void RemotePieces::send(std::shared_ptr<const data::Bytes> bytes, Deadline deadline, Executor executor, Answer<data::PieceRef> done) {
  _volume.ask(Put{*bytes}, deadline, std::move(executor),
              [name = _hash.digest(*bytes), size = bytes->size(), done = std::move(done)](RemoteVolume::Answer answer) {
                auto put = told<data::PieceRef>(std::move(answer.response));
                if (put.ok() && (put.value.name != name || put.value.size != size)) {
                  return done(Outcome<data::PieceRef>::failure(Fault::failed, "the store node names another piece than was put"));
                }
                done(std::move(put));
              });
}

void RemotePieces::keep(const data::Bytes& object, std::shared_ptr<const data::Bytes> bytes) {
  // Kept, it would push out all the others and then itself.
  if (bytes->size() > _kept_max) return;
  const Lock lock(_mutex);
  const auto [at, added] = _kept.try_emplace(object);
  Kept& kept = at->second;
  kept.now = object;
  ++kept.puts;
  if (!added) {
    _order.splice(_order.end(), _order, kept.order);
    return;
  }
  kept.order = _order.insert(_order.end(), object);
  _kept_bytes += bytes->size();
  kept.bytes = std::move(bytes);
  while (_kept_bytes > _kept_max) forget(_kept.find(_order.front()));
}

void RemotePieces::forget(KeptMap::iterator at) {
  _kept_bytes -= at->second.bytes->size();
  _order.erase(at->second.order);
  _kept.erase(at);
}

}  // namespace ath::client
