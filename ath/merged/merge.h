//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// The merged engine's merge of two heads (docs/operations.md Part 3, M.3 and M.7 to M.13), as
// Dagda's reconciler asks for it (dagda::heads::Merge). A function of the two heads alone: it never
// reads their common ancestor, nor anything of this node's (M.3).
//
// The heads' clocks say what each side has seen (M.8): a change whose dot the other side's clock
// covers has been seen there, and yields to whatever that side did since. So, file by file:
//   - a file only one side holds was made there, unseen by the other, and stays; or the other side
//     saw everything this side did to it and removed it, and it goes;
//   - a file both sides hold takes its name from one side and its content from one side: the side
//     that has seen the other's change, else the later stamp (decision 21). Two content changes
//     that did not see each other keep the earlier as a content conflict (M.7). A file renamed on
//     one side and changed on the other ends under its new name with its new content (M.9).
// Then the namespace is made whole again:
//   - a directory removed on one side while a file was added beneath it on the other comes back,
//     from the side that kept it (M.10);
//   - two moves that form a cycle: the later stands, the earlier is undone and kept as a cycle
//     conflict (M.11a);
//   - two files for one name: a directory holding entries keeps it, else the later name stamp; a
//     file or empty directory that gives way leaves the namespace and is kept whole as a name
//     conflict (M.7, M.11). A directory holding entries that gives way to another is renamed
//     beside it, "<name>.conflict-<inode in hex>", so nothing beneath it is lost (M.11b);
//   - every directory whose entries changed is recounted, and takes the later of the two sides'
//     times.
// A merge that would lose a directory rather than keep it is refused (M.11b): the result carries the
// reason, and Dagda sets the head aside.
//
// Conflicts both sides carry are the union (one pair is one conflict however many heads carry it,
// M.7). A content or cycle conflict goes with its file; a name conflict stays until resolved (M.12).
//
// Conflicts standing are not counted: that would walk the namespace.
//
// Plain code over the two trees: thread-safe, holding nothing but the tree. Its cost follows what
// differs between the heads, and the directories that holds.

#include "ath/merged/format.h"
#include "dagda/heads/space.h"

namespace ath::merged {

class Merge final : public dagda::heads::Merge {
 public:
  // `tree` outlives the merge.
  explicit Merge(const Tree& tree) : _tree(tree) {}

  Result merge(const std::optional<dagda::heads::State>& base, const dagda::heads::MergeHeads& heads) const override;

 private:
  const Tree& _tree;
};

}  // namespace ath::merged
