//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// What a volume is made with: the arguments of `ath volume create <name>` (decision 109). They are
// written in the volume at its making and are no node's settings, so they are read from the command
// line alone, never from a file or a variable:
//
//   <name>: the volume's name, 1 to 63 of a-z, 0-9 and '-', not starting or ending with '-'.
//   --id: the identity of a volume whose making was cut short, to finish it (create.h). Absent, a volume
//     is made and its identity drawn.
//   --name-max (14 to 255, default 255), --symlink-max (255 to 4,095, default 4,095),
//     --xattr-value-max (1 to 65,536, default 65,536), --link-max (8 to 2^32 - 1, default 65,000): the
//     filesystem's limits, written in the volume's record (M.26).
//   --root-uid, --root-gid (default 0), --root-mode (octal permission bits, default 0755): the root
//     directory's owner and mode.
//
// The extent size is not among them: it is the store's, storage.extent_size, on the node that makes
// the volume (settings.h). Every refusal is a dannan::config::ConfigError naming the argument.

#include <optional>
#include <string>
#include <string_view>

#include "ath/merged/edit.h"
#include "ath/meta/ports.h"
#include "ath/volume/catalogue.h"
#include "dannan/config/config.h"

namespace ath::node {

struct Making {
  std::string name;
  // Set to finish that volume's making.
  std::optional<volume::VolumeId> id;
  meta::Limits limits;
  merged::Edit::Root root;
};

// Whether `name` is a name a volume may bear.
bool valid_volume_name(std::string_view name) noexcept;

// The reader of the act's arguments. The reader requires an environment, which outlives it, and reads
// nothing from it.
dannan::config::Reader making_reader(const dannan::config::Environment& environment);

// The arguments, checked.
Making making(const dannan::config::Settings& arguments);

}  // namespace ath::node
