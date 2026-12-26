//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "ath/meta/namespace.h"

#include <algorithm>
#include <utility>

#include "ath/meta/acl.h"

namespace ath::meta {

const char* error_name(Error error) noexcept {
  switch (error) {
    case Error::none:
      return "none";
    case Error::no_entry:
      return "no_entry";
    case Error::exists:
      return "exists";
    case Error::not_directory:
      return "not_directory";
    case Error::is_directory:
      return "is_directory";
    case Error::not_empty:
      return "not_empty";
    case Error::invalid:
      return "invalid";
    case Error::too_many_links:
      return "too_many_links";
    case Error::name_too_long:
      return "name_too_long";
    case Error::no_data:
      return "no_data";
    case Error::range:
      return "range";
    case Error::too_big:
      return "too_big";
    case Error::file_too_big:
      return "file_too_big";
    case Error::stale:
      return "stale";
    case Error::not_permitted:
      return "not_permitted";
    case Error::access:
      return "access";
    case Error::busy:
      return "busy";
    case Error::not_supported:
      return "not_supported";
    case Error::cross_device:
      return "cross_device";
    case Error::no_space:
      return "no_space";
    case Error::quota:
      return "quota";
    case Error::read_only:
      return "read_only";
    case Error::again:
      return "again";
    case Error::too_many_files:
      return "too_many_files";
    case Error::bad_handle:
      return "bad_handle";
    case Error::io:
      return "io";
    case Error::no_address:
      return "no_address";
  }
  return "unknown";
}

namespace {

constexpr uint64_t dot_cookie = 1;
constexpr uint64_t dotdot_cookie = 2;

}  // namespace

Namespace::Namespace(const dannan::contract::WallClock& wall, Root root, Limits limits) : _wall(wall), _limits(limits) {
  Node node;
  node.attr.ino = root_ino;
  node.attr.type = Type::directory;
  node.attr.mode = root.mode & mode_bits;
  node.attr.uid = root.uid;
  node.attr.gid = root.gid;
  const int64_t t = now();
  node.attr.atime = node.attr.mtime = node.attr.ctime = t;
  node.links = 1;
  node.parent = root_ino;
  _nodes.emplace(root_ino, std::move(node));
}

int64_t Namespace::now() const { return static_cast<int64_t>(_wall.unix_us()) * 1000; }

Namespace::Node* Namespace::find(Ino ino) {
  const auto it = _nodes.find(ino);
  return it == _nodes.end() ? nullptr : &it->second;
}

const Namespace::Node* Namespace::find(Ino ino) const {
  const auto it = _nodes.find(ino);
  return it == _nodes.end() ? nullptr : &it->second;
}

Attr Namespace::attr_of(const Node& node) const {
  Attr attr = node.attr;
  attr.generation = generation;
  switch (attr.type) {
    case Type::directory:
      attr.nlink = node.links == 0 ? 0 : 2 + node.subdirs;
      attr.size = node.names.size();
      break;
    case Type::regular: {
      attr.nlink = node.links;
      attr.size = node.extents.size();
      uint64_t stored = 0;
      for (const auto& extent : node.extents.extents()) stored += extent.length;
      attr.blocks = (stored + 511) / 512;
      break;
    }
    case Type::symlink:
      attr.nlink = node.links;
      attr.size = node.target.size();
      break;
    default:
      attr.nlink = node.links;
      break;
  }
  return attr;
}

Error Namespace::directory(Ino ino) const {
  const Node* node = find(ino);
  if (node == nullptr) return Error::stale;
  if (node->attr.type != Type::directory) return Error::not_directory;
  return Error::none;
}

bool Namespace::within(Ino ancestor, Ino dir) const {
  // Parents form a tree rooted at the root, whose parent is itself; the walk is bounded by depth.
  Ino at = dir;
  for (;;) {
    if (at == ancestor) return true;
    if (at == root_ino) return false;
    const Node* node = find(at);
    if (node == nullptr) return false;
    at = node->parent;
  }
}

void Namespace::add_entry(Node& dir, const std::string& name, Ino ino) {
  const uint64_t cookie = dir.next_cookie++;
  dir.names[name] = Entry{ino, cookie};
  dir.by_cookie[cookie] = name;
}

void Namespace::drop_entry(Node& dir, const std::string& name) {
  const auto it = dir.names.find(name);
  if (it == dir.names.end()) return;
  dir.by_cookie.erase(it->second.cookie);
  dir.names.erase(it);
}

void Namespace::settle(Ino ino) {
  if (ino == root_ino) return;
  const auto it = _nodes.find(ino);
  if (it == _nodes.end()) return;
  // Freed from the namespace only: its pieces are Dagda's to collect (decision 24).
  if (it->second.links == 0 && it->second.holds.empty()) _nodes.erase(it);
}

Reply<Attr> Namespace::getattr(Ino ino) const {
  const Node* node = find(ino);
  if (node == nullptr) return refuse(Error::stale);
  return Reply<Attr>::success(attr_of(*node));
}

Reply<Attr> Namespace::lookup(Ino parent, const std::string& name) const {
  if (const Error e = directory(parent); e != Error::none) return refuse(e);
  if (const Error e = check_name(name, _limits); e != Error::none) return refuse(e);
  const Node& dir = *find(parent);
  const auto it = dir.names.find(name);
  if (it == dir.names.end()) return refuse(Error::no_entry);
  return Reply<Attr>::success(attr_of(*find(it->second.ino)));
}

Reply<DirPage> Namespace::readdir(Ino dir_ino, uint64_t after, size_t max) const {
  if (const Error e = directory(dir_ino); e != Error::none) return refuse(e);
  if (max == 0) return refuse(Error::invalid);
  max = std::min(max, readdir_page_max);
  const Node& dir = *find(dir_ino);
  DirPage page;
  if (after < dot_cookie) page.entries.push_back(DirEntry{".", attr_of(dir), dot_cookie});
  if (after < dotdot_cookie && page.entries.size() < max) {
    // A removed directory lies nowhere, and the one it was in may be gone: it is its own parent.
    page.entries.push_back(DirEntry{"..", attr_of(dir.links == 0 ? dir : *find(dir.parent)), dotdot_cookie});
  }
  auto it = dir.by_cookie.upper_bound(std::max(after, dotdot_cookie));
  for (; it != dir.by_cookie.end() && page.entries.size() < max; ++it) {
    const Entry& entry = dir.names.at(it->second);
    page.entries.push_back(DirEntry{it->second, attr_of(*find(entry.ino)), entry.cookie});
  }
  page.end = it == dir.by_cookie.end();
  return Reply<DirPage>::success(std::move(page));
}

Reply<std::string> Namespace::readlink(Ino ino) const {
  const Node* node = find(ino);
  if (node == nullptr) return refuse(Error::stale);
  if (node->attr.type != Type::symlink) return refuse(Error::invalid);
  return Reply<std::string>::success(node->target);
}

Reply<Attr> Namespace::make(Ino parent, const std::string& name, const NewNode& made, const Caller& caller) {
  if (const Error e = directory(parent); e != Error::none) return refuse(e);
  if (const Error e = check_name(name, _limits); e != Error::none) return refuse(e);
  Node& dir = *find(parent);
  if (dir.links == 0) return refuse(Error::no_entry);
  if (dir.names.count(name) != 0) return refuse(Error::exists);
  if (const Error e = make_refusal(made, _limits); e != Error::none) return refuse(e);
  if (made.type == Type::directory && uint64_t{2} + dir.subdirs + 1 > _limits.link_max) return refuse(Error::too_many_links);

  const int64_t t = now();
  Node node;
  node.attr = made_attr(dir.attr, made, caller, _next_ino++, t);
  auto acls = inherit_acls(node.attr, made.umask, xattr_value(dir, acl_default_name));
  if (acls.access) node.xattrs[acl_access_name] = std::move(*acls.access);
  if (acls.defaults) node.xattrs[acl_default_name] = std::move(*acls.defaults);
  node.links = 1;
  if (made.type == Type::directory) {
    node.parent = parent;
    ++dir.subdirs;
  }
  if (made.type == Type::symlink) node.target = made.target;
  const Ino ino = node.attr.ino;
  _nodes.emplace(ino, std::move(node));
  add_entry(dir, name, ino);
  dir.attr.mtime = dir.attr.ctime = t;
  return Reply<Attr>::success(attr_of(*find(ino)));
}

Reply<Attr> Namespace::link(Ino ino, Ino parent, const std::string& name, const Caller&) {
  Node* node = find(ino);
  if (node == nullptr) return refuse(Error::stale);
  if (const Error e = directory(parent); e != Error::none) return refuse(e);
  if (const Error e = check_name(name, _limits); e != Error::none) return refuse(e);
  if (node->attr.type == Type::directory) return refuse(Error::not_permitted);
  Node& dir = *find(parent);
  if (dir.links == 0) return refuse(Error::no_entry);
  if (dir.names.count(name) != 0) return refuse(Error::exists);
  // A file whose last name has gone is not given another (Linux's choice).
  if (node->links == 0) return refuse(Error::no_entry);
  if (uint64_t{node->links} + 1 > _limits.link_max) return refuse(Error::too_many_links);
  const int64_t t = now();
  ++node->links;
  node->attr.ctime = t;
  add_entry(dir, name, ino);
  dir.attr.mtime = dir.attr.ctime = t;
  return Reply<Attr>::success(attr_of(*node));
}

Reply<> Namespace::unlink(Ino parent, const std::string& name, const Caller& caller) {
  if (const Error e = directory(parent); e != Error::none) return refuse(e);
  if (const Error e = check_name(name, _limits); e != Error::none) return refuse(e);
  Node& dir = *find(parent);
  const auto it = dir.names.find(name);
  if (it == dir.names.end()) return refuse(Error::no_entry);
  const Ino ino = it->second.ino;
  Node& node = *find(ino);
  if (node.attr.type == Type::directory) return refuse(Error::is_directory);
  if (!may_remove(dir.attr, node.attr, caller)) return refuse(Error::not_permitted);
  const int64_t t = now();
  drop_entry(dir, name);
  --node.links;
  node.attr.ctime = t;
  dir.attr.mtime = dir.attr.ctime = t;
  settle(ino);
  return Reply<>::success();
}

Reply<> Namespace::rmdir(Ino parent, const std::string& name, const Caller& caller) {
  if (const Error e = directory(parent); e != Error::none) return refuse(e);
  if (const Error e = check_name(name, _limits); e != Error::none) return refuse(e);
  Node& dir = *find(parent);
  const auto it = dir.names.find(name);
  if (it == dir.names.end()) return refuse(Error::no_entry);
  const Ino ino = it->second.ino;
  Node& node = *find(ino);
  if (node.attr.type != Type::directory) return refuse(Error::not_directory);
  if (!node.names.empty()) return refuse(Error::not_empty);
  if (!may_remove(dir.attr, node.attr, caller)) return refuse(Error::not_permitted);
  const int64_t t = now();
  drop_entry(dir, name);
  --dir.subdirs;
  node.links = 0;
  node.attr.ctime = t;
  dir.attr.mtime = dir.attr.ctime = t;
  settle(ino);
  return Reply<>::success();
}

Reply<> Namespace::rename(Ino parent, const std::string& name, Ino new_parent, const std::string& new_name, RenameFlag flag, const Caller& caller) {
  if (flag == RenameFlag::whiteout) return refuse(Error::invalid);
  if (const Error e = directory(parent); e != Error::none) return refuse(e);
  if (const Error e = directory(new_parent); e != Error::none) return refuse(e);
  if (const Error e = check_name(name, _limits); e != Error::none) return refuse(e);
  if (const Error e = check_name(new_name, _limits); e != Error::none) return refuse(e);
  Node& from = *find(parent);
  Node& to = *find(new_parent);
  const auto source = from.names.find(name);
  if (source == from.names.end()) return refuse(Error::no_entry);
  if (to.links == 0) return refuse(Error::no_entry);
  const Ino src = source->second.ino;
  Node& moved = *find(src);
  const auto target = to.names.find(new_name);
  const bool replacing = target != to.names.end();
  const Ino dst = replacing ? target->second.ino : 0;

  if (flag == RenameFlag::exchange && !replacing) return refuse(Error::no_entry);
  if (flag == RenameFlag::noreplace && replacing) return refuse(Error::exists);
  // R.2: both names already name the one inode.
  if (replacing && dst == src) return Reply<>::success();
  if (!may_remove(from.attr, moved.attr, caller)) return refuse(Error::not_permitted);
  if (replacing && !may_remove(to.attr, find(dst)->attr, caller)) return refuse(Error::not_permitted);

  const bool src_dir = moved.attr.type == Type::directory;
  const bool across = parent != new_parent;
  const int64_t t = now();

  if (flag == RenameFlag::exchange) {
    Node& other = *find(dst);
    const bool dst_dir = other.attr.type == Type::directory;
    // R.4, both ways: neither directory may land in or below itself.
    if (src_dir && across && within(src, new_parent)) return refuse(Error::invalid);
    if (dst_dir && across && within(dst, parent)) return refuse(Error::invalid);
    if (across && src_dir != dst_dir) {
      Node& gains = src_dir ? to : from;
      if (uint64_t{2} + gains.subdirs + 1 > _limits.link_max) return refuse(Error::too_many_links);
      if (src_dir) {
        --from.subdirs;
        ++to.subdirs;
      } else {
        ++from.subdirs;
        --to.subdirs;
      }
    }
    // The entries keep their cookies and swap what they name.
    source->second.ino = dst;
    target->second.ino = src;
    if (src_dir) moved.parent = new_parent;
    if (dst_dir) other.parent = parent;
    moved.attr.ctime = other.attr.ctime = t;
    from.attr.mtime = from.attr.ctime = t;
    to.attr.mtime = to.attr.ctime = t;
    return Reply<>::success();
  }

  bool replaces_dir = false;
  if (replacing) {
    const Node& old = *find(dst);
    replaces_dir = old.attr.type == Type::directory;
    if (src_dir && !replaces_dir) return refuse(Error::not_directory);
    if (!src_dir && replaces_dir) return refuse(Error::is_directory);
    if (replaces_dir && !old.names.empty()) return refuse(Error::not_empty);
  }
  if (src_dir && across) {
    if (within(src, new_parent)) return refuse(Error::invalid);
    if (!replaces_dir && uint64_t{2} + to.subdirs + 1 > _limits.link_max) return refuse(Error::too_many_links);
  }

  if (replacing) {
    Node& old = *find(dst);
    drop_entry(to, new_name);
    if (replaces_dir) {
      --to.subdirs;
      old.links = 0;
    } else {
      --old.links;
    }
    old.attr.ctime = t;
  }
  drop_entry(from, name);
  add_entry(to, new_name, src);
  if (src_dir && across) {
    --from.subdirs;
    ++to.subdirs;
    moved.parent = new_parent;
  }
  moved.attr.ctime = t;
  from.attr.mtime = from.attr.ctime = t;
  to.attr.mtime = to.attr.ctime = t;
  if (replacing) settle(dst);
  return Reply<>::success();
}

Reply<Attr> Namespace::setattr(Ino ino, const SetAttr& set, const Caller& caller) {
  Node* node = find(ino);
  if (node == nullptr) return refuse(Error::stale);
  // Every check first: a refused setattr changes nothing.
  const auto access = xattr_value(*node, acl_access_name);
  if (const Error e = setattr_refusal(node->attr, access, set, caller); e != Error::none) return refuse(e);
  const bool size_changed = set.size && *set.size != node->extents.size();
  if (size_changed) node->extents.truncate(*set.size);
  apply_setattr(node->attr, set, caller, size_changed, now());
  if (set.mode) {
    if (auto acl = acl_after_chmod(access, node->attr.mode)) node->xattrs[acl_access_name] = std::move(*acl);
  }
  return Reply<Attr>::success(attr_of(*node));
}

Reply<> Namespace::note_read(Ino ino) {
  Node* node = find(ino);
  if (node == nullptr) return refuse(Error::stale);
  const int64_t t = now();
  if (read_moves_atime(node->attr, t)) node->attr.atime = t;
  return Reply<>::success();
}

std::optional<Bytes> Namespace::xattr_value(const Node& node, const std::string& name) {
  const auto it = node.xattrs.find(name);
  return it == node.xattrs.end() ? std::nullopt : std::optional<Bytes>(it->second);
}

Reply<Bytes> Namespace::getxattr(Ino ino, const std::string& name, const Caller& caller) const {
  const Node* node = find(ino);
  if (node == nullptr) return refuse(Error::stale);
  if (const Error e = xattr_allowed(node->attr.type, name, caller); e != Error::none) return refuse(e == Error::not_permitted ? Error::no_data : e);
  const auto it = node->xattrs.find(name);
  if (it == node->xattrs.end()) return refuse(Error::no_data);
  return Reply<Bytes>::success(it->second);
}

Reply<std::vector<std::string>> Namespace::listxattr(Ino ino, const Caller& caller) const {
  const Node* node = find(ino);
  if (node == nullptr) return refuse(Error::stale);
  std::vector<std::string> names;
  size_t bytes = 0;
  for (const auto& [name, value] : node->xattrs) {
    if (xattr_allowed(node->attr.type, name, caller) != Error::none) continue;
    bytes += name.size() + 1;
    if (bytes > xattr_list_max) return refuse(Error::too_big);
    names.push_back(name);
  }
  return Reply<std::vector<std::string>>::success(std::move(names));
}

Reply<> Namespace::setxattr(Ino ino, const std::string& name, const Bytes& value, XattrFlag flag, const Caller& caller) {
  Node* node = find(ino);
  if (node == nullptr) return refuse(Error::stale);
  if (const Error e = xattr_allowed(node->attr.type, name, caller); e != Error::none) return refuse(e);
  if (const Error e = xattr_set_refusal(node->xattrs.count(name) != 0, value.size(), flag, _limits); e != Error::none) return refuse(e);
  std::optional<Bytes> kept = value;
  if (is_acl_name(name)) {
    if (const Error e = set_acl(node->attr, name, value, caller, kept); e != Error::none) return refuse(e);
  }
  if (kept) {
    node->xattrs[name] = std::move(*kept);
  } else {
    node->xattrs.erase(name);
  }
  node->attr.ctime = now();
  return Reply<>::success();
}

Reply<> Namespace::removexattr(Ino ino, const std::string& name, const Caller& caller) {
  Node* node = find(ino);
  if (node == nullptr) return refuse(Error::stale);
  if (const Error e = xattr_allowed(node->attr.type, name, caller); e != Error::none) return refuse(e);
  const bool acl = is_acl_name(name);
  if (const Error e = acl ? remove_acl_refusal(node->attr, caller) : Error::none; e != Error::none) return refuse(e);
  if (node->xattrs.erase(name) == 0) return acl ? Reply<>::success() : refuse(Error::no_data);
  node->attr.ctime = now();
  return Reply<>::success();
}

Reply<data::ExtentRange> Namespace::extents(Ino ino, uint64_t offset, uint64_t length) const {
  const Node* node = find(ino);
  if (node == nullptr) return refuse(Error::stale);
  if (node->attr.type == Type::directory) return refuse(Error::is_directory);
  if (node->attr.type != Type::regular) return refuse(Error::invalid);
  return Reply<data::ExtentRange>::success(node->extents.range(offset, std::min(length, extents_range_max)));
}

Reply<Sought> Namespace::seek(Ino ino, uint64_t offset, Seek what) const {
  const Node* node = find(ino);
  if (node == nullptr) return refuse(Error::stale);
  if (node->attr.type == Type::directory) return refuse(Error::is_directory);
  if (node->attr.type != Type::regular) return refuse(Error::invalid);
  const auto at = what == Seek::data ? node->extents.next_data(offset) : node->extents.next_hole(offset);
  if (!at) return refuse(Error::no_address);
  return Reply<Sought>::success({*at, true});
}

Reply<Attr> Namespace::write(Ino ino, uint64_t offset, const data::PieceRef& piece, uint64_t piece_offset, uint64_t length, const Caller& caller) {
  Node* node = find(ino);
  if (node == nullptr) return refuse(Error::stale);
  if (node->attr.type == Type::directory) return refuse(Error::is_directory);
  if (node->attr.type != Type::regular) return refuse(Error::invalid);
  if (length == 0) return refuse(Error::invalid);
  if (offset > data::max_file_size || length > data::max_file_size - offset) return refuse(Error::file_too_big);
  if (piece_offset > piece.size || length > piece.size - piece_offset) return refuse(Error::invalid);
  if (!node->extents.write(offset, piece, piece_offset, length)) return refuse(Error::again);
  apply_write(node->attr, caller, now());
  return Reply<Attr>::success(attr_of(*node));
}

Reply<Attr> Namespace::append(Ino ino, const data::PieceRef& piece, uint64_t piece_offset, uint64_t length, const Caller& caller) {
  const Node* node = find(ino);
  if (node == nullptr) return refuse(Error::stale);
  return write(ino, node->extents.size(), piece, piece_offset, length, caller);
}

Reply<Attr> Namespace::punch(Ino ino, uint64_t offset, uint64_t length, const Caller&) {
  Node* node = find(ino);
  if (node == nullptr) return refuse(Error::stale);
  if (node->attr.type == Type::directory) return refuse(Error::is_directory);
  if (node->attr.type != Type::regular) return refuse(Error::invalid);
  if (length == 0 || offset > data::max_file_size || length > data::max_file_size - offset) return refuse(Error::invalid);
  if (!node->extents.punch(offset, length)) return refuse(Error::again);
  const int64_t t = now();
  node->attr.mtime = node->attr.ctime = t;
  return Reply<Attr>::success(attr_of(*node));
}

Reply<> Namespace::hold(Ino ino, SessionId session) {
  Node* node = find(ino);
  if (node == nullptr) return refuse(Error::stale);
  ++node->holds[session];
  return Reply<>::success();
}

Reply<> Namespace::release(Ino ino, SessionId session) {
  Node* node = find(ino);
  if (node == nullptr) return refuse(Error::stale);
  const auto it = node->holds.find(session);
  if (it == node->holds.end()) return refuse(Error::invalid);
  if (--it->second == 0) node->holds.erase(it);
  settle(ino);
  return Reply<>::success();
}

Reply<> Namespace::end_session(SessionId session) {
  std::vector<Ino> touched;
  for (auto& [ino, node] : _nodes) {
    if (node.holds.erase(session) != 0) touched.push_back(ino);
  }
  for (const Ino ino : touched) settle(ino);
  return Reply<>::success();
}

StatFs Namespace::statfs() const {
  StatFs usage;
  usage.inodes = _nodes.size();
  usage.max_name = static_cast<uint32_t>(_limits.name_max);
  for (const auto& [ino, node] : _nodes) {
    for (const auto& extent : node.extents.extents()) usage.bytes += extent.length;
  }
  return usage;
}

}  // namespace ath::meta
