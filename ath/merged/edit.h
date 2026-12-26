//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// One change to the merged engine's namespace (design 4.11, docs/operations.md Part 3), decided
// on a head's tree: the operation rules of the metadata port, applied to the stored form of
// ath/merged/format.h. An Edit reads the tree it is given and keeps what it changes beside it, as
// the tree's change set, which its own reads see first; the engine applies that set as the commit.
// Each operation checks every rule first and changes nothing when it refuses, so a refused one
// leaves the set as it was. The rules on one inode are ath/meta/rules.h's, shared with the
// in-memory namespace.
//
// What the merged engine decides differently from the agreed one (Part 3):
//   - a directory has one name, and link to one is refused with not_permitted; a file's further
//     names are entries of their own, each under a number drawn as a file's is, and its first name
//     is its record's, which is left unnamed when that name goes while others stand (M.14,
//     decision 66);
//   - a read moves no atime, and atime shows the mtime until a caller sets a time (M.19);
//   - "fails if it exists" is decided on the tree this node has (M.15);
//   - a held file whose name went is the engine's, kept in memory (K.9): removed() hands it over.
//
// The stamps (decision 21) say what a merge compares. A record's name stamp moves when it is made
// or moved. Its content stamp moves when it is made and when the file itself changes: mode, owner,
// times set by setattr, extended attributes, content. A directory's mtime, ctime and counts, which
// move when its entries change, are derived: they leave its stamps alone, and a merge takes the
// later times and recounts.
//
// Plain code: no I/O beyond the tree's node store, which it only reads; no clock, the time being
// the stamp's. A tree node it cannot read throws, as the tree does. Not thread-safe: one change on
// one thread.

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "ath/merged/format.h"
#include "ath/meta/ports.h"

namespace ath::merged {

// What an append answers: the file after it, and the group its flush's next piece gives.
struct Appended {
  meta::Attr attr;
  Stamp group;
};

class Edit {
 public:
  // Randomness for a made file's counter (decision 50): each call a fresh 64-bit draw, of which
  // the low 40 bits are used.
  using Draw = std::function<uint64_t()>;
  // Draws one make takes before it says its prefix is full: with a prefix held to half its numbers,
  // the chance that every draw is held is 2^-32.
  static constexpr unsigned draws_max = 32;

  // An edit of the tree under `root` (none before founding), read through `store`. `stamp` is the
  // change's; its time is the times the change sets, and it is a made file's birth (decision 51). A
  // file made is numbered under `prefix` by a counter from `draw`, drawn again while the tree holds
  // the number; with no draw, or prefix 0, nothing is made.
  Edit(const Tree& tree, std::optional<ObjectId> root, const dagda::heads::TreeNodeStore& store, Stamp stamp, Prefix prefix, Draw draw);

  // Whether a make answered no_space because every draw under the prefix was held (decision 64):
  // the node then claims another prefix.
  bool full() const { return _full; }

  // The root's owner and permission bits, at founding.
  struct Root {
    uint32_t uid = 0;
    uint32_t gid = 0;
    uint32_t mode = 0755;
  };
  // Makes the root directory: exists when there is one.
  meta::Reply<meta::Attr> found(const Root& root);
  // Writes the volume's record, at founding only (decision 45): exists when there is one, invalid
  // when it cannot be stored (volume_fault).
  meta::Reply<> found_volume(const Volume& volume);
  // The volume's record: no_entry when the tree has none.
  meta::Reply<Volume> volume() const;

  // Writes a client's capability as this change's own, not revoked, whatever `entry` says of either:
  // exists for an id there is, invalid when it cannot be stored (capability_fault), and stale or
  // not_directory for a root that is not that directory. Removes up to capabilities_removed_max of those
  // that ended capability_kept_ms ago or more: only issuing adds to them, so they stay few (decision 98).
  meta::Reply<> issue_capability(const CapabilityKey& id, CapabilityEntry entry);
  // Revokes one for good: no_entry when there is none, and nothing changed when it was already.
  meta::Reply<> revoke_capability(const CapabilityKey& id);
  // One as it stands, revoked or ended though it may be: no_entry when there is none.
  meta::Reply<CapabilityEntry> capability(const CapabilityKey& id) const;

  meta::Reply<meta::Attr> getattr(meta::InodeRef ino) const;
  meta::Reply<meta::Attr> lookup(meta::InodeRef parent, const std::string& name) const;
  // A listing's cookie is the entry's number and 2: the file's for its first name, the name's own
  // for a further one (M.18). It survives any change to the directory but the entry's own removal
  // (L.1 to L.3).
  meta::Reply<meta::DirPage> readdir(meta::InodeRef dir, uint64_t after, size_t max) const;
  meta::Reply<std::string> readlink(meta::InodeRef ino) const;

