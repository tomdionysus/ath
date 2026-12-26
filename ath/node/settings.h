//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// athd's own settings. Its main is Dannan's node-program helper, which reads cluster.*, log.* and
// node.* for every node program of the stack, in the stack's pattern: defaults, the YAML file
// (--config, $ATH_CONFIG, else /etc/ath/config.yaml if it exists), secrets.yaml beside it, ATH_*
// variables, then flags. Ath adds the volume this node serves and its store. A volume is made by
// `ath volume create` (making.h), never by a setting (decision 109):
//
//   volume.name: the volume's name, 1 to 63 of a-z, 0-9 and '-', not starting or ending with '-'.
//     Looked up in the cluster's catalogue.
//   volume.id: the volume's identity, 32 hex digits, which `ath volume create` prints. It chooses the
//     volume whatever its name, so it is what tells two volumes of one name apart. One of the two is
//     required.
//   mount.path: where the volume is mounted, default /srv/ath/<volume.name>, or /srv/ath/<volume.id>
//     where no name is given.
//   storage.extent_size: the largest piece and the store's extent size, a power of two from 4 KiB to
//     64 MiB (M.26), default 1 MiB. A volume is made with its maker's, and a node set otherwise refuses it.
//   storage.data.path, storage.data.limit, storage.data.reserve_free: the node's Dagda store's DATA
//     backend, where file pieces live. Required.
//   storage.metadata.path, storage.metadata.limit, storage.metadata.reserve_free: the store's
//     metadata, Dagda's defaults unless set (metadata-objects in its state, 4 GiB, 256 MiB). Every
//     store node holds all of the volume's metadata, so the smallest limit bounds the volume.
//   storage.metadata.warn_files: warn when metadata has room for about fewer files than this
//     (metadata_room.h), 0 to 10^12, default 1,000,000; 0 never warns.
//   storage.blocking_threads: the threads the store's blocking calls run on, 1 to 64, default 4.
//
// The Dagda store's state is "dagda" under the node's state directory and its key is derived from
// the cluster key, heads on. Every refusal is a dannan::config::ConfigError naming the key, so a
// setting that cannot be used stops the start (exit 2).

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "ath/node/metadata_room.h"
#include "ath/volume/catalogue.h"
#include "dagda/domain/storage_key.h"
#include "dagda/node.h"
#include "dannan/config/config.h"
#include "dannan/node.h"

namespace ath::node {

inline constexpr std::string_view settings_prefix = "ATH";
// Read when no file is named and it exists.
inline constexpr const char* default_config = "/etc/ath/config.yaml";
// Decision 39: the first volume starts at 1 MiB pieces.
inline constexpr uint64_t default_extent_size = uint64_t{1} << 20;
// Under every mount's.
inline constexpr const char* mount_root = "/srv/ath";

struct VolumeSettings {
  // Empty where only the identity is given.
  std::string name;
  std::optional<volume::VolumeId> id;
  uint64_t extent_size = default_extent_size;
  std::filesystem::path mount;
  size_t blocking_threads = 4;
  uint64_t metadata_warn_files = default_metadata_warn_files;
};

// Adds Ath's own settings to the helper's reader.
void add_settings(dannan::config::Reader& reader);

// The reader the node-program helper reads athd's command line with: Dannan's program settings and
// Ath's, under its prefix, its variables read from `environment`, which outlives the reader.
dannan::config::Reader program_reader(const dannan::config::Environment& environment);

// Ath's rule for a node, after Dannan's: a state directory, and a cluster key, from which the
// store's key is derived.
void require_node(const dannan::config::Settings& settings, const dannan::NodeConfig& node);

// The volume's settings, checked.
VolumeSettings volume_settings(const dannan::config::Settings& settings);

// The key the node's Dagda store seals under, for the root to hand it: derived from the cluster key
// under Dagda's storage_key_label_v2. Refused as a ConfigError when `node` carries no cluster key.
std::shared_ptr<const dagda::domain::StorageKey> storage_key(const dannan::NodeConfig& node);

// The node's Dagda store, as the header says, its extent size storage.extent_size. The root adds the
// clocks, the files and the store's files, which outlive the node.
dagda::NodeOptions store_options(const dannan::config::Settings& settings, const dannan::NodeConfig& node, const VolumeSettings& volume);

}  // namespace ath::node
