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

uint64_t stored_bytes(const data::ExtentMap& extents) {
  uint64_t stored = 0;
  for (const auto& extent : extents.extents()) stored += extent.length;
  return stored;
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

Edit::Edit(const Tree& tree, std::optional<ObjectId> root, const dagda::heads::TreeNodeStore& store, Stamp stamp, uint16_t prefix, uint64_t counter)
    : _tree(tree), _root(std::move(root)), _store(store), _stamp(stamp), _prefix(prefix), _counter(counter) {}

Attr Edit::attr_of(const FileRecord& record) {
  Attr attr;
  attr.ino = record.ino;
  attr.type = record.type;
  attr.mode = record.mode;
  attr.uid = record.uid;
  attr.gid = record.gid;
  attr.rdev = record.rdev;
  attr.mtime = record.mtime;
  attr.atime = record.mtime;
  attr.ctime = record.ctime;
  switch (record.type) {
    case Type::directory:
      attr.nlink = 2 + record.subdirs;
      attr.size = record.entries;
      break;
    case Type::regular:
      attr.nlink = 1;
      attr.size = record.extents.size();
      attr.blocks = (stored_bytes(record.extents) + 511) / 512;
      break;
    case Type::symlink:
      attr.nlink = 1;
      attr.size = record.target.size();
      break;
    default:
      attr.nlink = 1;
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

std::optional<FileRecord> Edit::record(Ino ino) const {
  auto found = item(file_key(ino), true);
  if (!found) return std::nullopt;
  auto* file = std::get_if<FileRecord>(&*found);
  if (file == nullptr) throw dannan::net::DecodeError("merged edit: a file key holding something else");
  return std::move(*file);
}

std::optional<Ino> Edit::named(Ino parent, const std::string& name) const {
  const auto found = item(name_key(parent, name), false);
  if (!found) return std::nullopt;
  const auto* link = std::get_if<NameLink>(&*found);
  if (link == nullptr) throw dannan::net::DecodeError("merged edit: a name key holding something else");
  return link->ino;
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

Error Edit::directory(Ino ino) const {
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

Reply<Attr> Edit::getattr(Ino ino) const {
  const auto node = record(ino);
  if (!node) return refuse(Error::stale);
  return Reply<Attr>::success(attr_of(*node));
}

Reply<Attr> Edit::lookup(Ino parent, const std::string& name) const {
  if (const Error e = directory(parent); e != Error::none) return refuse(e);
  if (const Error e = meta::check_name(name); e != Error::none) return refuse(e);
  const auto ino = named(parent, name);
  if (!ino) return refuse(Error::no_entry);
  const auto node = record(*ino);
  if (!node) throw dannan::net::DecodeError("merged edit: a name naming no file");
  return Reply<Attr>::success(attr_of(*node));
}

Reply<meta::DirPage> Edit::readdir(Ino dir_ino, uint64_t after, size_t max) const {
  const auto dir = record(dir_ino);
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
    const auto ino = listed_ino(key);
    if (!ino) throw dannan::net::DecodeError("merged edit: a listing key that is not one");
    const auto node = record(*ino);
    if (!node) throw dannan::net::DecodeError("merged edit: a listing naming no file");
    page.entries.push_back(meta::DirEntry{node->name, attr_of(*node), *ino + cookie_offset});
    ++listed;
  }
  page.end = tree_end && keys.size() <= room;
  return Reply<meta::DirPage>::success(std::move(page));
}

Reply<std::string> Edit::readlink(Ino ino) const {
  const auto node = record(ino);
  if (!node) return refuse(Error::stale);
  if (node->type != Type::symlink) return refuse(Error::invalid);
  return Reply<std::string>::success(node->target);
}

Reply<Bytes> Edit::getxattr(Ino ino, const std::string& name, const meta::Caller& caller) const {
  const auto node = record(ino);
  if (!node) return refuse(Error::stale);
  if (const Error e = meta::xattr_allowed(node->type, name, caller); e != Error::none) return refuse(e == Error::not_permitted ? Error::no_data : e);
  const auto it = node->xattrs.find(name);
  if (it == node->xattrs.end()) return refuse(Error::no_data);
  return Reply<Bytes>::success(it->second);
}

Reply<std::vector<std::string>> Edit::listxattr(Ino ino, const meta::Caller& caller) const {
  const auto node = record(ino);
  if (!node) return refuse(Error::stale);
  std::vector<std::string> names;
  for (const auto& [name, value] : node->xattrs) {
    if (meta::xattr_allowed(node->type, name, caller) == Error::none) names.push_back(name);
  }
  return Reply<std::vector<std::string>>::success(std::move(names));
}

Reply<data::ExtentMap> Edit::extents(Ino ino) const {
  const auto node = record(ino);
  if (!node) return refuse(Error::stale);
  if (node->type == Type::directory) return refuse(Error::is_directory);
  if (node->type != Type::regular) return refuse(Error::invalid);
  return Reply<data::ExtentMap>::success(node->extents);
}

meta::StatFs Edit::statfs() const {
  meta::StatFs usage;
  const std::string prefix = file_key(0).substr(0, 1);
  const auto count = [&](const Item& value) {
    const auto* file = std::get_if<FileRecord>(&value);
    if (file == nullptr) return;
    ++usage.inodes;
    usage.bytes += stored_bytes(file->extents);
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
  erase(file_key(gone.ino));
  erase(name_key(gone.parent, gone.name));
  erase(listing_key(gone.parent, gone.ino));
  FileRecord last = gone;
  last.ctime = _stamp.time;
  _removed.push_back(std::move(last));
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
  node.name_stamp = node.content_stamp = _stamp;
  put_record(node);
  return Reply<Attr>::success(attr_of(node));
}

Reply<Attr> Edit::make(Ino parent, const std::string& name, const meta::NewNode& made, const meta::Caller& caller) {
  const auto dir = record(parent);
  if (!dir) return refuse(Error::stale);
  if (dir->type != Type::directory) return refuse(Error::not_directory);
  if (const Error e = meta::check_name(name); e != Error::none) return refuse(e);
  if (named(parent, name)) return refuse(Error::exists);
  if (const Error e = meta::make_refusal(made); e != Error::none) return refuse(e);
  if (made.type == Type::directory && 2 + dir->subdirs + 1 > meta::link_max) return refuse(Error::too_many_links);
  // A node without a prefix is not a founding node, and numbers no file (decision 29).
  if (_prefix == 0) return refuse(Error::read_only);
  // The prefix's numbers are spent: the highest are kept clear so a listing cookie, the number and
  // 2, cannot wrap.
  if (_counter >= ino_counter_max - cookie_offset) return refuse(Error::no_space);

  const Ino ino = make_ino(_prefix, _counter + 1);
  const Attr attr = meta::made_attr(attr_of(*dir), made, caller, ino, _stamp.time);
  FileRecord node;
  node.ino = ino;
  node.type = made.type;
  node.rdev = attr.rdev;
  take_attr(node, attr);
  node.parent = parent;
  node.name = name;
  node.name_stamp = node.content_stamp = _stamp;
  if (made.type == Type::symlink) node.target = made.target;

  ++_counter;
  put_record(node);
  put(name_key(parent, name), NameLink{ino});
  put(listing_key(parent, ino), Listed{});
  touch_directory(parent, 1, made.type == Type::directory ? 1 : 0);
  return Reply<Attr>::success(attr_of(node));
}

Reply<Attr> Edit::link(Ino ino, Ino parent, const std::string& name, const meta::Caller&) {
  if (!record(ino)) return refuse(Error::stale);
  if (const Error e = directory(parent); e != Error::none) return refuse(e);
  if (const Error e = meta::check_name(name); e != Error::none) return refuse(e);
  // M.14: a file has one name.
  return refuse(Error::not_permitted);
}

Reply<> Edit::unlink(Ino parent, const std::string& name, const meta::Caller& caller) {
  const auto dir = record(parent);
  if (!dir) return refuse(Error::stale);
  if (dir->type != Type::directory) return refuse(Error::not_directory);
  if (const Error e = meta::check_name(name); e != Error::none) return refuse(e);
  const auto ino = named(parent, name);
  if (!ino) return refuse(Error::no_entry);
  const auto node = record(*ino);
  if (!node) throw dannan::net::DecodeError("merged edit: a name naming no file");
  if (node->type == Type::directory) return refuse(Error::is_directory);
  if (!meta::may_remove(attr_of(*dir), attr_of(*node), caller)) return refuse(Error::not_permitted);
  remove_file(*node);
  touch_directory(parent, -1, 0);
  return Reply<>::success();
}

Reply<> Edit::rmdir(Ino parent, const std::string& name, const meta::Caller& caller) {
  const auto dir = record(parent);
  if (!dir) return refuse(Error::stale);
  if (dir->type != Type::directory) return refuse(Error::not_directory);
  if (const Error e = meta::check_name(name); e != Error::none) return refuse(e);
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

Reply<> Edit::rename(Ino parent, const std::string& name, Ino new_parent, const std::string& new_name, meta::RenameFlag flag, const meta::Caller& caller) {
  using meta::RenameFlag;
  if (flag == RenameFlag::whiteout) return refuse(Error::invalid);
  const auto from = record(parent);
  if (!from) return refuse(Error::stale);
  if (from->type != Type::directory) return refuse(Error::not_directory);
  const auto to = record(new_parent);
  if (!to) return refuse(Error::stale);
  if (to->type != Type::directory) return refuse(Error::not_directory);
  if (const Error e = meta::check_name(name); e != Error::none) return refuse(e);
  if (const Error e = meta::check_name(new_name); e != Error::none) return refuse(e);
  const auto src = named(parent, name);
  if (!src) return refuse(Error::no_entry);
  const auto dst = named(new_parent, new_name);
  const bool replacing = dst.has_value();

  if (flag == RenameFlag::exchange && !replacing) return refuse(Error::no_entry);
  if (flag == RenameFlag::noreplace && replacing) return refuse(Error::exists);
  // R.2: both names already name the one file, which with one name each is one name.
  if (replacing && *dst == *src) return Reply<>::success();
  auto moved = record(*src);
  if (!moved) throw dannan::net::DecodeError("merged edit: a name naming no file");
  std::optional<FileRecord> other;
  if (replacing) {
    other = record(*dst);
    if (!other) throw dannan::net::DecodeError("merged edit: a name naming no file");
  }
  if (!meta::may_remove(attr_of(*from), attr_of(*moved), caller)) return refuse(Error::not_permitted);
  if (replacing && !meta::may_remove(attr_of(*to), attr_of(*other), caller)) return refuse(Error::not_permitted);

  const bool src_dir = moved->type == Type::directory;
  const bool across = parent != new_parent;

  if (flag == RenameFlag::exchange) {
    const bool dst_dir = other->type == Type::directory;
    // R.4, both ways: neither directory may land in or below itself.
    if (src_dir && across && within(*src, new_parent)) return refuse(Error::invalid);
    if (dst_dir && across && within(*dst, parent)) return refuse(Error::invalid);
    int64_t to_subdirs = 0;
    if (across && src_dir != dst_dir) {
      const FileRecord& gains = src_dir ? *to : *from;
      if (2 + gains.subdirs + 1 > meta::link_max) return refuse(Error::too_many_links);
      to_subdirs = src_dir ? 1 : -1;
    }
    // Each takes the other's name; a listing entry follows its file.
    put(name_key(parent, name), NameLink{*dst});
    put(name_key(new_parent, new_name), NameLink{*src});
    if (across) {
      erase(listing_key(parent, *src));
      erase(listing_key(new_parent, *dst));
      put(listing_key(parent, *dst), Listed{});
      put(listing_key(new_parent, *src), Listed{});
    }
    moved->parent = new_parent;
    moved->name = new_name;
    other->parent = parent;
    other->name = name;
    for (FileRecord* node : {&*moved, &*other}) {
      node->name_stamp = _stamp;
      node->ctime = _stamp.time;
      put_record(*node);
    }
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
    if (within(*src, new_parent)) return refuse(Error::invalid);
    if (!replaces_dir && 2 + to->subdirs + 1 > meta::link_max) return refuse(Error::too_many_links);
  }

  if (replacing) {
    remove_file(*other);
    touch_directory(new_parent, -1, replaces_dir ? -1 : 0);
  }
  erase(name_key(parent, name));
  erase(listing_key(parent, *src));
  put(name_key(new_parent, new_name), NameLink{*src});
  put(listing_key(new_parent, *src), Listed{});
  moved->parent = new_parent;
  moved->name = new_name;
  moved->name_stamp = _stamp;
  moved->ctime = _stamp.time;
  put_record(*moved);
  const int64_t subdirs = src_dir && across ? 1 : 0;
  touch_directory(parent, -1, -subdirs);
  touch_directory(new_parent, 1, subdirs);
  return Reply<>::success();
}

Reply<Attr> Edit::setattr(Ino ino, const meta::SetAttr& set, const meta::Caller& caller) {
  auto node = record(ino);
  if (!node) return refuse(Error::stale);
  Attr attr = attr_of(*node);
  // Every check first: a refused setattr changes nothing.
  if (const Error e = meta::setattr_refusal(attr, set, caller); e != Error::none) return refuse(e);
  const bool times = set.atime.kind != meta::TimeSet::Kind::omit || set.mtime.kind != meta::TimeSet::Kind::omit;
  if (!set.mode && !set.uid && !set.gid && !set.size && !times) return Reply<Attr>::success(attr);
  const bool size_changed = set.size && *set.size != node->extents.size();
  if (size_changed && !node->extents.truncate(*set.size)) return refuse(Error::file_too_big);
  meta::apply_setattr(attr, set, caller, size_changed, _stamp.time);
  take_attr(*node, attr);
  node->content_stamp = _stamp;
  put_record(*node);
  return Reply<Attr>::success(attr_of(*node));
}

Reply<> Edit::setxattr(Ino ino, const std::string& name, const Bytes& value, meta::XattrFlag flag, const meta::Caller& caller) {
  auto node = record(ino);
  if (!node) return refuse(Error::stale);
  if (const Error e = meta::xattr_allowed(node->type, name, caller); e != Error::none) return refuse(e);
  const auto present = node->xattrs.find(name);
  if (const Error e = meta::xattr_set_refusal(present != node->xattrs.end(), value.size(), flag); e != Error::none) return refuse(e);
  // The file's attribute block (format.h's bounds): full is no_space.
  size_t bytes = name.size() + value.size();
  for (const auto& [kept, kept_value] : node->xattrs) {
    if (kept != name) bytes += kept.size() + kept_value.size();
  }
  const size_t count = node->xattrs.size() + (present == node->xattrs.end() ? 1 : 0);
  if (count > xattr_count_max || bytes > xattr_bytes_max) return refuse(Error::no_space);
  node->xattrs[name] = value;
  node->ctime = _stamp.time;
  node->content_stamp = _stamp;
  put_record(*node);
  return Reply<>::success();
}

Reply<> Edit::removexattr(Ino ino, const std::string& name, const meta::Caller& caller) {
  auto node = record(ino);
  if (!node) return refuse(Error::stale);
  if (const Error e = meta::xattr_allowed(node->type, name, caller); e != Error::none) return refuse(e);
  if (node->xattrs.erase(name) == 0) return refuse(Error::no_data);
  node->ctime = _stamp.time;
  node->content_stamp = _stamp;
  put_record(*node);
  return Reply<>::success();
}

Reply<Attr> Edit::write(Ino ino, uint64_t offset, const data::PieceRef& piece, uint64_t piece_offset, uint64_t length, const meta::Caller& caller) {
  auto node = record(ino);
  if (!node) return refuse(Error::stale);
  if (node->type == Type::directory) return refuse(Error::is_directory);
  if (node->type != Type::regular) return refuse(Error::invalid);
  if (length == 0) return refuse(Error::invalid);
  if (offset > data::max_file_size || length > data::max_file_size - offset) return refuse(Error::file_too_big);
  if (piece_offset > piece.size || length > piece.size - piece_offset) return refuse(Error::invalid);
  if (piece.object.size() != object_id_size || piece.name.size() != data::piece_name_size) return refuse(Error::invalid);
  if (!node->extents.write(offset, piece, piece_offset, length)) return refuse(Error::again);
  Attr attr = attr_of(*node);
  meta::apply_write(attr, caller, _stamp.time);
  take_attr(*node, attr);
  node->content_stamp = _stamp;
  put_record(*node);
  if (std::find(_introduced.begin(), _introduced.end(), piece.object) == _introduced.end()) _introduced.push_back(piece.object);
  return Reply<Attr>::success(attr_of(*node));
}

Reply<Attr> Edit::punch(Ino ino, uint64_t offset, uint64_t length, const meta::Caller&) {
  auto node = record(ino);
  if (!node) return refuse(Error::stale);
  if (node->type == Type::directory) return refuse(Error::is_directory);
  if (node->type != Type::regular) return refuse(Error::invalid);
  if (length == 0 || offset > data::max_file_size || length > data::max_file_size - offset) return refuse(Error::invalid);
  if (!node->extents.punch(offset, length)) return refuse(Error::again);
  node->mtime = node->ctime = _stamp.time;
  node->content_stamp = _stamp;
  put_record(*node);
  return Reply<Attr>::success(attr_of(*node));
}

}  // namespace ath::merged