  // read_only on a node with no prefix (prefix 0) or no draw: it numbers no file. no_space when
  // every draw finds its number held. link draws its name's number the same way, and refuses a
  // directory with not_permitted and a name past the volume's link limit with too_many_links.
  meta::Reply<meta::Attr> make(meta::InodeRef parent, const std::string& name, const meta::NewNode& node, const meta::Caller& caller);
  meta::Reply<meta::Attr> link(meta::InodeRef ino, meta::InodeRef parent, const std::string& name, const meta::Caller& caller);
  meta::Reply<> unlink(meta::InodeRef parent, const std::string& name, const meta::Caller& caller);
  meta::Reply<> rmdir(meta::InodeRef parent, const std::string& name, const meta::Caller& caller);
  meta::Reply<> rename(meta::InodeRef parent, const std::string& name, meta::InodeRef new_parent, const std::string& new_name, meta::RenameFlag flag,
                       const meta::Caller& caller);
  meta::Reply<meta::Attr> setattr(meta::InodeRef ino, const meta::SetAttr& set, const meta::Caller& caller);
  // T.6 at this edit's time: the atime alone, and no stamp (M.19). again when it does not move, so that
  // nothing is committed.
  meta::Reply<> note_read(meta::InodeRef ino);

  meta::Reply<Bytes> getxattr(meta::InodeRef ino, const std::string& name, const meta::Caller& caller) const;
  meta::Reply<std::vector<std::string>> listxattr(meta::InodeRef ino, const meta::Caller& caller) const;
  meta::Reply<> setxattr(meta::InodeRef ino, const std::string& name, const Bytes& value, meta::XattrFlag flag, const meta::Caller& caller);
  meta::Reply<> removexattr(meta::InodeRef ino, const std::string& name, const meta::Caller& caller);

  // The size and the extents over [offset, offset + length), the length cut to
  // meta::extents_range_max; for a keyed file one scan of its entries from offset + 1.
  meta::Reply<data::ExtentRange> extents(meta::InodeRef ino, uint64_t offset, uint64_t length) const;
  // D.10, as the port says: for a keyed file one scan of its entries from offset + 1.
  meta::Reply<meta::Sought> seek(meta::InodeRef ino, uint64_t offset, meta::Seek what) const;
  // The piece's object id must be the store's (object_id_size bytes). `first_sent` as the port says; a
  // file kept past its last name (K.9) has changes no clock counts, so one the writer may not have seen
  // among them is io too.
  meta::Reply<meta::Attr> write(meta::InodeRef ino, uint64_t offset, const data::PieceRef& piece, uint64_t piece_offset, uint64_t length,
                                const meta::Caller& caller, const std::optional<meta::Seen>& first_sent = std::nullopt);
  // Lays the bytes at the file's end, wherever that is (M.7b). An empty `group` is a flush's first piece,
  // whose group is this edit's stamp, raised where Ranges::append_stamps says; its later pieces give the
  // group the first answered.
  meta::Reply<Appended> append(meta::InodeRef ino, const Stamp& group, const data::PieceRef& piece, uint64_t piece_offset, uint64_t length,
                               const meta::Caller& caller);
  meta::Reply<meta::Attr> punch(meta::InodeRef ino, uint64_t offset, uint64_t length, const meta::Caller& caller);

  // Every file record and its stored bytes. Walks every record: its cost follows the filesystem.
  meta::StatFs statfs() const;

  // The tree's change set: a value to upsert, nothing to erase.
  const Tree::Changes& changes() const noexcept { return _changes; }
  // The records whose name went, as they were last: the engine keeps those still held (K.9).
  const std::vector<FileRecord>& removed() const noexcept { return _removed; }
  // The file's content entries (content_prefixes) as they stand, a removed file's too.
  std::map<std::string, Item> contents(meta::Ino ino) const;
  // The pieces the change's writes point at, each once: what the commit claims.
  const std::vector<Bytes>& introduced() const noexcept { return _introduced; }

  // A record's attributes: nlink (T.1) and size from its counts and content, atime its mtime, the
  // generation its birth's (decision 52).
  static meta::Attr attr_of(const FileRecord& record);

