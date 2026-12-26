//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// What a capability allows, from design 4.3 and docs/operations.md Part 1: any write under a read-only
// capability gives EROFS, and anything else outside a capability gives EACCES. A read-only client still
// reads, holds what it has open, and takes the locks a program may take on a file it cannot write.

#include <gtest/gtest.h>

#include <vector>

#include "ath/client/capability.h"

namespace ath::client {
namespace {

using meta::Error;

constexpr uint64_t now = 1'800'000'000'000;

Capability whole() {
  Capability capability;
  capability.expires_ms = now + 1;
  return capability;
}

lock::Want want(lock::Place place, lock::Kind kind, lock::Mode mode) { return lock::Want{std::move(place), {kind, 1}, 7, {0, 9, mode}}; }

// Every operation that carries who asks, asked by `caller`.
std::vector<Operation> asked_by(const meta::Caller& caller) {
  return {Make{2, "a", {}, caller},
          Link{3, 2, "a", caller},
          Unlink{2, "a", caller},
          Rmdir{2, "a", caller},
          Rename{2, "a", 2, "b", meta::RenameFlag::none, caller},
          Setattr{3, {}, caller},
          Getxattr{3, "user.a", caller},
          Listxattr{3, caller},
          Setxattr{3, "user.a", {1}, meta::XattrFlag::either, caller},
          Removexattr{3, "user.a", caller},
          Write{3, 0, {}, 0, 1, caller, {}},
          Append{3, 1, {}, {}, 0, 1, caller},
          Punch{3, 0, 1, caller}};
}

// Every operation that changes the filesystem, or takes a lock only a writer may take.
std::vector<Operation> changes() {
  return {Make{2, "a", {}, {}},
          Link{3, 2, "a", {}},
          Unlink{2, "a", {}},
          Rmdir{2, "a", {}},
          Rename{2, "a", 2, "b", meta::RenameFlag::none, {}},
          Setattr{3, {}, {}},
          Setxattr{3, "user.a", {1}, meta::XattrFlag::either, {}},
          Removexattr{3, "user.a", {}},
          Put{{1}},
          Write{3, 0, {}, 0, 1, {}, {}},
          Append{3, 1, {}, {}, 0, 1, {}},
          Punch{3, 0, 1, {}},
          TakeLock{want(meta::InodeRef{3}, lock::Kind::record, lock::Mode::write)},
          TakeLock{want({2, "a"}, lock::Kind::flock, lock::Mode::write)},
          TakeOver{{2, "a"}, {lock::Kind::flock, 1}, 0, {}},
          NoteRead{3}};
}

// Every other operation.
std::vector<Operation> the_rest() {
  const lock::Holder holder{lock::Kind::flock, 1};
  return {Begin{},
          Renew{},
          End{},
          Getattr{3},
          Lookup{2, "a"},
          Readdir{2, 0, 10},
          Readlink{3},
          Getxattr{3, "user.a", {}},
          Listxattr{3, {}},
          Hold{3},
          Release{3},
          Statfs{},
          Extents{3, 0, 1},
          Seek{3, 0, meta::Seek::data},
          Get{3, 0, {1}, 0, 1},
          Spread{3, {{0, 1, {1}}}},
          Unstage{{1}},
          TakeLock{want(meta::InodeRef{3}, lock::Kind::record, lock::Mode::read)},
          TakeLock{want(meta::InodeRef{3}, lock::Kind::flock, lock::Mode::read)},
          TakeLock{want(meta::InodeRef{3}, lock::Kind::flock, lock::Mode::write)},
          InterruptLock{1},
          Unlock{meta::InodeRef{3}, holder},
          ForgetHolder{meta::InodeRef{3}, holder},
          TestLock{want(meta::InodeRef{3}, lock::Kind::record, lock::Mode::write)},
          RecordFlush{3},
          ConfirmChange{meta::InodeRef{3}, holder},
          LockStands{3, holder},
          TakeOver{meta::InodeRef{3}, holder, 0, {}}};
}

TEST(CapabilityTest, AWholeCapabilityAllowsEveryOperation) {
  for (const Operation& operation : changes()) EXPECT_EQ(refusal(whole(), operation, now), Error::none) << operation.index();
  for (const Operation& operation : the_rest()) EXPECT_EQ(refusal(whole(), operation, now), Error::none) << operation.index();
}

TEST(CapabilityTest, AReadOnlyOneRefusesEachKindOfChangeAndNothingElse) {
  Capability capability = whole();
  capability.read_only = true;
  for (const Operation& operation : changes()) EXPECT_EQ(refusal(capability, operation, now), Error::read_only) << operation.index();
  for (const Operation& operation : the_rest()) EXPECT_EQ(refusal(capability, operation, now), Error::none) << operation.index();
}

TEST(CapabilityTest, AClientActsOnlyAsTheUsersItMay) {
  Capability capability = whole();
  capability.uids = {1000, 1001};
  for (const Operation& operation : asked_by({1001, 5, {6}})) EXPECT_EQ(refusal(capability, operation, now), Error::none) << operation.index();
  for (const Operation& operation : asked_by({1002, 5, {6}})) EXPECT_EQ(refusal(capability, operation, now), Error::access) << operation.index();
  for (const Operation& operation : asked_by({0, 5, {6}})) EXPECT_EQ(refusal(capability, operation, now), Error::access) << operation.index();
}

TEST(CapabilityTest, AClientActsOnlyInTheGroupsItMaySupplementaryOnesToo) {
  Capability capability = whole();
  capability.gids = {5, 6};
  for (const Operation& operation : asked_by({1000, 5, {6}})) EXPECT_EQ(refusal(capability, operation, now), Error::none) << operation.index();
  for (const Operation& operation : asked_by({1000, 7, {6}})) EXPECT_EQ(refusal(capability, operation, now), Error::access) << operation.index();
  for (const Operation& operation : asked_by({1000, 5, {6, 7}})) EXPECT_EQ(refusal(capability, operation, now), Error::access) << operation.index();
}

TEST(CapabilityTest, ACapabilityThatNamesNoUserAllowsNone) {
  Capability capability = whole();
  capability.uids.emplace();
  for (const Operation& operation : asked_by({1000, 5, {}})) EXPECT_EQ(refusal(capability, operation, now), Error::access) << operation.index();
}

TEST(CapabilityTest, AnExpiredOneAllowsOnlyTheSessionsEnd) {
  Capability capability = whole();
  capability.expires_ms = now;
  EXPECT_EQ(refusal(capability, Getattr{3}, now - 1), Error::none);
  for (const Operation& operation : changes()) EXPECT_EQ(refusal(capability, operation, now), Error::access) << operation.index();
  for (const Operation& operation : the_rest()) {
    const bool end = std::holds_alternative<End>(operation);
    EXPECT_EQ(refusal(capability, operation, now), end ? Error::none : Error::access) << operation.index();
  }
}

}  // namespace
}  // namespace ath::client
