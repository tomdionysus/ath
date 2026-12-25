//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// The merged engine's stored form (design 4.11, decisions 28 to 30): a filesystem's namespace as
// one tree under a Dagda head, and the head that names it.
//
// The tree is keyed by identity (decision 30). Each file is one record under its inode number,
// holding its attributes with the stamp of the change that set them, its parent and name with the
// stamp of the change that gave it them, and its content with the stamps of the changes that made
// it, each of its ranges with its own (decision 68). Beside the records, two indexes a record
// implies: a name entry under (parent, name) naming the file, for lookup, and a listing entry under
// (parent, inode), for a directory listing whose cookies survive any change to the directory (L.1 to
// L.3). A conflict (M.7, M.11, M.11a) is a record of its own under the subject's inode, holding the
// alternative kept aside whole, so its pieces stay alive while it does (M.13).
//
// A file's first name is in its record. Each further name (M.14, decision 66) is an entry of its own
// under a number drawn as a file's is, from the same space, so no file takes it: the entry names the
// file and holds the name's place and stamps, and the name's number is its key in the listing in
// place of the file's, so two names of one file in one directory list apart. A file whose first
// name went while others stand is unnamed: parent 0 and no name.
//
//   'f' ino                  a file's record
//   'n' parent name          the inode named
//   'l' parent ino           nothing: the file, or the further name of that number, is listed
//   'h' number               a further name of a file (decision 66)
//   'x' ino kind dot         a conflict: the alternative, by the change that yielded (decision 69)
//   'e' ino end              one range of a keyed file (decision 40), by its end offset
//   'y' ino kind dot end     one extent of a conflict's keyed alternative (decision 43)
//   'a' ino name             one extended attribute of a file (decision 65)
//   'b' ino kind dot name    one extended attribute of a conflict's alternative (decision 65)
//   'v'                      the volume's record (decision 45)
//   'p'                      where the volume's metadata lives (decision 82)
//   'c' id                   a client's capability (design 4.3)
//
// A regular file holds its extents, the ranges a change punched among them, in its record while they
// are few (held_extents_max). Past that the record is keyed: it holds its size and its bounds
// (ranges.h) alone, and each extent is an entry of its own under the file's inode and offset, so a
// read or a write touches only its range and a delta carries only the extents it changed. An extent is keyed by its end, one past its last
// byte: the first entry at or after 'e' ino (offset + 1) is the first extent reaching past
// `offset`, so a range is one forward scan. A conflict whose alternative is keyed holds that
// alternative's extents the same way under its own key, 'y' for 'x', since the file's 'e' entries
// are the winner's.
//
// A file's extended attributes are entries of their own, 'a' under its inode and the name, however
// many (M.27); a conflict's alternative keeps its own as 'b' entries under the conflict's key. A
// file's 'e' and 'a' entries are its content entries. A merge takes the 'e' range by range, and the
// 'a' as one whole with the mode and owner (M.24); an unlink leaves both for collection (M.25).
//
// The volume's record holds what every node of the volume must agree on, fixed at founding: the
// cluster's extent size (decisions 34, 39, 45). No change writes it after founding, and a merge of
// two heads holding different records is refused: they are of two volumes. What may change after
// founding is an entry of its own: the volume's placement, which a merge joins (merge.h).
//
// Inode numbers are a 24-bit prefix above a 40-bit counter drawn at random (decisions 29, 50, 51,
// 64). The head holds each prefix with the node it was given to, which founding and a node's policy
// commits set; a node may hold several, and numbers under its newest. Each file record holds its
// birth stamp, so a merge tells two files given one number apart.
//
// Plain code: no I/O, no clock. Every reader here is a parser of untrusted bytes (they come from
// other nodes): bounded, refusing what it does not understand by throwing dannan::net::DecodeError,
// with a fuzz target (ath/fuzz/merged_format_fuzz.cpp). The form is version 1, in its magics and
// domains; another is refused. Thread-safe: the codecs hold nothing but their constants.

#include <array>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "ath/data/extent_map.h"
#include "ath/merged/ranges.h"
#include "ath/merged/stamp.h"
#include "ath/meta/ports.h"
#include "dagda/heads/codec.h"
#include "dagda/heads/record.h"
#include "dagda/heads/sealed_file.h"
#include "dagda/heads/tree.h"

