//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// The operation rules of docs/operations.md that judge one inode's attributes against a caller,
// written once for every engine: the in-memory namespace (ath/meta/namespace.h) and the merged
// engine's edit (ath/merged/edit.h) both decide by these. What a rule needs of the namespace around
// the inode (whether a name exists, a directory is empty, a move lands below itself) stays with the
// engine, which holds that state.
//
// Plain code: no I/O, no clock. A time is passed in. Thread-safe: nothing is kept.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

#include "ath/meta/ports.h"

namespace ath::meta {

// M.26: why `limits` cannot be a filesystem's (a limit outside its least and most), or nothing.
std::optional<std::string> limits_fault(const Limits& limits);

// C.1: ok, name_too_long past the filesystem's name limit, invalid when empty, ".", "..", or
// holding '/' or NUL.
Error check_name(const std::string& name, const Limits& limits) noexcept;

// K.8, R.9: whether `caller` may take `victim`'s name out of the directory `dir`, by the sticky bit.
bool may_remove(const Attr& dir, const Attr& victim, const Caller& caller) noexcept;

// X.1, X.2: whether the extended attribute `name` may be had on a file of `type` by `caller`.
Error xattr_allowed(Type type, const std::string& name, const Caller& caller) noexcept;

// X.3 and the value bound: the refusal of a set, given whether the attribute is present.
Error xattr_set_refusal(bool present, size_t value_size, XattrFlag flag, const Limits& limits) noexcept;

// K.4, K.6: what is to be made, apart from its name and its parent: a symbolic link's target.
Error make_refusal(const NewNode& node, const Limits& limits) noexcept;

// K.2, K.6: the attributes of an inode `node` makes under the directory `dir`, by `caller`, at
// `now`. nlink, size and blocks are the engine's.
Attr made_attr(const Attr& dir, const NewNode& node, const Caller& caller, Ino ino, int64_t now);

// T.2 to T.5: the refusal of `set` on `attr` by `caller`, before anything changes. `access` is the
// access ACL stored, which T.5's "now" times ask for write permission: every other check of
// permission is the kernel's (C.4).
Error setattr_refusal(const Attr& attr, const std::optional<Bytes>& access, const SetAttr& set, const Caller& caller);

// T.2 to T.5, once setattr_refusal has passed: the mode, owner and times `set` gives, and ctime.
// The size is the engine's; `size_changed` says whether it moved, which sets mtime.
void apply_setattr(Attr& attr, const SetAttr& set, const Caller& caller, bool size_changed, int64_t now) noexcept;

// T.6: whether a read at `now` moves the atime.
bool read_moves_atime(const Attr& attr, int64_t now) noexcept;

// D.5: a write by an unprivileged caller clears the set-ID bits; mtime and ctime are `now`.
void apply_write(Attr& attr, const Caller& caller, int64_t now) noexcept;

}  // namespace ath::meta
