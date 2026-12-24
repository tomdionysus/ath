//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// Warns when the room this node has left for metadata runs low. A volume whose placement is `whole`
// (M.28) keeps all its metadata on every store node, so it holds no more than its smallest node can,
// and adding nodes adds no room for it. Each node judges its own store: the smallest one warns first,
// and none needs to be told what the others have.
//
// The room is what the store says it has left, so it counts everything stored. The files that would
// fit in it are an estimate: metadata_file_bytes was measured from the tree's nodes alone, and leaves
// out what the store adds to each node and the superseded nodes not yet collected. metadata_margin
// allows for both; it is an allowance, not a measurement.

#include <cstdint>
#include <functional>
#include <optional>

#include "dannan/status/log.h"

namespace ath::node {

// A file of one piece with a 24-byte name and no attributes, its share of its directory included
// (MergedEditTest.MetadataGrowsInProportionToTheFiles). An empty file costs about 200 bytes less, and
// each further piece about 200 more.
inline constexpr uint64_t metadata_file_bytes = 710;
inline constexpr uint64_t metadata_margin = 2;
// storage.metadata.warn_files: warned when fewer files than this would fit.
inline constexpr uint64_t default_metadata_warn_files = 1'000'000;
inline constexpr uint64_t metadata_warn_files_max = 1'000'000'000'000;

struct MetadataUse {
  // The bytes the store holds, and the most it may.
  uint64_t used = 0;
  uint64_t limit = 0;
  // The device's free bytes, and those of them the store leaves free.
  uint64_t device_free = 0;
  uint64_t reserve_free = 0;
};

// The bytes the store can still take: the less of what its limit and its device leave.
uint64_t metadata_room(const MetadataUse& use) noexcept;
// About how many files of one piece fit in `room` bytes, the margin taken off.
uint64_t metadata_files(uint64_t room) noexcept;

// Not thread-safe: looked at from one executor, one look at a time.
class MetadataRoom {
 public:
  // `use` reads the store and its device, none when they cannot be read; it may wait on the device.
  using Use = std::function<std::optional<MetadataUse>()>;

  // `warn_files` is at most metadata_warn_files_max; 0 never warns.
  MetadataRoom(Use use, uint64_t warn_files, dannan::status::ScopedLogger log);
  MetadataRoom(const MetadataRoom&) = delete;
  MetadataRoom& operator=(const MetadataRoom&) = delete;

  // Looks once, when metadata has been stored or collected. Warns when the room falls below the
  // threshold, and not again until it has risen an eighth above it. Waits as `use` does.
  void look();
  bool low() const noexcept { return _low; }

 private:
  const Use _use;
  const uint64_t _warn_files;
  const dannan::status::ScopedLogger _log;
  bool _low = false;
};

}  // namespace ath::node