namespace ath::merged {

using dagda::heads::Dot;
using dagda::heads::Hash256;
using dagda::heads::HeadClock;
using dagda::heads::NodeId;
using dagda::heads::ObjectId;
using data::Bytes;
using meta::Ino;

// The form's version, in every magic and domain.
inline constexpr uint8_t format_version = 1;
// A piece's object id in the merged engine is Dagda's: this long.
inline constexpr size_t object_id_size = 32;
// Decision 64: a prefix is 24 bits above a 40-bit counter. Prefix 0 is no node's.
using Prefix = uint32_t;
inline constexpr unsigned ino_counter_bits = 40;
inline constexpr uint64_t ino_counter_max = (uint64_t{1} << ino_counter_bits) - 1;
inline constexpr Prefix prefix_max = (Prefix{1} << (64 - ino_counter_bits)) - 1;
// The application root carried in each commit (decision 12, M.11c): at most this long.
inline constexpr size_t application_max = 64 * 1024;
// Changes one delta carries, and authors one head's clock holds. A change past it is not refused
// (M.22): its commit carries no delta, and the head goes whole.
inline constexpr size_t delta_changes_max = 65536;

// The inode number of `counter` under `prefix`.
constexpr Ino make_ino(Prefix prefix, uint64_t counter) noexcept { return (uint64_t{prefix} << ino_counter_bits) | (counter & ino_counter_max); }
constexpr Prefix ino_prefix(Ino ino) noexcept { return static_cast<Prefix>(ino >> ino_counter_bits); }
// Whether a file may take `counter` (decision 50): not 0, and below the highest, kept clear so a
// listing cookie, the number and 2, cannot wrap.
constexpr bool counter_usable(uint64_t counter) noexcept { return counter != 0 && counter < ino_counter_max - 2; }

// A fixed 64-bit mixer (splitmix64's finaliser), alike on every node: what a moved file's number
// (decision 51) and a file's generation (decision 52) are derived from.
constexpr uint64_t mix(uint64_t x) noexcept {
  x += 0x9e3779b97f4a7c15ULL;
  x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
  x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
  return x ^ (x >> 31);
}

// A file's generation (decision 52): its birth, mixed; never 0, which names any file.
inline meta::Generation generation_of(const Stamp& born) noexcept {
  uint64_t h = mix(static_cast<uint64_t>(born.time));
  for (const uint8_t byte : born.node.bytes) h = mix(h ^ byte);
  for (const uint8_t byte : born.dot.author.bytes) h = mix(h ^ byte);
  h = mix(h ^ born.dot.sequence);
  return h == 0 ? 1 : h;
}

// One file, keyed by its inode number. The root has parent 0 and no name, as has a file whose first
// name went while further names stand.
struct FileRecord {
  Ino ino = 0;
  meta::Type type = meta::Type::regular;
  // Permission bits only (meta::mode_bits).
  uint32_t mode = 0;
  uint32_t uid = 0;
  uint32_t gid = 0;
  uint64_t rdev = 0;
  // None shows the mtime: no caller has set a time (M.19).
  std::optional<int64_t> atime = std::nullopt;
  int64_t mtime = 0;
  int64_t ctime = 0;
  // A directory's counts, derived from its entries and kept with it so its nlink (T.1: 2 and its
  // subdirectories) and its size (its entries) need no walk: zero on any other file. An edit keeps
  // them; a merge recounts them from what it changed.
  uint32_t subdirs = 0;
  uint64_t entries = 0;
  // How many further names the file has (decision 66): 'h' entries naming it. An edit keeps it; a
  // merge recounts it from what it changed. Zero on a directory, which has one name.
  uint32_t links = 0;

  // The stamp of the change that made the file (decision 51); it never changes.
  Stamp born;

  Ino parent = 0;
  std::string name;
  Stamp name_stamp;

  // The latest of the changes to the file's data, and every other a merge joined with it that no
  // later edit has covered, in order (decision 68): whoever has seen the file's data has seen them
  // all. An edit collapses them to its own.
  Stamp content_stamp;
  std::vector<Stamp> joined_stamps;
  // The change that set the mode, the owner, a caller's times and the extended attributes (M.24).
  Stamp attr_stamp;
  // A symbolic link's.
  std::string target;
  // A regular file's, each range with its stamp (M.7a).
  Ranges extents;
  // The size of a record whose ranges are not in it, keyed or partial: the larger of the size its
  // bounds set and the end of its last piece. 0 for any other, whose size `extents` gives.
  uint64_t apart_size = 0;
  // Set when the extents are 'e' entries of their own (decision 40): `extents` then holds the bounds
  // and no range.
  bool keyed = false;
  // A keyed record's bytes in extents (st_blocks, statfs), kept by each change to its range: its
  // extents are not in it to count. 0 for a record holding its extents.
  uint64_t stored = 0;
  // Set when the record was read without its extents (a tree read without children): it holds no
  // range and must not be written back.
  bool partial = false;

