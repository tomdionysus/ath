//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "ath/merged/edit.h"

#include <algorithm>
#include <limits>
#include <set>
#include <stdexcept>
#include <utility>

#include "ath/meta/acl.h"
#include "ath/meta/rules.h"

namespace ath::merged {

namespace {

using meta::Attr;
using meta::Error;
using meta::Ino;
using meta::refuse;
using meta::Reply;
using meta::Type;

constexpr uint64_t dot_cookie = 1;
constexpr uint64_t dotdot_cookie = 2;
// A listing cookie is the inode number and this.
constexpr uint64_t cookie_offset = 2;
bool has_prefix(const std::string& key, const std::string& prefix) { return key.compare(0, prefix.size(), prefix) == 0; }

Ranges ranges_of(const Bounds& bounds, const std::vector<Range>& ranges) {
  auto out = Ranges::of(bounds, ranges);
  if (!out) throw dannan::net::DecodeError("merged edit: a file's ranges that do not fit together");
  return std::move(*out);
}

ExtentEntry entry_of(const Range& range) { return ExtentEntry{range.length, range.piece_offset, range.piece, range.stamp, range.group, range.laid}; }

Range range_of(uint64_t end, const ExtentEntry& entry) {
  return Range{end - entry.length, entry.length, entry.piece, entry.piece_offset, entry.stamp, entry.group, entry.laid};
}

// A change to the file's data covers every change to it before (decision 68).
void data_changed(FileRecord& record, const Stamp& stamp) {
  record.content_stamp = stamp;
  record.joined_stamps.clear();
}

// Why `length` bytes of the piece cannot be laid at `offset` of the file; none when they can.
Error write_refusal(const FileRecord& record, uint64_t offset, const data::PieceRef& piece, uint64_t piece_offset, uint64_t length) {
  if (record.type == Type::directory) return Error::is_directory;
  if (record.type != Type::regular || length == 0) return Error::invalid;
  if (offset > data::max_file_size || length > data::max_file_size - offset) return Error::file_too_big;
  if (piece_offset > piece.size || length > piece.size - piece_offset) return Error::invalid;
  if (piece.object.size() != object_id_size || piece.name.size() != data::piece_name_size) return Error::invalid;
  return Error::none;
}

// The kept fields of an Attr, back into the record.
void take_attr(FileRecord& record, const Attr& attr) {
  record.mode = attr.mode;
  record.uid = attr.uid;
  record.gid = attr.gid;
  record.mtime = attr.mtime;
  record.ctime = attr.ctime;
}

}  // namespace

Edit::Edit(const Tree& tree, std::optional<ObjectId> root, const dagda::heads::TreeNodeStore& store, Stamp stamp, Prefix prefix, Draw draw)
    : _tree(tree), _root(std::move(root)), _store(store), _stamp(stamp), _prefix(prefix), _draw(std::move(draw)) {}

Attr Edit::attr_of(const FileRecord& record) {
  Attr attr;
  attr.ino = record.ino;
  attr.generation = generation_of(record.born);
  attr.type = record.type;
  attr.mode = record.mode;
  attr.uid = record.uid;
  attr.gid = record.gid;
  attr.rdev = record.rdev;
  attr.mtime = record.mtime;
  attr.atime = record.atime.value_or(record.mtime);
  attr.ctime = record.ctime;
  // A file's names: its record's, unless it is unnamed, and each further one (decision 66).
  attr.nlink = (record.parent != 0 ? 1 : 0) + record.links;
  switch (record.type) {
    case Type::directory:
      attr.nlink = 2 + record.subdirs;
      attr.size = record.entries;
      break;
    case Type::regular:
      attr.size = record.size();
      attr.blocks = (stored_bytes(record) + 511) / 512;
      break;
    case Type::symlink:
      attr.size = record.target.size();
      break;
    default:
      break;
  }
  return attr;
}

// ---- Reads ------------------------------------------------------------------

std::optional<Item> Edit::item(const std::string& key, bool with_children) const {
  if (const auto it = _changes.find(key); it != _changes.end()) return it->second;
  if (!_root) return std::nullopt;
  return _tree.lookup(*_root, key, _store, with_children);
}

std::optional<FileRecord> Edit::record(meta::InodeRef ref) const {
  auto found = item(file_key(ref.ino), true);
  if (!found) return std::nullopt;
  auto* file = std::get_if<FileRecord>(&*found);
  if (file == nullptr) throw dannan::net::DecodeError("merged edit: a file key holding something else");
  // Another file under the number (decision 52): the one named has gone from it.
  if (!ref.names(generation_of(file->born))) return std::nullopt;
  return std::move(*file);
}

std::optional<Ino> Edit::named(Ino parent, const std::string& name) const {
  const auto found = item(name_key(parent, name), false);
  if (!found) return std::nullopt;
  const auto* link = std::get_if<NameLink>(&*found);
  if (link == nullptr) throw dannan::net::DecodeError("merged edit: a name key holding something else");
  return link->ino;
}

std::optional<NameLink> Edit::name_entry(Ino parent, const std::string& name) const {
  const auto found = item(name_key(parent, name), false);
  if (!found) return std::nullopt;
  const auto* link = std::get_if<NameLink>(&*found);
  if (link == nullptr) throw dannan::net::DecodeError("merged edit: a name key holding something else");
  return *link;
}

std::optional<LinkEntry> Edit::further(Ino number) const {
  const auto found = item(link_key(number), false);
  if (!found) return std::nullopt;
  const auto* link = std::get_if<LinkEntry>(&*found);
  if (link == nullptr) throw dannan::net::DecodeError("merged edit: a link key holding something else");
  return *link;
}

std::vector<std::string> Edit::keys_with_prefix(const std::string& prefix) const {
  std::set<std::string> keys;
  if (_root) _tree.for_each_with_prefix(*_root, _store, prefix, [&](const std::string& key, const Item&) { keys.insert(key); });
  for (auto it = _changes.lower_bound(prefix); it != _changes.end() && has_prefix(it->first, prefix); ++it) {
    if (it->second) {
      keys.insert(it->first);
    } else {
      keys.erase(it->first);
    }
  }
  return {keys.begin(), keys.end()};
}

Error Edit::directory(meta::InodeRef ino) const {
  const auto dir = record(ino);
  if (!dir) return Error::stale;
  if (dir->type != Type::directory) return Error::not_directory;
  return Error::none;
}

bool Edit::within(Ino ancestor, Ino dir) const {
  // Parents form a tree rooted at the root, whose parent is 0; a merge undoes any cycle (M.11a),
  // and the walk is bounded by the records it may visit regardless.
  Ino at = dir;
  for (uint64_t steps = 0; steps <= std::numeric_limits<uint32_t>::max(); ++steps) {
    if (at == ancestor) return true;
    if (at == meta::root_ino || at == 0) return false;
    const auto node = record(at);
    if (!node) return false;
    at = node->parent;
  }
  return false;
}

Reply<Attr> Edit::getattr(meta::InodeRef ino) const {
  const auto node = record(ino);
  if (!node) return refuse(Error::stale);
  return Reply<Attr>::success(attr_of(*node));
}

Reply<Attr> Edit::lookup(meta::InodeRef parent_ref, const std::string& name) const {
  const Ino parent = parent_ref.ino;
  if (const Error e = directory(parent_ref); e != Error::none) return refuse(e);
  if (const Error e = meta::check_name(name, limits()); e != Error::none) return refuse(e);
  const auto ino = named(parent, name);
  if (!ino) return refuse(Error::no_entry);
  const auto node = record(*ino);
  if (!node) throw dannan::net::DecodeError("merged edit: a name naming no file");
  return Reply<Attr>::success(attr_of(*node));
}

Reply<meta::DirPage> Edit::readdir(meta::InodeRef dir_ino_ref, uint64_t after, size_t max) const {
  const Ino dir_ino = dir_ino_ref.ino;
  const auto dir = record(dir_ino_ref);
  if (!dir) return refuse(Error::stale);
  if (dir->type != Type::directory) return refuse(Error::not_directory);
  if (max == 0) return refuse(Error::invalid);
  max = std::min(max, meta::readdir_page_max);
  meta::DirPage page;
  if (after < dot_cookie) page.entries.push_back(meta::DirEntry{".", attr_of(*dir), dot_cookie});
  if (after < dotdot_cookie && page.entries.size() < max) {
    const auto up = dir->parent == 0 ? dir : record(dir->parent);
    if (!up) throw dannan::net::DecodeError("merged edit: a directory whose parent is gone");
    page.entries.push_back(meta::DirEntry{"..", attr_of(*up), dotdot_cookie});
  }
  const size_t room = max - page.entries.size();
  if (room == 0) {
    page.end = false;
    return Reply<meta::DirPage>::success(std::move(page));
  }

  // The listing entries after the cookie, the change set's merged in: the first `room` of the
  // tree's (those the change set erased skipped) and every one the change set adds. The first
  // `room` of that union are the page's, since every tree entry not taken lies after them.
  const std::string prefix = listing_prefix(dir_ino);
  const Ino from = after <= dotdot_cookie ? 0 : after - cookie_offset + 1;
  const std::string start = after <= dotdot_cookie ? prefix : listing_key(dir_ino, from);
  std::set<std::string> keys;
  bool tree_end = true;
  if (_root) {
    size_t taken = 0;
    _tree.walk_from(*_root, _store, start, [&](Tree::Item&& entry) {
      if (!has_prefix(entry.first, prefix)) return false;
      if (const auto it = _changes.find(entry.first); it != _changes.end() && !it->second) return true;
      if (taken == room) {
        tree_end = false;
        return false;
      }
      keys.insert(std::move(entry.first));
      ++taken;
      return true;
    });
  }
  for (auto it = _changes.lower_bound(start); it != _changes.end() && has_prefix(it->first, prefix); ++it) {
    if (it->second) keys.insert(it->first);
  }
  size_t listed = 0;
  for (const auto& key : keys) {
    if (listed == room) break;
    const auto number = listed_ino(key);
    if (!number) throw dannan::net::DecodeError("merged edit: a listing key that is not one");
    // The number is a file's for its first name, else a further name's (decision 66).
    if (const auto node = record(*number)) {
      page.entries.push_back(meta::DirEntry{node->name, attr_of(*node), *number + cookie_offset});
    } else {
      const auto link = further(*number);
      if (!link) throw dannan::net::DecodeError("merged edit: a listing naming no file");
      const auto file = record(link->ino);
      if (!file) throw dannan::net::DecodeError("merged edit: a further name naming no file");
      page.entries.push_back(meta::DirEntry{link->name, attr_of(*file), *number + cookie_offset});
    }
    ++listed;
  }
  page.end = tree_end && keys.size() <= room;
  return Reply<meta::DirPage>::success(std::move(page));
}

Reply<std::string> Edit::readlink(meta::InodeRef ino) const {
  const auto node = record(ino);
  if (!node) return refuse(Error::stale);
  if (node->type != Type::symlink) return refuse(Error::invalid);
  return Reply<std::string>::success(node->target);
}

Reply<Bytes> Edit::getxattr(meta::InodeRef ino, const std::string& name, const meta::Caller& caller) const {
  const auto node = record(ino);
  if (!node) return refuse(Error::stale);
  if (const Error e = meta::xattr_allowed(node->type, name, caller); e != Error::none) return refuse(e == Error::not_permitted ? Error::no_data : e);
  auto value = xattr_value(node->ino, name);
  if (!value) return refuse(Error::no_data);
  return Reply<Bytes>::success(std::move(*value));
}

Reply<std::vector<std::string>> Edit::listxattr(meta::InodeRef ino, const meta::Caller& caller) const {
  const auto node = record(ino);
  if (!node) return refuse(Error::stale);
  // However many the file holds (M.27), a listing is the kernel's at most: each name and its NUL.
  const std::string prefix = xattr_prefix(node->ino);
  std::set<std::string> names;
  size_t bytes = 0;
  bool over = false;
  const auto take = [&](const std::string& key, const Item& value) {
    if (!std::holds_alternative<XattrEntry>(value)) throw dannan::net::DecodeError("merged edit: an attribute key holding something else");
    std::string name = key.substr(prefix.size());
    if (meta::xattr_allowed(node->type, name, caller) != Error::none) return true;
    bytes += name.size() + 1;
    if (bytes > meta::xattr_list_max) {
      over = true;
      return false;
    }
    names.insert(std::move(name));
    return true;
  };
  if (_root) {
    _tree.walk_from(*_root, _store, prefix, [&](Tree::Item&& item) {
      if (!has_prefix(item.first, prefix)) return false;
      if (_changes.count(item.first) != 0) return true;
      return take(item.first, item.second);
    });
  }
  for (auto it = _changes.lower_bound(prefix); !over && it != _changes.end() && has_prefix(it->first, prefix); ++it) {
    if (it->second && !take(it->first, *it->second)) break;
  }
  if (over) return refuse(Error::too_big);
  return Reply<std::vector<std::string>>::success(std::vector<std::string>(names.begin(), names.end()));
}

std::optional<Bytes> Edit::xattr_value(Ino ino, const std::string& name) const {
  auto found = item(xattr_key(ino, name), false);
  if (!found) return std::nullopt;
  auto* entry = std::get_if<XattrEntry>(&*found);
  if (entry == nullptr) throw dannan::net::DecodeError("merged edit: an attribute key holding something else");
  return std::move(entry->value);
}

void Edit::drop_xattr(Ino ino, const std::string& name) {
  const std::string key = xattr_key(ino, name);
  // One this change set made, and the tree lacks, is simply dropped from the set.
  if (_changes.count(key) != 0 && !(_root && _tree.lookup(*_root, key, _store, false))) {
    _changes.erase(key);
  } else {
    erase(key);
  }
}

bool Edit::holds_any(const std::string& prefix) const {
  for (auto it = _changes.lower_bound(prefix); it != _changes.end() && has_prefix(it->first, prefix); ++it) {
    if (it->second) return true;
  }
  bool found = false;
  if (_root) {
    _tree.walk_from(*_root, _store, prefix, [&](Tree::Item&& item) {
      if (!has_prefix(item.first, prefix)) return false;
      // An entry this change set erased is gone; one it holds was seen above.
      if (_changes.count(item.first) != 0) return true;
      found = true;
      return false;
    });
  }
  return found;
}

bool Edit::holds_content(Ino ino) const {
  for (const auto& prefix : content_prefixes(ino)) {
    if (holds_any(prefix)) return true;
  }
  return false;
}

std::map<std::string, Item> Edit::contents(Ino ino) const {
  std::map<std::string, Item> out;
  for (const auto& prefix : content_prefixes(ino)) {
    for (const auto& key : keys_with_prefix(prefix)) {
      if (auto held = item(key, true)) out.emplace(key, std::move(*held));
    }
  }
  return out;
}

Reply<data::ExtentRange> Edit::extents(meta::InodeRef ino_ref, uint64_t offset, uint64_t length) const {
  const Ino ino = ino_ref.ino;
  const auto node = record(ino_ref);
  if (!node) return refuse(Error::stale);
  if (node->type == Type::directory) return refuse(Error::is_directory);
  if (node->type != Type::regular) return refuse(Error::invalid);
  length = std::min(length, meta::extents_range_max);
  data::ExtentRange out;
  out.size = node->size();
  if (offset >= out.size || length == 0) return Reply<data::ExtentRange>::success(std::move(out));
  const uint64_t to = offset + std::min(length, out.size - offset);
  // A punched range is a hole to a reader, and may lie past the size a merge gave.
  const auto take = [&](const Range& range) {
    if (!range.piece || range.end() <= offset || range.offset >= to) return;
    if (range.end() > out.size) throw dannan::net::DecodeError("merged edit: an extent entry past its file's size");
    out.extents.push_back(data::Extent{range.offset, range.length, *range.piece, range.piece_offset});
  };
  if (!node->keyed) {
    for (const auto& range : node->extents.ranges()) take(range);
    return Reply<data::ExtentRange>::success(std::move(out));
  }
  // Entries never overlap and each holds a byte, so the range bounds the scan (decision 42 leaves
  // the file unbounded, never a read).
  const auto found = keyed_extents(ino, offset, to, std::numeric_limits<size_t>::max());
  for (const auto& [key, entry] : *found) take(range_of(extent_of_key(key)->second, entry));
  return Reply<data::ExtentRange>::success(std::move(out));
}

Reply<meta::Sought> Edit::seek(meta::InodeRef ino_ref, uint64_t offset, meta::Seek what) const {
  const auto node = record(ino_ref);
  if (!node) return refuse(Error::stale);
  if (node->type == Type::directory) return refuse(Error::is_directory);
  if (node->type != Type::regular) return refuse(Error::invalid);
  const uint64_t size = node->size();
  if (offset >= size) return refuse(Error::no_address);
  const bool data = what == meta::Seek::data;
  // Nothing sought lies between `offset` and `at`.
  uint64_t at = offset;
  std::optional<uint64_t> found;
  // Whether the search ends at `range`. A punched range is a hole, as extents() reads it.
  const auto ends = [&](const Range& range) {
    if (range.end() <= at) return false;
    if (range.piece && range.end() > size) throw dannan::net::DecodeError("merged edit: an extent entry past its file's size");
    if (data && range.piece) found = std::max(at, range.offset);
    if (!data && (!range.piece || range.offset > at)) found = at;
    if (found) return true;
    at = range.end();
    return false;
  };

  bool over = false;
  if (!node->keyed) {
    for (const auto& range : node->extents.ranges()) {
      if (ends(range)) break;
    }
  } else {
    const std::string prefix = extent_prefix(ino_ref.ino);
    // Keys are by an entry's end: this is the first that holds the byte at `offset` or a later one.
    const std::string start = extent_key(ino_ref.ino, offset + 1);
    size_t looked = 0;
    const auto more = [&](const std::string& key, const Item& value) {
      const auto* entry = std::get_if<ExtentEntry>(&value);
      const auto key_at = extent_of_key(key);
      if (entry == nullptr || !key_at) throw dannan::net::DecodeError("merged edit: an extent key holding something else");
      if (looked == meta::seek_extents_max) {
        over = true;
        return false;
      }
      ++looked;
      return !ends(range_of(key_at->second, *entry));
    };
    // The tree's entries and the change set's, together in key order.
    auto changed = _changes.lower_bound(start);
    const auto changed_before = [&](const std::string* key) {
      for (; changed != _changes.end() && has_prefix(changed->first, prefix) && (key == nullptr || changed->first < *key); ++changed) {
        if (changed->second && !more(changed->first, *changed->second)) return false;
      }
      return true;
    };
    bool going = true;
    if (_root) {
      _tree.walk_from(*_root, _store, start, [&](Tree::Item&& item) {
        if (!has_prefix(item.first, prefix)) return false;
        going = changed_before(&item.first);
        // The change set's word on this key is taken with the next.
        if (going && _changes.count(item.first) == 0) going = more(item.first, item.second);
        return going;
      });
    }
    if (going) changed_before(nullptr);
  }
  if (found) return Reply<meta::Sought>::success({*found, true});
  if (over && at < size) return Reply<meta::Sought>::success({at, false});
  // The end of the file is a hole.
  if (data) return refuse(Error::no_address);
  return Reply<meta::Sought>::success({std::min(at, size), true});
}

std::optional<std::map<std::string, ExtentEntry>> Edit::keyed_extents(Ino ino, uint64_t from, uint64_t to, size_t most, bool to_appends) const {
  const std::string prefix = extent_prefix(ino);
  const std::string start = extent_key(ino, from);
  std::map<std::string, ExtentEntry> found;
  bool over = false;
  // Entries end in key order and never overlap, so their starts ascend too: the first starting past
  // `to` ends the scan.
  const auto take = [&](const std::string& key, const Item& value) {
    const auto* entry = std::get_if<ExtentEntry>(&value);
    const auto at = extent_of_key(key);
    if (entry == nullptr || !at) throw dannan::net::DecodeError("merged edit: an extent key holding something else");
    if (at->second - entry->length > to && (!to_appends || entry->group != Stamp{})) return false;
    if (found.size() == most) {
      over = true;
      return false;
    }
    found.emplace(key, *entry);
    return true;
  };
  if (_root) {
    _tree.walk_from(*_root, _store, start, [&](Tree::Item&& item) {
      if (!has_prefix(item.first, prefix)) return false;
      // The change set's word on this key is taken below.
      if (_changes.count(item.first) != 0) return true;
      return take(item.first, item.second);
    });
  }
  for (auto it = _changes.lower_bound(start); !over && it != _changes.end() && has_prefix(it->first, prefix); ++it) {
    if (it->second && !take(it->first, *it->second)) break;
  }
  if (over) return std::nullopt;
  return found;
}

bool Edit::change_content(FileRecord& node, uint64_t from, uint64_t to, const std::function<bool(Ranges&)>& change) {
  if (!node.keyed) return change_held(node, change);

  const uint64_t set = node.extents.bounds().size_set;
  const auto last = last_past_set(node);
  const bool appends = last && last->group != Stamp{};
  // A change that reaches past the size last set may fix appends (M.7b): the window then runs from
  // there, through what a merge left before them, to the last append the change touches.
  const bool reaches = appends && to > set;
  // Every entry of the range, however many (decision 42): a change is one commit.
  auto old = keyed_extents(node.ino, reaches ? std::min(from, set) : from, to, std::numeric_limits<size_t>::max(), reaches);
  if (!old) return false;
  // A size a merge gave may rest on the last piece alone: the window holds it, so its size is the
  // file's. Appends past the window stay as they are, and the size with them.
  if (last && !appends) old->emplace(extent_key(node.ino, node.apart_size), *last);
  return change_window(node, *old, appends, change);
}

bool Edit::append_content(FileRecord& node, const Stamp& group, const std::function<bool(Ranges&)>& change) {
  if (!node.keyed) return change_held(node, change);
  // The last append is all one of a later place needs, a new group's or the last group's next piece; a
  // piece of an earlier group moves the later along, so its window is the whole appended part. Without
  // appends, punched ranges may follow the size.
  const auto last = last_past_set(node);
  const bool between = last && last->group != Stamp{} && group != Stamp{} && group < last->group;
  const uint64_t from = between ? node.extents.bounds().size_set : node.apart_size;
  const auto old = keyed_extents(node.ino, from, data::max_file_size, std::numeric_limits<size_t>::max());
  return old && change_window(node, *old, false, change);
}

std::optional<ExtentEntry> Edit::last_past_set(const FileRecord& node) const {
  if (node.extents.bounds().size_set >= node.apart_size) return std::nullopt;
  // A piece ending at the size is under the size's key.
  const auto held = item(extent_key(node.ino, node.apart_size), false);
  const auto* entry = held ? std::get_if<ExtentEntry>(&*held) : nullptr;
  if (entry == nullptr || !entry->piece) throw dannan::net::DecodeError("merged edit: a size no change set and no extent ends at");
  return *entry;
}

bool Edit::change_held(FileRecord& node, const std::function<bool(Ranges&)>& change) {
  if (!change(node.extents)) return false;
  if (node.extents.count() <= held_extents_max) return true;
  for (const auto& range : node.extents.ranges()) put(extent_key(node.ino, range.end()), entry_of(range));
  node.stored = stored_bytes(node.extents);
  node.apart_size = node.extents.size();
  node.extents = ranges_of(node.extents.bounds(), {});
  node.keyed = true;
  return true;
}

bool Edit::change_window(FileRecord& node, const std::map<std::string, ExtentEntry>& old, bool appends_after, const std::function<bool(Ranges&)>& change) {
  std::vector<Range> held;
  held.reserve(old.size());
  for (const auto& [key, entry] : old) held.push_back(range_of(extent_of_key(key)->second, entry));
  Ranges window = ranges_of(node.extents.bounds(), held);
  const bool short_of_end = appends_after && window.size() < node.apart_size;
  if (!short_of_end && window.size() != node.apart_size) throw dannan::net::DecodeError("merged edit: an extent entry past its file's size");
  const uint64_t before = stored_bytes(window);
  if (!change(window)) return false;

  std::map<std::string, ExtentEntry> now;
  const uint64_t after = stored_bytes(window);
  for (const auto& range : window.ranges()) now.emplace(extent_key(node.ino, range.end()), entry_of(range));
  for (const auto& [key, entry] : old) {
    if (const auto it = now.find(key); it != now.end() && it->second == entry) continue;
    // An entry this change set made, and the tree lacks, is simply dropped from the set.
    if (_changes.count(key) != 0 && !(_root && _tree.lookup(*_root, key, _store, false))) {
      _changes.erase(key);
    } else {
      erase(key);
    }
  }
  for (const auto& [key, entry] : now) {
    if (const auto it = old.find(key); it == old.end() || !(it->second == entry)) put(key, entry);
  }
  node.extents = ranges_of(window.bounds(), {});
  if (!short_of_end) node.apart_size = window.size();
  node.stored = node.stored - before + after;
  return true;
}

meta::StatFs Edit::statfs() const {
  meta::StatFs usage;
  usage.max_name = static_cast<uint32_t>(limits().name_max);
  const std::string prefix = file_key(0).substr(0, 1);
  const auto count = [&](const Item& value) {
    const auto* file = std::get_if<FileRecord>(&value);
    if (file == nullptr) return;
    ++usage.inodes;
    usage.bytes += stored_bytes(*file);
  };
  if (_root) {
    _tree.for_each_with_prefix(*_root, _store, prefix, [&](const std::string& key, const Item& value) {
      if (_changes.count(key) == 0) count(value);
    });
  }
  for (auto it = _changes.lower_bound(prefix); it != _changes.end() && has_prefix(it->first, prefix); ++it) {
    if (it->second) count(*it->second);
  }
  return usage;
}

// ---- Changes ----------------------------------------------------------------

void Edit::put(const std::string& key, Item value) { _changes[key] = std::move(value); }

void Edit::erase(const std::string& key) { _changes[key] = std::nullopt; }

void Edit::put_record(const FileRecord& record) { put(file_key(record.ino), record); }

void Edit::touch_directory(Ino dir_ino, int64_t entries, int64_t subdirs) {
  auto dir = record(dir_ino);
  if (!dir) throw std::logic_error("merged edit: a directory that is gone");
  dir->entries = static_cast<uint64_t>(static_cast<int64_t>(dir->entries) + entries);
  dir->subdirs = static_cast<uint32_t>(static_cast<int64_t>(dir->subdirs) + subdirs);
  dir->mtime = dir->ctime = _stamp.time;
  put_record(*dir);
}

void Edit::remove_file(const FileRecord& gone) {
  for (const auto& key : keys_with_prefix(conflict_prefix(gone.ino))) erase(key);
  // A conflict's content entries go with it (decision 43); the file's own are left for collection
  // (41, M.25), and its number is not drawn again while they stand.
  for (const auto& prefix : conflict_contents_prefixes(gone.ino)) {
    for (const auto& key : keys_with_prefix(prefix)) erase(key);
  }
  erase(file_key(gone.ino));
  // An unnamed record's name went before it (decision 66).
  if (gone.parent != 0) {
    erase(name_key(gone.parent, gone.name));
    erase(listing_key(gone.parent, gone.ino));
  }
  FileRecord last = gone;
  last.ctime = _stamp.time;
  _removed.push_back(std::move(last));
}

void Edit::drop_name(FileRecord file, const NameLink& at, Ino parent, const std::string& name) {
  erase(name_key(parent, name));
  file.ctime = _stamp.time;
  if (at.link != 0) {
    erase(link_key(at.link));
    erase(listing_key(parent, at.link));
    --file.links;
    if (file.parent == 0 && file.links == 0) {
      remove_file(file);
    } else {
      put_record(file);
    }
    return;
  }
  if (file.links == 0) {
    remove_file(file);
    return;
  }
  // The first name goes and the further names stand: the record is left unnamed rather than taking
  // one of them, so a concurrent rename of the first gives the file no name beyond its count.
  erase(listing_key(parent, file.ino));
  file.parent = 0;
  file.name.clear();
  file.name_stamp = _stamp;
  put_record(file);
}

void Edit::place_name(FileRecord& file, Ino link, Ino parent, const std::string& name) {
  file.ctime = _stamp.time;
  if (link == 0) {
    file.parent = parent;
    file.name = name;
    file.name_stamp = _stamp;
    return;
  }
  auto entry = further(link);
  if (!entry) throw dannan::net::DecodeError("merged edit: a name naming no further name");
  entry->parent = parent;
  entry->name = name;
  entry->name_stamp = _stamp;
  put(link_key(link), std::move(*entry));
}

std::optional<Ino> Edit::draw_number() {
  // The counter is drawn (decision 50), one a file may take; a number the tree holds, as a file, as
  // a further name or as content entries an unlinked file left for collection (M.25), is drawn
  // again. Bounded: a prefix so full that every draw is held answers none, and says it is full so
  // the node claims another (decision 64).
  for (unsigned attempt = 0; attempt < draws_max; ++attempt) {
    const uint64_t counter = _draw() & ino_counter_max;
    if (!counter_usable(counter)) continue;
    const Ino candidate = make_ino(_prefix, counter);
    if (!record(candidate) && !further(candidate) && !holds_content(candidate)) return candidate;
  }
  _full = true;
  return std::nullopt;
}

Reply<Attr> Edit::found(const Root& root) {
  if (record(meta::root_ino)) return refuse(Error::exists);
  FileRecord node;
  node.ino = meta::root_ino;
  node.type = Type::directory;
  node.mode = root.mode & meta::mode_bits;
  node.uid = root.uid;
  node.gid = root.gid;
  node.mtime = node.ctime = _stamp.time;
  node.born = _stamp;
  node.name_stamp = node.content_stamp = node.attr_stamp = _stamp;
  put_record(node);
  return Reply<Attr>::success(attr_of(node));
}

Reply<> Edit::found_volume(const Volume& volume) {
  if (item(volume_key(), false)) return refuse(Error::exists);
  if (volume_fault(volume)) return refuse(Error::invalid);
  put(volume_key(), volume);
  put(placement_key(), Placement{});
  _limits.reset();
  return Reply<>::success();
}

Reply<Volume> Edit::volume() const {
  const auto held = item(volume_key(), false);
  if (!held) return refuse(Error::no_entry);
  const auto* volume = std::get_if<Volume>(&*held);
  if (volume == nullptr) return refuse(Error::no_entry);
  return Reply<Volume>::success(*volume);
}

Reply<> Edit::issue_capability(const CapabilityKey& id, CapabilityEntry entry) {
  if (item(capability_key(id), false)) return refuse(Error::exists);
  entry.issued = _stamp;
  entry.revoked = false;
  if (capability_fault(entry)) return refuse(Error::invalid);
  if (const Error e = directory(entry.root); e != Error::none) return refuse(e);
  remove_ended_capabilities();
  put(capability_key(id), std::move(entry));
  return Reply<>::success();
}

void Edit::remove_ended_capabilities() {
  if (!_root) return;
  const uint64_t now_ms = static_cast<uint64_t>(std::max<int64_t>(_stamp.time, 0)) / 1'000'000;
  size_t gone = 0;
  _tree.for_each_with_prefix(*_root, _store, capabilities_prefix(), [&](const std::string& key, const Item& value) {
    const auto* held = std::get_if<CapabilityEntry>(&value);
    if (held == nullptr || gone == capabilities_removed_max || _changes.count(key) != 0) return;
    if (held->expires_ms > now_ms || now_ms - held->expires_ms < capability_kept_ms) return;
    erase(key);
    ++gone;
  });
}

Reply<> Edit::revoke_capability(const CapabilityKey& id) {
  auto held = capability(id);
  if (!held.ok()) return refuse(held.error);
  if (held.value.revoked) return Reply<>::success();
  held.value.revoked = true;
  put(capability_key(id), std::move(held.value));
  return Reply<>::success();
}

Reply<CapabilityEntry> Edit::capability(const CapabilityKey& id) const {
  const auto held = item(capability_key(id), false);
  if (!held) return refuse(Error::no_entry);
  const auto* entry = std::get_if<CapabilityEntry>(&*held);
  if (entry == nullptr) return refuse(Error::no_entry);
  return Reply<CapabilityEntry>::success(*entry);
}

const meta::Limits& Edit::limits() const {
  if (!_limits) {
    const auto held = volume();
    _limits = held.ok() ? held.value.limits : meta::Limits{};
  }
  return *_limits;
}

Reply<Attr> Edit::make(meta::InodeRef parent_ref, const std::string& name, const meta::NewNode& made, const meta::Caller& caller) {
  const Ino parent = parent_ref.ino;
  const auto dir = record(parent_ref);
  if (!dir) return refuse(Error::stale);
  if (dir->type != Type::directory) return refuse(Error::not_directory);
  if (const Error e = meta::check_name(name, limits()); e != Error::none) return refuse(e);
  if (named(parent, name)) return refuse(Error::exists);
  if (const Error e = meta::make_refusal(made, limits()); e != Error::none) return refuse(e);
  if (made.type == Type::directory && uint64_t{2} + dir->subdirs + 1 > limits().link_max) return refuse(Error::too_many_links);
  // A node without a prefix is not a founding node, and numbers no file (decision 29).
  if (_prefix == 0 || !_draw) return refuse(Error::read_only);
  const auto drawn = draw_number();
  if (!drawn) return refuse(Error::no_space);

  const Ino ino = *drawn;
  Attr attr = meta::made_attr(attr_of(*dir), made, caller, ino, _stamp.time);
  auto acls = meta::inherit_acls(attr, made.umask, xattr_value(parent, meta::acl_default_name));
  FileRecord node;
  node.ino = ino;
  node.type = made.type;
  node.rdev = attr.rdev;
  take_attr(node, attr);
  node.parent = parent;
  node.name = name;
  node.born = node.name_stamp = node.content_stamp = node.attr_stamp = _stamp;
  if (made.type == Type::symlink) node.target = made.target;

  put_record(node);
  if (acls.access) put(xattr_key(ino, meta::acl_access_name), XattrEntry{std::move(*acls.access)});
  if (acls.defaults) put(xattr_key(ino, meta::acl_default_name), XattrEntry{std::move(*acls.defaults)});
  put(name_key(parent, name), NameLink{ino});
  put(listing_key(parent, ino), Listed{});
  touch_directory(parent, 1, made.type == Type::directory ? 1 : 0);
  return Reply<Attr>::success(attr_of(node));
}

Reply<Attr> Edit::link(meta::InodeRef ino, meta::InodeRef parent_ref, const std::string& name, const meta::Caller&) {
  const Ino parent = parent_ref.ino;
  auto node = record(ino);
  if (!node) return refuse(Error::stale);
  if (const Error e = directory(parent_ref); e != Error::none) return refuse(e);
  if (const Error e = meta::check_name(name, limits()); e != Error::none) return refuse(e);
  // M.14: a directory has one name.
  if (node->type == Type::directory) return refuse(Error::not_permitted);
  if (named(parent, name)) return refuse(Error::exists);
  if (uint64_t{attr_of(*node).nlink} + 1 > limits().link_max) return refuse(Error::too_many_links);
  if (_prefix == 0 || !_draw) return refuse(Error::read_only);
  // The name's number is drawn as a file's is, from the same space (M.18).
  const auto drawn = draw_number();
  if (!drawn) return refuse(Error::no_space);

  LinkEntry entry;
  entry.ino = node->ino;
  entry.file_born = node->born;
  entry.parent = parent;
  entry.name = name;
  entry.name_stamp = entry.born = _stamp;
  put(link_key(*drawn), std::move(entry));
  put(name_key(parent, name), NameLink{node->ino, *drawn});
  put(listing_key(parent, *drawn), Listed{});
  ++node->links;
  node->ctime = _stamp.time;
  put_record(*node);
  touch_directory(parent, 1, 0);
  return Reply<Attr>::success(attr_of(*node));
}

Reply<> Edit::unlink(meta::InodeRef parent_ref, const std::string& name, const meta::Caller& caller) {
  const Ino parent = parent_ref.ino;
  const auto dir = record(parent_ref);
  if (!dir) return refuse(Error::stale);
  if (dir->type != Type::directory) return refuse(Error::not_directory);
  if (const Error e = meta::check_name(name, limits()); e != Error::none) return refuse(e);
  const auto at = name_entry(parent, name);
  if (!at) return refuse(Error::no_entry);
  const auto node = record(at->ino);
  if (!node) throw dannan::net::DecodeError("merged edit: a name naming no file");
  if (node->type == Type::directory) return refuse(Error::is_directory);
  if (!meta::may_remove(attr_of(*dir), attr_of(*node), caller)) return refuse(Error::not_permitted);
  drop_name(*node, *at, parent, name);
  touch_directory(parent, -1, 0);
  return Reply<>::success();
}

Reply<> Edit::rmdir(meta::InodeRef parent_ref, const std::string& name, const meta::Caller& caller) {
  const Ino parent = parent_ref.ino;
  const auto dir = record(parent_ref);
  if (!dir) return refuse(Error::stale);
  if (dir->type != Type::directory) return refuse(Error::not_directory);
  if (const Error e = meta::check_name(name, limits()); e != Error::none) return refuse(e);
  const auto ino = named(parent, name);
  if (!ino) return refuse(Error::no_entry);
  const auto node = record(*ino);
  if (!node) throw dannan::net::DecodeError("merged edit: a name naming no file");
  if (node->type != Type::directory) return refuse(Error::not_directory);
  if (node->entries != 0) return refuse(Error::not_empty);
  if (!meta::may_remove(attr_of(*dir), attr_of(*node), caller)) return refuse(Error::not_permitted);
  remove_file(*node);
  touch_directory(parent, -1, -1);
  return Reply<>::success();
}

Reply<> Edit::rename(meta::InodeRef parent_ref, const std::string& name, meta::InodeRef new_parent_ref, const std::string& new_name, meta::RenameFlag flag,
                     const meta::Caller& caller) {
  const Ino parent = parent_ref.ino;
  const Ino new_parent = new_parent_ref.ino;
  using meta::RenameFlag;
  if (flag == RenameFlag::whiteout) return refuse(Error::invalid);
  const auto from = record(parent_ref);
  if (!from) return refuse(Error::stale);
  if (from->type != Type::directory) return refuse(Error::not_directory);
  const auto to = record(new_parent_ref);
  if (!to) return refuse(Error::stale);
  if (to->type != Type::directory) return refuse(Error::not_directory);
  if (const Error e = meta::check_name(name, limits()); e != Error::none) return refuse(e);
  if (const Error e = meta::check_name(new_name, limits()); e != Error::none) return refuse(e);
  const auto src_at = name_entry(parent, name);
  if (!src_at) return refuse(Error::no_entry);
  const auto dst_at = name_entry(new_parent, new_name);
  const bool replacing = dst_at.has_value();
  // The files the names name; `dst` is 0 when the new name is free.
  const Ino src = src_at->ino;
  const Ino dst = replacing ? dst_at->ino : 0;
  // Each name is listed under its own number: the file's for its first, the name's for a further.
  const Ino src_number = src_at->link != 0 ? src_at->link : src;
  const Ino dst_number = replacing ? (dst_at->link != 0 ? dst_at->link : dst) : 0;

  if (flag == RenameFlag::exchange && !replacing) return refuse(Error::no_entry);
  if (flag == RenameFlag::noreplace && replacing) return refuse(Error::exists);
  // R.2: both names already name the one file: nothing is done.
  if (replacing && dst == src) return Reply<>::success();
  auto moved = record(src);
  if (!moved) throw dannan::net::DecodeError("merged edit: a name naming no file");
  std::optional<FileRecord> other;
  if (replacing) {
    other = record(dst);
    if (!other) throw dannan::net::DecodeError("merged edit: a name naming no file");
  }
  if (!meta::may_remove(attr_of(*from), attr_of(*moved), caller)) return refuse(Error::not_permitted);
  if (replacing && !meta::may_remove(attr_of(*to), attr_of(*other), caller)) return refuse(Error::not_permitted);

  const bool src_dir = moved->type == Type::directory;
  const bool across = parent != new_parent;

  if (flag == RenameFlag::exchange) {
    const bool dst_dir = other->type == Type::directory;
    // R.4, both ways: neither directory may land in or below itself.
    if (src_dir && across && within(src, new_parent)) return refuse(Error::invalid);
    if (dst_dir && across && within(dst, parent)) return refuse(Error::invalid);
    int64_t to_subdirs = 0;
    if (across && src_dir != dst_dir) {
      const FileRecord& gains = src_dir ? *to : *from;
      if (uint64_t{2} + gains.subdirs + 1 > limits().link_max) return refuse(Error::too_many_links);
      to_subdirs = src_dir ? 1 : -1;
    }
    // Each name takes the other's place; a listing entry follows its name.
    put(name_key(parent, name), *dst_at);
    put(name_key(new_parent, new_name), *src_at);
    if (across) {
      erase(listing_key(parent, src_number));
      erase(listing_key(new_parent, dst_number));
      put(listing_key(parent, dst_number), Listed{});
      put(listing_key(new_parent, src_number), Listed{});
    }
    place_name(*moved, src_at->link, new_parent, new_name);
    place_name(*other, dst_at->link, parent, name);
    put_record(*moved);
    put_record(*other);
    touch_directory(parent, 0, -to_subdirs);
    if (across) touch_directory(new_parent, 0, to_subdirs);
    return Reply<>::success();
  }

  bool replaces_dir = false;
  if (replacing) {
    replaces_dir = other->type == Type::directory;
    if (src_dir && !replaces_dir) return refuse(Error::not_directory);
    if (!src_dir && replaces_dir) return refuse(Error::is_directory);
    if (replaces_dir && other->entries != 0) return refuse(Error::not_empty);
  }
  if (src_dir && across) {
    if (within(src, new_parent)) return refuse(Error::invalid);
    if (!replaces_dir && uint64_t{2} + to->subdirs + 1 > limits().link_max) return refuse(Error::too_many_links);
  }

  if (replacing) {
    // The name replaced goes, and with it its file only when it was the file's last (R.2).
    drop_name(*other, *dst_at, new_parent, new_name);
    touch_directory(new_parent, -1, replaces_dir ? -1 : 0);
  }
  erase(name_key(parent, name));
  erase(listing_key(parent, src_number));
  put(name_key(new_parent, new_name), *src_at);
  put(listing_key(new_parent, src_number), Listed{});
  place_name(*moved, src_at->link, new_parent, new_name);
  put_record(*moved);
  const int64_t subdirs = src_dir && across ? 1 : 0;
  touch_directory(parent, -1, -subdirs);
  touch_directory(new_parent, 1, subdirs);
  return Reply<>::success();
}

Reply<Attr> Edit::setattr(meta::InodeRef ino, const meta::SetAttr& set, const meta::Caller& caller) {
  auto node = record(ino);
  if (!node) return refuse(Error::stale);
  Attr attr = attr_of(*node);
  const bool times = set.atime.kind != meta::TimeSet::Kind::omit || set.mtime.kind != meta::TimeSet::Kind::omit;
  // The access ACL is read only where it counts: for a chmod (X.6) and for the times (T.5).
  const auto access = set.mode || times ? xattr_value(node->ino, meta::acl_access_name) : std::nullopt;
  // Every check first: a refused setattr changes nothing.
  if (const Error e = meta::setattr_refusal(attr, access, set, caller); e != Error::none) return refuse(e);
  if (!set.mode && !set.uid && !set.gid && !set.size && !times) return Reply<Attr>::success(attr);
  const uint64_t old_size = node->size();
  const bool size_changed = set.size && *set.size != old_size;
  if (size_changed && *set.size > data::max_file_size) return refuse(Error::file_too_big);
  if (size_changed) {
    // A shrink changes everything from the new size on, the punched ranges past the old one included.
    const uint64_t to = *set.size < old_size ? data::max_file_size : *set.size;
    if (!change_content(*node, std::min(*set.size, old_size), to, [&](Ranges& ranges) { return ranges.truncate(*set.size, _stamp); })) {
      return refuse(Error::again);
    }
    data_changed(*node, _stamp);
  }
  meta::apply_setattr(attr, set, caller, size_changed, _stamp.time);
  if (set.mode) {
    if (auto acl = meta::acl_after_chmod(access, attr.mode)) put(xattr_key(node->ino, meta::acl_access_name), XattrEntry{std::move(*acl)});
  }
  // A truncate may clear the set-id bits, which changes the attributes too (M.24).
  if (set.mode || set.uid || set.gid || times || (attr.mode & meta::mode_bits) != node->mode) node->attr_stamp = _stamp;
  // Kept from here on even when only the mtime was set, or it would move with it (T.5, M.19).
  if (times) node->atime = attr.atime;
  take_attr(*node, attr);
  put_record(*node);
  return Reply<Attr>::success(attr_of(*node));
}

Reply<> Edit::note_read(meta::InodeRef ino) {
  auto node = record(ino);
  if (!node) return refuse(Error::stale);
  if (!meta::read_moves_atime(attr_of(*node), _stamp.time)) return refuse(Error::again);
  node->atime = _stamp.time;
  put_record(*node);
  return Reply<>::success();
}

Reply<> Edit::setxattr(meta::InodeRef ino, const std::string& name, const Bytes& value, meta::XattrFlag flag, const meta::Caller& caller) {
  auto node = record(ino);
  if (!node) return refuse(Error::stale);
  if (const Error e = meta::xattr_allowed(node->type, name, caller); e != Error::none) return refuse(e);
  const bool present = xattr_value(node->ino, name).has_value();
  if (const Error e = meta::xattr_set_refusal(present, value.size(), flag, limits()); e != Error::none) return refuse(e);
  std::optional<Bytes> kept = value;
  if (meta::is_acl_name(name)) {
    Attr attr = attr_of(*node);
    if (const Error e = meta::set_acl(attr, name, value, caller, kept); e != Error::none) return refuse(e);
    take_attr(*node, attr);
  }
  // An entry of its own (M.27): no count or total bound but the space.
  if (kept) {
    put(xattr_key(node->ino, name), XattrEntry{std::move(*kept)});
  } else if (present) {
    drop_xattr(node->ino, name);
  }
  node->ctime = _stamp.time;
  node->attr_stamp = _stamp;
  put_record(*node);
  return Reply<>::success();
}

Reply<> Edit::removexattr(meta::InodeRef ino, const std::string& name, const meta::Caller& caller) {
  auto node = record(ino);
  if (!node) return refuse(Error::stale);
  if (const Error e = meta::xattr_allowed(node->type, name, caller); e != Error::none) return refuse(e);
  const bool acl = meta::is_acl_name(name);
  if (const Error e = acl ? meta::remove_acl_refusal(attr_of(*node), caller) : Error::none; e != Error::none) return refuse(e);
  if (!xattr_value(node->ino, name)) return acl ? Reply<>::success() : refuse(Error::no_data);
  drop_xattr(node->ino, name);
  node->ctime = _stamp.time;
  node->attr_stamp = _stamp;
  put_record(*node);
  return Reply<>::success();
}

Reply<Attr> Edit::write(meta::InodeRef ino, uint64_t offset, const data::PieceRef& piece, uint64_t piece_offset, uint64_t length, const meta::Caller& caller,
                        const std::optional<meta::Seen>& first_sent) {
  auto node = record(ino);
  if (!node) return refuse(Error::stale);
  if (const Error e = write_refusal(*node, offset, piece, piece_offset, length); e != Error::none) return refuse(e);
  Rewrite outcome = Rewrite::laid;
  const auto lay = [&](Ranges& ranges) {
    if (!first_sent) return ranges.write(offset, piece, piece_offset, length, _stamp);
    bool uncounted = false;
    outcome = ranges.write_again(offset, piece, piece_offset, length, _stamp, [&](const Stamp& stamp) {
      // A change to a kept file has a time and no dot: whether the writer saw it is not known.
      if (stamp.dot == dagda::heads::Dot{}) uncounted = true;
      return dagda::heads::clock_covers(*first_sent, stamp.dot);
    });
    if (uncounted) outcome = Rewrite::unsure;
    return outcome == Rewrite::laid;
  };
  // A write past the end changes the gap before it too.
  const uint64_t from = std::min(offset, node->size());
  if (!change_content(*node, from, offset + length, lay)) {
    if (outcome == Rewrite::left) return Reply<Attr>::success(attr_of(*node));
    return refuse(outcome == Rewrite::unsure ? Error::io : Error::again);
  }
  return Reply<Attr>::success(put_written(*node, piece, caller));
}

Reply<Appended> Edit::append(meta::InodeRef ino, const Stamp& group, const data::PieceRef& piece, uint64_t piece_offset, uint64_t length,
                             const meta::Caller& caller) {
  auto node = record(ino);
  if (!node) return refuse(Error::stale);
  if (const Error e = write_refusal(*node, node->size(), piece, piece_offset, length); e != Error::none) return refuse(e);
  Stamp in;
  const auto laid = [&](Ranges& ranges) {
    const AppendStamps at = ranges.append_stamps(group, _stamp);
    in = at.group;
    return ranges.append(piece, piece_offset, length, at.group, at.stamp);
  };
  // The one refusal left: punched ranges past the size leave no room before the largest file's end.
  if (!append_content(*node, group, laid)) return refuse(Error::file_too_big);
  return Reply<Appended>::success(Appended{put_written(*node, piece, caller), in});
}

Attr Edit::put_written(FileRecord& node, const data::PieceRef& piece, const meta::Caller& caller) {
  Attr attr = attr_of(node);
  meta::apply_write(attr, caller, _stamp.time);
  // The set-id bits a write clears are the attributes' (M.24).
  if ((attr.mode & meta::mode_bits) != node.mode) node.attr_stamp = _stamp;
  take_attr(node, attr);
  data_changed(node, _stamp);
  put_record(node);
  if (std::find(_introduced.begin(), _introduced.end(), piece.object) == _introduced.end()) _introduced.push_back(piece.object);
  return attr_of(node);
}

Reply<Attr> Edit::punch(meta::InodeRef ino, uint64_t offset, uint64_t length, const meta::Caller&) {
  auto node = record(ino);
  if (!node) return refuse(Error::stale);
  if (node->type == Type::directory) return refuse(Error::is_directory);
  if (node->type != Type::regular) return refuse(Error::invalid);
  if (length == 0 || offset > data::max_file_size || length > data::max_file_size - offset) return refuse(Error::invalid);
  const auto punched = [&](Ranges& ranges) {
    ranges.punch(offset, length, _stamp);
    return true;
  };
  if (!change_content(*node, offset, offset + length, punched)) return refuse(Error::again);
  node->mtime = node->ctime = _stamp.time;
  data_changed(*node, _stamp);
  put_record(*node);
  return Reply<Attr>::success(attr_of(*node));
}

}  // namespace ath::merged
