//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// What lies under one directory (decision 100), by which a quota on it is held: the directory itself
// and every file with a name below it, each once however many names it has there, with its stored
// bytes as st_blocks gives them and the names and values of its extended attributes.
//
// It is counted from the tree of a head and stored nowhere: walked once, then brought to each later
// tree by the difference of the two, at a cost of what changed. So it is a function of the tree alone,
// and two nodes at one head have one figure.
//
// Not counted, since no name leads to it: a file unlinked while it is open, and what a conflict keeps
// aside.

#include <cstdint>
#include <map>
#include <optional>

#include "ath/merged/format.h"
#include "ath/meta/ports.h"
#include "dannan/status/log.h"

namespace ath::merged {

struct Used {
  uint64_t bytes = 0;
  uint64_t inodes = 0;

  bool operator==(const Used&) const = default;
};

// Single owner. Its memory is that of the files with more than one name that have any under the
// directory, and, while it follows, of the difference. Waits as the store given does.
class SubtreeUsage {
 public:
  // The tree outlives this. A directory that is gone, or is of another generation, holds nothing.
  SubtreeUsage(const Tree& tree, meta::InodeRef root, dannan::status::ScopedLogger log);

  enum class Took : uint8_t { nothing, difference, walk };
  // Counts the tree at `to`: by its difference from the one last counted, or by a walk where there is
  // none, where the difference cannot be read, and where it does not fit the count. `pause` runs between
  // the entries, and may throw to stop. Whatever is thrown leaves the count where it was: DecodeError
  // when the tree at `to` cannot be read.
  Took bring_to(const ObjectId& to, const dagda::heads::TreeNodeStore& store, const dagda::heads::TreePause& pause = {});

  // The tree counted, none before the first, and what it holds.
  const std::optional<ObjectId>& at() const noexcept { return _at; }
  const Used& used() const noexcept { return _used; }

 private:
  void walk(const ObjectId& to, const dagda::heads::TreeNodeStore& store, const dagda::heads::TreePause& pause);
  // Whether the difference fitted.
  bool follow(const ObjectId& to, const dagda::heads::TreeNodeStore& store, const dagda::heads::TreePause& pause);

  const Tree& _tree;
  const meta::InodeRef _root;
  const dannan::status::ScopedLogger _log;
  std::optional<ObjectId> _at;
  Used _used;
  // For each file with further names, how many of its names lie under the directory; those with none
  // there are left out. A record tells only where the first is.
  std::map<Ino, uint64_t> _several;
};

}  // namespace ath::merged
