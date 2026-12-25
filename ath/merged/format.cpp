//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "ath/merged/format.h"

#include <algorithm>
#include <array>
#include <memory>
#include <stdexcept>
#include <type_traits>
#include <utility>

#include "ath/meta/rules.h"

namespace ath::merged {

using dagda::heads::State;
using dagda::heads::TreeChildReader;
using dagda::heads::TreeChildWriter;
using dagda::heads::TreeRecordShape;
using dagda::heads::TreeReferences;
using dannan::net::DecodeError;
using dannan::net::Reader;
using dannan::net::Writer;

namespace {

using Magic8 = std::array<uint8_t, 8>;

constexpr Magic8 magic(const char (&text)[9]) {
  Magic8 out{};
  for (size_t i = 0; i < 8; ++i) out[i] = static_cast<uint8_t>(text[i]);
  return out;
}

constexpr Magic8 head_magic = magic("ATHMHED1");
constexpr Magic8 delta_magic = magic("ATHMDLT1");
constexpr Magic8 genesis_magic = magic("ATHMGEN1");

// An item's leading byte.
constexpr uint8_t tag_file = 1;
constexpr uint8_t tag_name = 2;
constexpr uint8_t tag_listed = 3;
constexpr uint8_t tag_conflict = 4;
constexpr uint8_t tag_extent = 5;
constexpr uint8_t tag_volume = 6;
constexpr uint8_t tag_xattr = 7;
constexpr uint8_t tag_link = 8;
// The volume record's own layout (decision 45): a later one is refused.
constexpr uint8_t volume_version = 1;
constexpr uint8_t tag_placement = 9;
// The placement's own layout (decision 82): a later one is refused.
constexpr uint8_t placement_version = 1;
constexpr uint8_t tag_capability = 10;
// The capability's own layout (decision 96): a later one is refused.
constexpr uint8_t capability_version = 1;
constexpr uint8_t capability_read_only = 1;
constexpr uint8_t capability_any_user = 2;
constexpr uint8_t capability_any_group = 4;
constexpr uint8_t capability_revoked = 8;
constexpr uint8_t capability_flags = capability_read_only | capability_any_user | capability_any_group | capability_revoked;

// How a record holds its extents in the tree.
constexpr uint8_t extents_none = 0;
constexpr uint8_t extents_inline = 1;
constexpr uint8_t extents_child = 2;
// Decision 40: the size alone; the extents are 'e' entries.
constexpr uint8_t extents_keyed = 3;

// One range as a child sequence or a record holds it: offset, piece name, object id, length, piece
// offset, piece size, stamp, an append's group, and the stamp a fixed append was laid under. The
// boundary is the offset and piece name; the DATA, the object id. A punched range has no piece: its piece fields are all zero, which no piece's
// size is.
constexpr size_t stamp_bytes = 8 + 16 + 16 + 8;
constexpr size_t extent_record_bytes = 8 + data::piece_name_size + object_id_size + 8 + 8 + 8 + 3 * stamp_bytes;
constexpr size_t boundary_bytes = 8 + data::piece_name_size;
constexpr size_t object_at = boundary_bytes;
constexpr size_t piece_size_at = object_at + object_id_size + 8 + 8;

constexpr char key_file = 'f';
constexpr char key_name = 'n';
constexpr char key_listing = 'l';
constexpr char key_conflict = 'x';
constexpr char key_extent = 'e';
constexpr char key_conflict_extent = 'y';
constexpr char key_volume = 'v';
constexpr char key_xattr = 'a';
constexpr char key_conflict_xattr = 'b';
constexpr char key_link = 'h';
constexpr char key_placement = 'p';
constexpr char key_capability = 'c';
constexpr size_t extent_key_bytes = 1 + 8 + 8;
constexpr size_t conflict_key_bytes = 1 + 8 + 1 + 16 + 8;
constexpr size_t conflict_extent_key_bytes = conflict_key_bytes + 8;

void put_be64(std::string& out, uint64_t value) {
  for (int shift = 56; shift >= 0; shift -= 8) out.push_back(static_cast<char>(static_cast<uint8_t>(value >> shift)));
}

uint64_t get_be64(std::string_view in, size_t at) {
  uint64_t value = 0;
  for (size_t i = 0; i < 8; ++i) value = (value << 8) | static_cast<uint8_t>(in[at + i]);
  return value;
}

bool valid_name(std::string_view name) {
  if (name.empty() || name.size() > meta::name_max) return false;
  if (name == "." || name == "..") return false;
  return name.find('/') == std::string_view::npos && name.find('\0') == std::string_view::npos;
}

bool known_type(meta::Type type) { return type >= meta::Type::regular && type <= meta::Type::block_device; }

void write_stamp(Writer& out, const Stamp& stamp) {
  out.i64(stamp.time);
  out.fixed(stamp.node.bytes);
  out.fixed(stamp.dot.author.bytes);
  out.u64(stamp.dot.sequence);
}

Stamp read_stamp(Reader& in) {
  Stamp stamp;
  stamp.time = in.i64();
  stamp.node.bytes = in.fixed<16>();
  stamp.dot.author.bytes = in.fixed<16>();
  stamp.dot.sequence = in.u64();
  return stamp;
}

// Why a range's length, piece and place in it cannot be stored, or nothing when they can.
std::optional<std::string> piece_fault(uint64_t length, const std::optional<data::PieceRef>& piece, uint64_t piece_offset) {
  if (length == 0) return "an empty extent";
  if (length > data::max_file_size) return "an extent past the largest file";
  if (!piece) return piece_offset == 0 ? std::nullopt : std::optional<std::string>("a punched range with a place in a piece");
  if (piece->name.size() != data::piece_name_size) return "a piece name that is not a digest";
  if (piece->object.size() != object_id_size) return "a piece's object id that is not Dagda's";
  if (piece_offset > piece->size || length > piece->size - piece_offset) return "an extent past its piece";
  return std::nullopt;
}

// Why an extent entry cannot be stored whatever its offset, or nothing when it can.
std::optional<std::string> entry_fault(const ExtentEntry& entry) {
  if (!entry.piece && entry.group != Stamp{}) return "an append with no piece";
  if (entry.laid != Stamp{} && (!entry.piece || entry.group != Stamp{})) return "a fixed append with no piece, or still in a group";
  return piece_fault(entry.length, entry.piece, entry.piece_offset);
}

// A piece as its name, object id and size, each zero for none; its reader refuses a part of one.
constexpr std::array<uint8_t, data::piece_name_size> no_name{};
constexpr std::array<uint8_t, object_id_size> no_object{};

std::span<const uint8_t> name_bytes(const std::optional<data::PieceRef>& piece) { return piece ? std::span<const uint8_t>(piece->name) : no_name; }
std::span<const uint8_t> object_bytes(const std::optional<data::PieceRef>& piece) { return piece ? std::span<const uint8_t>(piece->object) : no_object; }

std::optional<data::PieceRef> piece_of(std::span<const uint8_t> name, std::span<const uint8_t> object, uint64_t size) {
  if (size == 0) {
    if (!std::ranges::equal(name, no_name) || !std::ranges::equal(object, no_object)) throw DecodeError("merged format: a piece of no size");
    return std::nullopt;
  }
  data::PieceRef piece;
  piece.name.assign(name.begin(), name.end());
  piece.object.assign(object.begin(), object.end());
  piece.size = size;
  return piece;
}

ObjectId object_of(std::span<const uint8_t> object) {
  ObjectId id;
  std::copy(object.begin(), object.end(), id.bytes.begin());
  return id;
}

void write_volume(Writer& out, const Volume& volume) {
  if (const auto fault = volume_fault(volume)) throw std::invalid_argument("merged format: " + *fault);
  out.u8(volume_version);
  out.u64(volume.extent_size);
  out.u32(static_cast<uint32_t>(volume.limits.name_max));
  out.u32(static_cast<uint32_t>(volume.limits.symlink_max));
  out.u32(static_cast<uint32_t>(volume.limits.xattr_value_max));
  out.u32(volume.limits.link_max);
}

Volume read_volume(Reader& in) {
  if (in.u8() != volume_version) throw DecodeError("merged format: a volume record of a version not known");
  Volume volume;
  volume.extent_size = in.u64();
  volume.limits.name_max = in.u32();
  volume.limits.symlink_max = in.u32();
  volume.limits.xattr_value_max = in.u32();
  volume.limits.link_max = in.u32();
  if (const auto fault = volume_fault(volume)) throw DecodeError("merged format: " + *fault);
  return volume;
}

void write_placement(Writer& out, const Placement& placement) {
  if (const auto fault = placement_fault(placement)) throw std::invalid_argument("merged format: " + *fault);
  out.u8(placement_version);
  out.u8(static_cast<uint8_t>(placement.state));
  out.u32(placement.copies);
  out.u32(static_cast<uint32_t>(placement.stamps.size()));
  for (const auto& stamp : placement.stamps) write_stamp(out, stamp);
}

Placement read_placement(Reader& in) {
  if (in.u8() != placement_version) throw DecodeError("merged format: a placement of a version not known");
  Placement placement;
  placement.state = static_cast<Placement::State>(in.u8());
  placement.copies = in.u32();
  // One a node at most in what an honest merge writes; the bytes there are bound it here.
  const uint32_t stamps = in.u32();
  for (uint32_t i = 0; i < stamps; ++i) placement.stamps.push_back(read_stamp(in));
  if (const auto fault = placement_fault(placement)) throw DecodeError("merged format: " + *fault);
  return placement;
}

// The ids a capability names, counted and ascending; any is none, which its flag tells from nobody.
void write_ids(Writer& out, const std::optional<std::set<uint32_t>>& ids) {
  out.u32(ids ? static_cast<uint32_t>(ids->size()) : 0);
  if (!ids) return;
  for (const uint32_t id : *ids) out.u32(id);
}

std::optional<std::set<uint32_t>> read_ids(Reader& in, bool any) {
  const uint32_t count = in.u32();
  if (any) {
    if (count != 0) throw DecodeError("merged format: a capability for any id that lists some");
    return std::nullopt;
  }
  if (count > capability_ids_max) throw DecodeError("merged format: a capability of too many ids");
  std::set<uint32_t> ids;
  for (uint32_t i = 0; i < count; ++i) {
    const uint32_t id = in.u32();
    if (!ids.empty() && id <= *ids.rbegin()) throw DecodeError("merged format: a capability's ids out of order");
    ids.insert(ids.end(), id);
  }
  return ids;
}

void write_capability(Writer& out, const CapabilityEntry& entry) {
  if (const auto fault = capability_fault(entry)) throw std::invalid_argument("merged format: " + *fault);
  uint8_t flags = 0;
  if (entry.read_only) flags |= capability_read_only;
  if (!entry.uids) flags |= capability_any_user;
  if (!entry.gids) flags |= capability_any_group;
  if (entry.revoked) flags |= capability_revoked;
  out.u8(capability_version);
  out.u8(flags);
  out.fixed(entry.certificate);
  out.u64(entry.root.ino);
  out.u64(entry.root.generation);
  out.u64(entry.expires_ms);
  out.u64(entry.quota.bytes);
  out.u64(entry.quota.inodes);
  write_ids(out, entry.uids);
  write_ids(out, entry.gids);
  out.fixed(entry.proof);
  write_stamp(out, entry.issued);
}

CapabilityEntry read_capability(Reader& in) {
  if (in.u8() != capability_version) throw DecodeError("merged format: a capability of a version not known");
  const uint8_t flags = in.u8();
  if ((flags & ~capability_flags) != 0) throw DecodeError("merged format: a capability's flag not known");
  CapabilityEntry entry;
  entry.read_only = (flags & capability_read_only) != 0;
  entry.revoked = (flags & capability_revoked) != 0;
  entry.certificate = in.fixed<32>();
  entry.root.ino = in.u64();
  entry.root.generation = in.u64();
  entry.expires_ms = in.u64();
  entry.quota.bytes = in.u64();
  entry.quota.inodes = in.u64();
  entry.uids = read_ids(in, (flags & capability_any_user) != 0);
  entry.gids = read_ids(in, (flags & capability_any_group) != 0);
  entry.proof = in.fixed<48>();
  entry.issued = read_stamp(in);
  if (const auto fault = capability_fault(entry)) throw DecodeError("merged format: " + *fault);
  return entry;
}

void write_entry(Writer& out, const ExtentEntry& entry) {
  if (const auto fault = entry_fault(entry)) throw std::invalid_argument("merged format: " + *fault);
  out.u64(entry.length);
  out.u64(entry.piece_offset);
  out.u64(entry.piece ? entry.piece->size : 0);
  out.raw(name_bytes(entry.piece));
  out.raw(object_bytes(entry.piece));
  write_stamp(out, entry.stamp);
  write_stamp(out, entry.group);
  write_stamp(out, entry.laid);
}

ExtentEntry read_entry(Reader& in) {
  ExtentEntry entry;
  entry.length = in.u64();
  entry.piece_offset = in.u64();
  const uint64_t piece_size = in.u64();
  const auto name = in.view(data::piece_name_size);
  const auto object = in.view(object_id_size);
  entry.piece = piece_of(name, object, piece_size);
  entry.stamp = read_stamp(in);
  entry.group = read_stamp(in);
  entry.laid = read_stamp(in);
  if (const auto fault = entry_fault(entry)) throw DecodeError("merged format: " + *fault);
  return entry;
}

void write_xattr(Writer& out, const XattrEntry& entry) {
  if (entry.value.size() > meta::xattr_value_max) throw std::invalid_argument("merged format: an extended attribute's value past its bound");
  out.bytes(entry.value);
}

XattrEntry read_xattr(Reader& in) { return XattrEntry{in.bytes(meta::xattr_value_max)}; }

void write_name(Writer& out, const NameLink& link) {
  if (link.ino == 0) throw std::invalid_argument("merged format: a name naming inode 0");
  if (link.link == link.ino) throw std::invalid_argument("merged format: a further name under its file's number");
  out.u64(link.ino);
  out.u64(link.link);
}

NameLink read_name(Reader& in) {
  NameLink link;
  link.ino = in.u64();
  link.link = in.u64();
  if (link.ino == 0) throw DecodeError("merged format: a name naming inode 0");
  if (link.link == link.ino) throw DecodeError("merged format: a further name under its file's number");
  return link;
}

void write_link(Writer& out, const LinkEntry& link) {
  if (const auto fault = link_fault(link)) throw std::invalid_argument("merged format: " + *fault);
  out.u64(link.ino);
  write_stamp(out, link.file_born);
  out.u64(link.parent);
  out.string(link.name);
  write_stamp(out, link.name_stamp);
  write_stamp(out, link.born);
}

LinkEntry read_link(Reader& in) {
  LinkEntry link;
  link.ino = in.u64();
  link.file_born = read_stamp(in);
  link.parent = in.u64();
  link.name = in.string(meta::name_max);
  link.name_stamp = read_stamp(in);
  link.born = read_stamp(in);
  if (const auto fault = link_fault(link)) throw DecodeError("merged format: " + *fault);
  return link;
}

// An attribute's name as a key holds it: 1 to xattr_name_max bytes, no NUL.
bool valid_xattr_name(std::string_view name) { return !name.empty() && name.size() <= meta::xattr_name_max && name.find('\0') == std::string_view::npos; }

bool known_conflict_kind(uint8_t kind) { return kind >= static_cast<uint8_t>(Conflict::Kind::content) && kind <= static_cast<uint8_t>(Conflict::Kind::cycle); }

// The ranges as fixed records. Throws std::invalid_argument for one that cannot be stored.
Bytes extent_records(const Ranges& ranges) {
  Writer out;
  for (const auto& range : ranges.ranges()) {
    if (const auto fault = piece_fault(range.length, range.piece, range.piece_offset)) throw std::invalid_argument("merged format: " + *fault);
    out.u64(range.offset);
    out.raw(name_bytes(range.piece));
    out.raw(object_bytes(range.piece));
    out.u64(range.length);
    out.u64(range.piece_offset);
    out.u64(range.piece ? range.piece->size : 0);
    write_stamp(out, range.stamp);
    write_stamp(out, range.group);
    write_stamp(out, range.laid);
  }
  return out.take();
}

// The ranges `count` records make under `bounds`, in the one form an edit or a merge gives them.
Ranges rebuild(const Bounds& bounds, std::span<const uint8_t> records, uint64_t count) {
  if (records.size() != count * extent_record_bytes) throw DecodeError("merged format: extent records are not their count");
  std::vector<Range> ranges;
  ranges.reserve(count);
  Reader in(records);
  for (uint64_t i = 0; i < count; ++i) {
    Range range;
    range.offset = in.u64();
    const auto name = in.view(data::piece_name_size);
    const auto object = in.view(object_id_size);
    range.length = in.u64();
    range.piece_offset = in.u64();
    range.piece = piece_of(name, object, in.u64());
    range.stamp = read_stamp(in);
    range.group = read_stamp(in);
    range.laid = read_stamp(in);
    ranges.push_back(std::move(range));
  }
  auto built = Ranges::of(bounds, ranges);
  if (!built) throw DecodeError("merged format: extents out of order or out of their bounds");
  if (built->count() != count) throw DecodeError("merged format: one extent held as two");
  return std::move(*built);
}

void write_bounds(Writer& out, const Bounds& bounds) {
  out.u64(bounds.size_set);
  write_stamp(out, bounds.size_stamp);
  write_stamp(out, bounds.tail_stamp);
}

Bounds read_bounds(Reader& in) {
  Bounds bounds;
  bounds.size_set = in.u64();
  if (bounds.size_set > data::max_file_size) throw DecodeError("merged format: a size past the largest file");
  bounds.size_stamp = read_stamp(in);
  bounds.tail_stamp = read_stamp(in);
  return bounds;
}

// Everything of a record but its extents.
void write_fields(Writer& out, const FileRecord& record) {
  if (const auto fault = record_fault(record)) throw std::invalid_argument("merged format: " + *fault);
  if (record.partial) throw std::logic_error("merged format: a record read without its extents is written back");
  out.u64(record.ino);
  out.u8(static_cast<uint8_t>(record.type));
  out.u32(record.mode);
  out.u32(record.uid);
  out.u32(record.gid);
  out.u64(record.rdev);
  out.u8(record.atime ? 1 : 0);
  if (record.atime) out.i64(*record.atime);
  out.i64(record.mtime);
  out.i64(record.ctime);
  out.u32(record.subdirs);
  out.u64(record.entries);
  out.u32(record.links);
  write_stamp(out, record.born);
  out.u64(record.parent);
  out.string(record.name);
  write_stamp(out, record.name_stamp);
  write_stamp(out, record.content_stamp);
  out.u32(static_cast<uint32_t>(record.joined_stamps.size()));
  for (const auto& stamp : record.joined_stamps) write_stamp(out, stamp);
  write_stamp(out, record.attr_stamp);
  out.string(record.target);
}

FileRecord read_fields(Reader& in) {
  FileRecord record;
  record.ino = in.u64();
  record.type = static_cast<meta::Type>(in.u8());
  record.mode = in.u32();
  record.uid = in.u32();
  record.gid = in.u32();
  record.rdev = in.u64();
  const uint8_t has_atime = in.u8();
  if (has_atime > 1) throw DecodeError("merged format: an atime neither there nor not");
  if (has_atime == 1) record.atime = in.i64();
  record.mtime = in.i64();
  record.ctime = in.i64();
  record.subdirs = in.u32();
  record.entries = in.u64();
  record.links = in.u32();
  record.born = read_stamp(in);
  record.parent = in.u64();
  record.name = in.string(meta::name_max);
  record.name_stamp = read_stamp(in);
  record.content_stamp = read_stamp(in);
  // One a node at most in what an honest merge writes; the bytes there are bound it here.
  const uint32_t joined = in.u32();
  for (uint32_t i = 0; i < joined; ++i) record.joined_stamps.push_back(read_stamp(in));
  record.attr_stamp = read_stamp(in);
  record.target = in.string(meta::symlink_max);
  return record;
}

// A record's extents as a reader finds them, before any child is fetched.
struct ExtentsSection {
  Bounds bounds;
  uint64_t size = 0;
  uint64_t count = 0;
  std::span<const uint8_t> records;
  std::optional<ObjectId> root;
  bool keyed = false;
  uint64_t stored = 0;
};

ExtentsSection read_tree_extents(Reader& in, size_t inline_max) {
  ExtentsSection section;
  section.bounds = read_bounds(in);
  section.size = in.u64();
  if (section.size > data::max_file_size) throw DecodeError("merged format: a size past the largest file");
  switch (in.u8()) {
    case extents_none:
      break;
    case extents_inline:
      section.count = in.u32();
      if (section.count == 0 || section.count > inline_max) throw DecodeError("merged format: an inline extent count out of its form");
      section.records = in.view(section.count * extent_record_bytes);
      break;
    case extents_keyed:
      section.keyed = true;
      section.stored = in.u64();
      break;
    case extents_child:
      section.count = in.u64();
      if (section.count <= inline_max || section.count > data::max_extents) throw DecodeError("merged format: a child extent count out of its form");
      section.root = ObjectId{in.fixed<32>()};
      break;
    default:
      throw DecodeError("merged format: an extent form not known");
  }
  return section;
}

void write_tree_extents(Writer& out, const FileRecord& record, TreeChildWriter& children) {
  const auto records = extent_records(record.extents);
  const size_t count = record.extents.count();
  write_bounds(out, record.extents.bounds());
  out.u64(record.size());
  if (record.keyed) {
    out.u8(extents_keyed);
    out.u64(record.stored);
  } else if (count == 0) {
    out.u8(extents_none);
  } else if (count <= children.inline_max()) {
    out.u8(extents_inline);
    out.u32(static_cast<uint32_t>(count));
    out.raw(records);
  } else {
    out.u8(extents_child);
    out.u64(count);
    out.fixed(children.build(records).bytes);
  }
}

// The size a record gives beside its ranges: its own where they are not in it, else theirs.
void take_size(FileRecord& record, uint64_t size) {
  if (record.keyed || record.partial) {
    record.apart_size = size;
  } else if (record.extents.size() != size) {
    throw DecodeError("merged format: a size that is not the extents'");
  }
}

// A record's whole value in the tree: fields, then extents.
FileRecord read_tree_record(Reader& in, const TreeChildReader& children, bool with_children, size_t inline_max) {
  auto record = read_fields(in);
  const auto section = read_tree_extents(in, inline_max);
  if (section.root && with_children) {
    Bytes records;
    children.read(*section.root, records, section.count);
    record.extents = rebuild(section.bounds, records, section.count);
  } else {
    record.partial = section.root.has_value();
    record.extents = rebuild(section.bounds, section.records, record.partial ? 0 : section.count);
  }
  record.keyed = section.keyed;
  record.stored = section.stored;
  take_size(record, section.size);
  if (const auto fault = record_fault(record)) throw DecodeError("merged format: " + *fault);
  return record;
}

void write_flat_record(Writer& out, const FileRecord& record) {
  write_fields(out, record);
  write_bounds(out, record.extents.bounds());
  out.u64(record.size());
  out.u8(record.keyed ? 1 : 0);
  if (record.keyed) out.u64(record.stored);
  out.u32(static_cast<uint32_t>(record.extents.count()));
  out.raw(extent_records(record.extents));
}

FileRecord read_flat_record(Reader& in) {
  auto record = read_fields(in);
  const auto bounds = read_bounds(in);
  const uint64_t size = in.u64();
  if (size > data::max_file_size) throw DecodeError("merged format: a size past the largest file");
  const uint8_t keyed = in.u8();
  if (keyed > 1) throw DecodeError("merged format: an extent form not known");
  const uint64_t stored = keyed == 1 ? in.u64() : 0;
  const uint32_t count = in.u32();
  if (count > data::max_extents) throw DecodeError("merged format: more extents than a map holds");
  const auto records = in.view(count * extent_record_bytes);
  record.extents = rebuild(bounds, records, count);
  record.keyed = keyed == 1;
  record.stored = stored;
  take_size(record, size);
  if (const auto fault = record_fault(record)) throw DecodeError("merged format: " + *fault);
  return record;
}

Conflict::Kind read_conflict_kind(Reader& in) {
  const uint8_t kind = in.u8();
  if (kind < static_cast<uint8_t>(Conflict::Kind::content) || kind > static_cast<uint8_t>(Conflict::Kind::cycle))
    throw DecodeError("merged format: a conflict kind not known");
  return static_cast<Conflict::Kind>(kind);
}

// The records an item holds: a file's, a conflict's alternative; none for an index entry.
const FileRecord* record_of(const Item& item) {
  if (const auto* file = std::get_if<FileRecord>(&item)) return file;
  if (const auto* conflict = std::get_if<Conflict>(&item)) return &conflict->alternative;
  return nullptr;
}

TreeReferences record_references(const FileRecord& record, TreeChildWriter& children) {
  if (record.partial) throw std::logic_error("merged format: a record read without its extents is counted");
  TreeReferences out;
  const auto records = extent_records(record.extents);
  out.items = record.extents.count();
  for (const auto& range : record.extents.ranges()) {
    if (range.piece) out.data.push_back(object_of(range.piece->object));
  }
  if (out.items > children.inline_max()) (void)children.build(records);
  return out;
}

// The DATA a fixed extent record names, none for a punched range.
std::optional<ObjectId> record_object(std::span<const uint8_t> record) {
  if (std::ranges::all_of(record.subspan(piece_size_at, 8), [](uint8_t byte) { return byte == 0; })) return std::nullopt;
  return object_of(record.subspan(object_at, object_id_size));
}

void shape_record(Reader& in, TreeRecordShape& out, size_t inline_max) {
  (void)read_fields(in);
  const auto section = read_tree_extents(in, inline_max);
  out.items = section.count;
  out.child_root = section.root;
  for (uint64_t i = 0; i < section.count && !section.root; ++i) {
    if (const auto id = record_object(section.records.subspan(i * extent_record_bytes, extent_record_bytes))) out.data.push_back(*id);
  }
}

// Each prefix and its holder, ascending by prefix.
void write_prefixes(Writer& out, const std::map<Prefix, NodeId>& prefixes) {
  out.u32(static_cast<uint32_t>(prefixes.size()));
  for (const auto& [prefix, node] : prefixes) {
    out.u32(prefix);
    out.fixed(node.bytes);
  }
}

std::map<Prefix, NodeId> read_prefixes(Reader& in) {
  const uint32_t count = in.u32();
  if (count > prefix_max) throw DecodeError("merged format: more prefixes than there are");
  std::map<Prefix, NodeId> prefixes;
  for (uint32_t i = 0; i < count; ++i) {
    const Prefix prefix = in.u32();
    NodeId node;
    node.bytes = in.fixed<16>();
    if (prefix == 0 || prefix > prefix_max) throw DecodeError("merged format: a prefix out of its bounds");
    if (!prefixes.empty() && !(prefixes.rbegin()->first < prefix)) throw DecodeError("merged format: prefixes out of order");
    prefixes.emplace(prefix, node);
  }
  return prefixes;
}

// Why the prefixes cannot stand, or nothing.
std::optional<std::string> numbering_fault(const std::map<Prefix, NodeId>& prefixes) {
  if (prefixes.empty()) return std::nullopt;
  if (prefixes.begin()->first == 0) return "prefix 0 given to a node";
  if (prefixes.rbegin()->first > prefix_max) return "a prefix past the largest";
  return std::nullopt;
}

std::optional<std::string> head_fault(const Head& head) {
  if (head.floor == 0) {
    const bool empty = head.clock.empty() && head.merge_parents.empty() && !head.root && head.prefixes.empty() && head.application.empty();
    return empty ? std::nullopt : std::optional<std::string>("genesis holds nothing");
  }
  if (head.application.size() > application_max) return "an application root past its bound";
  return numbering_fault(head.prefixes);
}

// Dagda's clock, refused unless in its written order, so a head reads back to its own bytes. `all`
// is what `in` reads from.
HeadClock read_clock(Reader& in, std::span<const uint8_t> all) {
  const size_t start = all.size() - in.remaining();
  auto clock = dagda::heads::decode_clock(in);
  const size_t end = all.size() - in.remaining();
  Writer again;
  dagda::heads::encode_clock(again, clock);
  const auto read = all.subspan(start, end - start);
  if (!std::equal(again.data().begin(), again.data().end(), read.begin(), read.end())) throw DecodeError("merged format: a clock out of order");
  return clock;
}

bool magic_is(std::span<const uint8_t> bytes, const Magic8& expected) {
  return bytes.size() >= 8 && std::equal(expected.begin(), expected.end(), bytes.begin());
}

const Head& head_cast(const State& state) {
  if (!state) throw std::logic_error("merged format: no state");
  return *static_cast<const Head*>(state.get());
}

}  // namespace

// ---- Keys -------------------------------------------------------------------

std::string file_key(Ino ino) {
  std::string key(1, key_file);
  put_be64(key, ino);
  return key;
}

std::string name_prefix(Ino parent) {
  std::string key(1, key_name);
  put_be64(key, parent);
  return key;
}

std::string name_key(Ino parent, const std::string& name) { return name_prefix(parent) + name; }

std::string listing_prefix(Ino parent) {
  std::string key(1, key_listing);
  put_be64(key, parent);
  return key;
}

std::string listing_key(Ino parent, Ino ino) {
  auto key = listing_prefix(parent);
  put_be64(key, ino);
  return key;
}

std::string conflict_prefix(Ino ino) {
  std::string key(1, key_conflict);
  put_be64(key, ino);
  return key;
}

std::string conflict_key(const Conflict& conflict) {
  const auto& stamp = conflict.yielded;
  auto key = conflict_prefix(conflict.alternative.ino);
  key.push_back(static_cast<char>(conflict.kind));
  key.append(reinterpret_cast<const char*>(stamp.dot.author.bytes.data()), stamp.dot.author.bytes.size());
  put_be64(key, stamp.dot.sequence);
  return key;
}

std::string conflicts_prefix() { return std::string(1, key_conflict); }

std::string extent_prefix(Ino ino) {
  std::string key(1, key_extent);
  put_be64(key, ino);
  return key;
}

std::string extent_key(Ino ino, uint64_t end) {
  auto key = extent_prefix(ino);
  put_be64(key, end);
  return key;
}

std::optional<std::pair<Ino, uint64_t>> extent_of_key(std::string_view key) {
  if (key.size() != extent_key_bytes || key[0] != key_extent) return std::nullopt;
  return std::make_pair(get_be64(key, 1), get_be64(key, 9));
}

std::string conflict_extent_prefix(const std::string& conflict_key) {
  std::string key = conflict_key;
  if (!key.empty()) key[0] = key_conflict_extent;
  return key;
}

std::string conflict_extent_key(const std::string& conflict_key, uint64_t end) {
  auto key = conflict_extent_prefix(conflict_key);
  put_be64(key, end);
  return key;
}

std::string conflict_extents_prefix(Ino ino) {
  std::string key(1, key_conflict_extent);
  put_be64(key, ino);
  return key;
}

std::optional<std::pair<std::string, uint64_t>> conflict_extent_of_key(std::string_view key) {
  if (key.size() != conflict_extent_key_bytes || key[0] != key_conflict_extent) return std::nullopt;
  std::string conflict(key.substr(0, conflict_key_bytes));
  conflict[0] = key_conflict;
  return std::make_pair(std::move(conflict), get_be64(key, conflict_key_bytes));
}

std::string xattr_prefix(Ino ino) {
  std::string key(1, key_xattr);
  put_be64(key, ino);
  return key;
}

std::string xattr_key(Ino ino, std::string_view name) {
  auto key = xattr_prefix(ino);
  key.append(name);
  return key;
}

std::optional<std::pair<Ino, std::string>> xattr_of_key(std::string_view key) {
  if (key.size() <= 9 || key[0] != key_xattr) return std::nullopt;
  return std::make_pair(get_be64(key, 1), std::string(key.substr(9)));
}

std::string conflict_xattr_prefix(const std::string& conflict_key) {
  std::string key = conflict_key;
  if (!key.empty()) key[0] = key_conflict_xattr;
  return key;
}

std::string conflict_xattr_key(const std::string& conflict_key, std::string_view name) {
  auto key = conflict_xattr_prefix(conflict_key);
  key.append(name);
  return key;
}

std::array<std::string, 2> content_prefixes(Ino ino) { return {extent_prefix(ino), xattr_prefix(ino)}; }

std::optional<Ino> content_of_key(std::string_view key) {
  if (const auto extent = extent_of_key(key)) return extent->first;
  if (const auto xattr = xattr_of_key(key)) return xattr->first;
  return std::nullopt;
}

std::string content_key_for(std::string_view key, Ino ino) {
  if (!content_of_key(key)) throw std::logic_error("merged format: moving a key that is no content entry");
  std::string out(1, key[0]);
  put_be64(out, ino);
  out.append(key.substr(9));
  return out;
}

std::array<std::string, 2> conflict_content_prefixes(const std::string& conflict_key) {
  return {conflict_extent_prefix(conflict_key), conflict_xattr_prefix(conflict_key)};
}

std::array<std::string, 2> conflict_contents_prefixes(Ino ino) {
  std::string xattrs(1, key_conflict_xattr);
  put_be64(xattrs, ino);
  return {conflict_extents_prefix(ino), xattrs};
}

std::optional<std::string> conflict_content_of_key(std::string_view key) {
  if (key.size() <= conflict_key_bytes) return std::nullopt;
  if (key[0] != key_conflict_extent && key[0] != key_conflict_xattr) return std::nullopt;
  if (key[0] == key_conflict_extent && key.size() != conflict_extent_key_bytes) return std::nullopt;
  std::string conflict(key.substr(0, conflict_key_bytes));
  conflict[0] = key_conflict;
  return conflict;
}

std::string conflict_content_key(const std::string& conflict_key, std::string_view key) {
  if (extent_of_key(key)) return conflict_extent_prefix(conflict_key) + std::string(key.substr(9));
  if (xattr_of_key(key)) return conflict_xattr_prefix(conflict_key) + std::string(key.substr(9));
  throw std::logic_error("merged format: keeping a key that is no content entry");
}

std::string conflict_content_moved(std::string_view key, const std::string& conflict_key) {
  if (!conflict_content_of_key(key)) throw std::logic_error("merged format: moving a key that is no conflict's content entry");
  const std::string tail(key.substr(conflict_key_bytes));
  return key[0] == key_conflict_extent ? conflict_extent_prefix(conflict_key) + tail : conflict_xattr_prefix(conflict_key) + tail;
}

std::optional<std::string> volume_fault(const Volume& volume) {
  const uint64_t size = volume.extent_size;
  if (size < volume_extent_min || size > volume_extent_max || (size & (size - 1)) != 0) return "an extent size out of its bounds or not a power of two";
  return meta::limits_fault(volume.limits);
}

std::string volume_key() { return std::string(1, key_volume); }

std::optional<std::string> placement_fault(const Placement& placement) {
  switch (placement.state) {
    case Placement::State::whole:
      break;
    case Placement::State::filling:
      return "a placement of filling, which this version does not serve";
    case Placement::State::spread:
      return "a placement of spread, which this version does not serve";
    default:
      return "a placement of a state not known";
  }
  if (placement.copies == 0) return "a placement of no copies";
  const auto descends = [](const Stamp& a, const Stamp& b) { return !(a < b); };
  if (std::adjacent_find(placement.stamps.begin(), placement.stamps.end(), descends) != placement.stamps.end()) {
    return "a placement's changes out of order";
  }
  return std::nullopt;
}

std::string placement_key() { return std::string(1, key_placement); }

std::optional<std::string> capability_fault(const CapabilityEntry& entry) {
  if (entry.root.ino == 0) return "a capability of no root";
  if (entry.root.generation == 0) return "a capability whose root may be any file of its number";
  if (entry.expires_ms == 0) return "a capability that never ends";
  for (const auto* ids : {&entry.uids, &entry.gids}) {
    if (!*ids) continue;
    if ((*ids)->empty()) return "a capability for nobody";
    if ((*ids)->size() > capability_ids_max) return "a capability of too many ids";
  }
  return std::nullopt;
}

std::string capability_key(const CapabilityKey& id) { return capabilities_prefix() + std::string(id.begin(), id.end()); }

std::optional<CapabilityKey> capability_of_key(std::string_view key) {
  CapabilityKey id{};
  if (key.size() != 1 + id.size() || key[0] != key_capability) return std::nullopt;
  std::copy(key.begin() + 1, key.end(), id.begin());
  return id;
}

std::string capabilities_prefix() { return std::string(1, key_capability); }

std::string link_key(Ino number) {
  std::string key(1, key_link);
  put_be64(key, number);
  return key;
}

std::optional<Ino> link_of_key(std::string_view key) {
  if (key.size() != 9 || key[0] != key_link) return std::nullopt;
  return get_be64(key, 1);
}

std::string links_prefix() { return std::string(1, key_link); }

uint64_t stored_bytes(const Ranges& ranges) {
  uint64_t stored = 0;
  for (const auto& range : ranges.ranges()) {
    if (range.piece) stored += range.length;
  }
  return stored;
}

uint64_t stored_bytes(const FileRecord& record) { return record.keyed ? record.stored : stored_bytes(record.extents); }

std::optional<std::string> link_fault(const LinkEntry& link) {
  if (link.ino == 0) return "a further name of inode 0";
  if (link.parent == 0 || link.parent == link.ino) return "a further name without a parent";
  if (!valid_name(link.name)) return "a name that is not one";
  return std::nullopt;
}

std::optional<Ino> listed_ino(std::string_view key) {
  if (key.size() != 17 || key[0] != key_listing) return std::nullopt;
  return get_be64(key, 9);
}

bool valid_key(std::string_view key) {
  if (key.empty()) return false;
  switch (key[0]) {
    case key_file:
      return key.size() == 9 && get_be64(key, 1) != 0;
    case key_name:
      return key.size() > 9 && valid_name(key.substr(9));
    case key_listing:
      return key.size() == 17 && get_be64(key, 9) != 0;
    case key_conflict: {
      if (key.size() != conflict_key_bytes) return false;
      const auto kind = static_cast<uint8_t>(key[9]);
      return kind >= static_cast<uint8_t>(Conflict::Kind::content) && kind <= static_cast<uint8_t>(Conflict::Kind::cycle);
    }
    case key_extent:
      return key.size() == extent_key_bytes && get_be64(key, 1) != 0 && get_be64(key, 9) != 0 && get_be64(key, 9) <= data::max_file_size;
    case key_conflict_extent: {
      if (key.size() != conflict_extent_key_bytes || get_be64(key, 1) == 0) return false;
      const auto kind = static_cast<uint8_t>(key[9]);
      const uint64_t end = get_be64(key, conflict_key_bytes);
      return kind >= static_cast<uint8_t>(Conflict::Kind::content) && kind <= static_cast<uint8_t>(Conflict::Kind::cycle) && end != 0 &&
             end <= data::max_file_size;
    }
    case key_volume:
    case key_placement:
      return key.size() == 1;
    case key_capability:
      return capability_of_key(key).has_value();
    case key_xattr:
      return key.size() > 9 && get_be64(key, 1) != 0 && valid_xattr_name(key.substr(9));
    case key_conflict_xattr:
      return key.size() > conflict_key_bytes && get_be64(key, 1) != 0 && known_conflict_kind(static_cast<uint8_t>(key[9])) &&
             valid_xattr_name(key.substr(conflict_key_bytes));
    case key_link:
      return key.size() == 9 && get_be64(key, 1) != 0;
    default:
      return false;
  }
}

bool valid_entry(std::string_view key, const Item& item) {
  if (!valid_key(key)) return false;
  switch (key[0]) {
    case key_file: {
      const auto* record = std::get_if<FileRecord>(&item);
      return record != nullptr && record->ino == get_be64(key, 1);
    }
    case key_name: {
      const auto* link = std::get_if<NameLink>(&item);
      return link != nullptr && link->ino != 0 && link->link != link->ino;
    }
    case key_link: {
      // A further name's number is no file's, its own file's least of all.
      const auto* link = std::get_if<LinkEntry>(&item);
      return link != nullptr && !link_fault(*link) && link->ino != get_be64(key, 1);
    }
    case key_listing:
      return std::holds_alternative<Listed>(item);
    case key_conflict: {
      const auto* conflict = std::get_if<Conflict>(&item);
      if (conflict == nullptr || conflict_key(*conflict) != key) return false;
      return conflict->kind == Conflict::Kind::content || conflict->yielded == conflict->alternative.name_stamp;
    }
    case key_extent: {
      const auto* entry = std::get_if<ExtentEntry>(&item);
      return entry != nullptr && !entry_fault(*entry) && entry->length <= get_be64(key, 9);
    }
    case key_conflict_extent: {
      const auto* entry = std::get_if<ExtentEntry>(&item);
      return entry != nullptr && !entry_fault(*entry) && entry->length <= get_be64(key, conflict_key_bytes);
    }
    case key_volume: {
      const auto* volume = std::get_if<Volume>(&item);
      return volume != nullptr && !volume_fault(*volume);
    }
    case key_placement: {
      const auto* placement = std::get_if<Placement>(&item);
      return placement != nullptr && !placement_fault(*placement);
    }
    case key_capability: {
      const auto* entry = std::get_if<CapabilityEntry>(&item);
      return entry != nullptr && !capability_fault(*entry);
    }
    case key_xattr:
    case key_conflict_xattr: {
      const auto* entry = std::get_if<XattrEntry>(&item);
      return entry != nullptr && entry->value.size() <= meta::xattr_value_max;
    }
    default:
      return false;
  }
}

Bytes group_bytes(const Stamp& group) {
  if (group == Stamp{}) return {};
  Writer out;
  write_stamp(out, group);
  return out.take();
}

std::optional<Stamp> group_of_bytes(std::span<const uint8_t> bytes) {
  if (bytes.empty()) return Stamp{};
  if (bytes.size() != stamp_bytes) return std::nullopt;
  Reader in(bytes);
  const Stamp group = read_stamp(in);
  if (group == Stamp{}) return std::nullopt;
  return group;
}

std::optional<std::string> record_fault(const FileRecord& record) {
  if (record.ino == 0) return "inode 0";
  if (!known_type(record.type)) return "a file type not known";
  if ((record.mode & ~meta::mode_bits) != 0) return "a mode carrying more than permission bits";
  if (record.ino == meta::root_ino) {
    if (record.type != meta::Type::directory) return "a root that is not a directory";
    if (record.parent != 0 || !record.name.empty()) return "a root with a parent or a name";
  } else if (record.parent == 0) {
    // Unnamed (decision 66): its first name went while further names stand.
    if (!record.name.empty()) return "a name without a parent";
    if (record.links == 0) return "a file without a name";
  } else {
    if (record.parent == record.ino) return "a file its own parent";
    if (!valid_name(record.name)) return "a name that is not one";
  }
  if (record.type == meta::Type::directory && record.links != 0) return "a directory with further names";
  if (record.type == meta::Type::symlink) {
    if (record.target.empty() || record.target.size() > meta::symlink_max) return "a symbolic link's target out of its bounds";
  } else if (!record.target.empty()) {
    return "a target on a file that is not a symbolic link";
  }
  if (record.type == meta::Type::directory) {
    if (record.subdirs > record.entries) return "more subdirectories than entries";
    if (record.subdirs > meta::link_max - 2) return "more subdirectories than links";
  } else if (record.subdirs != 0 || record.entries != 0) {
    return "entry counts on a file that is not a directory";
  }
  if (record.type != meta::Type::regular && (record.size() != 0 || record.extents != Ranges{})) return "contents on a file that is not regular";
  if (record.keyed && record.type != meta::Type::regular) return "keyed extents on a file that is not regular";
  if (record.keyed && record.extents.count() != 0) return "a keyed record holding extents of its own";
  if (record.keyed || record.partial) {
    if (record.apart_size < record.extents.bounds().size_set) return "a size below the one its bounds set";
    if (record.apart_size > data::max_file_size) return "a size past the largest file";
  } else if (record.apart_size != 0) {
    return "a size beside the extents it is of";
  }
  if (!record.partial && !record.extents.whole()) return "appends that do not start at the file's end";
  if (record.keyed && record.stored > record.apart_size) return "a keyed record storing more than its size";
  for (size_t i = 0; i < record.joined_stamps.size(); ++i) {
    const Stamp& after = i + 1 < record.joined_stamps.size() ? record.joined_stamps[i + 1] : record.content_stamp;
    if (!(record.joined_stamps[i] < after)) return "joined changes out of order";
  }
  if (!record.keyed && record.stored != 0) return "a stored count on a record holding its extents";
  return std::nullopt;
}

// ---- Values -----------------------------------------------------------------

void Values::encode(Writer& out, const Item& item, TreeChildWriter& children) const {
  if (const auto* file = std::get_if<FileRecord>(&item)) {
    out.u8(tag_file);
    write_fields(out, *file);
    write_tree_extents(out, *file, children);
  } else if (const auto* link = std::get_if<NameLink>(&item)) {
    out.u8(tag_name);
    write_name(out, *link);
  } else if (std::holds_alternative<Listed>(item)) {
    out.u8(tag_listed);
  } else if (const auto* entry = std::get_if<ExtentEntry>(&item)) {
    out.u8(tag_extent);
    write_entry(out, *entry);
  } else if (const auto* volume = std::get_if<Volume>(&item)) {
    out.u8(tag_volume);
    write_volume(out, *volume);
  } else if (const auto* xattr = std::get_if<XattrEntry>(&item)) {
    out.u8(tag_xattr);
    write_xattr(out, *xattr);
  } else if (const auto* further = std::get_if<LinkEntry>(&item)) {
    out.u8(tag_link);
    write_link(out, *further);
  } else if (const auto* placement = std::get_if<Placement>(&item)) {
    out.u8(tag_placement);
    write_placement(out, *placement);
  } else if (const auto* capability = std::get_if<CapabilityEntry>(&item)) {
    out.u8(tag_capability);
    write_capability(out, *capability);
  } else {
    const auto& conflict = std::get<Conflict>(item);
    out.u8(tag_conflict);
    out.u8(static_cast<uint8_t>(conflict.kind));
    write_stamp(out, conflict.installed);
    write_stamp(out, conflict.yielded);
    write_fields(out, conflict.alternative);
    write_tree_extents(out, conflict.alternative, children);
  }
}

Item Values::decode(Reader& in, const TreeChildReader& children, bool with_children) const {
  switch (in.u8()) {
    case tag_file:
      return read_tree_record(in, children, with_children, _inline_max);
    case tag_name:
      return read_name(in);
    case tag_listed:
      return Listed{};
    case tag_conflict: {
      Conflict conflict;
      conflict.kind = read_conflict_kind(in);
      conflict.installed = read_stamp(in);
      conflict.yielded = read_stamp(in);
      conflict.alternative = read_tree_record(in, children, with_children, _inline_max);
      return conflict;
    }
    case tag_extent:
      return read_entry(in);
    case tag_volume:
      return read_volume(in);
    case tag_xattr:
      return read_xattr(in);
    case tag_link:
      return read_link(in);
    case tag_placement:
      return read_placement(in);
    case tag_capability:
      return read_capability(in);
    default:
      throw DecodeError("merged format: an item kind not known");
  }
}

TreeReferences Values::references(const Item& item, TreeChildWriter& children) const {
  if (const auto* record = record_of(item)) return record_references(*record, children);
  if (const auto* entry = std::get_if<ExtentEntry>(&item)) {
    if (const auto fault = entry_fault(*entry)) throw std::invalid_argument("merged format: " + *fault);
    TreeReferences out;
    if (entry->piece) out.data.push_back(object_of(entry->piece->object));
    return out;
  }
  return {};
}

void Values::skip(Reader& in) const { (void)shape(in); }

TreeRecordShape Values::shape(Reader& in) const {
  TreeRecordShape out;
  switch (in.u8()) {
    case tag_file:
      shape_record(in, out, _inline_max);
      break;
    case tag_name:
      (void)read_name(in);
      break;
    case tag_link:
      (void)read_link(in);
      break;
    case tag_listed:
      break;
    case tag_conflict:
      (void)read_conflict_kind(in);
      (void)read_stamp(in);
      (void)read_stamp(in);
      shape_record(in, out, _inline_max);
      break;
    case tag_extent: {
      const auto entry = read_entry(in);
      if (entry.piece) out.data.push_back(object_of(entry.piece->object));
      break;
    }
    case tag_volume:
      (void)read_volume(in);
      break;
    case tag_xattr:
      (void)read_xattr(in);
      break;
    case tag_placement:
      (void)read_placement(in);
      break;
    case tag_capability:
      (void)read_capability(in);
      break;
    default:
      throw DecodeError("merged format: an item kind not known");
  }
  return out;
}

std::span<const uint8_t> Values::child_boundary(std::span<const uint8_t> record) const {
  if (record.size() != extent_record_bytes) throw DecodeError("merged format: an extent record of the wrong length");
  return record.first(boundary_bytes);
}

std::optional<ObjectId> Values::child_data(std::span<const uint8_t> record) const {
  if (record.size() != extent_record_bytes) throw DecodeError("merged format: an extent record of the wrong length");
  return record_object(record);
}

void write_flat_item(Writer& out, const Item& item) {
  if (const auto* file = std::get_if<FileRecord>(&item)) {
    out.u8(tag_file);
    write_flat_record(out, *file);
  } else if (const auto* link = std::get_if<NameLink>(&item)) {
    out.u8(tag_name);
    write_name(out, *link);
  } else if (std::holds_alternative<Listed>(item)) {
    out.u8(tag_listed);
  } else if (const auto* entry = std::get_if<ExtentEntry>(&item)) {
    out.u8(tag_extent);
    write_entry(out, *entry);
  } else if (const auto* volume = std::get_if<Volume>(&item)) {
    out.u8(tag_volume);
    write_volume(out, *volume);
  } else if (const auto* xattr = std::get_if<XattrEntry>(&item)) {
    out.u8(tag_xattr);
    write_xattr(out, *xattr);
  } else if (const auto* further = std::get_if<LinkEntry>(&item)) {
    out.u8(tag_link);
    write_link(out, *further);
  } else if (const auto* placement = std::get_if<Placement>(&item)) {
    out.u8(tag_placement);
    write_placement(out, *placement);
  } else if (const auto* capability = std::get_if<CapabilityEntry>(&item)) {
    out.u8(tag_capability);
    write_capability(out, *capability);
  } else {
    const auto& conflict = std::get<Conflict>(item);
    out.u8(tag_conflict);
    out.u8(static_cast<uint8_t>(conflict.kind));
    write_stamp(out, conflict.installed);
    write_stamp(out, conflict.yielded);
    write_flat_record(out, conflict.alternative);
  }
}

Item read_flat_item(Reader& in) {
  switch (in.u8()) {
    case tag_file:
      return read_flat_record(in);
    case tag_name:
      return read_name(in);
    case tag_link:
      return read_link(in);
    case tag_listed:
      return Listed{};
    case tag_conflict: {
      Conflict conflict;
      conflict.kind = read_conflict_kind(in);
      conflict.installed = read_stamp(in);
      conflict.yielded = read_stamp(in);
      conflict.alternative = read_flat_record(in);
      return conflict;
    }
    case tag_extent:
      return read_entry(in);
    case tag_volume:
      return read_volume(in);
    case tag_xattr:
      return read_xattr(in);
    case tag_placement:
      return read_placement(in);
    case tag_capability:
      return read_capability(in);
    default:
      throw DecodeError("merged format: an item kind not known");
  }
}

dagda::heads::TreeForm tree_form(dagda::heads::TreeLimits limits) {
  dagda::heads::TreeForm form;
  form.leaf_magic = {'A', 'M', 'L', '1'};
  form.branch_magic = {'A', 'M', 'B', '1'};
  form.child_leaf_magic = {'A', 'M', 'X', '1'};
  form.child_branch_magic = {'A', 'M', 'Y', '1'};
  form.entry_domain = "ath/merged/tree/entry/v1";
  form.branch_domain = "ath/merged/tree/branch/v1";
  form.child_domain = "ath/merged/tree/child/v1";
  form.child_branch_domain = "ath/merged/tree/child-branch/v1";
  form.child_record_bytes = extent_record_bytes;
  form.limits = limits;
  return form;
}

// ---- The head ---------------------------------------------------------------

Bytes encode_head(const Head& head) {
  if (const auto fault = head_fault(head)) throw std::invalid_argument("merged format: " + *fault);
  if (head.floor == 0) return Bytes(genesis_magic.begin(), genesis_magic.end());
  Writer out;
  out.fixed(head_magic);
  out.u32(head.floor);
  dagda::heads::encode_clock(out, head.clock);
  dagda::heads::encode_merge_parents(out, head.merge_parents);
  out.u8(head.root ? 1 : 0);
  if (head.root) out.fixed(head.root->bytes);
  write_prefixes(out, head.prefixes);
  out.bytes(head.application);
  return out.take();
}

Head decode_head(std::span<const uint8_t> payload) {
  if (magic_is(payload, genesis_magic)) {
    if (payload.size() != genesis_magic.size()) throw DecodeError("merged format: a genesis carrying more");
    Head head;
    head.floor = 0;
    return head;
  }
  if (!magic_is(payload, head_magic)) throw DecodeError("merged format: a head form not known");
  const auto body = payload.subspan(head_magic.size());
  Reader in(body);
  Head head;
  head.floor = in.u32();
  if (head.floor == 0) throw DecodeError("merged format: floor 0 past genesis");
  head.clock = read_clock(in, body);
  head.merge_parents = dagda::heads::decode_merge_parents(in);
  switch (in.u8()) {
    case 0:
      break;
    case 1:
      head.root = ObjectId{in.fixed<32>()};
      break;
    default:
      throw DecodeError("merged format: a bad root flag");
  }
  head.prefixes = read_prefixes(in);
  head.application = in.bytes(application_max);
  in.finish();
  if (const auto fault = head_fault(head)) throw DecodeError("merged format: " + *fault);
  return head;
}

Bytes encode_delta(const HeadDelta& delta) {
  if (delta.erase.size() + delta.upsert.size() > delta_changes_max) throw std::invalid_argument("merged format: a delta past its bound");
  if (delta.application && delta.application->size() > application_max) throw std::invalid_argument("merged format: an application root past its bound");
  auto erase = delta.erase;
  std::sort(erase.begin(), erase.end());
  if (std::adjacent_find(erase.begin(), erase.end()) != erase.end()) throw std::invalid_argument("merged format: a key erased twice");
  Writer out;
  out.fixed(delta_magic);
  dagda::heads::encode_clock(out, delta.clock);
  out.u8(delta.merge_parents ? 1 : 0);
  if (delta.merge_parents) dagda::heads::encode_merge_parents(out, *delta.merge_parents);
  out.u8(delta.application ? 1 : 0);
  if (delta.application) out.bytes(*delta.application);
  out.u32(static_cast<uint32_t>(erase.size()));
  for (const auto& key : erase) {
    if (!valid_key(key)) throw std::invalid_argument("merged format: erasing a key that is not one");
    out.string(key);
  }
  out.u32(static_cast<uint32_t>(delta.upsert.size()));
  for (const auto& [key, item] : delta.upsert) {
    if (!valid_entry(key, item)) throw std::invalid_argument("merged format: an entry whose key and value disagree");
    out.string(key);
    write_flat_item(out, item);
  }
  return out.take();
}

HeadDelta decode_delta(std::span<const uint8_t> bytes) {
  if (!magic_is(bytes, delta_magic)) throw DecodeError("merged format: a delta form not known");
  const auto body = bytes.subspan(delta_magic.size());
  Reader in(body);
  HeadDelta delta;
  delta.clock = read_clock(in, body);
  switch (in.u8()) {
    case 0:
      break;
    case 1:
      delta.merge_parents = dagda::heads::decode_merge_parents(in);
      break;
    default:
      throw DecodeError("merged format: a bad merge parents flag");
  }
  switch (in.u8()) {
    case 0:
      break;
    case 1:
      delta.application = in.bytes(application_max);
      break;
    default:
      throw DecodeError("merged format: a bad application flag");
  }
  const uint32_t erasing = in.u32();
  if (erasing > delta_changes_max) throw DecodeError("merged format: a delta past its bound");
  for (uint32_t i = 0; i < erasing; ++i) {
    auto key = in.string(key_max_bytes);
    if (!valid_key(key)) throw DecodeError("merged format: erasing a key that is not one");
    if (!delta.erase.empty() && !(delta.erase.back() < key)) throw DecodeError("merged format: erased keys out of order");
    delta.erase.push_back(std::move(key));
  }
  const uint32_t upserting = in.u32();
  if (upserting > delta_changes_max - erasing) throw DecodeError("merged format: a delta past its bound");
  for (uint32_t i = 0; i < upserting; ++i) {
    auto key = in.string(key_max_bytes);
    if (!delta.upsert.empty() && !(delta.upsert.rbegin()->first < key)) throw DecodeError("merged format: written keys out of order");
    auto item = read_flat_item(in);
    if (!valid_entry(key, item)) throw DecodeError("merged format: an entry whose key and value disagree");
    delta.upsert.emplace(std::move(key), std::move(item));
  }
  in.finish();
  return delta;
}

std::optional<HeadDelta> head_delta(const Head& before, const Head& after) {
  if (before.floor != after.floor || before.floor == 0) return std::nullopt;
  if (before.root != after.root || before.prefixes != after.prefixes) return std::nullopt;
  HeadDelta delta;
  for (const auto& [author, sequence] : before.clock) {
    const auto found = after.clock.find(author);
    if (found == after.clock.end() || found->second < sequence) return std::nullopt;
  }
  for (const auto& [author, sequence] : after.clock) {
    const auto found = before.clock.find(author);
    if (found == before.clock.end() || found->second != sequence) delta.clock[author] = sequence;
  }
  if (before.merge_parents != after.merge_parents) delta.merge_parents = after.merge_parents;
  if (before.application != after.application) delta.application = after.application;
  return delta;
}

std::span<const uint8_t> genesis_payload() { return genesis_magic; }

Prefix newest_prefix(const Head& head, const NodeId& node) noexcept {
  for (auto at = head.prefixes.rbegin(); at != head.prefixes.rend(); ++at)
    if (at->second == node) return at->first;
  return 0;
}

uint32_t prefixes_held(const Head& head, const NodeId& node) noexcept {
  uint32_t held = 0;
  for (const auto& [prefix, holder] : head.prefixes)
    if (holder == node) ++held;
  return held;
}

dagda::heads::ReplicaMagics replica_magics() {
  dagda::heads::ReplicaMagics magics;
  magics.checkpoint = magic("ATHMCHK1");
  magics.journal = magic("ATHMJNL1");
  magics.history = magic("ATHMHST1");
  magics.heads = magic("ATHMACC1");
  magics.author = magic("ATHMAUT1");
  magics.set_aside = magic("ATHMSAS1");
  return magics;
}

// ---- The codec --------------------------------------------------------------

Bytes Codec::genesis() const { return Bytes(genesis_magic.begin(), genesis_magic.end()); }

State Codec::decode_full(std::span<const uint8_t> payload) const { return std::make_shared<const Head>(decode_head(payload)); }

Bytes Codec::encode_full(const State& state) const { return encode_head(head_cast(state)); }

std::optional<Bytes> Codec::encode_delta(const State& before, const State& after) const {
  const auto delta = head_delta(head_cast(before), head_cast(after));
  if (!delta) return std::nullopt;
  return merged::encode_delta(*delta);
}

void Codec::check_delta(std::span<const uint8_t> delta) const { (void)decode_delta(delta); }

State Codec::apply_delta(const State& parent, std::span<const uint8_t> bytes, dagda::heads::TreeNodeStore* tree) const {
  const auto delta = decode_delta(bytes);
  const auto& from = head_cast(parent);
  if (from.floor == 0) throw DecodeError("merged format: a delta on genesis");
  auto next = std::make_shared<Head>(from);
  for (const auto& [author, sequence] : delta.clock) {
    const auto found = from.clock.find(author);
    if (found != from.clock.end() && found->second > sequence) throw DecodeError("merged format: a delta moving a clock back");
    next->clock[author] = sequence;
  }
  if (delta.merge_parents) next->merge_parents = *delta.merge_parents;
  if (delta.application) next->application = *delta.application;
  if (const auto fault = head_fault(*next)) throw DecodeError("merged format: " + *fault);
  if (!delta.erase.empty() || !delta.upsert.empty()) {
    if (tree == nullptr) throw DecodeError("merged format: a delta needs a node store");
    const ObjectId root = from.root ? *from.root : _tree.build({}, *tree);
    Tree::Delta changes;
    changes.erase = delta.erase;
    changes.upsert = Tree::Entries(delta.upsert.begin(), delta.upsert.end());
    next->root = _tree.apply(root, *tree, changes);
  }
  return next;
}

Bytes Codec::encode_after_delta(std::span<const uint8_t> delta, const State& state) const {
  if (!magic_is(delta, delta_magic)) throw DecodeError("merged format: a delta form not known");
  return encode_head(head_cast(state));
}

dagda::heads::HeadFields Codec::head_fields(const State& state) const {
  const auto& head = head_cast(state);
  dagda::heads::HeadFields fields{head.clock, head.merge_parents, head.floor, head.root, {}};
  // Decision 29: the prefixes are policy; no ordinary commit moves them.
  if (head.floor != 0) {
    Writer out;
    write_prefixes(out, head.prefixes);
    fields.policy = out.take();
  }
  return fields;
}

uint64_t Codec::resident_bytes(const State& state) const {
  const auto& head = head_cast(state);
  return sizeof(Head) + head.clock.size() * 64 + head.merge_parents.size() * 32 + head.prefixes.size() * 48 + head.application.size();
}

}  // namespace ath::merged