  // The file's size in bytes, whichever way its extents are held.
  uint64_t size() const noexcept { return keyed || partial ? apart_size : extents.size(); }
  // The latest change to the file's data or its attributes.
  const Stamp& changed() const noexcept { return attr_stamp > content_stamp ? attr_stamp : content_stamp; }

  bool operator==(const FileRecord&) const = default;
};
// The bytes held in pieces (st_blocks): a punched range holds none. A record's must have been read with
// its extents, or be keyed.
uint64_t stored_bytes(const Ranges& ranges);
uint64_t stored_bytes(const FileRecord& record);

// The name entry's value: the file a (parent, name) names, and the further name's number when it is
// one, 0 when it is the file's first name.
struct NameLink {
  Ino ino = 0;
  Ino link = 0;
  bool operator==(const NameLink&) const = default;
};

// A file's further name (M.14, decision 66), under 'h' and its number: the file it names and that
// file's birth (so a merge that moves the file moves the names of that file alone), the name's place
// and the stamp of the change that gave it, and the stamp of the change that made it.
struct LinkEntry {
  Ino ino = 0;
  Stamp file_born;
  Ino parent = 0;
  std::string name;
  Stamp name_stamp;
  Stamp born;

  bool operator==(const LinkEntry&) const = default;
};
// Why a further name cannot be stored, or nothing when it can.
std::optional<std::string> link_fault(const LinkEntry& link);

// The listing entry's value: nothing, the key says it.
struct Listed {
  bool operator==(const Listed&) const = default;
};

// A change kept aside by a merge (M.7, M.11, M.11a), until it is resolved or its subject rewritten
// (M.12).
struct Conflict {
  enum class Kind : uint8_t {
    // M.7a, M.24: two changes to one range of a file, or to its attributes; the alternative is the
    // file as the side whose change yielded left it. Where each side's yielded somewhere, two.
    content = 1,
    // M.7, M.11: two files for one name; the alternative is the file that gave way, whole.
    name = 2,
    // M.11a: two moves forming a cycle; the alternative is the directory as the undone move left it.
    cycle = 3,
  };
  Kind kind = Kind::content;
  // The stamp standing over the alternative, as the last merge left it (M.3): the latest change to
  // the file's data or attributes, the name holder's name stamp, or the latest move of the cycle that
  // made it.
  Stamp installed;
  // The latest of the alternative's changes that yielded (M.7a). The file it is whole in may hold
  // later changes that stand, so a content conflict is keyed by this one.
  Stamp yielded;
  FileRecord alternative;

  bool operator==(const Conflict&) const = default;
};

// One extent of a keyed file, under 'e' ino end: the `length` bytes of the file before `end`, from
// `piece_offset` in the piece, or a punched range when it has none; the change that laid it; an
// append's group (M.7b), empty for any other; and for an append fixed in place, whose stamp is that of
// the change that fixed it, the one it was laid under, empty for any other.
struct ExtentEntry {
  uint64_t length = 0;
  uint64_t piece_offset = 0;
  std::optional<data::PieceRef> piece;
  Stamp stamp;
  Stamp group = {};
  Stamp laid = {};

  bool operator==(const ExtentEntry&) const = default;
};

// One extended attribute, under 'a' ino name or 'b' conflict name: its value.
struct XattrEntry {
  Bytes value;

  bool operator==(const XattrEntry&) const = default;
};

// The volume's record (decision 45), under 'v'.
struct Volume {
  Volume() = default;
  // A volume of the given extent size; Part 1's default limits unless given.
  explicit Volume(uint64_t extent, meta::Limits set = meta::Limits{}) : extent_size(extent), limits(set) {}

  // The largest piece, and every node's Dagda extent size: a power of two from volume_extent_min to
  // volume_extent_max.
  uint64_t extent_size = 0;
  // The filesystem's limits (docs/operations.md Part 1), within meta::limits_fault's bounds.
  meta::Limits limits;

