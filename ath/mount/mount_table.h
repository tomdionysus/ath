//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// The mount table as Linux gives it in /proc/self/mountinfo (proc(5)): what is mounted at a path. The
// FUSE adapter reads it before mounting, to recover a stale mount of its own and refuse to cover anyone
// else's, and whenever the table changes, to see its mount lost. The text is read as untrusted: a line
// not of the form is skipped, and the reader bounds the text.
//
// A line is `id parent major:minor root mount-point options [optional fields...] - type source
// super-options`, each field with space, tab, newline and backslash escaped as three octal digits.
// Mounts stacked at one path are listed bottom first, so the topmost is the last line naming it.

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ath::mount {

enum class MountState : uint8_t {
  // Nothing is mounted at the path.
  missing,
  // The topmost mount at the path is of the filesystem type asked for.
  ours,
  // The topmost mount at the path is another filesystem.
  other,
};

// One mount at a path.
struct MountEntry {
  // The filesystem type, unescaped: "fuse.ath", "ext4".
  std::string type;
  // The device of its superblock, as major:minor gives it.
  uint32_t major = 0;
  uint32_t minor = 0;

  bool operator==(const MountEntry&) const = default;
};

// Every mount at `path` in `table`, bottom first.
std::vector<MountEntry> mounts_at(std::string_view table, std::string_view path);
// The topmost mount at `path` in `table`, or none when nothing is mounted there.
std::optional<MountEntry> topmost_mount(std::string_view table, std::string_view path);
// The state of `path` in `table`, where Ath's mounts have filesystem type `type` ("fuse.ath").
MountState mount_state(std::string_view table, std::string_view path, std::string_view type);

// A field with its octal escapes undone; a backslash not followed by three octal digits naming a byte
// is kept as it is.
std::string unescape_mount_field(std::string_view field);

}  // namespace ath::mount