 private:
  // Reads, the change set first.
  std::optional<Item> item(const std::string& key, bool with_children) const;
  // The file under the ref's number, none when it holds none or another generation's (decision 52).
  std::optional<FileRecord> record(meta::InodeRef ref) const;
  std::optional<meta::Ino> named(meta::Ino parent, const std::string& name) const;
  // The name's entry: the file it names and, for a further name, the name's number.
  std::optional<NameLink> name_entry(meta::Ino parent, const std::string& name) const;
  // The further name under `number`, none when the number holds none.
  std::optional<LinkEntry> further(meta::Ino number) const;
  // A number under the prefix that no file, content and further name holds (decisions 50 and 64,
  // M.18): none, the edit then full, when every draw finds its number held.
  std::optional<meta::Ino> draw_number();
  // Every key under `prefix` now present.
  std::vector<std::string> keys_with_prefix(const std::string& prefix) const;
  // Whether any key under `prefix` is now present, stopping at the first.
  bool holds_any(const std::string& prefix) const;
  // Whether the number holds content entries (M.25's, an unlinked file's left for collection).
  bool holds_content(meta::Ino ino) const;
  // The file's attribute `name` now (M.27), none when it holds none.
  std::optional<Bytes> xattr_value(meta::Ino ino, const std::string& name) const;
  // A directory that exists: stale when the inode is gone, not_directory when it is not one.
  meta::Error directory(meta::InodeRef ino) const;
  // Whether `dir` is `ancestor` or lies below it.
  bool within(meta::Ino ancestor, meta::Ino dir) const;
  // The volume's limits (M.26), read from its record once per edit; the defaults before founding.
  const meta::Limits& limits() const;

  void put(const std::string& key, Item value);
  void erase(const std::string& key);
  // Removes an attribute the file holds.
  void drop_xattr(meta::Ino ino, const std::string& name);
  void remove_ended_capabilities();
  void put_record(const FileRecord& record);
  // Moves a directory's counts by the deltas given and sets its mtime and ctime.
  void touch_directory(meta::Ino dir, int64_t entries, int64_t subdirs);
  // Takes a file out of the tree: its record, name, listing and conflicts. A keyed file's extent
  // entries stay, for collection (decision 41).
  void remove_file(const FileRecord& record);
  // Takes one of the file's names, `at`, at (parent, name), out of the tree: a further name's entry,
  // or the first name, leaving the record unnamed while further names stand; the file goes with its
  // last name. The parent's counts are the caller's.
  void drop_name(FileRecord file, const NameLink& at, meta::Ino parent, const std::string& name);
  // Sets the place of the file's name `link` (0 for its first) to (parent, name), with the edit's
  // stamp; the name and listing entries are the caller's, and so is putting the record.
  void place_name(FileRecord& file, meta::Ino link, meta::Ino parent, const std::string& name);

  // A keyed file's entries ending at or after `from` and starting at or before `to`: the extents
  // over [from, to) and the neighbour touching either end, the change set's over the tree's. One
  // forward scan from 'e' ino from. Nothing, having stopped, past `most`. With `to_appends`, every
  // entry before the first append too, past `to` or not.
  std::optional<std::map<std::string, ExtentEntry>> keyed_extents(meta::Ino ino, uint64_t from, uint64_t to, size_t most, bool to_appends = false) const;
  // A keyed file's last piece, when its size rests on that and not on the size last set.
  std::optional<ExtentEntry> last_past_set(const FileRecord& node) const;
  // Applies `change`, which alters the bytes only within [from, to), to the file's ranges: the held
  // ones themselves, keying the file when they pass held_extents_max; or for a keyed file, a window
  // of the entries over the range and touching it, with the file's bounds and size. The entries that
  // differ after are written, and the record's bounds, size and stored count follow; its stamps are
  // the caller's. False, and nothing changed, when `change` refuses. A keyed range is one change
  // however many entries it erases (decision 42): no operation is refused for its size.
  bool change_content(FileRecord& node, uint64_t from, uint64_t to, const std::function<bool(Ranges&)>& change);
  // The same for an append in `group`: a keyed file's window is its last entry, however long the file.
  bool append_content(FileRecord& node, const Stamp& group, const std::function<bool(Ranges&)>& change);
  // The two forms' parts of both: a record's own ranges, and a keyed file's entries `old`.
  // `appends_after` says appends may follow the window, which the change leaves alone.
  bool change_held(FileRecord& node, const std::function<bool(Ranges&)>& change);
  bool change_window(FileRecord& node, const std::map<std::string, ExtentEntry>& old, bool appends_after, const std::function<bool(Ranges&)>& change);
  // Puts the record of a file `piece` was just laid in, and answers its attributes.
  meta::Attr put_written(FileRecord& node, const data::PieceRef& piece, const meta::Caller& caller);

  const Tree& _tree;
  const std::optional<ObjectId> _root;
  const dagda::heads::TreeNodeStore& _store;
  const Stamp _stamp;
  const Prefix _prefix;
  const Draw _draw;
  bool _full = false;
  Tree::Changes _changes;
  std::vector<FileRecord> _removed;
  std::vector<Bytes> _introduced;
  mutable std::optional<meta::Limits> _limits;
};

}  // namespace ath::merged