  bool operator==(const Volume&) const = default;
};
inline constexpr uint64_t volume_extent_min = 4 * 1024;
inline constexpr uint64_t volume_extent_max = 64 * 1024 * 1024;
// Why a volume record cannot be stored, or nothing when it can.
std::optional<std::string> volume_fault(const Volume& volume);

// Where the volume's metadata lives (decision 82), under 'p': on every node, or each tree node on a
// few. Only `whole` is stored; the others are reserved, and refused by name.
struct Placement {
  enum class State : uint8_t {
    // Every node holds all of it.
    whole = 1,
    // On the way to `whole`: every node fetches what it lacks, and none may count on another's.
    filling = 2,
    // Each tree node is on `copies` nodes.
    spread = 3,
  };
  State state = State::whole;
  // The nodes each tree node is kept on when it is spread; at least 1.
  uint32_t copies = 3;
  // The changes it stands on, ascending, each once; none as founded. After a merge joins two changes
  // it stands on both, so whoever has seen only one of them has not seen it.
  std::vector<Stamp> stamps = {};

  bool operator==(const Placement&) const = default;
};
// Why a placement cannot be stored, or nothing when it can.
std::optional<std::string> placement_fault(const Placement& placement);

// A client's capability (design 4.3), under 'c' and its id: what the holder of one certificate may
// do. Nothing in it changes once issued but `revoked`.
using CapabilityKey = std::array<uint8_t, 16>;
struct CapabilityEntry {
  // The SHA-256 of the client's certificate.
  std::array<uint8_t, 32> certificate{};
  // The directory the client sees as its root, always with its generation.
  meta::InodeRef root;
  bool read_only = false;
  // The users and the groups it may act as; none for any.
  std::optional<std::set<uint32_t>> uids;
  std::optional<std::set<uint32_t>> gids;
  // When it ends, in milliseconds since the Unix epoch; never 0, since every one ends.
  uint64_t expires_ms = 0;
  // The most that may lie under the root before the client's writes are refused.
  meta::Quota quota;
  // A code over the id, the volume and all of the above, by a key only the store nodes that serve
  // clients hold. Not checked here.
  std::array<uint8_t, 48> proof{};
  // The change that issued it, by which a merge tells one removed from one not heard of.
  Stamp issued;
  bool revoked = false;

