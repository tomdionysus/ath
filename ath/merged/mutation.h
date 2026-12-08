//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// One attempt of a change to the merged engine's namespace, as Dagda's heads run it
// (dagda::heads::Mutation, for Space::mutate_delta): the operation runs as an Edit on the parent
// head's tree, and its change set becomes the head's tree change and the delta. A refused operation
// throws Refused from edit(), which ends the mutation with nothing committed; the engine answers the
// refusal. Every attempt is a new EditMutation on that attempt's parent, so the operation is run
// again on each, and decides again.
//
// The change's stamp is the attempt's: the node's wall clock at the attempt, the node, and the dot,
// which is the same on every attempt.
//
// Plain code over the parent's state and the attempt's node stores. Called by Dagda on one thread
// at a time, as the interface says.

#include <cstdint>
#include <exception>
#include <functional>
#include <optional>
#include <vector>

#include "ath/merged/edit.h"
#include "ath/merged/format.h"
#include "dagda/heads/space.h"

namespace ath::merged {

// An operation refused: thrown from EditMutation::edit, so the mutation ends uncommitted.
struct Refused : std::exception {
  explicit Refused(meta::Error why) noexcept : error(why) {}
  const char* what() const noexcept override { return meta::error_name(error); }
  meta::Error error;
};

class EditMutation final : public dagda::heads::Mutation {
 public:
  // Runs the operation on the attempt's Edit and says whether it was refused; it keeps its own
  // answer (an Attr, a page) where its caller can take it after the commit.
  using Operation = std::function<meta::Error(Edit&)>;

  // `tree` outlives the mutation; `parent` is the attempt's parent state, a merged Head.
  EditMutation(const Tree& tree, const dagda::heads::State& parent, Operation operation);

  void edit(const dagda::heads::MutationContext& context) override;
  void stamp(const dagda::heads::MutationContext& context) override;
  void advance_clock(const dagda::heads::MutationContext& context) override;
  void apply(const dagda::heads::MutationContext& context) override;
  dagda::heads::State state() const override;
  Bytes delta() const override;
  dagda::heads::Introduced introduced(const dagda::heads::MutationContext& context) const override;

  // The records whose name the change took, for the engine's held files (K.9). After edit().
  const std::vector<FileRecord>& removed() const noexcept { return _removed; }

 private:
  const Tree& _tree;
  const Operation _operation;
  // The working head, from the parent with its merge parents cleared.
  Head _head;
  bool _had_parents = false;
  Tree::Changes _changes;
  std::optional<uint16_t> _prefix;
  uint64_t _counter = 0;
  bool _counter_moved = false;
  HeadClock _clock;
  std::vector<FileRecord> _removed;
  std::vector<ObjectId> _introduced;
};

}  // namespace ath::merged
