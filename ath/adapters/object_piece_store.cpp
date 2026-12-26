//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "ath/adapters/object_piece_store.h"

#include <algorithm>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>

namespace ath::adapters {

namespace {

using dannan::contract::Fault;
using Answer = dannan::contract::Outcome<data::Bytes>;

void refuse(const dannan::contract::Executor& executor, dannan::contract::Done<Answer> done, Fault fault, std::string why) {
  dannan::contract::answer_now(executor, std::move(done), Answer::failure(fault, std::move(why)));
}

// Why each node that did not take a write did not, for a person.
std::string pending_why(const dagda::WriteEvidence& evidence) {
  std::string out;
  for (const auto& replica : evidence.replicas) {
    if (replica.state == dagda::store::ReplicaState::acknowledged || replica.why.empty()) continue;
    if (!out.empty()) out += "; ";
    out += replica.why;
  }
  return out;
}

Answer written(const dagda::WriteEvidence& evidence) {
  if (evidence.met) return Answer::success(data::Bytes(evidence.id.bytes.begin(), evidence.id.bytes.end()));
  if (evidence.cancelled) return Answer::failure(Fault::cancelled, "the piece's write was cancelled");
  // Still pending at the deadline: the write may yet land.
  if (!evidence.settled) return Answer::failure(Fault::timed_out, "the store did not take the piece in time: " + pending_why(evidence));
  return Answer::failure(Fault::unavailable, "too few nodes took the piece: " + pending_why(evidence));
}

Answer read_range(const dagda::ReadResult& result, uint64_t offset, uint64_t length) {
  switch (result.end) {
    case dagda::store::ReadEnd::served:
      break;
    case dagda::store::ReadEnd::not_found:
      return Answer::failure(Fault::not_found, "no node holds the piece");
    case dagda::store::ReadEnd::cancelled:
      return Answer::failure(Fault::cancelled, "the piece's read was cancelled");
    case dagda::store::ReadEnd::timed_out:
      return Answer::failure(Fault::timed_out, "the store did not read the piece in time");
    case dagda::store::ReadEnd::unavailable:
      return Answer::failure(Fault::unavailable, "no node that answered could read the piece");
  }
  if (!result.object) return Answer::failure(Fault::unavailable, "the store served the piece without its bytes");
  const auto& bytes = result.object->bytes;
  if (offset > bytes.size() || length > bytes.size() - offset) return Answer::failure(Fault::invalid, "the range passes the piece's end");
  const auto from = bytes.begin() + static_cast<std::ptrdiff_t>(offset);
  return Answer::success(data::Bytes(from, from + static_cast<std::ptrdiff_t>(length)));
}

}  // namespace

void ObjectPieceStore::put(data::Bytes bytes, dannan::sched::WorkClass work, dannan::contract::Deadline deadline, dannan::contract::Executor executor,
                           dannan::contract::Done<Answer> done) {
  if (bytes.empty()) return refuse(executor, std::move(done), Fault::invalid, "a piece holds at least one byte");
  if (work == dannan::sched::WorkClass::control) return refuse(executor, std::move(done), Fault::invalid, "control work moves no data (law 1)");
  if (deadline.count() <= 0) return refuse(executor, std::move(done), Fault::invalid, "a put needs a positive deadline");
  dagda::WriteOptions options;
  options.ack_level = dagda::Durability::persisted;
  options.frame = dannan::sched::frame_for(work);
  // Shared, so a refusal thrown after the callback was built still has it.
  auto answer = std::make_shared<dannan::contract::Done<Answer>>(std::move(done));
  try {
    _objects.write(std::move(bytes), std::move(options), deadline, executor, [answer](dagda::WriteEvidence evidence) { (*answer)(written(evidence)); });
  } catch (const dagda::store::StorageUnavailable& e) {
    refuse(executor, std::move(*answer), Fault::unavailable, e.what());
  } catch (const std::invalid_argument& e) {
    refuse(executor, std::move(*answer), Fault::invalid, e.what());
  } catch (const std::runtime_error& e) {
    // Larger than an extent (decision 33).
    refuse(executor, std::move(*answer), Fault::invalid, e.what());
  }
}

void ObjectPieceStore::spread(std::vector<data::LaidPiece> pieces, dannan::sched::WorkClass, dannan::contract::Deadline, dannan::contract::Executor executor,
                              dannan::contract::Done<dannan::contract::Outcome<dannan::contract::Nothing>> done) {
  using Told = dannan::contract::Outcome<dannan::contract::Nothing>;
  if (pieces.empty()) return dannan::contract::answer_now(executor, std::move(done), Told::success());
  dannan::contract::answer_now(executor, std::move(done), Told::failure(Fault::unavailable, "Dagda does not yet say how far an object it holds has spread"));
}

void ObjectPieceStore::get(const data::FilePlace&, const data::Bytes& object, uint64_t offset, uint64_t length, dannan::sched::WorkClass work,
                           dannan::contract::Deadline deadline, dannan::contract::Executor executor, dannan::contract::Done<Answer> done) {
  dagda::ObjectId id;
  if (object.size() != id.bytes.size()) return refuse(executor, std::move(done), Fault::invalid, "not one of Dagda's object ids");
  if (work == dannan::sched::WorkClass::control) return refuse(executor, std::move(done), Fault::invalid, "control work moves no data (law 1)");
  if (deadline.count() <= 0) return refuse(executor, std::move(done), Fault::invalid, "a get needs a positive deadline");
  std::copy(object.begin(), object.end(), id.bytes.begin());
  dagda::ReadOptions options;
  options.frame = dannan::sched::frame_for(work);
  auto answer = std::make_shared<dannan::contract::Done<Answer>>(std::move(done));
  try {
    _objects.read(id, std::move(options), deadline, executor,
                  [offset, length, answer](dagda::ReadResult result) { (*answer)(read_range(result, offset, length)); });
  } catch (const std::invalid_argument& e) {
    refuse(executor, std::move(*answer), Fault::invalid, e.what());
  }
}

}  // namespace ath::adapters