  bool operator==(const CapabilityEntry&) const = default;
};
// The most users, and the most groups, one names.
inline constexpr size_t capability_ids_max = 8192;
// How long one is kept after it ends, since the nodes' clocks differ; and the most that one issue removes.
inline constexpr uint64_t capability_kept_ms = 24 * 60 * 60 * 1000;
inline constexpr size_t capabilities_removed_max = 16;
// Why a capability cannot be stored, or nothing when it can.
std::optional<std::string> capability_fault(const CapabilityEntry& entry);

// What a tree entry holds; the key's first byte says which.
using Item = std::variant<FileRecord, NameLink, Listed, Conflict, ExtentEntry, Volume, XattrEntry, LinkEntry, Placement, CapabilityEntry>;

// The keys.
std::string file_key(Ino ino);
std::string name_key(Ino parent, const std::string& name);
// Every name entry of a directory starts with this.
std::string name_prefix(Ino parent);
std::string listing_key(Ino parent, Ino ino);
std::string listing_prefix(Ino parent);
// A further name's entry, by its number; the number such a key names, nothing for another key; and
// the prefix every further name's key starts with.
std::string link_key(Ino number);
std::optional<Ino> link_of_key(std::string_view key);
std::string links_prefix();
// A conflict's key: under the alternative's inode, by kind and the dot of the change that yielded, so
// one pair is one conflict however many heads carry it (M.7).
std::string conflict_key(const Conflict& conflict);
std::string conflict_prefix(Ino ino);
// The prefix every conflict's key starts with.
std::string conflicts_prefix();
// The most extents a regular file's record holds itself (decision 40). Past it the edit keys the
// record, and its extents are entries of their own from then on; a delta carries a held record
// whole, so this bounds what a write to a small file sends.
inline constexpr size_t held_extents_max = 64;

// A keyed file's extent ending at `end` (one past its last byte), and the prefix every extent of the
// file starts with.
std::string extent_key(Ino ino, uint64_t end);
std::string extent_prefix(Ino ino);
// The inode and end an extent entry's key names; nothing for another key.
std::optional<std::pair<Ino, uint64_t>> extent_of_key(std::string_view key);
// A conflict's keyed alternative's extent ending at `end`, under the conflict's key (decision 43);
// the prefix every extent of that conflict starts with; the prefix of every conflict extent of a
// file; and the conflict key and end such an entry's key names, nothing for another key.
std::string conflict_extent_key(const std::string& conflict_key, uint64_t end);
std::string conflict_extent_prefix(const std::string& conflict_key);
std::string conflict_extents_prefix(Ino ino);
std::optional<std::pair<std::string, uint64_t>> conflict_extent_of_key(std::string_view key);
// A file's extended attribute `name`, and the prefix every attribute of the file starts with; the
// inode and name such a key names, nothing for another key. A conflict's alternative's attribute
// `name`, under the conflict's key, and the prefix every attribute of that conflict starts with.
std::string xattr_key(Ino ino, std::string_view name);
std::string xattr_prefix(Ino ino);
std::optional<std::pair<Ino, std::string>> xattr_of_key(std::string_view key);
std::string conflict_xattr_key(const std::string& conflict_key, std::string_view name);
std::string conflict_xattr_prefix(const std::string& conflict_key);

// A file's content entries (M.24, M.27), its 'e' and 'a' entries, as the merge and the draw take
// them: the prefixes they lie under; the inode a content key names, nothing for another key; the
// same entry for the file under another number. A conflict's content entries, its 'y' and 'b':
// the prefixes under a conflict's key, and those of every conflict of a file; the conflict key one
// names, nothing for another key; a file's content key `key` as the entry kept under
// `conflict_key`; and a conflict's content key moved to another conflict key.
std::array<std::string, 2> content_prefixes(Ino ino);
std::optional<Ino> content_of_key(std::string_view key);
std::string content_key_for(std::string_view key, Ino ino);
std::array<std::string, 2> conflict_content_prefixes(const std::string& conflict_key);
std::array<std::string, 2> conflict_contents_prefixes(Ino ino);
std::optional<std::string> conflict_content_of_key(std::string_view key);
std::string conflict_content_key(const std::string& conflict_key, std::string_view key);
std::string conflict_content_moved(std::string_view key, const std::string& conflict_key);
// The volume record's key.
std::string volume_key();
// The volume's placement's key.
std::string placement_key();
// A capability's key, the id such a key names (nothing for another key), and the prefix every
// capability's key starts with.
std::string capability_key(const CapabilityKey& id);
std::optional<CapabilityKey> capability_of_key(std::string_view key);
std::string capabilities_prefix();
// The inode a listing entry's key names, the last eight bytes; nothing for another key.
std::optional<Ino> listed_ino(std::string_view key);
// The longest key: a conflict's attribute's.
inline constexpr size_t key_max_bytes = 1 + 8 + 1 + 16 + 8 + meta::xattr_name_max;
// Whether `key` is one of the forms above, and `item` the value that form holds, agreeing
// with what the key names. Every entry a reader takes from another node passes this.
bool valid_key(std::string_view key);
bool valid_entry(std::string_view key, const Item& item);
// An append's group as the metadata port carries it (meta::Appended), opaque to a caller, and back:
// empty bytes are the empty stamp, a write's first piece. Nothing for bytes group_bytes never gives.
Bytes group_bytes(const Stamp& group);
std::optional<Stamp> group_of_bytes(std::span<const uint8_t> bytes);
// Why a file record cannot be stored (a bad name, a type's fields on another type, a bound
// passed), or nothing when it can.
std::optional<std::string> record_fault(const FileRecord& record);

// The tree's value codec. Extents go in the record while there are few (the tree form's
// child_inline_max), else in a child sequence of fixed 192-byte records: offset, piece name, object
// id, length, piece offset, piece size, stamp, and an append's group, zero for any other. A punched
// range's piece fields are all zero, and it names no piece. A record's ranges are read back through Ranges::of, so a tree can hold only ranges
// an edit could have made.
class Values final : public dagda::heads::TreeValues<Item> {
 public:
  // `inline_max` is the tree form's child_inline_max: a record holds its extents itself at or below
  // it, and a reader refuses a record that does not.
  explicit Values(size_t inline_max = dagda::heads::TreeLimits{}.child_inline_max) : _inline_max(inline_max) {}

