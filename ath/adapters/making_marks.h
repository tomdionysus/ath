//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// The volumes this node has begun to make and not finished (node::Unfinished), one empty file each, named
// by the identity, in a directory of the store's: a store lost or replaced takes them with it. An empty
// file has no contents to be torn.

#include <utility>

#include "ath/node/create.h"
#include "dannan/storage/file_system.h"

namespace ath::adapters {

// Thread-safe, as the file system is. Blocks on the disk.
class MakingMarks : public node::Unfinished {
 public:
  // `restored`: this node's state was put back from a copy, whose marks may be older than its heads, so
  // none is held. `files` outlives this.
  MakingMarks(dannan::storage::FileSystem& files, dannan::storage::Path directory, bool restored)
      : _files(files), _directory(std::move(directory)), _restored(restored) {}

  bool holds(const volume::VolumeId& id) const override;
  bool add(const volume::VolumeId& id) override;
  bool remove(const volume::VolumeId& id) override;

 private:
  dannan::storage::Path path_of(const volume::VolumeId& id) const;

  dannan::storage::FileSystem& _files;
  const dannan::storage::Path _directory;
  const bool _restored;
};

}  // namespace ath::adapters
