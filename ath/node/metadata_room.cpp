//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "ath/node/metadata_room.h"

#include <algorithm>
#include <string>
#include <utility>

namespace ath::node {

uint64_t metadata_room(const MetadataUse& use) noexcept {
  const auto left = [](uint64_t have, uint64_t gone) { return have > gone ? have - gone : 0; };
  return std::min(left(use.limit, use.used), left(use.device_free, use.reserve_free));
}

uint64_t metadata_files(uint64_t room) noexcept { return room / (metadata_file_bytes * metadata_margin); }

MetadataRoom::MetadataRoom(Use use, uint64_t warn_files, dannan::status::ScopedLogger log)
    : _use(std::move(use)), _warn_files(warn_files), _log(std::move(log)) {}

void MetadataRoom::look() {
  if (_warn_files == 0) return;
  const auto use = _use();
  if (!use) return;
  const uint64_t room = metadata_room(*use);
  const uint64_t files = metadata_files(room);
  if (_low) {
    if (files < _warn_files + _warn_files / 8) return;
    _low = false;
    _log.info("this node has room for its volume's metadata again: " + std::to_string(room) + " bytes");
    return;
  }
  if (files >= _warn_files) return;
  _low = true;
  _log.warn("this node has " + std::to_string(room) + " bytes left for metadata, room for about " + std::to_string(files) +
            " more files of one piece (an estimate); every store node holds all of a volume's metadata, so when it is full, changes to the volume fail here: "
            "raise storage.metadata.limit, lower storage.metadata.reserve_free, or free space on the device");
}

}  // namespace ath::node