  void encode(dannan::net::Writer& out, const Item& item, dagda::heads::TreeChildWriter& children) const override;
  Item decode(dannan::net::Reader& in, const dagda::heads::TreeChildReader& children, bool with_children) const override;
  dagda::heads::TreeReferences references(const Item& item, dagda::heads::TreeChildWriter& children) const override;
  void skip(dannan::net::Reader& in) const override;
  dagda::heads::TreeRecordShape shape(dannan::net::Reader& in) const override;
  std::span<const uint8_t> child_boundary(std::span<const uint8_t> record) const override;
  std::optional<ObjectId> child_data(std::span<const uint8_t> record) const override;

 private:
  const size_t _inline_max;
};

// An item as a delta carries it: whole, every extent in the record. A delta's reader takes up to
// data::max_extents in a record.
void write_flat_item(dannan::net::Writer& out, const Item& item);
Item read_flat_item(dannan::net::Reader& in);

using Tree = dagda::heads::Tree<Item>;

// The tree's magics and domains.
dagda::heads::TreeForm tree_form(dagda::heads::TreeLimits limits = {});

// A head of the merged space.
struct Head {
  // Zero only on genesis.
  uint32_t floor = 1;
  HeadClock clock;
  std::vector<Hash256> merge_parents;
  std::optional<ObjectId> root;
  // Decisions 29 and 64: each prefix given and the node it was given to, set at founding and by a
  // node's policy commits; a node may hold several, and none is ever taken back.
  std::map<Prefix, NodeId> prefixes;
  // The application's root (decision 12), opaque here.
  Bytes application;

  bool operator==(const Head&) const = default;
};

// The newest (highest) prefix `head` gives `node`, under which it numbers: 0 when it gives none.
Prefix newest_prefix(const Head& head, const NodeId& node) noexcept;
// How many prefixes `head` gives `node`.
uint32_t prefixes_held(const Head& head, const NodeId& node) noexcept;

// What a delta does to a head: the clock's entries that moved, the parents when they changed, the
// application root when it changed, and the tree's keys. Floor and
// prefixes never change in a delta.
struct HeadDelta {
  HeadClock clock;
  std::optional<std::vector<Hash256>> merge_parents;
  std::optional<Bytes> application;
  std::vector<std::string> erase;
  std::map<std::string, Item> upsert;

  bool operator==(const HeadDelta&) const = default;
};

// A whole head's payload. Genesis is its own constant.
Bytes encode_head(const Head& head);
Head decode_head(std::span<const uint8_t> payload);
Bytes encode_delta(const HeadDelta& delta);
HeadDelta decode_delta(std::span<const uint8_t> bytes);
// The delta from `before` to `after` when their trees are one: nothing when the roots differ (only a
// mutation knows the keys it changed), a floor or the prefixes changed, or a clock or counter went
// back, none of which a delta can say.
std::optional<HeadDelta> head_delta(const Head& before, const Head& after);

// The payload of generation 1.
std::span<const uint8_t> genesis_payload();
// The magics of the merged space's files.
dagda::heads::ReplicaMagics replica_magics();

// The space's codec. Holds the tree it applies deltas with; `tree` outlives it.
class Codec final : public dagda::heads::Codec {
 public:
  explicit Codec(const Tree& tree) : _tree(tree) {}

  Bytes genesis() const override;
  dagda::heads::State decode_full(std::span<const uint8_t> payload) const override;
  Bytes encode_full(const dagda::heads::State& state) const override;
  std::optional<Bytes> encode_delta(const dagda::heads::State& before, const dagda::heads::State& after) const override;
  void check_delta(std::span<const uint8_t> delta) const override;
  dagda::heads::State apply_delta(const dagda::heads::State& parent, std::span<const uint8_t> delta, dagda::heads::TreeNodeStore* tree) const override;
  Bytes encode_after_delta(std::span<const uint8_t> delta, const dagda::heads::State& state) const override;
  dagda::heads::HeadFields head_fields(const dagda::heads::State& state) const override;
  uint64_t resident_bytes(const dagda::heads::State& state) const override;

  static const Head& head_of(const dagda::heads::State& state) { return *static_cast<const Head*>(state.get()); }

 private:
  const Tree& _tree;
};

}  // namespace ath::merged
