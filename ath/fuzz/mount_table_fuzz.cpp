//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// The mount table (/proc/self/mountinfo) over untrusted bytes: reading it never throws, a field never
// grows when unescaped, the topmost mount is the last of those listed, and a path is ours only when
// the table, unescaped, names Ath's type at all.

#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "ath/data/ports.h"
#include "ath/mount/mount_table.h"
#include "dannan/fuzz/fuzz.h"

namespace ath::fuzz {
namespace {

void read_table(std::span<const uint8_t> input) {
  const std::string_view text(reinterpret_cast<const char*>(input.data()), input.size());
  // An escape holds no space, so the whole text unescaped holds every field unescaped.
  const std::string plain = mount::unescape_mount_field(text);
  if (plain.size() > text.size()) throw std::logic_error("a field grew when unescaped");
  for (const auto* path : {"/srv/ath/volume", "/", ""}) {
    const auto state = mount::mount_state(text, path, "fuse.ath");
    if (state == mount::MountState::ours && plain.find("fuse.ath") == std::string::npos) throw std::logic_error("ours with no type of ours");
    const auto top = mount::topmost_mount(text, path);
    if ((state == mount::MountState::missing) != !top.has_value()) throw std::logic_error("the state and the topmost mount disagree");
    const auto all = mount::mounts_at(text, path);
    if (all.empty() != !top.has_value() || (top && all.back() != *top)) throw std::logic_error("the topmost mount is not the last listed");
  }
}

data::Bytes bytes(const std::string& text) { return data::Bytes(text.begin(), text.end()); }

const dannan::fuzz::Registration mount_table("mount_table", read_table, [] {
  std::vector<data::Bytes> out;
  out.push_back(bytes(""));
  out.push_back(bytes("22 1 8:2 / / rw,relatime shared:1 - ext4 /dev/sda2 rw\n"));
  out.push_back(bytes("22 1 8:2 / / rw,relatime shared:1 - ext4 /dev/sda2 rw\n"
                      "36 22 0:42 / /srv/ath/volume rw,nosuid,nodev shared:9 - fuse.ath ath:volume rw,user_id=0,group_id=0\n"));
  out.push_back(bytes("36 22 0:42 / /srv/ath/my\\040volume rw - fuse.ath ath:volume rw\n"));
  return out;
});

}  // namespace
}  // namespace ath::fuzz
