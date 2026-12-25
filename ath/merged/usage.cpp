//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "ath/merged/usage.h"

#include <functional>
#include <set>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "dannan/net/codec.h"

namespace ath::merged {

namespace {

using dagda::heads::TreeNodeStore;
using dagda::heads::TreePause;
using meta::Type;

// One tree, and which of its directories lie under the counted one.
class View {
 public:
  View(const Tree& tree, const TreeNodeStore& store, const ObjectId& at, meta::InodeRef root) : _tree(tree), _store(store), _at(at), _root(root) {}

  // `whole` for one whose stored bytes are asked.
  std::optional<FileRecord> record(Ino ino, bool whole) const {
    auto found = _tree.lookup(_at, file_key(ino), _store, whole);
    if (!found) return std::nullopt;
    return std::get<FileRecord>(std::move(*found));
  }

  // Whether `dir` is the counted directory or lies under it. Each directory is climbed from once.
  bool inside(Ino dir) {
    std::vector<Ino> climbed;
    bool in = false;
    while (dir != 0) {
      // Outside until it is known, so that a cycle ends.
      const auto [known, fresh] = _inside.try_emplace(dir, false);
      if (!fresh) {
        in = known->second;
        break;
      }
      climbed.push_back(dir);
      const auto file = record(dir, false);
      if (!file || file->type != Type::directory) break;
      if (dir == _root.ino) {
        in = _root.names(generation_of(file->born));
        break;
      }
      dir = file->parent;
    }
    for (const Ino each : climbed) _inside[each] = in;
    return in;
  }

  uint64_t attribute_bytes(Ino ino) const {
    uint64_t bytes = 0;
    const std::string prefix = xattr_prefix(ino);
    _tree.for_each_with_prefix(_at, _store, prefix, [&](const std::string& key, const Item& value) {
      if (const auto* attribute = std::get_if<XattrEntry>(&value)) bytes += key.size() - prefix.size() + attribute->value.size();
    });
    return bytes;
  }

  // Each name in `dir`.
  void each_name(Ino dir, const std::function<void(const NameLink&)>& visit) const {
    _tree.for_each_with_prefix(_at, _store, name_prefix(dir), [&](const std::string&, const Item& value) {
      if (const auto* name = std::get_if<NameLink>(&value)) visit(*name);
    });
  }

