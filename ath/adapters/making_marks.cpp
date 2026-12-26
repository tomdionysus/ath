//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "ath/adapters/making_marks.h"

namespace ath::adapters {

using dannan::storage::OpenMode;

bool MakingMarks::holds(const volume::VolumeId& id) const { return !_restored && _files.stat(path_of(id)).ok(); }

bool MakingMarks::add(const volume::VolumeId& id) {
  // The directory's own name is made durable with its parent, or a crash could take the mark and it both.
  if (!_files.make_directories(_directory).ok() || !_files.sync_directory(_directory.parent_path()).ok()) return false;
  auto file = _files.open(path_of(id), OpenMode::creating());
  if (!file.ok() || !file.value()->sync().ok() || !file.value()->close().ok()) return false;
  return _files.sync_directory(_directory).ok();
}

bool MakingMarks::remove(const volume::VolumeId& id) { return _files.remove(path_of(id)).ok() && _files.sync_directory(_directory).ok(); }

dannan::storage::Path MakingMarks::path_of(const volume::VolumeId& id) const { return _directory / to_string(id); }

}  // namespace ath::adapters
