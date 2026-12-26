//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "ath/node/making.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <utility>

namespace ath::node {

namespace config = dannan::config;

namespace {

constexpr size_t volume_name_max = 63;
// Permission bits with setuid, setgid and sticky.
constexpr uint32_t mode_bits = 07777;
constexpr uint64_t id_most = std::numeric_limits<uint32_t>::max();

// An argument with no variable.
config::Setting argument(std::string key, std::string flag, std::string what) {
  return {std::move(key), config::Setting::Kind::value, std::move(flag), "", std::move(what)};
}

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

config::Reader making_reader(const config::Environment& environment) {
  config::Reader reader;
  reader.settings = {
      argument("id", "--id", "the identity of a volume whose making was cut short, to finish it"),
      argument("name_max", "--name-max", "the longest name, bytes, 14 to 255; default 255"),
      argument("symlink_max", "--symlink-max", "the longest symbolic link target, bytes, 255 to 4095; default 4095"),
      argument("xattr_value_max", "--xattr-value-max", "the largest extended attribute value, bytes, 1 to 65536; default 65536"),
      argument("link_max", "--link-max", "the most links to one file, 8 to 4294967295; default 65000"),
      argument("root.uid", "--root-uid", "the root directory's owner; default 0"),
      argument("root.gid", "--root-gid", "the root directory's group; default 0"),
      argument("root.mode", "--root-mode", "the root directory's permission bits, octal; default 0755"),
  };
  reader.secrets_name.clear();
  reader.environment = &environment;
  return reader;
}

Making making(const config::Settings& arguments) {
  Making out;
  // The reader takes --config whatever its settings: what a file says is no part of the act.
  if (!arguments.path.empty()) throw config::ConfigError("a volume's arguments are read from the command line alone: --config is not taken");
  if (arguments.positional.size() != 1) throw config::ConfigError("one name is required: the volume to make");
  out.name = arguments.positional.front();
  if (!valid_volume_name(out.name))
    throw config::ConfigError("a volume's name is 1 to 63 of a-z, 0-9 and '-', not starting or ending with '-', not \"" + out.name + "\"");

  if (const auto id = arguments.text("id")) {
    out.id = volume::VolumeId::parse(*id);
    if (!out.id) throw arguments.refuse("id", "a volume's identity, 32 hex digits");
  }

  // M.26: each limit within its least and most, so the record is one volume_fault takes.
  if (const auto most = arguments.number("name_max", meta::name_max_least, meta::name_max)) out.limits.name_max = static_cast<size_t>(*most);
  if (const auto most = arguments.number("symlink_max", meta::symlink_max_least, meta::symlink_max)) out.limits.symlink_max = static_cast<size_t>(*most);
  if (const auto most = arguments.number("xattr_value_max", meta::xattr_value_max_least, meta::xattr_value_max))
    out.limits.xattr_value_max = static_cast<size_t>(*most);
  if (const auto most = arguments.number("link_max", meta::link_max_least, meta::link_max_most)) out.limits.link_max = static_cast<uint32_t>(*most);

  if (const auto uid = arguments.number("root.uid", 0, id_most)) out.root.uid = static_cast<uint32_t>(*uid);
  if (const auto gid = arguments.number("root.gid", 0, id_most)) out.root.gid = static_cast<uint32_t>(*gid);
  if (const auto mode = arguments.text("root.mode")) {
    const auto bits = octal_mode(*mode);
    if (!bits) throw arguments.refuse("root.mode", "octal permission bits, 0 to 7777");
    out.root.mode = *bits;
  }
  return out;
}

}  // namespace ath::node
