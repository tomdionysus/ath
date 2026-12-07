//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "ath/meta/namespace.h"

#include <algorithm>
#include <utility>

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
  }
  return "unknown";
}

Error check_name(const std::string& name) noexcept {
  if (name.size() > name_max) return Error::name_too_long;
  if (name.empty() || name == "." || name == "..") return Error::invalid;
  if (name.find('/') != std::string::npos || name.find('\0') != std::string::npos) return Error::invalid;
  return Error::none;
}

namespace {

constexpr uint64_t dot_cookie = 1;
constexpr uint64_t dotdot_cookie = 2;

bool starts_with(const std::string& s, const char* prefix) { return s.rfind(prefix, 0) == 0; }

}  // namespace

Namespace::Namespace(const dannan::contract::WallClock& wall, Root root) : _wall(wall) {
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

bool Namespace::may_remove(const Node& dir, const Node& victim, const Caller& caller) {
  if ((dir.attr.mode & mode_sticky) == 0) return true;
  return caller.privileged() || caller.uid == victim.attr.uid || caller.uid == dir.attr.uid;
}

bool Namespace::may_write(const Attr& attr, const Caller& caller) {
  if (caller.privileged()) return true;
  if (caller.uid == attr.uid) return (attr.mode & 0200) != 0;
  if (caller.in_group(attr.gid)) return (attr.mode & 0020) != 0;
  return (attr.mode & 0002) != 0;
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

Error Namespace::xattr_allowed(const Node& node, const std::string& name, const Caller& caller) {
  if (name.empty() || name.size() > xattr_name_max) return Error::range;
  if (starts_with(name, "user.")) {
    if (name.size() == 5) return Error::invalid;
    if (node.attr.type != Type::regular && node.attr.type != Type::directory) return Error::not_permitted;
    return Error::none;
  }
  if (starts_with(name, "trusted.")) {
    if (name.size() == 8) return Error::invalid;
    return caller.privileged() ? Error::none : Error::not_permitted;
  }
  if (starts_with(name, "security.")) return name.size() == 9 ? Error::invalid : Error::none;
  if (name == "system.posix_acl_access" || name == "system.posix_acl_default") return Error::none;
  return Error::not_supported;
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
  if (const Error e = check_name(name); e != Error::none) return refuse(e);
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
    page.entries.push_back(DirEntry{"..", attr_of(*find(dir.parent)), dotdot_cookie});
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
  if (const Error e = check_name(name); e != Error::none) return refuse(e);
  Node& dir = *find(parent);
  if (dir.links == 0) return refuse(Error::no_entry);
  if (dir.names.count(name) != 0) return refuse(Error::exists);
  if (made.type == Type::symlink) {
    if (made.target.empty()) return refuse(Error::no_entry);
    if (made.target.size() > symlink_max) return refuse(Error::name_too_long);
  }
  if (made.type == Type::directory && 2 + dir.subdirs + 1 > link_max) return refuse(Error::too_many_links);

  Node node;
  node.attr.ino = _next_ino++;
  node.attr.type = made.type;
  node.attr.mode = made.type == Type::symlink ? 0777 : (made.mode & mode_bits);
  node.attr.uid = caller.uid;
  node.attr.gid = caller.gid;
  // K.2: a set-group-ID parent gives its group, and a new directory its S_ISGID.
  if ((dir.attr.mode & mode_sgid) != 0) {
    node.attr.gid = dir.attr.gid;
    if (made.type == Type::directory) node.attr.mode |= mode_sgid;
  } else if (made.type == Type::directory) {
    node.attr.mode &= ~mode_sgid;
  }
  if (made.type == Type::char_device || made.type == Type::block_device) node.attr.rdev = made.rdev;
  const int64_t t = now();
  node.attr.atime = node.attr.mtime = node.attr.ctime = t;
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
  if (const Error e = check_name(name); e != Error::none) return refuse(e);
  if (node->attr.type == Type::directory) return refuse(Error::not_permitted);
  Node& dir = *find(parent);
  if (dir.links == 0) return refuse(Error::no_entry);
  if (dir.names.count(name) != 0) return refuse(Error::exists);
  // A file whose last name has gone is not given another (Linux's choice).
  if (node->links == 0) return refuse(Error::no_entry);
  if (node->links + 1 > link_max) return refuse(Error::too_many_links);
  const int64_t t = now();
  ++node->links;
  node->attr.ctime = t;
  add_entry(dir, name, ino);
  dir.attr.mtime = dir.attr.ctime = t;
  return Reply<Attr>::success(attr_of(*node));
}

Reply<> Namespace::unlink(Ino parent, const std::string& name, const Caller& caller) {
  if (const Error e = directory(parent); e != Error::none) return refuse(e);
  if (const Error e = check_name(name); e != Error::none) return refuse(e);
  Node& dir = *find(parent);
  const auto it = dir.names.find(name);
  if (it == dir.names.end()) return refuse(Error::no_entry);
  const Ino ino = it->second.ino;
  Node& node = *find(ino);
  if (node.attr.type == Type::directory) return refuse(Error::is_directory);
  if (!may_remove(dir, node, caller)) return refuse(Error::not_permitted);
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
  if (const Error e = check_name(name); e != Error::none) return refuse(e);
  Node& dir = *find(parent);
  const auto it = dir.names.find(name);
  if (it == dir.names.end()) return refuse(Error::no_entry);
  const Ino ino = it->second.ino;
  Node& node = *find(ino);
  if (node.attr.type != Type::directory) return refuse(Error::not_directory);
  if (!node.names.empty()) return refuse(Error::not_empty);
  if (!may_remove(dir, node, caller)) return refuse(Error::not_permitted);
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
  if (const Error e = check_name(name); e != Error::none) return refuse(e);
  if (const Error e = check_name(new_name); e != Error::none) return refuse(e);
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
  if (!may_remove(from, moved, caller)) return refuse(Error::not_permitted);
  if (replacing && !may_remove(to, *find(dst), caller)) return refuse(Error::not_permitted);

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
      if (2 + gains.subdirs + 1 > link_max) return refuse(Error::too_many_links);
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
    if (!replaces_dir && 2 + to.subdirs + 1 > link_max) return refuse(Error::too_many_links);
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
  Attr& attr = node->attr;
  const bool privileged = caller.privileged();
  const bool owner = caller.uid == attr.uid;

  // Every check first: a refused setattr changes nothing.
  if (set.mode && !owner && !privileged) return refuse(Error::not_permitted);
  if (set.uid && *set.uid != attr.uid && !privileged) return refuse(Error::not_permitted);
  if (set.gid && *set.gid != attr.gid && !privileged && !(owner && caller.in_group(*set.gid))) return refuse(Error::not_permitted);
  if (set.size) {
    if (attr.type == Type::directory) return refuse(Error::is_directory);
    if (attr.type != Type::regular) return refuse(Error::invalid);
    if (*set.size > data::max_file_size) return refuse(Error::file_too_big);
  }
  const bool times = set.atime.kind != TimeSet::Kind::omit || set.mtime.kind != TimeSet::Kind::omit;
  if (times && !owner && !privileged) {
    const bool given = set.atime.kind == TimeSet::Kind::given || set.mtime.kind == TimeSet::Kind::given;
    if (given) return refuse(Error::not_permitted);
    if (!may_write(attr, caller)) return refuse(Error::access);
  }

  const int64_t t = now();
  const bool any = set.mode || set.uid || set.gid || set.size || times;
  if (set.size && *set.size != node->extents.size()) {
    node->extents.truncate(*set.size);
    attr.mtime = t;
  }
  if (set.mode) {
    attr.mode = *set.mode & mode_bits;
    if (!privileged && !caller.in_group(attr.gid)) attr.mode &= ~mode_sgid;
  }
  if (set.uid || set.gid) {
    if (set.uid) attr.uid = *set.uid;
    if (set.gid) attr.gid = *set.gid;
    if (!privileged && attr.type != Type::directory) {
      attr.mode &= ~mode_suid;
      if ((attr.mode & mode_group_exec) != 0) attr.mode &= ~mode_sgid;
    }
  }
  if (set.atime.kind != TimeSet::Kind::omit) attr.atime = set.atime.kind == TimeSet::Kind::now ? t : set.atime.ns;
  if (set.mtime.kind != TimeSet::Kind::omit) attr.mtime = set.mtime.kind == TimeSet::Kind::now ? t : set.mtime.ns;
  if (any) attr.ctime = t;
  return Reply<Attr>::success(attr_of(*node));
}

Reply<Bytes> Namespace::getxattr(Ino ino, const std::string& name, const Caller& caller) const {
  const Node* node = find(ino);
  if (node == nullptr) return refuse(Error::stale);
  if (const Error e = xattr_allowed(*node, name, caller); e != Error::none) return refuse(e == Error::not_permitted ? Error::no_data : e);
  const auto it = node->xattrs.find(name);
  if (it == node->xattrs.end()) return refuse(Error::no_data);
  return Reply<Bytes>::success(it->second);
}

Reply<std::vector<std::string>> Namespace::listxattr(Ino ino, const Caller& caller) const {
  const Node* node = find(ino);
  if (node == nullptr) return refuse(Error::stale);
  std::vector<std::string> names;
  for (const auto& [name, value] : node->xattrs) {
    if (xattr_allowed(*node, name, caller) == Error::none) names.push_back(name);
  }
  return Reply<std::vector<std::string>>::success(std::move(names));
}

Reply<> Namespace::setxattr(Ino ino, const std::string& name, const Bytes& value, XattrFlag flag, const Caller& caller) {
  Node* node = find(ino);
  if (node == nullptr) return refuse(Error::stale);
  if (const Error e = xattr_allowed(*node, name, caller); e != Error::none) return refuse(e);
  if (value.size() > xattr_value_max) return refuse(Error::too_big);
  const bool present = node->xattrs.count(name) != 0;
  if (flag == XattrFlag::create && present) return refuse(Error::exists);
  if (flag == XattrFlag::replace && !present) return refuse(Error::no_data);
  node->xattrs[name] = value;
  node->attr.ctime = now();
  return Reply<>::success();
}

Reply<> Namespace::removexattr(Ino ino, const std::string& name, const Caller& caller) {
  Node* node = find(ino);
  if (node == nullptr) return refuse(Error::stale);
  if (const Error e = xattr_allowed(*node, name, caller); e != Error::none) return refuse(e);
  if (node->xattrs.erase(name) == 0) return refuse(Error::no_data);
  node->attr.ctime = now();
  return Reply<>::success();
}

Reply<data::ExtentMap> Namespace::extents(Ino ino) const {
  const Node* node = find(ino);
  if (node == nullptr) return refuse(Error::stale);
  if (node->attr.type == Type::directory) return refuse(Error::is_directory);
  if (node->attr.type != Type::regular) return refuse(Error::invalid);
  return Reply<data::ExtentMap>::success(node->extents);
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
  const int64_t t = now();
  node->attr.mtime = node->attr.ctime = t;
  // D.5: a write by an unprivileged caller clears the set-ID bits.
  if (!caller.privileged()) node->attr.mode &= ~(mode_suid | mode_sgid);
  return Reply<Attr>::success(attr_of(*node));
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
  for (const auto& [ino, node] : _nodes) {
    for (const auto& extent : node.extents.extents()) usage.bytes += extent.length;
  }
  return usage;
}

}  // namespace ath::meta
