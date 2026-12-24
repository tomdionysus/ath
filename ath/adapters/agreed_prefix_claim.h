//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// The real claim of a node's inode prefixes (ath/merged/joining.h) on Dannan's agreement: registers of
// one space, the volume's claims' own, named by ath/merged/claim_form.h. The composition root serves
// the space, on acceptors that keep their votes across a restart: one that forgot could give a prefix
// twice.
//
// A claim reads its own register, and answers what that holds. Where it holds nothing, the highest
// prefix given is raised by one, which makes that number this claim's alone, and the claim's register
// is written with it, unless another call for the same claim wrote it first: then that one's stands.
// So a claim cut short anywhere is asked again safely; at worst a number is skipped, never given twice.
//
// A register whose bytes do not read back fails the claim and is never written over.
//
// Thread-safe.

#include <cstdint>
#include <optional>

#include "ath/merged/joining.h"
#include "dannan/agree/registers.h"
#include "dannan/contract/completion.h"

namespace ath::adapters {

class AgreedPrefixClaim final : public merged::PrefixClaim {
 public:
  // The claims of node `self`. `registers`, those of the claims' own space, outlives this. Each of a
  // claim's three round trips is given `deadline`. `executor` runs them, on a thread that never calls
  // claim, and runs until no claim is under way.
  AgreedPrefixClaim(dannan::agree::Registers& registers, merged::NodeId self, dannan::contract::Deadline deadline, dannan::contract::Executor executor);

  // Throws std::runtime_error when no answer can be had now.
  std::optional<merged::Prefix> claim(uint32_t index, merged::Prefix above) override;

 private:
  dannan::agree::Registers& _registers;
  const merged::NodeId _self;
  const dannan::contract::Deadline _deadline;
  const dannan::contract::Executor _executor;
};

}  // namespace ath::adapters
