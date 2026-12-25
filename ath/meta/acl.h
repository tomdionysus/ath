//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// POSIX access control lists, as docs/operations.md's K.3, T.5, X.6 and X.7 have them, written once
// for every engine. An ACL is kept in its extended attribute's own form, the kernel's: a version, then
// entries of a tag, a permission and an id, all little endian. The kernel checks access by it (C.4);
// what is here keeps the ACL and the mode saying the same, and gives a parent's default ACL to what is
// made in it.
//
// A value comes from outside the process, so decode takes only what the kernel's own check does.
//
// Plain code: no I/O, no clock. Thread-safe: nothing is kept.

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "ath/meta/ports.h"

namespace ath::meta {

inline constexpr const char* acl_access_name = "system.posix_acl_access";
inline constexpr const char* acl_default_name = "system.posix_acl_default";

// Whether the extended attribute `name` holds an ACL.
bool is_acl_name(const std::string& name) noexcept;

class Acl {
 public:
  enum class Tag : uint16_t { owner = 0x01, user = 0x02, group = 0x04, named_group = 0x08, mask = 0x10, other = 0x20 };
  // The id is a named user's or group's, and no_id for the rest.
  static constexpr uint32_t no_id = 0xffffffff;
  struct Entry {
    Tag tag = Tag::owner;
    uint16_t perm = 0;
    uint32_t id = no_id;

    bool operator==(const Entry&) const = default;
  };

  // Nothing if malformed: entries out of the order of their tags, not exactly one each of owner,
  // group and other, no mask beside a named entry, a permission past rwx, a named entry without an
  // id. A value with no entries is an empty ACL.
  static std::optional<Acl> decode(std::span<const uint8_t> value);
  Bytes encode() const;

  bool empty() const noexcept { return _entries.empty(); }
  // Whether it says no more than a mode does.
  bool only_mode() const noexcept { return _entries.size() <= 3; }
  const std::vector<Entry>& entries() const noexcept { return _entries; }

  // The nine permission bits it gives a mode, and the entries a mode's nine bits give it (X.6).
  uint32_t mode() const noexcept;
  void set_mode(uint32_t mode) noexcept;

  // Whether `caller`, not privileged, may have all of `want` (rwx bits) of an inode of `attr`'s owner
  // and group.
  bool allows(const Attr& attr, const Caller& caller, uint16_t want) const noexcept;

 private:
  // The entry that stands for the mode's group bits: the mask, or the group's where there is none.
  Entry* group_class() noexcept;

  std::vector<Entry> _entries;
};

// What a new inode keeps of its parent's default ACL.
struct InheritedAcls {
  std::optional<Bytes> access;
  std::optional<Bytes> defaults;
};
// K.3: gives `made` its mode, and says the ACLs it is made with. `parent_default` is the parent's
// attribute as stored; one that cannot be read counts as none.
InheritedAcls inherit_acls(Attr& made, uint32_t umask, const std::optional<Bytes>& parent_default);

// X.7: setting the ACL attribute `name` to `value` by `caller`: the refusal, or none with the mode in
// `attr` as the ACL gives it and in `kept` what to store, where nothing means to store none.
Error set_acl(Attr& attr, const std::string& name, const Bytes& value, const Caller& caller, std::optional<Bytes>& kept);

// X.7: whether `caller` may remove an ACL of `attr`'s.
Error remove_acl_refusal(const Attr& attr, const Caller& caller) noexcept;

// X.6: the access ACL to store once the mode is `mode`; nothing when what is stored stays, as one
// that cannot be read does.
std::optional<Bytes> acl_after_chmod(const std::optional<Bytes>& access, uint32_t mode);

// T.5: whether `caller` may write, by the access ACL stored or the mode where there is none. An ACL
// that cannot be read lets no unprivileged caller write.
bool may_write(const Attr& attr, const std::optional<Bytes>& access, const Caller& caller);

}  // namespace ath::meta
