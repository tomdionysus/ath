//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "ath/meta/acl.h"

#include <algorithm>

namespace ath::meta {

namespace {

constexpr uint32_t acl_version = 2;
constexpr size_t header_size = 4;
constexpr size_t entry_size = 8;
constexpr uint16_t rwx = 7;

uint32_t read_le(std::span<const uint8_t> from, size_t at, size_t width) {
  uint32_t value = 0;
  for (size_t i = 0; i < width; ++i) value |= uint32_t{from[at + i]} << (8 * i);
  return value;
}

void write_le(Bytes& to, size_t at, size_t width, uint32_t value) {
  for (size_t i = 0; i < width; ++i) to[at + i] = static_cast<uint8_t>(value >> (8 * i));
}

// The entries' tags in their one order, with what must be there: the kernel's posix_acl_valid.
bool well_formed(const std::vector<Acl::Entry>& entries) {
  using Tag = Acl::Tag;
  enum class Next { owner, users, groups, other, nothing } next = Next::owner;
  bool named = false;
  for (const auto& entry : entries) {
    if (entry.perm > rwx) return false;
    switch (entry.tag) {
      case Tag::owner:
        if (next != Next::owner) return false;
        next = Next::users;
        break;
      case Tag::user:
        if (next != Next::users || entry.id == Acl::no_id) return false;
        named = true;
        break;
      case Tag::group:
        if (next != Next::users) return false;
        next = Next::groups;
        break;
      case Tag::named_group:
        if (next != Next::groups || entry.id == Acl::no_id) return false;
        named = true;
        break;
      case Tag::mask:
        if (next != Next::groups) return false;
        next = Next::other;
        break;
      case Tag::other:
        if (next != Next::other && (next != Next::groups || named)) return false;
        next = Next::nothing;
        break;
      default:
        return false;
    }
  }
  return next == Next::nothing;
}

}  // namespace

bool is_acl_name(const std::string& name) noexcept { return name == acl_access_name || name == acl_default_name; }

std::optional<Acl> Acl::decode(std::span<const uint8_t> value) {
  if (value.size() < header_size || (value.size() - header_size) % entry_size != 0) return std::nullopt;
  if (read_le(value, 0, 4) != acl_version) return std::nullopt;
  Acl acl;
  acl._entries.resize((value.size() - header_size) / entry_size);
  size_t at = header_size;
  for (auto& entry : acl._entries) {
    entry.tag = static_cast<Tag>(read_le(value, at, 2));
    entry.perm = static_cast<uint16_t>(read_le(value, at + 2, 2));
    if (entry.tag == Tag::user || entry.tag == Tag::named_group) entry.id = read_le(value, at + 4, 4);
    at += entry_size;
  }
  if (!acl.empty() && !well_formed(acl._entries)) return std::nullopt;
  return acl;
}

Bytes Acl::encode() const {
  Bytes out(header_size + _entries.size() * entry_size);
  write_le(out, 0, 4, acl_version);
  size_t at = header_size;
  for (const auto& entry : _entries) {
    write_le(out, at, 2, static_cast<uint32_t>(entry.tag));
    write_le(out, at + 2, 2, entry.perm);
    write_le(out, at + 4, 4, entry.id);
    at += entry_size;
  }
  return out;
}

uint32_t Acl::mode() const noexcept {
  uint32_t owner = 0;
  uint32_t group = 0;
  uint32_t other = 0;
  for (const auto& entry : _entries) {
    if (entry.tag == Tag::owner) owner = entry.perm;
    // The mask comes after the group's entry, and stands for it.
    if (entry.tag == Tag::group || entry.tag == Tag::mask) group = entry.perm;
    if (entry.tag == Tag::other) other = entry.perm;
  }
  return (owner << 6) | (group << 3) | other;
}

void Acl::set_mode(uint32_t mode) noexcept {
  for (auto& entry : _entries) {
    if (entry.tag == Tag::owner) entry.perm = static_cast<uint16_t>((mode >> 6) & rwx);
    if (entry.tag == Tag::other) entry.perm = static_cast<uint16_t>(mode & rwx);
  }
  if (Entry* group = group_class(); group != nullptr) group->perm = static_cast<uint16_t>((mode >> 3) & rwx);
}

bool Acl::allows(const Attr& attr, const Caller& caller, uint16_t want) const noexcept {
  uint16_t mask = rwx;
  for (const auto& entry : _entries) {
    if (entry.tag == Tag::mask) mask = entry.perm;
  }
  const auto gives = [want](int perm) { return (perm & want) == want; };
  bool in_a_group = false;
  for (const auto& entry : _entries) {
    switch (entry.tag) {
      case Tag::owner:
        if (caller.uid == attr.uid) return gives(entry.perm);
        break;
      case Tag::user:
        if (caller.uid == entry.id) return gives(entry.perm & mask);
        break;
      case Tag::group:
      case Tag::named_group:
        if (!caller.in_group(entry.tag == Tag::group ? attr.gid : entry.id)) break;
        in_a_group = true;
        if (gives(entry.perm & mask)) return true;
        break;
      case Tag::mask:
        break;
      case Tag::other:
        return !in_a_group && gives(entry.perm);
    }
  }
  return false;
}

Acl::Entry* Acl::group_class() noexcept {
  Entry* found = nullptr;
  for (auto& entry : _entries) {
    if (entry.tag == Tag::group || entry.tag == Tag::mask) found = &entry;
  }
  return found;
}

InheritedAcls inherit_acls(Attr& made, uint32_t umask, const std::optional<Bytes>& parent_default) {
  InheritedAcls out;
  if (made.type == Type::symlink) return out;
  auto acl = parent_default ? Acl::decode(*parent_default) : std::nullopt;
  if (!acl || acl->empty()) {
    made.mode &= ~(umask & 0777);
    return out;
  }
  if (made.type == Type::directory) out.defaults = acl->encode();
  const uint32_t allowed = made.mode & acl->mode();
  made.mode = (made.mode & ~uint32_t{0777}) | (allowed & 0777);
  acl->set_mode(made.mode);
  if (!acl->only_mode()) out.access = acl->encode();
  return out;
}

Error set_acl(Attr& attr, const std::string& name, const Bytes& value, const Caller& caller, std::optional<Bytes>& kept) {
  const auto acl = Acl::decode(value);
  if (!acl) return Error::invalid;
  const bool access = name == acl_access_name;
  if (!access && attr.type != Type::directory && !acl->empty()) return Error::access;
  if (const Error e = remove_acl_refusal(attr, caller); e != Error::none) return e;
  kept.reset();
  if (acl->empty()) return Error::none;
  if (access) {
    attr.mode = (attr.mode & ~uint32_t{0777}) | acl->mode();
    if (!caller.privileged() && !caller.in_group(attr.gid)) attr.mode &= ~mode_sgid;
    if (acl->only_mode()) return Error::none;
  }
  kept = acl->encode();
  return Error::none;
}

Error remove_acl_refusal(const Attr& attr, const Caller& caller) noexcept {
  return caller.uid == attr.uid || caller.privileged() ? Error::none : Error::not_permitted;
}

std::optional<Bytes> acl_after_chmod(const std::optional<Bytes>& access, uint32_t mode) {
  if (!access) return std::nullopt;
  auto acl = Acl::decode(*access);
  if (!acl || acl->empty()) return std::nullopt;
  acl->set_mode(mode);
  return acl->encode();
}

bool may_write(const Attr& attr, const std::optional<Bytes>& access, const Caller& caller) {
  if (caller.privileged()) return true;
  if (access) {
    const auto acl = Acl::decode(*access);
    return acl && acl->allows(attr, caller, 2);
  }
  if (caller.uid == attr.uid) return (attr.mode & 0200) != 0;
  if (caller.in_group(attr.gid)) return (attr.mode & 0020) != 0;
  return (attr.mode & 0002) != 0;
}

}  // namespace ath::meta
