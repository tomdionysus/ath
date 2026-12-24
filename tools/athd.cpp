//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// athd: the Ath daemon, a Dannan node program. Its roles come from settings: a store node (holds
// file data, votes on metadata, checks capabilities), a mount (exposes filesystems through FUSE), or
// both. Its main is Dannan's node-program helper: the settings (cluster.*, log.*, node.*; `athd
// --help` lists them), the node, signals and the drain. This is the composition root: every
// component is made here and given the one service it uses, and only here is Dannan's Context
// touched. It serves nothing yet (TODO/ACTIVE.md).

#include <string>

#include "ath/version.h"
#include "dannan/crypto/openssl/standard.h"
#include "dannan/supervise/node_program.h"

int main(int argc, char** argv) {
  dannan::supervise::ProgramSpec spec;
  spec.name = "athd";
  spec.prefix = "ATH";
  spec.version = ath::kVersion;
  spec.default_config = "/etc/ath/config.yaml";

  const dannan::crypto::openssl::StandardSuite crypto;
  return dannan::supervise::run_node_program(argc, argv, crypto.suite(), std::move(spec), [](dannan::supervise::Program& program) {
    auto log = program.logger("ath.node");
    log.info(std::string("athd ") + ath::kVersion + " is up and serves nothing yet");
  });
}
