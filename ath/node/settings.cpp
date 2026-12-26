//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "ath/node/settings.h"

#include <cctype>
#include <limits>
#include <memory>
#include <string>
#include <utility>

#include "ath/merged/format.h"
#include "ath/node/making.h"
#include "dannan/supervise/node_program.h"

namespace ath::node {

namespace config = dannan::config;
using Kind = config::Setting::Kind;

namespace {

// The flag and the variable made from the key, by Dannan's docs/config.md rule.
config::Setting setting(std::string key, Kind kind, std::string what) {
  std::string flag = "--";
  std::string variable = std::string(settings_prefix) + "_";
  for (const char c : key) {
    flag += (c == '.' || c == '_') ? '-' : c;
    variable += (c == '.' || c == '-') ? '_' : static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  }
  return {std::move(key), kind, std::move(flag), std::move(variable), std::move(what)};
}

constexpr int64_t blocking_threads_max = 64;

}  // namespace

void add_settings(config::Reader& reader) {
  for (auto s : {
           setting("volume.name", Kind::value, "the volume's name: 1 to 63 of a-z, 0-9 and '-'; this or volume.id is required"),
           setting("volume.id", Kind::value, "the volume's identity, 32 hex digits; it chooses the volume whatever its name"),
           setting("mount.path", Kind::value, "where the volume is mounted; default /srv/ath/<volume.name>, or its identity where no name is given"),
           setting("storage.extent_size", Kind::value, "the largest piece and the store's extent size, a power of two from 4096 to 67108864; default 1048576"),
           setting("storage.data.path", Kind::value, "the store's DATA directory, where file pieces live"),
           setting("storage.data.limit", Kind::value, "the most bytes the DATA directory holds"),
           setting("storage.data.reserve_free", Kind::value, "free bytes the DATA directory's filesystem keeps"),
           setting("storage.metadata.path", Kind::value, "where the store keeps metadata; default metadata-objects in the store's state"),
           setting("storage.metadata.limit", Kind::value, "the most bytes of metadata the node holds; default 4294967296"),
           setting("storage.metadata.reserve_free", Kind::value, "free bytes the metadata's filesystem keeps; default 268435456"),
           setting("storage.metadata.warn_files", Kind::value, "warn when metadata has room for about fewer files than this; default 1000000, 0 never"),
           setting("storage.blocking_threads", Kind::value, "threads for the store's blocking calls, 1 to 64; default 4"),
       })
    reader.settings.push_back(std::move(s));
}

config::Reader program_reader(const config::Environment& environment) {
  config::Reader reader;
  dannan::supervise::add_program_settings(reader, std::string(settings_prefix));
  add_settings(reader);
  reader.config_variable = std::string(settings_prefix) + "_CONFIG";
  reader.default_path = default_config;
  reader.environment = &environment;
  return reader;
}

void require_node(const config::Settings& settings, const dannan::NodeConfig& node) {
  if (node.state_path.empty()) throw config::ConfigError("cluster.state is required: the node's state directory");
  if (!settings.find("cluster.key")) throw config::ConfigError("cluster.key is required: the store's key is derived from it");
}

VolumeSettings volume_settings(const config::Settings& settings) {
  VolumeSettings out;
  const auto name = settings.text("volume.name");
  const auto id = settings.text("volume.id");
  if (!name && !id) throw config::ConfigError("volume.name or volume.id is required: the volume this node holds");
  if (name) {
    if (!valid_volume_name(*name)) throw settings.refuse("volume.name", "1 to 63 of a-z, 0-9 and '-', not starting or ending with '-'");
    out.name = *name;
  }
  if (id) {
    out.id = volume::VolumeId::parse(*id);
    if (!out.id) throw settings.refuse("volume.id", "an identity of 32 hex digits, as ath volume create prints it");
  }

  if (const auto size = settings.number("storage.extent_size", 0, std::numeric_limits<int64_t>::max())) {
    if (merged::volume_fault(merged::Volume{static_cast<uint64_t>(*size)}))
      throw settings.refuse("storage.extent_size",
                            "a power of two from " + std::to_string(merged::volume_extent_min) + " to " + std::to_string(merged::volume_extent_max));
    out.extent_size = static_cast<uint64_t>(*size);
  }

  if (const auto mount = settings.path_of("mount.path"))
    out.mount = *mount;
  else
    out.mount = std::filesystem::path(mount_root) / (name ? out.name : dagda::domain::to_string(*out.id));

  if (const auto threads = settings.number("storage.blocking_threads", 1, blocking_threads_max)) out.blocking_threads = static_cast<size_t>(*threads);
  if (const auto files = settings.number("storage.metadata.warn_files", 0, metadata_warn_files_max)) out.metadata_warn_files = static_cast<uint64_t>(*files);
  return out;
}

std::shared_ptr<const dagda::domain::StorageKey> storage_key(const dannan::NodeConfig& node) {
  if (!node.key) throw config::ConfigError("a cluster key is required: the store's key is derived from it");
  return std::make_shared<const dagda::domain::StorageKey>(node.key->derive(dagda::domain::storage_key_label_v2, 32));
}

dagda::NodeOptions store_options(const config::Settings& settings, const dannan::NodeConfig& node, const VolumeSettings& volume) {
  require_node(settings, node);
  dagda::NodeOptions out;
  out.state = node.state_path / "dagda";
  out.heads = true;
  constexpr int64_t most = std::numeric_limits<int64_t>::max();
  const auto path = settings.path_of("storage.data.path");
  const auto limit = settings.number("storage.data.limit", 1, most);
  const auto reserve = settings.number("storage.data.reserve_free", 0, most);
  if (!path) throw config::ConfigError("storage.data.path is required: file pieces live in the store's DATA directory");
  if (!limit) throw config::ConfigError("storage.data.limit is required with storage.data.path");
  out.pool.backends.push_back({*path, static_cast<uint64_t>(*limit), static_cast<uint64_t>(reserve.value_or(0))});
  if (const auto metadata = settings.path_of("storage.metadata.path")) out.control.path = *metadata;
  if (const auto bytes = settings.number("storage.metadata.limit", 1, most)) out.control.limit = static_cast<uint64_t>(*bytes);
  if (const auto bytes = settings.number("storage.metadata.reserve_free", 0, most)) out.control.reserve_free = static_cast<uint64_t>(*bytes);
  // M.26: one extent size, the volume's, for the store, the server and repair.
  const auto extent = static_cast<size_t>(volume.extent_size);
  out.store.extent_size = extent;
  out.server.extent_size = extent;
  out.repair.extent_size = extent;
  return out;
}

}  // namespace ath::node
