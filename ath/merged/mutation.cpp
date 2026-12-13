//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "ath/merged/mutation.h"

#include <algorithm>
#include <array>
#include <memory>
#include <stdexcept>
#include <utility>

namespace ath::merged {

EditMutation::EditMutation(const Tree& tree, const dagda::heads::State& parent, Edit::Draw draw, Operation operation)
    : _tree(tree), _draw(std::move(draw)), _operation(std::move(operation)), _head(Codec::head_of(parent)) {
  _had_parents = !_head.merge_parents.empty();
  _head.merge_parents.clear();
}

void EditMutation::edit(const dagda::heads::MutationContext& context) {
  // Founding writes the first head whole (decision 29): a change is made on a founded one.
  if (_head.floor == 0) throw std::logic_error("merged mutation: a change on genesis");
  const auto prefix = _head.prefixes.find(context.node);
  const uint16_t mine = prefix == _head.prefixes.end() ? 0 : prefix->second;

  Edit change(_tree, _head.root, context.reader, Stamp{context.now_ns, context.node, context.dot}, mine, _draw);
  if (const meta::Error refused = _operation(change); refused != meta::Error::none) throw Refused(refused);

  _changes = change.changes();
  _removed = change.removed();
  for (const auto& object : change.introduced()) {
    std::array<uint8_t, object_id_size> raw{};
    if (object.size() != raw.size()) throw std::logic_error("merged mutation: a piece id of the wrong size");
    std::copy(object.begin(), object.end(), raw.begin());
    _introduced.push_back(ObjectId{raw});
  }
}

// Every change carries its stamp in the records it wrote (edit()); there is nothing more to say.
void EditMutation::stamp(const dagda::heads::MutationContext&) {}

void EditMutation::advance_clock(const dagda::heads::MutationContext& context) {
  _clock[context.dot.author] = context.dot.sequence;
  if (context.identity) _clock[context.identity->origin] = std::max(_head.clock[context.identity->origin], context.identity->sequence);
  for (const auto& [author, sequence] : _clock) _head.clock[author] = sequence;
}

void EditMutation::apply(const dagda::heads::MutationContext& context) {
  if (_changes.empty()) return;
  const ObjectId root = _head.root ? *_head.root : _tree.build({}, context.nodes);
  _head.root = _tree.update(root, context.nodes, _changes);
}

dagda::heads::State EditMutation::state() const { return std::make_shared<const Head>(_head); }

Bytes EditMutation::delta() const {
  // M.22: a change past what a delta carries is still one commit. No delta then, and Dagda sends
  // the head whole, its tree's nodes with it (an empty delta is the whole record).
  if (_changes.size() > delta_changes_max) return {};
  HeadDelta delta;
  delta.clock = _clock;
  if (_had_parents) delta.merge_parents = std::vector<Hash256>{};
  for (const auto& [key, value] : _changes) {
    if (value) {
      delta.upsert.emplace(key, *value);
    } else {
      delta.erase.push_back(key);
    }
  }
  return encode_delta(delta);
}

dagda::heads::Introduced EditMutation::introduced(const dagda::heads::MutationContext&) const {
  dagda::heads::Introduced out;
  // A write lays a piece this node has just stored: the commit brings it, and a node present must
  // hold it.
  out.data = _introduced;
  out.brought = _introduced;
  return out;
}

}  // namespace ath::merged
