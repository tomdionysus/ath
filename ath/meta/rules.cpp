//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "ath/meta/rules.h"

#include <limits>

#include "ath/meta/acl.h"

namespace ath::meta {

namespace {

bool starts_with(const std::string& s, const char* prefix) { return s.rfind(prefix, 0) == 0; }

}  // namespace

std::optional<std::string> limits_fault(const Limits& limits) {
  if (limits.name_max < name_max_least || limits.name_max > name_max) return "a name limit outside 14 to 255";
  if (limits.symlink_max < symlink_max_least || limits.symlink_max > symlink_max) return "a link target limit outside 255 to 4,095";
  if (limits.xattr_value_max < xattr_value_max_least || limits.xattr_value_max > xattr_value_max) return "an attribute value limit outside 1 to 65,536";
  if (limits.link_max < link_max_least) return "a link count limit under 8";
  return std::nullopt;
}

Error check_name(const std::string& name, const Limits& limits) noexcept {
  if (name.size() > limits.name_max) return Error::name_too_long;
  if (name.empty() || name == "." || name == "..") return Error::invalid;
  if (name.find('/') != std::string::npos || name.find('\0') != std::string::npos) return Error::invalid;
  return Error::none;
}

bool may_remove(const Attr& dir, const Attr& victim, const Caller& caller) noexcept {
  if ((dir.mode & mode_sticky) == 0) return true;
  return caller.privileged() || caller.uid == victim.uid || caller.uid == dir.uid;
}

Error xattr_allowed(Type type, const std::string& name, const Caller& caller) noexcept {
  if (name.empty() || name.size() > xattr_name_max) return Error::range;
  // A listing separates names by NUL, so none holds one.
  if (name.find('\0') != std::string::npos) return Error::invalid;
  if (starts_with(name, "user.")) {
    if (name.size() == 5) return Error::invalid;
    if (type != Type::regular && type != Type::directory) return Error::not_permitted;
    return Error::none;
  }
  if (starts_with(name, "trusted.")) {
    if (name.size() == 8) return Error::invalid;
    return caller.privileged() ? Error::none : Error::not_permitted;
  }
  if (starts_with(name, "security.")) return name.size() == 9 ? Error::invalid : Error::none;
  if (is_acl_name(name) && type != Type::symlink) return Error::none;
  return Error::not_supported;
}

Error xattr_set_refusal(bool present, size_t value_size, XattrFlag flag, const Limits& limits) noexcept {
  if (value_size > limits.xattr_value_max) return Error::too_big;
  if (flag == XattrFlag::create && present) return Error::exists;
  if (flag == XattrFlag::replace && !present) return Error::no_data;
  return Error::none;
}

Error make_refusal(const NewNode& node, const Limits& limits) noexcept {
  if (node.type == Type::symlink) {
    if (node.target.empty()) return Error::no_entry;
    if (node.target.size() > limits.symlink_max) return Error::name_too_long;
  }
  return Error::none;
}

Attr made_attr(const Attr& dir, const NewNode& node, const Caller& caller, Ino ino, int64_t now) {
  Attr attr;
  attr.ino = ino;
  attr.type = node.type;
  attr.mode = node.type == Type::symlink ? 0777 : (node.mode & mode_bits);
  attr.uid = caller.uid;
  attr.gid = caller.gid;
  // K.2: a set-group-ID parent gives its group, and a new directory its S_ISGID.
  if ((dir.mode & mode_sgid) != 0) {
    attr.gid = dir.gid;
    if (node.type == Type::directory) attr.mode |= mode_sgid;
  } else if (node.type == Type::directory) {
    attr.mode &= ~mode_sgid;
  }
  if (node.type == Type::char_device || node.type == Type::block_device) attr.rdev = node.rdev;
  attr.atime = attr.mtime = attr.ctime = now;
  return attr;
}

Error setattr_refusal(const Attr& attr, const std::optional<Bytes>& access, const SetAttr& set, const Caller& caller) {
  const bool privileged = caller.privileged();
  const bool owner = caller.uid == attr.uid;
  if (set.mode && !owner && !privileged) return Error::not_permitted;
  if (set.uid && *set.uid != attr.uid && !privileged) return Error::not_permitted;
  if (set.gid && *set.gid != attr.gid && !privileged && !(owner && caller.in_group(*set.gid))) return Error::not_permitted;
  if (set.size) {
    if (attr.type == Type::directory) return Error::is_directory;
    if (attr.type != Type::regular) return Error::invalid;
    if (*set.size > data::max_file_size) return Error::file_too_big;
  }
  const bool times = set.atime.kind != TimeSet::Kind::omit || set.mtime.kind != TimeSet::Kind::omit;
  if (times && !owner && !privileged) {
    const bool given = set.atime.kind == TimeSet::Kind::given || set.mtime.kind == TimeSet::Kind::given;
    if (given) return Error::not_permitted;
    if (!may_write(attr, access, caller)) return Error::access;
  }
  return Error::none;
}

void apply_setattr(Attr& attr, const SetAttr& set, const Caller& caller, bool size_changed, int64_t now) noexcept {
  const bool privileged = caller.privileged();
  const bool times = set.atime.kind != TimeSet::Kind::omit || set.mtime.kind != TimeSet::Kind::omit;
  if (size_changed) attr.mtime = now;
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
  if (set.atime.kind != TimeSet::Kind::omit) attr.atime = set.atime.kind == TimeSet::Kind::now ? now : set.atime.ns;
  if (set.mtime.kind != TimeSet::Kind::omit) attr.mtime = set.mtime.kind == TimeSet::Kind::now ? now : set.mtime.ns;
  if (set.mode || set.uid || set.gid || set.size || times) attr.ctime = now;
}

bool read_moves_atime(const Attr& attr, int64_t now) noexcept {
  constexpr int64_t day = int64_t{24} * 60 * 60 * 1'000'000'000;
  if (attr.atime <= attr.mtime || attr.atime <= attr.ctime) return true;
  // A caller may set any atime, so neither side may overflow.
  return now >= std::numeric_limits<int64_t>::min() + day && attr.atime <= now - day;
}

void apply_write(Attr& attr, const Caller& caller, int64_t now) noexcept {
  attr.mtime = attr.ctime = now;
  if (!caller.privileged()) attr.mode &= ~(mode_suid | mode_sgid);
}

}  // namespace ath::meta
