//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// A POSIX ACL's attribute value over untrusted bytes: decode never throws; what it takes encodes to a
// value it takes again, the same; and the mode it gives, set on it, changes nothing.

#include <stdexcept>
#include <vector>

#include "ath/meta/acl.h"
#include "ath/test/acl_values.h"
#include "dannan/fuzz/fuzz.h"

namespace ath::fuzz {
namespace {

using meta::Acl;

void decode_and_check(std::span<const uint8_t> input) {
  const auto acl = Acl::decode(input);
  if (!acl) return;
  const data::Bytes again = acl->encode();
  if (again.size() != input.size()) throw std::logic_error("a taken value changed its length");
  auto back = Acl::decode(again);
  if (!back || back->entries() != acl->entries()) throw std::logic_error("a taken value does not come back");
  if (acl->empty()) return;
  back->set_mode(acl->mode());
  if (back->entries() != acl->entries()) throw std::logic_error("the mode and the ACL disagree");
}

const dannan::fuzz::Registration posix_acl("posix_acl", decode_and_check, [] {
  using Tag = Acl::Tag;
  std::vector<data::Bytes> out;
  out.push_back(test::acl_value({}));
  out.push_back(test::acl_value({{Tag::owner, 6}, {Tag::group, 4}, {Tag::other, 0}}));
  out.push_back(test::acl_value({{Tag::owner, 7}, {Tag::user, 6, 503}, {Tag::group, 5}, {Tag::named_group, 7, 40}, {Tag::mask, 6}, {Tag::other, 1}}));
  return out;
});

}  // namespace
}  // namespace ath::fuzz
