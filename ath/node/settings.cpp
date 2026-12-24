//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "ath/node/settings.h"

#include <algorithm>
#include <cctype>
#include <limits>
#include <memory>
#include <string>
#include <utility>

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
constexpr size_t volume_name_max = 63;
// Permission bits with setuid, setgid and sticky.
constexpr uint32_t mode_bits = 07777;
// Unix seconds that fit in an int64_t of nanoseconds.
constexpr int64_t founded_most = std::numeric_limits<int64_t>::max() / 1'000'000'000;
constexpr int64_t id_most = std::numeric_limits<uint32_t>::max();
// The settings only a founding reads, beside the founders and the time.
constexpr const char* founding_only[] = {"volume.name_max", "volume.symlink_max", "volume.xattr_value_max", "volume.link_max",
                                         "volume.root.uid", "volume.root.gid",    "volume.root.mode"};

// Octal permission bits, 1 to 5 digits, or nothing.
std::optional<uint32_t> octal_mode(const std::string& text) {
  if (text.empty() || text.size() > 5) return std::nullopt;
  uint32_t out = 0;
  for (const char c : text) {
    if (c < '0' || c > '7') return std::nullopt;
    out = out * 8 + static_cast<uint32_t>(c - '0');
  }
  if (out > mode_bits) return std::nullopt;
  return out;
}

}  // namespace

bool valid_volume_name(std::string_view name) noexcept {
  if (name.empty() || name.size() > volume_name_max || name.front() == '-' || name.back() == '-') return false;
  return std::all_of(name.begin(), name.end(), [](char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-'; });
}

void add_settings(config::Reader& reader) {
  for (auto s : {
           setting("volume.name", Kind::value, "the volume: 1 to 63 of a-z, 0-9 and '-'; its metadata is the space ath/volume/<name>"),
           setting("volume.extent_size", Kind::value, "the largest piece and the store's extent size, a power of two from 4096 to 67108864; default 1048576"),
           setting("volume.name_max", Kind::value, "the longest name, bytes, 14 to 255; default 255"),
           setting("volume.symlink_max", Kind::value, "the longest symbolic link target, bytes, 255 to 4095; default 4095"),
           setting("volume.xattr_value_max", Kind::value, "the largest extended attribute value, bytes, 1 to 65536; default 65536"),
           setting("volume.link_max", Kind::value, "the most links to one file, 8 to 4294967295; default 65000"),
           setting("volume.founders", Kind::list, "the founding nodes' node ids, 32 hex digits each; not set on a node that joins"),
           setting("volume.founded", Kind::value, "the founding time, Unix seconds, the root directory's times; set with volume.founders"),
           setting("volume.root.uid", Kind::value, "the root directory's owner at founding; default 0"),
           setting("volume.root.gid", Kind::value, "the root directory's group at founding; default 0"),
           setting("volume.root.mode", Kind::value, "the root directory's permission bits at founding, octal; default 0755"),
           setting("mount.path", Kind::value, "where the volume is mounted; default /srv/ath/<volume.name>"),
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
  if (!name) throw config::ConfigError("volume.name is required: the volume this node holds");
  if (!valid_volume_name(*name)) throw settings.refuse("volume.name", "1 to 63 of a-z, 0-9 and '-', not starting or ending with '-'");
  out.name = *name;

  if (const auto size = settings.number("volume.extent_size", 0, std::numeric_limits<int64_t>::max())) {
    if (merged::volume_fault(merged::Volume{static_cast<uint64_t>(*size)}))
      throw settings.refuse("volume.extent_size",
                            "a power of two from " + std::to_string(merged::volume_extent_min) + " to " + std::to_string(merged::volume_extent_max));
    out.extent_size = static_cast<uint64_t>(*size);
  }
  // M.26: each limit within its least and most, so the record founding writes is one volume_fault takes.
  if (const auto most = settings.number("volume.name_max", meta::name_max_least, meta::name_max)) out.limits.name_max = static_cast<size_t>(*most);
  if (const auto most = settings.number("volume.symlink_max", meta::symlink_max_least, meta::symlink_max)) out.limits.symlink_max = static_cast<size_t>(*most);
  if (const auto most = settings.number("volume.xattr_value_max", meta::xattr_value_max_least, meta::xattr_value_max))
    out.limits.xattr_value_max = static_cast<size_t>(*most);
  if (const auto most = settings.number("volume.link_max", meta::link_max_least, meta::link_max_most)) out.limits.link_max = static_cast<uint32_t>(*most);

  // Decision 81: a node told neither joins a volume others found, so what only a founding reads is refused.
  const auto founders = settings.list("volume.founders");
  const auto founded = settings.number("volume.founded", 0, founded_most);
  if (founders.empty()) {
    if (founded) throw config::ConfigError("volume.founders is required with volume.founded: the founding nodes' node ids");
    for (const char* key : founding_only) {
      if (settings.find(key)) throw settings.refuse(key, "set only with volume.founders: a node that joins takes it from the volume");
    }
  } else if (!founded) {
    throw config::ConfigError("volume.founded is required with volume.founders: the founding time, Unix seconds");
  }
  for (const auto& text : founders) {
    const auto id = dannan::identity::NodeId::parse(text);
    if (!id) throw settings.refuse("volume.founders", "node ids of 32 hex digits");
    if (std::find(out.founders.begin(), out.founders.end(), *id) != out.founders.end()) throw settings.refuse("volume.founders", "each node named once");
    out.founders.push_back(*id);
  }
  if (out.founders.size() > merged::prefix_max) throw settings.refuse("volume.founders", "at most " + std::to_string(merged::prefix_max) + " nodes");

  if (founded) out.founded_ns = static_cast<int64_t>(*founded) * 1'000'000'000;

  if (const auto uid = settings.number("volume.root.uid", 0, id_most)) out.root.uid = static_cast<uint32_t>(*uid);
  if (const auto gid = settings.number("volume.root.gid", 0, id_most)) out.root.gid = static_cast<uint32_t>(*gid);
  if (const auto mode = settings.text("volume.root.mode")) {
    const auto bits = octal_mode(*mode);
    if (!bits) throw settings.refuse("volume.root.mode", "octal permission bits, 0 to 7777");
    out.root.mode = *bits;
  }

  if (const auto mount = settings.path_of("mount.path"))
    out.mount = *mount;
  else
    out.mount = std::filesystem::path(mount_root) / out.name;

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
