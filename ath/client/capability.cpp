//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "ath/client/capability.h"

#include <algorithm>
#include <variant>

namespace ath::client {
namespace {

// Whether an operation needs a capability to write. Each is named, so that a new one does not compile
// until it is decided here.
struct NeedsWrite {
  bool operator()(const Begin&) const { return false; }
  bool operator()(const Renew&) const { return false; }
  bool operator()(const End&) const { return false; }
  bool operator()(const Getattr&) const { return false; }
  bool operator()(const Lookup&) const { return false; }
  bool operator()(const Readdir&) const { return false; }
  bool operator()(const Readlink&) const { return false; }
  bool operator()(const Make&) const { return true; }
  bool operator()(const Link&) const { return true; }
  bool operator()(const Unlink&) const { return true; }
  bool operator()(const Rmdir&) const { return true; }
  bool operator()(const Rename&) const { return true; }
  bool operator()(const Setattr&) const { return true; }
  bool operator()(const Getxattr&) const { return false; }
  bool operator()(const Listxattr&) const { return false; }
  bool operator()(const Setxattr&) const { return true; }
  bool operator()(const Removexattr&) const { return true; }
  bool operator()(const Hold&) const { return false; }
  bool operator()(const Release&) const { return false; }
  bool operator()(const Statfs&) const { return false; }
  bool operator()(const Extents&) const { return false; }
  bool operator()(const Get&) const { return false; }
  bool operator()(const Put&) const { return true; }
  bool operator()(const Unstage&) const { return false; }
  bool operator()(const Write&) const { return true; }
  bool operator()(const Append&) const { return true; }
  bool operator()(const Punch&) const { return true; }
  // A name is locked to make it (M.15), and a record lock for writing needs a descriptor open for
  // writing. An flock needs only a descriptor, so a client that only reads may have either kind.
  bool operator()(const TakeLock& take) const {
    return !take.want.place.name.empty() || (take.want.holder.kind == lock::Kind::record && take.want.range.mode == lock::Mode::write);
  }
  bool operator()(const InterruptLock&) const { return false; }
  bool operator()(const Unlock&) const { return false; }
  bool operator()(const ForgetHolder&) const { return false; }
  bool operator()(const TestLock&) const { return false; }
  bool operator()(const RecordFlush&) const { return false; }
  bool operator()(const ConfirmChange&) const { return false; }
  bool operator()(const LockStands&) const { return false; }
  // What it finds was granted under this capability, by TakeLock's rule; only a writer locks a name.
  bool operator()(const TakeOver& over) const { return !over.place.name.empty(); }
  bool operator()(const NoteRead&) const { return true; }
  bool operator()(const Seek&) const { return false; }
  bool operator()(const Spread&) const { return false; }
};

// Who asks, or null for an operation that does not say.
const meta::Caller* caller_of(const Operation& operation) {
  return std::visit(
      []<typename T>(const T& asked) -> const meta::Caller* {
        if constexpr (requires { asked.caller; }) {
          return &asked.caller;
        } else {
          return nullptr;
        }
      },
      operation);
}

bool may_act_as(const Capability& capability, const meta::Caller& caller) {
  if (capability.uids && !capability.uids->contains(caller.uid)) return false;
  if (!capability.gids) return true;
  const auto allowed = [&](uint32_t gid) { return capability.gids->contains(gid); };
  return allowed(caller.gid) && std::ranges::all_of(caller.groups, allowed);
}

}  // namespace

meta::Error refusal(const Capability& capability, const Operation& operation, uint64_t now_ms) {
  // An expired client may still say that it is done, so that its session need not wait to be ended.
  if (now_ms >= capability.expires_ms) return std::holds_alternative<End>(operation) ? meta::Error::none : meta::Error::access;
  if (capability.read_only && std::visit(NeedsWrite{}, operation)) return meta::Error::read_only;
  const meta::Caller* caller = caller_of(operation);
  if (caller != nullptr && !may_act_as(capability, *caller)) return meta::Error::access;
  return meta::Error::none;
}

}  // namespace ath::client
