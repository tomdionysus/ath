//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// The merged engine's stored form over untrusted bytes (another node's head, delta or tree node):
// the first byte picks the reader (a head, a delta, an item as a delta carries it, an item as the
// tree holds it). A reader refuses only by DecodeError, and a form it takes is canonical: writing
// what it read gives back the same bytes. A tree item's shape and skip step over exactly what its
// decode reads, and name the extents decode found. The seeds hold each item form, a keyed file's
// extent entry and keyed record among them (decision 40).

#include <algorithm>
#include <set>
#include <stdexcept>
#include <vector>

#include "ath/merged/format.h"
#include "dannan/fuzz/fuzz.h"

namespace ath::fuzz {
namespace {

using dannan::net::DecodeError;
using dannan::net::Reader;
using dannan::net::Writer;
using data::Bytes;
using merged::Item;

enum : uint8_t { pick_head, pick_delta, pick_flat, pick_tree, picks };

void same(std::span<const uint8_t> a, std::span<const uint8_t> b) {
  if (!std::equal(a.begin(), a.end(), b.begin(), b.end())) throw std::logic_error("a taken form is not canonical");
}

void tree_item(std::span<const uint8_t> input) {
  const merged::Values values;
  const auto form = merged::tree_form();
  dagda::heads::MemoryTreeNodeStore store;
  const dagda::heads::TreeChildReader children(store, form);
  Reader in(input);
  const Item item = values.decode(in, children, true);
  in.finish();
  Reader shaped(input);
  const auto shape = values.shape(shaped);
  shaped.finish();
  Reader skipped(input);
  values.skip(skipped);
  skipped.finish();
  dagda::heads::TreeChildWriter writer(store, form, values);
  Writer out;
  values.encode(out, item, writer);
  same(out.data(), input);
  const auto references = values.references(item, writer);
  if (references.items != shape.items) throw std::logic_error("shape and decode disagree on the extents");
  if (!shape.child_root && references.data != shape.data) throw std::logic_error("shape and decode disagree on the objects");
}

void decode_and_check(std::span<const uint8_t> input) {
  if (input.empty()) return;
  const auto body = input.subspan(1);
  try {
    switch (input[0] % picks) {
      case pick_head:
        same(merged::encode_head(merged::decode_head(body)), body);
        break;
      case pick_delta:
        same(merged::encode_delta(merged::decode_delta(body)), body);
        break;
      case pick_flat: {
        Reader in(body);
        const Item item = merged::read_flat_item(in);
        in.finish();
        Writer out;
        merged::write_flat_item(out, item);
        same(out.data(), body);
        break;
      }
      default:
        tree_item(body);
        break;
    }
  } catch (const DecodeError&) {
  }
}

Bytes with_pick(uint8_t pick, const Bytes& body) {
  Bytes out{pick};
  out.insert(out.end(), body.begin(), body.end());
  return out;
}

merged::FileRecord sample_file() {
  merged::FileRecord file;
  file.ino = merged::make_ino(1, 7);
  file.type = meta::Type::regular;
  file.mode = 0644;
  file.parent = meta::root_ino;
  file.name = "a";
  file.name_stamp.time = 5;
  file.name_stamp.dot.sequence = 1;
  file.born = file.attr_stamp = file.name_stamp;
  // A second change a merge joined with the first, and a range it punched.
  file.joined_stamps.push_back(file.name_stamp);
  file.content_stamp = file.name_stamp;
  file.content_stamp.time = 6;
  file.content_stamp.dot.sequence = 2;
  data::PieceRef piece;
  piece.name = Bytes(data::piece_name_size, 3);
  piece.object = Bytes(merged::object_id_size, 4);
  piece.size = 100;
  file.extents.write(0, piece, 0, 100, file.name_stamp);
  file.extents.punch(20, 10, file.content_stamp);
  // One append fixed in place, and one that is an append still.
  file.extents.append(piece, 0, 100, file.name_stamp, file.name_stamp);
  file.extents.write(150, piece, 0, 10, file.content_stamp);
  file.extents.append(piece, 0, 100, file.content_stamp, file.content_stamp);
  return file;
}

// One extent of a keyed file (decision 40), a punched one, and the keyed record that holds its size
// and bounds alone.
merged::ExtentEntry sample_entry() {
  merged::ExtentEntry entry;
  auto& piece = entry.piece.emplace();
  piece.name = Bytes(data::piece_name_size, 5);
  piece.object = Bytes(merged::object_id_size, 6);
  piece.size = 1 << 20;
  entry.piece_offset = 4096;
  entry.length = 8192;
  entry.stamp.time = 5;
  entry.stamp.dot.sequence = 1;
  // An append's (M.7b).
  entry.group = entry.stamp;
  return entry;
}

merged::ExtentEntry sample_hole() {
  auto entry = sample_entry();
  entry.piece.reset();
  entry.piece_offset = 0;
  entry.group = {};
  return entry;
}

merged::FileRecord sample_keyed() {
  auto file = sample_file();
  file.extents = merged::Ranges{};
  file.extents.truncate(uint64_t{1} << 40, file.content_stamp);
  file.apart_size = uint64_t{1} << 40;
  file.keyed = true;
  return file;
}

const dannan::fuzz::Registration merged_format("merged_format", decode_and_check, [] {
  std::vector<Bytes> out;
  merged::Head head;
  head.prefixes[1] = dagda::heads::NodeId{};
  head.prefixes[merged::prefix_max] = dagda::heads::NodeId{};
  head.clock[dagda::heads::NodeId{}] = 3;
  out.push_back(with_pick(pick_head, merged::encode_head(head)));
  const auto genesis = merged::genesis_payload();
  out.push_back(with_pick(pick_head, Bytes(genesis.begin(), genesis.end())));
  merged::HeadDelta delta;
  const auto file = sample_file();
  delta.upsert[merged::file_key(file.ino)] = file;
  delta.upsert[merged::name_key(file.parent, file.name)] = merged::NameLink{file.ino};
  delta.upsert[merged::listing_key(file.parent, file.ino)] = merged::Listed{};
  delta.upsert[merged::extent_key(file.ino, (uint64_t{1} << 30) + 8192)] = sample_entry();
  delta.upsert[merged::xattr_key(file.ino, "user.k")] = merged::XattrEntry{Bytes{1, 2}};
  merged::LinkEntry link;
  link.ino = file.ino;
  link.parent = file.parent;
  link.name = "further";
  delta.upsert[merged::link_key(merged::make_ino(1, 9))] = link;
  delta.upsert[merged::name_key(link.parent, link.name)] = merged::NameLink{file.ino, merged::make_ino(1, 9)};
  const merged::Placement placement{merged::Placement::State::whole, 3, {file.name_stamp}};
  delta.upsert[merged::placement_key()] = placement;
  merged::CapabilityEntry capability;
  capability.root = {file.parent, 9};
  capability.uids = std::set<uint32_t>{1000, 1001};
  capability.expires_ms = 5000;
  capability.issued = file.name_stamp;
  delta.upsert[merged::capability_key(merged::CapabilityKey{})] = capability;
  delta.erase.push_back(merged::file_key(merged::make_ino(1, 2)));
  out.push_back(with_pick(pick_delta, merged::encode_delta(delta)));
  Writer flat;
  merged::write_flat_item(flat, merged::Conflict{merged::Conflict::Kind::content, {}, file.name_stamp, file});
  out.push_back(with_pick(pick_flat, flat.take()));
  const std::vector<Item> items{sample_entry(), sample_hole(), sample_keyed(), merged::XattrEntry{Bytes{1, 2}}, link, placement, capability};
  for (const Item& item : items) {
    Writer more;
    merged::write_flat_item(more, item);
    out.push_back(with_pick(pick_flat, more.take()));
  }
  const merged::Values values;
  const auto form = merged::tree_form();
  dagda::heads::MemoryTreeNodeStore store;
  dagda::heads::TreeChildWriter writer(store, form, values);
  Writer tree;
  values.encode(tree, file, writer);
  out.push_back(with_pick(pick_tree, tree.take()));
  for (const Item& item : items) {
    Writer more;
    values.encode(more, item, writer);
    out.push_back(with_pick(pick_tree, more.take()));
  }
  return out;
});

}  // namespace
}  // namespace ath::fuzz
