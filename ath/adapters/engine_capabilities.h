//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// A volume's capabilities kept where the merged engine keeps the rest of its metadata (M.41).
//
// Thread-safe, as the engine is.

#include "ath/client/capabilities.h"
#include "ath/merged/engine.h"

namespace ath::adapters {

class EngineCapabilities final : public client::CapabilityStore {
 public:
  // `engine` outlives this.
  explicit EngineCapabilities(merged::Engine& engine) : _engine(engine) {}

  void issue(client::IssuedCapability issued, Deadline deadline, Executor executor, meta::Answer<Nothing> done) override;
  void revoke(client::CapabilityId id, Deadline deadline, Executor executor, meta::Answer<Nothing> done) override;
  void find(client::CapabilityId id, Deadline deadline, Executor executor, meta::Answer<client::IssuedCapability> done) override;

 private:
  merged::Engine& _engine;
};

}  // namespace ath::adapters