 private:
  const Tree& _tree;
  const TreeNodeStore& _store;
  const ObjectId& _at;
  const meta::InodeRef _root;
  std::map<Ino, bool> _inside;
};

// What the difference does to one file: names under the directory, and bytes of its attributes.
struct Touched {
  int64_t names = 0;
  uint64_t attributes_before = 0;
  uint64_t attributes_after = 0;
};

template <class Kind>
const Kind* as(const std::optional<Item>& item) {
  return item ? std::get_if<Kind>(&*item) : nullptr;
}

}  // namespace

SubtreeUsage::SubtreeUsage(const Tree& tree, meta::InodeRef root, dannan::status::ScopedLogger log) : _tree(tree), _root(root), _log(std::move(log)) {}

SubtreeUsage::Took SubtreeUsage::bring_to(const ObjectId& to, const TreeNodeStore& store, const TreePause& pause) {
  if (_at) {
    if (*_at == to) return Took::nothing;
    try {
      if (follow(to, store, pause)) return Took::difference;
      _log.warn("the usage of directory " + std::to_string(_root.ino) + " did not fit what changed; walking it again");
    } catch (const dannan::net::DecodeError& error) {
      _log.warn("the usage of directory " + std::to_string(_root.ino) + " cannot follow the tree; walking it again: " + error.what());
    }
  }
  walk(to, store, pause);
  return Took::walk;
}

void SubtreeUsage::walk(const ObjectId& to, const TreeNodeStore& store, const TreePause& pause) {
  View view(_tree, store, to, _root);
  Used used;
  std::map<Ino, uint64_t> several;
  std::vector<Ino> pending;
  const auto add = [&](Ino ino, const FileRecord& file) {
    ++used.inodes;
    used.bytes += stored_bytes(file) + view.attribute_bytes(ino);
    if (file.type == Type::directory) pending.push_back(ino);
  };
  if (view.inside(_root.ino)) add(_root.ino, *view.record(_root.ino, true));
  while (!pending.empty()) {
    const Ino dir = pending.back();
    pending.pop_back();
    view.each_name(dir, [&](const NameLink& name) {
      if (pause) pause();
      const auto file = view.record(name.ino, true);
      if (!file) return;
      if (file->links > 0 && ++several[name.ino] > 1) return;
      add(name.ino, *file);
    });
  }
  _at = to;
  _used = used;
  _several = std::move(several);
}

bool SubtreeUsage::follow(const ObjectId& to, const TreeNodeStore& store, const TreePause& pause) {
  const auto differences = _tree.diff(*_at, to, store, pause);
  View before(_tree, store, *_at, _root);
  View after(_tree, store, to, _root);
  std::map<Ino, Touched> touched;
  std::vector<Ino> crossed;
  for (const auto& [key, difference] : differences) {
    if (pause) pause();
    if (const auto attribute = xattr_of_key(key)) {
      Touched& file = touched[attribute->first];
      if (const auto* was = as<XattrEntry>(difference.before)) file.attributes_before += attribute->second.size() + was->value.size();
      if (const auto* is = as<XattrEntry>(difference.after)) file.attributes_after += attribute->second.size() + is->value.size();
      continue;
    }
    const auto* file_was = as<FileRecord>(difference.before);
    const auto* file_is = as<FileRecord>(difference.after);
    if (file_was != nullptr) touched[file_was->ino].names -= before.inside(file_was->parent) ? 1 : 0;
    if (file_is != nullptr) touched[file_is->ino].names += after.inside(file_is->parent) ? 1 : 0;
    if (file_was != nullptr && file_is != nullptr && file_is->type == Type::directory && before.inside(file_is->ino) != after.inside(file_is->ino)) {
      crossed.push_back(file_is->ino);
    }
    if (const auto* was = as<LinkEntry>(difference.before)) touched[was->ino].names -= before.inside(was->parent) ? 1 : 0;
    if (const auto* is = as<LinkEntry>(difference.after)) touched[is->ino].names += after.inside(is->parent) ? 1 : 0;
  }

  // The names in a directory that crossed did not change, so the difference does not have them. One
  // that did not cross is not entered: any below it that did has a changed record of its own.
  std::set<Ino> walked;
  while (!crossed.empty()) {
    const Ino dir = crossed.back();
    crossed.pop_back();
    const bool in = after.inside(dir);
    if (in == before.inside(dir) || !walked.insert(dir).second) continue;
    const View& holds = in ? after : before;
    holds.each_name(dir, [&](const NameLink& name) {
      if (pause) pause();
      const auto file = holds.record(name.ino, false);
      if (file && file->type == Type::directory) crossed.push_back(name.ino);
      if (differences.contains(name.link == 0 ? file_key(name.ino) : link_key(name.link))) return;
      touched[name.ino].names += in ? 1 : -1;
    });
  }

  Used gained;
  Used lost;
  std::map<Ino, uint64_t> several;
  for (const auto& [ino, change] : touched) {
    if (pause) pause();
    const auto changed = differences.find(file_key(ino));
    std::optional<FileRecord> was;
    std::optional<FileRecord> is;
    if (changed == differences.end()) {
      was = is = before.record(ino, true);
    } else {
      if (const auto* file = as<FileRecord>(changed->second.before)) was = *file;
      if (const auto* file = as<FileRecord>(changed->second.after)) is = *file;
    }

    int64_t names_before = 0;
    int64_t names_after = 0;
    if (ino == _root.ino) {
      // Counted for itself, wherever its own name is.
      names_before = before.inside(ino) ? 1 : 0;
      names_after = after.inside(ino) ? 1 : 0;
    } else {
      const auto held = _several.find(ino);
      if (held != _several.end()) {
        names_before = static_cast<int64_t>(held->second);
      } else if (was && was->links == 0) {
        names_before = before.inside(was->parent) ? 1 : 0;
      }
      names_after = names_before + change.names;
      if (names_after < 0 || (!is && names_after != 0)) return false;
      if (is && is->links == 0 && names_after != (after.inside(is->parent) ? 1 : 0)) return false;
      several[ino] = is && is->links > 0 ? static_cast<uint64_t>(names_after) : 0;
    }

    if (names_before > 0) {
      if (!was) return false;
      ++lost.inodes;
      lost.bytes += stored_bytes(*was) + (names_after > 0 ? change.attributes_before : before.attribute_bytes(ino));
    }
    if (names_after > 0) {
      if (!is) return false;
      ++gained.inodes;
      gained.bytes += stored_bytes(*is) + (names_before > 0 ? change.attributes_after : after.attribute_bytes(ino));
    }
  }
  if (_used.bytes + gained.bytes < lost.bytes || _used.inodes + gained.inodes < lost.inodes) return false;

  _at = to;
  _used = Used{_used.bytes + gained.bytes - lost.bytes, _used.inodes + gained.inodes - lost.inodes};
  for (const auto& [ino, names] : several) {
    if (names > 0) {
      _several[ino] = names;
    } else {
      _several.erase(ino);
    }
  }
  return true;
}

}  // namespace ath::merged
