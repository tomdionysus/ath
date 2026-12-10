//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// The mount table (ath/mount/mount_table.h), from proc(5)'s /proc/[pid]/mountinfo:
//
// - A path is ours when the topmost mount at it, the last line naming it, has Ath's type; other when
//   another filesystem is on top; missing when no line names it.
// - Optional fields may stand between the options and the separator.
// - Fields are unescaped (\040 space, \011 tab, \012 newline, \134 backslash) before they are compared.
// - A path matches exactly: a prefix, or a longer path, is not it.
// - A line not of the form, its device not major:minor among them, is skipped, never taken.
// - The topmost mount's device is given, for the FUSE connection it names.
// - Every mount at a path is listed bottom first, each with its device, so a session finds its own
//   mount under another.

#include "ath/mount/mount_table.h"

#include <gtest/gtest.h>

#include <string>

namespace ath {
namespace {

using mount::mount_state;
using mount::MountEntry;
using mount::mounts_at;
using mount::topmost_mount;
using mount::MountState;
using mount::unescape_mount_field;

const std::string kType = "fuse.ath";

std::string line(const std::string& point, const std::string& type, const std::string& optional = "shared:1") {
  return "36 35 0:42 / " + point + " rw,nosuid,nodev,relatime " + optional + " - " + type + " ath:volume rw,user_id=0,group_id=0\n";
}

TEST(MountTable, NothingMountedIsMissing) {
  const std::string table = line("/", "ext4") + line("/proc", "proc");
  EXPECT_EQ(mount_state(table, "/srv/ath/volume", kType), MountState::missing);
  EXPECT_EQ(mount_state("", "/srv/ath/volume", kType), MountState::missing);
}

TEST(MountTable, AthsTypeIsOursAndAnyOtherIsNot) {
  EXPECT_EQ(mount_state(line("/", "ext4") + line("/srv/ath/volume", kType), "/srv/ath/volume", kType), MountState::ours);
  EXPECT_EQ(mount_state(line("/srv/ath/volume", "tmpfs"), "/srv/ath/volume", kType), MountState::other);
  // Another FUSE filesystem is not Ath's.
  EXPECT_EQ(mount_state(line("/srv/ath/volume", "fuse.sshfs"), "/srv/ath/volume", kType), MountState::other);
}

TEST(MountTable, TheTopmostMountDecides) {
  const std::string under = line("/srv/ath/volume", "ext4");
  const std::string ath = line("/srv/ath/volume", kType);
  EXPECT_EQ(mount_state(under + ath, "/srv/ath/volume", kType), MountState::ours);
  EXPECT_EQ(mount_state(ath + under, "/srv/ath/volume", kType), MountState::other);
}

TEST(MountTable, OptionalFieldsMayBeNoneOrSeveral) {
  EXPECT_EQ(mount_state(line("/srv/ath/volume", kType, ""), "/srv/ath/volume", kType), MountState::ours);
  EXPECT_EQ(mount_state(line("/srv/ath/volume", kType, "shared:2 master:1 propagate_from:1"), "/srv/ath/volume", kType), MountState::ours);
}

TEST(MountTable, EscapedFieldsAreComparedUnescaped) {
  EXPECT_EQ(mount_state(line("/srv/ath/my\\040volume", kType), "/srv/ath/my volume", kType), MountState::ours);
  EXPECT_EQ(mount_state(line("/srv/ath/my\\040volume", kType), "/srv/ath/my\\040volume", kType), MountState::missing);
}

TEST(MountTable, APathMatchesExactly) {
  const std::string table = line("/srv/ath/volume", kType);
  EXPECT_EQ(mount_state(table, "/srv/ath/vol", kType), MountState::missing);
  EXPECT_EQ(mount_state(table, "/srv/ath/volume2", kType), MountState::missing);
  EXPECT_EQ(mount_state(table, "/srv/ath", kType), MountState::missing);
}

TEST(MountTable, ALineNotOfTheFormIsSkipped) {
  // No separator; a separator with no type after it; a separator among the first six fields.
  const std::string broken = "36 35 0:42 / /srv/ath/volume rw shared:1 fuse.ath ath rw\n"
                             "36 35 0:42 / /srv/ath/volume rw shared:1 -\n"
                             "36 35 - / /srv/ath/volume fuse.ath\n"
                             "/srv/ath/volume\n";
  EXPECT_EQ(mount_state(broken, "/srv/ath/volume", kType), MountState::missing);
  // A good line after them is still read, with or without a final newline.
  std::string table = broken + line("/srv/ath/volume", kType);
  table.pop_back();
  EXPECT_EQ(mount_state(table, "/srv/ath/volume", kType), MountState::ours);
}

TEST(MountTable, TheTopmostMountGivesItsDevice) {
  const std::string table = "30 1 8:2 / /srv/ath/volume rw - ext4 /dev/sda2 rw\n"
                            "36 30 0:1234 / /srv/ath/volume rw shared:9 - fuse.ath ath:volume rw\n";
  const auto top = topmost_mount(table, "/srv/ath/volume");
  ASSERT_TRUE(top.has_value());
  EXPECT_EQ(top->type, kType);
  EXPECT_EQ(top->major, 0u);
  EXPECT_EQ(top->minor, 1234u);
  EXPECT_FALSE(topmost_mount(table, "/srv/ath").has_value());
}

TEST(MountTable, ADeviceNotMajorMinorIsNotTheForm) {
  for (const std::string device : {"0", "0:", ":42", "a:42", "0:4x", "0:1234567890"}) {
    const std::string table = "36 35 " + device + " / /srv/ath/volume rw - fuse.ath ath rw\n";
    EXPECT_EQ(mount_state(table, "/srv/ath/volume", kType), MountState::missing) << device;
  }
}

TEST(MountTable, UnescapeUndoesThreeOctalDigitsNamingAByte) {
  EXPECT_EQ(unescape_mount_field("a\\040b\\011c\\012d\\134e"), std::string("a b\tc\nd\\e"));
  // Kept as they are: too few digits, a digit that is not octal, a value past a byte.
  EXPECT_EQ(unescape_mount_field("a\\04"), "a\\04");
  EXPECT_EQ(unescape_mount_field("a\\048"), "a\\048");
  EXPECT_EQ(unescape_mount_field("a\\777"), "a\\777");
  EXPECT_EQ(unescape_mount_field("\\"), "\\");
  EXPECT_EQ(unescape_mount_field(""), "");
}

TEST(MountTable, EveryMountAtAPathIsListedBottomFirst) {
  const std::string table = "40 35 0:51 / /srv/ath/volume rw shared:1 - fuse.ath ath:volume rw\n" + line("/srv", "ext4") +
                            "41 40 0:52 / /srv/ath/volume rw shared:1 - tmpfs tmpfs rw\n" + "42 41 0:53 / /srv/ath/volume rw - fuse.ath ath:volume rw\n";
  const auto all = mounts_at(table, "/srv/ath/volume");
  ASSERT_EQ(all.size(), 3u);
  EXPECT_EQ(all[0], (MountEntry{kType, 0, 51}));
  EXPECT_EQ(all[1], (MountEntry{"tmpfs", 0, 52}));
  EXPECT_EQ(all[2], (MountEntry{kType, 0, 53}));
  EXPECT_EQ(topmost_mount(table, "/srv/ath/volume"), all.back());
  EXPECT_TRUE(mounts_at(table, "/srv/ath").empty());
}

}  // namespace
}  // namespace ath
