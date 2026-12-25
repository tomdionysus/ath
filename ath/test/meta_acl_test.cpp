//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// POSIX ACLs (ath/meta/acl.h), from docs/operations.md's K.3, T.5, X.6 and X.7 and the kernel's
// posix_acl(5) form:
//
// - A value is taken only if well formed, and encodes back to what it was.
// - The mode and the ACL agree: the mask, where there is one, stands for the group bits.
// - Access is by the first entry that names the caller; the owner's and the others' are not masked.
// - A default ACL is inherited in place of the umask, cut to the mode asked for.
// - Setting one needs ownership, a directory for a default, and drops S_ISGID as chmod does.

#include <gtest/gtest.h>

#include <vector>

#include "ath/meta/acl.h"
#include "ath/test/acl_values.h"

namespace ath::meta {
namespace {

using test::acl_value;
using Tag = Acl::Tag;
using Entries = std::vector<Acl::Entry>;

const Caller owner{501, 20, {}};
const Caller member{502, 30, {20}};
const Caller stranger{503, 30, {}};
const Caller superuser{0, 0, {}};

Attr attr(uint32_t mode, Type type = Type::regular) {
  Attr out;
  out.ino = 9;
  out.type = type;
  out.mode = mode;
  out.uid = 501;
  out.gid = 20;
  return out;
}

const Entries base{{Tag::owner, 6}, {Tag::group, 4}, {Tag::other, 0}};
const Entries named{{Tag::owner, 7}, {Tag::user, 6, 503}, {Tag::group, 5}, {Tag::named_group, 7, 40}, {Tag::mask, 6}, {Tag::other, 1}};

TEST(Acl, AWellFormedValueIsTakenAndGivenBack) {
  for (const auto& entries : {base, named}) {
    const Bytes value = acl_value(entries);
    const auto acl = Acl::decode(value);
    ASSERT_TRUE(acl.has_value());
    EXPECT_EQ(acl->entries(), entries);
    EXPECT_EQ(acl->encode(), value);
  }
  const auto none = Acl::decode(acl_value({}));
  ASSERT_TRUE(none.has_value());
  EXPECT_TRUE(none->empty());
  // An id beside an entry that has none is not kept.
  const auto odd = Acl::decode(acl_value({{Tag::owner, 6, 5}, {Tag::group, 4, 5}, {Tag::other, 0, 5}}));
  ASSERT_TRUE(odd.has_value());
  EXPECT_EQ(odd->entries(), base);
}

TEST(Acl, AMalformedValueIsRefused) {
  const std::vector<std::pair<const char*, Entries>> bad{
      {"no owner", {{Tag::group, 4}, {Tag::other, 0}}},
      {"no group", {{Tag::owner, 4}, {Tag::other, 0}}},
      {"no other", {{Tag::owner, 4}, {Tag::group, 0}}},
      {"two owners", {{Tag::owner, 4}, {Tag::owner, 4}, {Tag::group, 4}, {Tag::other, 0}}},
      {"two masks", {{Tag::owner, 4}, {Tag::group, 4}, {Tag::mask, 4}, {Tag::mask, 4}, {Tag::other, 0}}},
      {"two others", {{Tag::owner, 4}, {Tag::group, 4}, {Tag::other, 0}, {Tag::other, 0}}},
      {"out of order", {{Tag::group, 4}, {Tag::owner, 6}, {Tag::other, 0}}},
      {"a named user after the group", {{Tag::owner, 4}, {Tag::group, 4}, {Tag::user, 4, 1}, {Tag::mask, 4}, {Tag::other, 0}}},
      {"a named user without a mask", {{Tag::owner, 4}, {Tag::user, 4, 1}, {Tag::group, 4}, {Tag::other, 0}}},
      {"a named group without a mask", {{Tag::owner, 4}, {Tag::group, 4}, {Tag::named_group, 4, 1}, {Tag::other, 0}}},
      {"a permission past rwx", {{Tag::owner, 8}, {Tag::group, 4}, {Tag::other, 0}}},
      {"a named user without an id", {{Tag::owner, 4}, {Tag::user, 4}, {Tag::group, 4}, {Tag::mask, 4}, {Tag::other, 0}}},
      {"an unknown tag", {{Tag::owner, 4}, {Tag::group, 4}, {static_cast<Tag>(0x40), 4}, {Tag::other, 0}}},
  };
  for (const auto& [what, entries] : bad) EXPECT_FALSE(Acl::decode(acl_value(entries)).has_value()) << what;

  const Bytes good = acl_value(base);
  EXPECT_FALSE(Acl::decode({}).has_value());
  EXPECT_FALSE(Acl::decode(std::span(good).first(3)).has_value());
  EXPECT_FALSE(Acl::decode(std::span(good).first(good.size() - 1)).has_value());
  Bytes other_version = good;
  other_version.at(0) = 3;
  EXPECT_FALSE(Acl::decode(other_version).has_value());
}

TEST(Acl, TheModeAndTheAclAgree) {  // X.6
  auto plain = Acl::decode(acl_value(base));
  auto masked = Acl::decode(acl_value(named));
  ASSERT_TRUE(plain && masked);
  EXPECT_TRUE(plain->only_mode());
  EXPECT_FALSE(masked->only_mode());
  EXPECT_EQ(plain->mode(), 0640u);
  EXPECT_EQ(masked->mode(), 0761u);
  plain->set_mode(04751);
  EXPECT_EQ(plain->entries(), (Entries{{Tag::owner, 7}, {Tag::group, 5}, {Tag::other, 1}}));
  masked->set_mode(0640);
  EXPECT_EQ(masked->entries(), (Entries{{Tag::owner, 6}, {Tag::user, 6, 503}, {Tag::group, 5}, {Tag::named_group, 7, 40}, {Tag::mask, 4}, {Tag::other, 0}}));
}

TEST(Acl, AccessIsByTheEntryThatNamesTheCaller) {  // X.6
  const auto acl = Acl::decode(
      acl_value({{Tag::owner, 1}, {Tag::user, 7, 503}, {Tag::user, 0, 504}, {Tag::group, 1}, {Tag::named_group, 7, 40}, {Tag::mask, 6}, {Tag::other, 7}}));
  ASSERT_TRUE(acl.has_value());
  const Attr file = attr(0167);
  // The owner's own entry, which the mask leaves alone, and no other of the owner's groups.
  EXPECT_TRUE(acl->allows(file, owner, 1));
  EXPECT_FALSE(acl->allows(file, Caller{501, 40, {}}, 2));
  // A named user, cut by the mask, and one named to be kept out whatever its groups.
  EXPECT_TRUE(acl->allows(file, stranger, 6));
  EXPECT_FALSE(acl->allows(file, stranger, 1));
  EXPECT_FALSE(acl->allows(file, Caller{504, 40, {}}, 4));
  // Any one group's entry that gives it is enough, cut by the mask.
  EXPECT_TRUE(acl->allows(file, Caller{505, 20, {40}}, 6));
  EXPECT_FALSE(acl->allows(file, Caller{505, 20, {40}}, 1));
  // In a group, and none gives it: the others' entry is not asked.
  EXPECT_FALSE(acl->allows(file, member, 4));
  // In none: the others', unmasked.
  EXPECT_TRUE(acl->allows(file, Caller{505, 30, {}}, 7));
}

TEST(Acl, WritePermissionFollowsTheAclOrTheMode) {  // T.5
  const std::optional<Bytes> none;
  EXPECT_TRUE(may_write(attr(0200), none, owner));
  EXPECT_FALSE(may_write(attr(0022), none, owner));
  EXPECT_TRUE(may_write(attr(0020), none, member));
  EXPECT_FALSE(may_write(attr(0002), none, member));
  EXPECT_TRUE(may_write(attr(0002), none, stranger));
  EXPECT_TRUE(may_write(attr(0761), acl_value(named), stranger));
  EXPECT_FALSE(may_write(attr(0761), acl_value(named), member));
  // An ACL that cannot be read keeps out all but the privileged.
  EXPECT_FALSE(may_write(attr(0777), Bytes{3}, owner));
  EXPECT_TRUE(may_write(attr(0), Bytes{3}, superuser));
}

TEST(Acl, WithoutADefaultTheUmaskIsTaken) {  // K.3
  for (const auto& parent : {std::optional<Bytes>(), std::optional<Bytes>(acl_value({})), std::optional<Bytes>(Bytes{3})}) {
    Attr made = attr(06777);
    const auto got = inherit_acls(made, 07022, parent);
    EXPECT_EQ(made.mode, 06755u);
    EXPECT_FALSE(got.access.has_value());
    EXPECT_FALSE(got.defaults.has_value());
  }
}

TEST(Acl, ADefaultIsInheritedInPlaceOfTheUmask) {  // K.3
  const Bytes parent = acl_value(named);
  Attr file = attr(0666);
  auto got = inherit_acls(file, 0077, parent);
  EXPECT_EQ(file.mode, 0660u);
  EXPECT_EQ(got.access, acl_value({{Tag::owner, 6}, {Tag::user, 6, 503}, {Tag::group, 5}, {Tag::named_group, 7, 40}, {Tag::mask, 6}, {Tag::other, 0}}));
  EXPECT_FALSE(got.defaults.has_value());

  Attr dir = attr(02750, Type::directory);
  got = inherit_acls(dir, 0077, parent);
  EXPECT_EQ(dir.mode, 02740u);
  EXPECT_EQ(got.access, acl_value({{Tag::owner, 7}, {Tag::user, 6, 503}, {Tag::group, 5}, {Tag::named_group, 7, 40}, {Tag::mask, 4}, {Tag::other, 0}}));
  EXPECT_EQ(got.defaults, parent);

  // One of the three base entries is the mode alone.
  Attr plain = attr(0777);
  got = inherit_acls(plain, 0077, acl_value(base));
  EXPECT_EQ(plain.mode, 0640u);
  EXPECT_FALSE(got.access.has_value());

  Attr link = attr(0777, Type::symlink);
  got = inherit_acls(link, 0077, parent);
  EXPECT_EQ(link.mode, 0777u);
  EXPECT_FALSE(got.access.has_value());
}

TEST(Acl, SettingAnAccessAclSetsTheMode) {  // X.6, X.7
  std::optional<Bytes> kept;
  Attr file = attr(06600);
  EXPECT_EQ(set_acl(file, acl_access_name, acl_value(named), owner, kept), Error::none);
  EXPECT_EQ(file.mode, 06761u);
  EXPECT_EQ(kept, acl_value(named));
  // No more than the mode: kept as the mode alone.
  EXPECT_EQ(set_acl(file, acl_access_name, acl_value(base), owner, kept), Error::none);
  EXPECT_EQ(file.mode, 06640u);
  EXPECT_FALSE(kept.has_value());
  // No entries: removed, the mode as it was.
  kept = Bytes{1};
  EXPECT_EQ(set_acl(file, acl_access_name, acl_value({}), owner, kept), Error::none);
  EXPECT_EQ(file.mode, 06640u);
  EXPECT_FALSE(kept.has_value());
  // An owner outside the file's group loses S_ISGID; the superuser does not.
  file = attr(06600);
  EXPECT_EQ(set_acl(file, acl_access_name, acl_value(named), Caller{501, 30, {}}, kept), Error::none);
  EXPECT_EQ(file.mode, 04761u);
  file = attr(06600);
  EXPECT_EQ(set_acl(file, acl_access_name, acl_value(named), superuser, kept), Error::none);
  EXPECT_EQ(file.mode, 06761u);
}

TEST(Acl, ADefaultAclIsADirectorysAndLeavesTheMode) {  // X.7
  std::optional<Bytes> kept;
  Attr dir = attr(02700, Type::directory);
  EXPECT_EQ(set_acl(dir, acl_default_name, acl_value(base), Caller{501, 30, {}}, kept), Error::none);
  EXPECT_EQ(dir.mode, 02700u);
  EXPECT_EQ(kept, acl_value(base));
  EXPECT_EQ(set_acl(dir, acl_default_name, acl_value({}), owner, kept), Error::none);
  EXPECT_FALSE(kept.has_value());
  Attr file = attr(0600);
  EXPECT_EQ(set_acl(file, acl_default_name, acl_value(base), owner, kept), Error::access);
}

TEST(Acl, OnlyTheOwnerOrThePrivilegedChangeAnAcl) {  // X.7
  std::optional<Bytes> kept;
  Attr file = attr(0600);
  EXPECT_EQ(set_acl(file, acl_access_name, acl_value(named), member, kept), Error::not_permitted);
  EXPECT_EQ(set_acl(file, acl_access_name, Bytes{3}, owner, kept), Error::invalid);
  EXPECT_EQ(file, attr(0600));
  EXPECT_EQ(remove_acl_refusal(file, member), Error::not_permitted);
  EXPECT_EQ(remove_acl_refusal(file, owner), Error::none);
  EXPECT_EQ(remove_acl_refusal(file, superuser), Error::none);
}

TEST(Acl, ChmodChangesTheMaskAndNotTheGroupsEntry) {  // X.6
  EXPECT_EQ(acl_after_chmod(acl_value(named), 0640),
            acl_value({{Tag::owner, 6}, {Tag::user, 6, 503}, {Tag::group, 5}, {Tag::named_group, 7, 40}, {Tag::mask, 4}, {Tag::other, 0}}));
  EXPECT_FALSE(acl_after_chmod(std::nullopt, 0640).has_value());
  EXPECT_FALSE(acl_after_chmod(Bytes{3}, 0640).has_value());
}

}  // namespace
}  // namespace ath::meta
