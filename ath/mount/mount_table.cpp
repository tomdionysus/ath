//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "ath/mount/mount_table.h"

#include <algorithm>
#include <utility>
#include <vector>

namespace ath::mount {

namespace {

bool octal(char c) noexcept { return c >= '0' && c <= '7'; }

// A decimal number of at most nine digits, so it fits; none for anything else.
std::optional<uint32_t> number_of(std::string_view text) {
  if (text.empty() || text.size() > 9) return std::nullopt;
  uint32_t value = 0;
  for (const char c : text) {
    if (c < '0' || c > '9') return std::nullopt;
    value = value * 10 + static_cast<uint32_t>(c - '0');
  }
  return value;
}

// The fields of one line, split on spaces.
std::vector<std::string_view> fields_of(std::string_view line) {
  std::vector<std::string_view> out;
  size_t at = 0;
  while (at < line.size()) {
    const size_t end = std::min(line.find(' ', at), line.size());
    if (end > at) out.push_back(line.substr(at, end - at));
    at = end + 1;
  }
  return out;
}

// The device is the third field and the mount point the fifth; optional fields may follow the options, the sixth.
constexpr size_t device_field = 2;
constexpr size_t point_field = 4;
constexpr size_t first_optional_field = 6;

}  // namespace

std::string unescape_mount_field(std::string_view field) {
  std::string out;
  out.reserve(field.size());
  for (size_t i = 0; i < field.size(); ++i) {
    if (field[i] == '\\' && i + 3 < field.size() && octal(field[i + 1]) && octal(field[i + 2]) && octal(field[i + 3])) {
      const int value = (field[i + 1] - '0') * 64 + (field[i + 2] - '0') * 8 + (field[i + 3] - '0');
      if (value <= 0xff) {
        out.push_back(static_cast<char>(value));
        i += 3;
        continue;
      }
    }
    out.push_back(field[i]);
  }
  return out;
}

std::vector<MountEntry> mounts_at(std::string_view table, std::string_view path) {
  std::vector<MountEntry> out;
  size_t at = 0;
  while (at < table.size()) {
    const size_t end = std::min(table.find('\n', at), table.size());
    const auto fields = fields_of(table.substr(at, end - at));
    at = end + 1;
    // The separator follows the options and any optional fields, and the type follows it.
    size_t separator = 0;
    for (size_t i = first_optional_field; i < fields.size(); ++i) {
      if (fields[i] == "-") {
        separator = i;
        break;
      }
    }
    if (separator == 0 || separator + 1 >= fields.size()) continue;
    const std::string_view device = fields[device_field];
    const size_t colon = device.find(':');
    if (colon == std::string_view::npos) continue;
    const auto major = number_of(device.substr(0, colon));
    const auto minor = number_of(device.substr(colon + 1));
    if (!major || !minor) continue;
    if (unescape_mount_field(fields[point_field]) != path) continue;
    out.push_back(MountEntry{unescape_mount_field(fields[separator + 1]), *major, *minor});
  }
  return out;
}

std::optional<MountEntry> topmost_mount(std::string_view table, std::string_view path) {
  auto all = mounts_at(table, path);
  if (all.empty()) return std::nullopt;
  return std::move(all.back());
}

MountState mount_state(std::string_view table, std::string_view path, std::string_view type) {
  const auto top = topmost_mount(table, path);
  if (!top) return MountState::missing;
  return top->type == type ? MountState::ours : MountState::other;
}

}  // namespace ath::mount
