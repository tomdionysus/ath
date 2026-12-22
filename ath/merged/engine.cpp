//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "ath/merged/engine.h"

#include <algorithm>
#include <boost/asio/post.hpp>
#include <exception>
#include <optional>
#include <stdexcept>
#include <type_traits>
#include <utility>

#include "ath/merged/mutation.h"

namespace ath::merged {

using dannan::contract::Completion;
using dannan::contract::Fault;
using dannan::contract::Lock;
using dannan::contract::Outcome;
using meta::Error;
using meta::Reply;

dagda::heads::State founding(const Tree& tree, dagda::heads::TreeNodeStore& nodes, std::vector<NodeId> founders, const Edit::Root& root, const Volume& volume,
                             int64_t time_ns) {
  std::sort(founders.begin(), founders.end());
  if (founders.empty()) throw std::invalid_argument("merged founding: no founder");
  if (std::adjacent_find(founders.begin(), founders.end()) != founders.end()) throw std::invalid_argument("merged founding: a founder named twice");
  if (founders.size() > prefix_max) throw std::invalid_argument("merged founding: more founders than prefixes");
  if (const auto fault = volume_fault(volume)) throw std::invalid_argument("merged founding: " + *fault);

  // The root is inode 1, under prefix 0: founding numbers nothing.
  Edit made(tree, std::nullopt, nodes, Stamp{time_ns, NodeId{}, dagda::heads::Dot{}}, 0, nullptr);
  if (!made.found(root).ok()) throw std::logic_error("merged founding: the root was not made");
  if (!made.found_volume(volume).ok()) throw std::logic_error("merged founding: the volume record was not made");
  Head head;
  head.root = tree.update(tree.build({}, nodes), nodes, made.changes());
  Prefix prefix = 0;
  for (const NodeId& founder : founders) head.prefixes[++prefix] = founder;
  return std::make_shared<const Head>(std::move(head));
}

Engine::Engine(const Tree& tree, Heads& heads, Joining& joining, Edit::Draw draw, Executor work, const dannan::contract::Schedule& schedule,
               const dannan::contract::WallClock& wall, Limits limits)
    : _tree(tree), _heads(heads), _joining(joining), _draw(std::move(draw)), _work(std::move(work)), _schedule(schedule), _wall(wall), _limits(limits) {}

void Engine::join() {
  if (_joining.holds()) return;
  std::optional<Head> head;
  _heads.read([&](const dagda::heads::State& state, const dagda::heads::TreeNodeStore&) { head = Codec::head_of(state); });
  if (!head) return;
  try {
    _joining.take(*head);
  } catch (const std::logic_error&) {
    throw;
  } catch (const std::exception&) {
    // No prefix now: the make answers read_only, and the next asks again.
  }
}

Engine::Extended Engine::extend() {
  std::optional<Head> head;
  _heads.read([&](const dagda::heads::State& state, const dagda::heads::TreeNodeStore&) { head = Codec::head_of(state); });
  if (!head) return Extended::unreachable;
  try {
    return _joining.extend(*head) ? Extended::claimed : Extended::spent;
  } catch (const std::logic_error&) {
    throw;
  } catch (const std::exception&) {
    // No answer now: the make answers read_only, and the next full make asks again.
    return Extended::unreachable;
  }
}

template <typename T>
void Engine::run(Deadline deadline, Executor executor, meta::Answer<T> done, std::function<Reply<T>()> work) {
  using Answer = Outcome<Reply<T>>;
  auto completion = Completion<Answer>::start(
      deadline, std::move(executor), std::move(done), [] { return Answer::failure(Fault::timed_out, "the merged engine did not answer in time"); }, _schedule);
  boost::asio::post(_work, [completion, work = std::move(work)] {
    // Work its caller has stopped waiting for is not started.
    if (completion->answered()) return;
    try {
      completion->finish(Answer::success(work()));
    } catch (const std::exception& e) {
      // The space throws before it commits (dagda::heads::Space::mutate_delta): nothing changed.
      completion->finish(Answer::failure(Fault::unavailable, e.what()));
    }
  });
}

template <typename T>
Reply<T> Engine::read(const std::function<Reply<T>(Edit&)>& operation) {
  Reply<T> reply;
  _heads.read([&](const dagda::heads::State& head, const dagda::heads::TreeNodeStore& reader) {
    // A read numbers nothing: prefix 0.
    Edit view(_tree, Codec::head_of(head).root, reader, Stamp{}, 0, nullptr);
    reply = operation(view);
  });
  return reply;
}

template <typename T>
Reply<T> Engine::change(const std::function<Reply<T>(Edit&)>& operation) {
  Reply<T> reply;
  try {
    _heads.commit([&](const dagda::heads::State& parent) {
      return std::make_unique<EditMutation>(_tree, parent, _draw, [&](Edit& edit) {
        reply = operation(edit);
        // Before the commit, so no read finds the head without the file and no copy of it.
        if (reply.ok()) keep_held(edit.removed());
        return reply.error;
      });
    });
  } catch (const Refused&) {
    // The last attempt's refusal is in the reply; nothing was committed.
  }
  return reply;
}

template <typename T>
Reply<T> Engine::on_inode(meta::Ino ino, bool changes, const std::function<Reply<T>(Edit&)>& operation) {
  Reply<T> reply = changes ? change<T>(operation) : read<T>(operation);
  if (reply.error != Error::stale) return reply;

  Lock lock(_mutex);
  const auto kept = _kept.find(ino);
  if (kept == _kept.end()) return reply;
  const Stamp now{static_cast<int64_t>(_wall.unix_us()) * 1000, NodeId{}, dagda::heads::Dot{}};
  Edit copy(_tree, kept->second.root, *kept->second.store, now, 0, nullptr);
  Reply<T> local = operation(copy);
  if (changes && local.ok() && !copy.changes().empty()) kept->second.root = _tree.update(kept->second.root, *kept->second.store, copy.changes());
  if constexpr (std::is_same_v<T, meta::Attr>) {
    if (local.ok()) local.value.nlink = 0;
  }
  return local;
}

void Engine::keep_held(const std::vector<FileRecord>& removed) {
  Lock lock(_mutex);
  for (const FileRecord& record : removed) {
    if (!_holds.contains(record.ino) || _kept.contains(record.ino)) continue;
    Kept kept;
    kept.store = std::make_unique<dagda::heads::MemoryTreeNodeStore>();
    kept.root = _tree.build({{file_key(record.ino), Item{record}}}, *kept.store);
    _kept.emplace(record.ino, std::move(kept));
  }
}

void Engine::settle(meta::Ino ino) {
  if (!_holds.contains(ino)) _kept.erase(ino);
}

void Engine::getattr(meta::InodeRef ino, Deadline deadline, Executor executor, meta::Answer<meta::Attr> done) {
  run<meta::Attr>(deadline, std::move(executor), std::move(done),
                  [this, ino] { return on_inode<meta::Attr>(ino.ino, false, [&](Edit& e) { return e.getattr(ino); }); });
}

void Engine::lookup(meta::InodeRef parent, std::string name, Deadline deadline, Executor executor, meta::Answer<meta::Attr> done) {
  run<meta::Attr>(deadline, std::move(executor), std::move(done),
                  [this, parent, name = std::move(name)] { return read<meta::Attr>([&](Edit& e) { return e.lookup(parent, name); }); });
}

void Engine::readdir(meta::InodeRef dir, uint64_t after, size_t max, Deadline deadline, Executor executor, meta::Answer<meta::DirPage> done) {
  run<meta::DirPage>(deadline, std::move(executor), std::move(done),
                     [this, dir, after, max] { return read<meta::DirPage>([&](Edit& e) { return e.readdir(dir, after, max); }); });
}

void Engine::readlink(meta::InodeRef ino, Deadline deadline, Executor executor, meta::Answer<std::string> done) {
  run<std::string>(deadline, std::move(executor), std::move(done),
                   [this, ino] { return on_inode<std::string>(ino.ino, false, [&](Edit& e) { return e.readlink(ino); }); });
}

void Engine::make(meta::InodeRef parent, std::string name, meta::NewNode node, meta::Caller caller, Deadline deadline, Executor executor,
                  meta::Answer<meta::Attr> done) {
  run<meta::Attr>(deadline, std::move(executor), std::move(done), [this, parent, name = std::move(name), node = std::move(node), caller = std::move(caller)] {
    join();
    bool full = false;
    const auto attempt = [&](Edit& e) {
      auto made = e.make(parent, name, node, caller);
      full = e.full();
      return made;
    };
    auto made = change<meta::Attr>(attempt);
    if (made.error != meta::Error::no_space || !full) return made;
    // Decision 64: every draw under the newest prefix was held. One more prefix, and once more.
    switch (extend()) {
      case Extended::claimed:
        return change<meta::Attr>(attempt);
      case Extended::spent:
        return made;
      case Extended::unreachable:
        break;
    }
    return meta::Reply<meta::Attr>::refusal(meta::Error::read_only);
  });
}

void Engine::link(meta::InodeRef ino, meta::InodeRef parent, std::string name, meta::Caller caller, Deadline deadline, Executor executor,
                  meta::Answer<meta::Attr> done) {
  run<meta::Attr>(deadline, std::move(executor), std::move(done), [this, ino, parent, name = std::move(name), caller = std::move(caller)] {
    return change<meta::Attr>([&](Edit& e) { return e.link(ino, parent, name, caller); });
  });
}

void Engine::unlink(meta::InodeRef parent, std::string name, meta::Caller caller, Deadline deadline, Executor executor, meta::Answer<Nothing> done) {
  run<Nothing>(deadline, std::move(executor), std::move(done), [this, parent, name = std::move(name), caller = std::move(caller)] {
    return change<Nothing>([&](Edit& e) { return e.unlink(parent, name, caller); });
  });
}

void Engine::rmdir(meta::InodeRef parent, std::string name, meta::Caller caller, Deadline deadline, Executor executor, meta::Answer<Nothing> done) {
  run<Nothing>(deadline, std::move(executor), std::move(done), [this, parent, name = std::move(name), caller = std::move(caller)] {
    return change<Nothing>([&](Edit& e) { return e.rmdir(parent, name, caller); });
  });
}

void Engine::rename(meta::InodeRef parent, std::string name, meta::InodeRef new_parent, std::string new_name, meta::RenameFlag flag, meta::Caller caller,
                    Deadline deadline, Executor executor, meta::Answer<Nothing> done) {
  run<Nothing>(deadline, std::move(executor), std::move(done),
               [this, parent, name = std::move(name), new_parent, new_name = std::move(new_name), flag, caller = std::move(caller)] {
                 return change<Nothing>([&](Edit& e) { return e.rename(parent, name, new_parent, new_name, flag, caller); });
               });
}

void Engine::setattr(meta::InodeRef ino, meta::SetAttr set, meta::Caller caller, Deadline deadline, Executor executor, meta::Answer<meta::Attr> done) {
  run<meta::Attr>(deadline, std::move(executor), std::move(done), [this, ino, set = std::move(set), caller = std::move(caller)] {
    return on_inode<meta::Attr>(ino.ino, true, [&](Edit& e) { return e.setattr(ino, set, caller); });
  });
}

void Engine::getxattr(meta::InodeRef ino, std::string name, meta::Caller caller, Deadline deadline, Executor executor, meta::Answer<Bytes> done) {
  run<Bytes>(deadline, std::move(executor), std::move(done), [this, ino, name = std::move(name), caller = std::move(caller)] {
    return on_inode<Bytes>(ino.ino, false, [&](Edit& e) { return e.getxattr(ino, name, caller); });
  });
}

void Engine::listxattr(meta::InodeRef ino, meta::Caller caller, Deadline deadline, Executor executor, meta::Answer<std::vector<std::string>> done) {
  run<std::vector<std::string>>(deadline, std::move(executor), std::move(done), [this, ino, caller = std::move(caller)] {
    return on_inode<std::vector<std::string>>(ino.ino, false, [&](Edit& e) { return e.listxattr(ino, caller); });
  });
}

void Engine::setxattr(meta::InodeRef ino, std::string name, Bytes value, meta::XattrFlag flag, meta::Caller caller, Deadline deadline, Executor executor,
                      meta::Answer<Nothing> done) {
  run<Nothing>(deadline, std::move(executor), std::move(done), [this, ino, name = std::move(name), value = std::move(value), flag, caller = std::move(caller)] {
    return on_inode<Nothing>(ino.ino, true, [&](Edit& e) { return e.setxattr(ino, name, value, flag, caller); });
  });
}

void Engine::removexattr(meta::InodeRef ino, std::string name, meta::Caller caller, Deadline deadline, Executor executor, meta::Answer<Nothing> done) {
  run<Nothing>(deadline, std::move(executor), std::move(done), [this, ino, name = std::move(name), caller = std::move(caller)] {
    return on_inode<Nothing>(ino.ino, true, [&](Edit& e) { return e.removexattr(ino, name, caller); });
  });
}

void Engine::extents(meta::InodeRef ino, uint64_t offset, uint64_t length, Deadline deadline, Executor executor, meta::Answer<data::ExtentRange> done) {
  run<data::ExtentRange>(deadline, std::move(executor), std::move(done), [this, ino, offset, length] {
    return on_inode<data::ExtentRange>(ino.ino, false, [&](Edit& e) { return e.extents(ino, offset, length); });
  });
}

void Engine::write(meta::InodeRef ino, uint64_t offset, data::PieceRef piece, uint64_t piece_offset, uint64_t length, meta::Caller caller, Deadline deadline,
                   Executor executor, meta::Answer<meta::Attr> done) {
  run<meta::Attr>(deadline, std::move(executor), std::move(done),
                  [this, ino, offset, piece = std::move(piece), piece_offset, length, caller = std::move(caller)] {
                    return on_inode<meta::Attr>(ino.ino, true, [&](Edit& e) { return e.write(ino, offset, piece, piece_offset, length, caller); });
                  });
}

void Engine::punch(meta::InodeRef ino, uint64_t offset, uint64_t length, meta::Caller caller, Deadline deadline, Executor executor,
                   meta::Answer<meta::Attr> done) {
  run<meta::Attr>(deadline, std::move(executor), std::move(done), [this, ino, offset, length, caller = std::move(caller)] {
    return on_inode<meta::Attr>(ino.ino, true, [&](Edit& e) { return e.punch(ino, offset, length, caller); });
  });
}

void Engine::hold(meta::InodeRef ino, meta::SessionId session, Deadline deadline, Executor executor, meta::Answer<Nothing> done) {
  run<Nothing>(deadline, std::move(executor), std::move(done), [this, ino, session]() -> Reply<Nothing> {
    // Taken before the inode is looked at, so a removal here that follows the look keeps it.
    {
      Lock lock(_mutex);
      if (_hold_count >= _limits.holds_max) return meta::refuse(Error::too_many_files);
      ++_holds[ino.ino][session];
      ++_hold_count;
    }
    const Reply<meta::Attr> present = on_inode<meta::Attr>(ino.ino, false, [&](Edit& e) { return e.getattr(ino); });
    if (present.ok()) return Reply<Nothing>::success();
    Lock lock(_mutex);
    auto& sessions = _holds[ino.ino];
    if (--sessions[session] == 0) sessions.erase(session);
    if (sessions.empty()) _holds.erase(ino.ino);
    --_hold_count;
    settle(ino.ino);
    return meta::refuse(present.error);
  });
}

void Engine::release(meta::InodeRef ino, meta::SessionId session, Deadline deadline, Executor executor, meta::Answer<Nothing> done) {
  run<Nothing>(deadline, std::move(executor), std::move(done), [this, ino, session]() -> Reply<Nothing> {
    Lock lock(_mutex);
    const auto held = _holds.find(ino.ino);
    if (held == _holds.end()) return meta::refuse(Error::invalid);
    const auto mine = held->second.find(session);
    if (mine == held->second.end()) return meta::refuse(Error::invalid);
    if (--mine->second == 0) held->second.erase(mine);
    if (held->second.empty()) _holds.erase(held);
    --_hold_count;
    settle(ino.ino);
    return Reply<Nothing>::success();
  });
}

void Engine::end_session(meta::SessionId session, Deadline deadline, Executor executor, meta::Answer<Nothing> done) {
  run<Nothing>(deadline, std::move(executor), std::move(done), [this, session] {
    Lock lock(_mutex);
    for (auto held = _holds.begin(); held != _holds.end();) {
      const meta::Ino ino = held->first;
      if (const auto mine = held->second.find(session); mine != held->second.end()) {
        _hold_count -= mine->second;
        held->second.erase(mine);
      }
      held = held->second.empty() ? _holds.erase(held) : std::next(held);
      settle(ino);
    }
    return Reply<Nothing>::success();
  });
}

void Engine::statfs(Deadline deadline, Executor executor, meta::Answer<meta::StatFs> done) {
  run<meta::StatFs>(deadline, std::move(executor), std::move(done),
                    [this] { return read<meta::StatFs>([&](Edit& e) { return Reply<meta::StatFs>::success(e.statfs()); }); });
}

void Engine::volume(Deadline deadline, Executor executor, meta::Answer<Volume> done) {
  run<Volume>(deadline, std::move(executor), std::move(done), [this] { return read<Volume>([&](Edit& e) { return e.volume(); }); });
}

}  // namespace ath::merged
