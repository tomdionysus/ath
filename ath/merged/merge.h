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
//   - a file both sides hold takes its name from one side, its attributes from one side (M.24), and
//     its data range by range (M.7a): each from the side that has seen the other's change, else the
//     later stamp (decision 21). A side with a change that yielded to one it had not seen is kept
//     whole as a content conflict, both sides when each lost something (M.7, decision 69). A file
//     renamed on one side and changed on the other ends under its new name with its new content
//     (M.9).
// A file's further names (M.14, decision 66) settle as files do, name by name: one only one side
// holds stays unless the other saw it and took it away; one both hold takes its place from the side
// whose change stands. A name standing for a file the merge would remove brings the file back,
// without the first name its remover saw. A record left unnamed yields to a rename it did not see.
// A file or name drawn under a number the other side gave another (a node restored from a backup)
// moves to a number derived from its own and its birth, and a moved file's names follow it
// (decision 51).
// Then the namespace is made whole again:
//   - a directory removed on one side while a file was added beneath it on the other comes back,
//     from the side that kept it (M.10);
//   - two moves that form a cycle: the later stands, the earlier is undone and kept as a cycle
//     conflict (M.11a);
//   - two files for one name: a directory holding entries keeps it, else the later name stamp; a
//     file or empty directory that gives way leaves the namespace and is kept whole as a name
//     conflict (M.7, M.11). A directory holding entries that gives way to another is renamed
//     beside it, "<name>.conflict-<inode in hex>", so nothing beneath it is lost (M.11b). A name
//     of a file holding others gives way alone: the file stays under its other names, and the name
//     is kept as a name conflict. Two names of one file at one place are one;
//   - every directory whose entries changed is recounted, and takes the later of the two sides'
//     times; every file whose names changed is recounted, and one left with none is removed.
// A merge that would lose a directory rather than keep it is refused (M.11b): the result carries the
// reason, and Dagda sets the head aside.
//
// The volume's placement (decision 82) is the side's that has seen the other's changes, by its clock
// and never by a time; where neither has, the one that holds more (merge_placement).
//
// A client's capability revoked on either side is revoked. One only one side holds was issued there
// and stays, or the other had it and removed it, and it goes. No merge gives a client back what
// either side took from it.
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

// The placement of a volume two heads hold differently (decision 82), the same whichever is primary.
// The side whose clock covers every change the other's stands on has seen it, and its own stands.
// Where neither has, or both, they are joined to what holds more: one state both name stays and any
// two are `filling`, since one side may have dropped copies the other counts on; the larger number of
// copies; and the changes either stands on, but one the other has seen and left behind.
Placement merge_placement(const Placement& primary, const HeadClock& primary_clock, const Placement& secondary, const HeadClock& secondary_clock);

// The capability two heads hold differently under one id, the same whichever is primary: revoked where
// either is. Honest ones differ in nothing else; of two that do, the one whose bytes sort first, whose
// proof then says whether it serves.
CapabilityEntry merge_capability(const CapabilityEntry& primary, const CapabilityEntry& secondary);

class Merge final : public dagda::heads::Merge {
 public:
  // `tree` outlives the merge.
  explicit Merge(const Tree& tree) : _tree(tree) {}

  Result merge(const std::optional<dagda::heads::State>& base, const dagda::heads::MergeHeads& heads) const override;

 private:
  const Tree& _tree;
};

}  // namespace ath::merged
