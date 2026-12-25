//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "ath/merged/merge.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace ath::merged {

namespace {

using dagda::heads::clock_covers;
using dagda::heads::State;
using dannan::net::Writer;
using meta::Ino;
using meta::Type;

// Whether `a` has seen everything `b` has.
bool dominates(const HeadClock& a, const HeadClock& b) {
  for (const auto& [author, sequence] : b) {
    const auto found = a.find(author);
    if (found == a.end() || found->second < sequence) return false;
  }
  return true;
}

// One file the heads differ on: as each side holds it, and as the merge settles it.
struct Version {
  std::optional<FileRecord> primary;
  std::optional<FileRecord> secondary;
  std::optional<FileRecord> settled;
  // Set when the settled attributes are the secondary's: the file then takes its 'a' entries (M.27),
  // the primary's tree holding its own.
  bool attrs_secondary = false;
  // Set when the settled data is the secondary's whole, and with it its 'e' entries.
  bool data_secondary = false;
  // For a file both sides hold, its data merged range by range (M.7a): the changes to the 'e' entries
  // the primary's tree holds under the file's number.
  std::optional<Tree::Changes> data = std::nullopt;
};

// Whether the clock covers every change the record's data, attributes and first name stand on.
bool has_seen(const HeadClock& clock, const FileRecord& record) {
  const auto covers = [&](const Stamp& stamp) { return clock_covers(clock, stamp.dot); };
  return covers(record.name_stamp) && covers(record.content_stamp) && covers(record.attr_stamp) &&
         std::all_of(record.joined_stamps.begin(), record.joined_stamps.end(), covers);
}

uint64_t stored_in(const std::vector<Range>& ranges) {
  uint64_t stored = 0;
  for (const auto& range : ranges) {
    if (range.piece) stored += range.length;
  }
  return stored;
}

// One further name the heads differ on (decision 66), under its number: as each side holds it, and
// as the merge settles it.
struct NameVersion {
  std::optional<LinkEntry> primary;
  std::optional<LinkEntry> secondary;
  std::optional<LinkEntry> settled;
};

// Decision 51: a moved file's number is derived by the fixed mixer, so every node merging the same
// heads moves it to the same number.
uint64_t move_seed(Ino ino, const Stamp& born) {
  uint64_t h = mix(ino);
  h = mix(h ^ static_cast<uint64_t>(born.time));
  for (const uint8_t byte : born.node.bytes) h = mix(h ^ byte);
  for (const uint8_t byte : born.dot.author.bytes) h = mix(h ^ byte);
  return mix(h ^ born.dot.sequence);
}

// Numbers one move tries before the merge gives up: with a prefix held to half its numbers, the
// chance that every one is held is 2^-32.
constexpr unsigned moves_max = 32;

// A name a merge gives a directory holding entries that gave way to another (M.11b): its own, cut
// to leave room, and its inode number.
std::string beside_name(const std::string& name, Ino ino) {
  std::array<char, 32> tail{};
  std::snprintf(tail.data(), tail.size(), ".conflict-%016llx", static_cast<unsigned long long>(ino));
  const std::string suffix(tail.data());
  return name.substr(0, std::min(name.size(), meta::name_max - suffix.size())) + suffix;
}

class Merging {
 public:
  Merging(const Tree& tree, const Head& primary, const Head& secondary, const dagda::heads::TreeNodeStore& reader, const dagda::heads::TreePause& pause)
      : _tree(tree), _p(primary), _s(secondary), _reader(reader), _pause(pause) {}

  // The changes to the primary's tree, or why there are none.
  std::optional<std::string> run() {
    const auto differences = _tree.diff(*_p.root, *_s.root, _reader, _pause);
    std::map<std::string, Tree::Difference> conflicts;
    std::optional<Placement> placement;
    Tree::Changes capabilities;
    for (const auto& [key, difference] : differences) {
      if (key.empty()) continue;
      if (key[0] == 'f') {
        const Item& item = difference.before ? *difference.before : *difference.after;
        const Ino ino = std::get<FileRecord>(item).ino;
        auto& version = _files[ino];
        if (difference.before) version.primary = std::get<FileRecord>(*difference.before);
        if (difference.after) version.secondary = std::get<FileRecord>(*difference.after);
      } else if (const auto number = link_of_key(key)) {
        auto& name = _names[*number];
        if (difference.before) name.primary = std::get<LinkEntry>(*difference.before);
        if (difference.after) name.secondary = std::get<LinkEntry>(*difference.after);
      } else if (key[0] == 'x') {
        conflicts.emplace(key, difference);
      } else if (key == volume_key()) {
        // One volume's heads hold one record from founding on (decision 45).
        return "the heads are of two volumes";
      } else if (key == placement_key()) {
        // Written with the volume's record: on one side only, or differing with no change made to
        // either, the heads were founded apart.
        if (!difference.before || !difference.after) return "the heads are of two volumes";
        const auto& before = std::get<Placement>(*difference.before);
        const auto& after = std::get<Placement>(*difference.after);
        if (before.stamps.empty() && after.stamps.empty()) return "the heads are of two volumes";
        placement = merge_placement(before, _p.clock, after, _s.clock);
      } else if (capability_of_key(key)) {
        // One side's alone was removed by the other if that one had seen it issued.
        const auto* mine = difference.before ? &std::get<CapabilityEntry>(*difference.before) : nullptr;
        const auto* theirs = difference.after ? &std::get<CapabilityEntry>(*difference.after) : nullptr;
        if (mine != nullptr && theirs != nullptr) {
          capabilities[key] = merge_capability(*mine, *theirs);
        } else if (mine != nullptr) {
          if (clock_covers(_s.clock, mine->issued.dot)) capabilities[key] = std::nullopt;
        } else if (!clock_covers(_p.clock, theirs->issued.dot)) {
          capabilities[key] = *theirs;
        }
      } else if (const auto content = content_of_key(key)) {
        _entries[*content].emplace_back(key, difference);
      } else if (const auto held = conflict_content_of_key(key)) {
        _held[*held].emplace_back(key, difference);
      }
    }
    if (auto why = renumber()) return why;
    for (auto& [ino, version] : _files) {
      if (auto why = settle(ino, version)) return why;
    }
    if (auto why = settle_names()) return why;
    if (auto why = restore_parents()) return why;
    if (auto why = undo_cycles()) return why;
    if (auto why = recount()) return why;
    if (auto why = resolve_clashes()) return why;
    if (const auto root = _files.find(meta::root_ino); root != _files.end() && !root->second.settled) return "the merge would lose the root";
    settle_conflicts(conflicts);
    changes();
    if (placement) _changes[placement_key()] = std::move(*placement);
    _changes.merge(capabilities);
    return std::nullopt;
  }

  const Tree::Changes& result() const noexcept { return _changes; }
  const std::set<ObjectId>& claimed() const noexcept { return _claimed; }
  uint64_t created() const noexcept { return _created; }
  uint64_t superseded() const noexcept { return _superseded; }

 private:
  enum class Side { primary, secondary };

  // A file the merge moved to a new number (decision 51): the number it left, the side that held it
  // there, and its birth.
  struct Move {
    Ino from = 0;
    Side side = Side::primary;
    Stamp born;
  };

  // A conflict this merge made, and the side whose file its alternative is; none when it is the file
  // as the merge settled it, its content perhaps from both.
  struct Made {
    Conflict conflict;
    std::optional<Side> side;
  };

  // The walk's stop, when Dagda gave one.
  void pause() const {
    if (_pause) _pause();
  }

  // Which side's change stands, of two stamps for one field set (M.7, M.8): the side that has seen
  // the other's change; when neither has, or both, the side that has seen all the other has; else
  // the later stamp. `concurrent` says neither had seen the other's: a conflict when content.
  Side pick(const Stamp& primary, const Stamp& secondary, bool& concurrent) const {
    concurrent = false;
    if (primary == secondary) return Side::primary;
    const bool secondary_saw = clock_covers(_s.clock, primary.dot);
    const bool primary_saw = clock_covers(_p.clock, secondary.dot);
    if (secondary_saw && !primary_saw) return Side::secondary;
    if (primary_saw && !secondary_saw) return Side::primary;
    concurrent = !secondary_saw && !primary_saw;
    if (!concurrent) {
      const bool secondary_all = dominates(_s.clock, _p.clock);
      const bool primary_all = dominates(_p.clock, _s.clock);
      if (secondary_all && !primary_all) return Side::secondary;
      if (primary_all && !secondary_all) return Side::primary;
    }
    return secondary > primary ? Side::secondary : Side::primary;
  }

  // A file one side holds was made there unseen, and stays; or the other side saw all this side did
  // to it and removed it (M.8). A file both hold takes its name and its attributes each from one side
  // (M.9, M.24) and its data range by range (M.7a); each side with a change that yielded to one it had
  // not seen is kept whole, as a conflict (M.7, decision 69).
  std::optional<std::string> settle(Ino ino, Version& version) {
    if (version.primary && !version.secondary) {
      if (!has_seen(_s.clock, *version.primary)) version.settled = version.primary;
      return std::nullopt;
    }
    if (version.secondary && !version.primary) {
      if (!has_seen(_p.clock, *version.secondary)) {
        version.settled = version.secondary;
        version.attrs_secondary = version.data_secondary = true;
      }
      return std::nullopt;
    }
    const auto& primary = *version.primary;
    const auto& secondary = *version.secondary;
    if (primary.type != secondary.type) return "one inode is two types";
    std::optional<Stamp> primary_yielded, secondary_yielded;
    bool concurrent = false;
    const Side attrs = pick(primary.attr_stamp, secondary.attr_stamp, concurrent);
    if (concurrent) (attrs == Side::primary ? secondary_yielded : primary_yielded) = attrs == Side::primary ? secondary.attr_stamp : primary.attr_stamp;
    FileRecord settled = attrs == Side::primary ? primary : secondary;
    version.attrs_secondary = attrs == Side::secondary;

    const auto primary_stamps = data_stamps(primary);
    const auto secondary_stamps = data_stamps(secondary);
    auto stamps = join_stamps(primary_stamps, secondary_stamps);
    if (settled.type == Type::regular) {
      const auto merged = merge_data(ino, version, settled);
      if (!merged) return "a file's ranges that do not fit together";
      const auto later = [](std::optional<Stamp>& yielded, const std::optional<Stamp>& other) {
        if (other && (!yielded || *yielded < *other)) yielded = other;
      };
      later(primary_yielded, merged->primary_yielded);
      later(secondary_yielded, merged->secondary_yielded);
    }
    // The atime is the standing attributes' (M.19); where both sides hold those, the later, none first.
    if (primary.attr_stamp == secondary.attr_stamp) settled.atime = std::max(primary.atime, secondary.atime);
    // A time set back must not lose to the other side's unchanged one, so where one side made both
    // the data and the attributes that stand, the time is its own; else the later (decision 70).
    settled.mtime = std::max(primary.mtime, secondary.mtime);
    if (settled.type != Type::directory) {
      const bool attrs_alike = primary.attr_stamp == secondary.attr_stamp;
      const bool data_alike = primary_stamps == secondary_stamps;
      const auto made_by = [&](Side side, const std::vector<Stamp>& held) {
        return !(attrs_alike && data_alike) && (attrs_alike || attrs == side) && (data_alike || stamps == held);
      };
      if (made_by(Side::primary, primary_stamps)) {
        settled.mtime = primary.mtime;
      } else if (made_by(Side::secondary, secondary_stamps)) {
        settled.mtime = secondary.mtime;
      }
    }
    settled.content_stamp = stamps.back();
    stamps.pop_back();
    settled.joined_stamps = std::move(stamps);
    for (const Side side : {Side::primary, Side::secondary}) {
      const auto& yielded = side == Side::primary ? primary_yielded : secondary_yielded;
      if (!yielded) continue;
      Conflict conflict;
      conflict.kind = Conflict::Kind::content;
      conflict.installed = settled.changed();
      conflict.yielded = *yielded;
      conflict.alternative = side == Side::primary ? primary : secondary;
      _made.push_back(Made{std::move(conflict), side});
    }
    bool renamed_on_both = false;
    Side name_side = pick(primary.name_stamp, secondary.name_stamp, renamed_on_both);
    // Decision 66: a record left unnamed yields to a rename of its first name it did not see, so the
    // rename is not lost; the file keeps its further names beside it.
    if (renamed_on_both && (primary.parent == 0) != (secondary.parent == 0)) name_side = primary.parent != 0 ? Side::primary : Side::secondary;
    const FileRecord& named = name_side == Side::primary ? primary : secondary;
    settled.parent = named.parent;
    settled.name = named.name;
    settled.name_stamp = named.name_stamp;
    // A file's ctime moves with its further names, and a directory's times with its entries, which
    // leave their stamps alone: the later stand.
    settled.ctime = std::max(primary.ctime, secondary.ctime);
    version.settled = std::move(settled);
    return std::nullopt;
  }

  // The changes a record's data stands on, in order, the latest last.
  static std::vector<Stamp> data_stamps(const FileRecord& record) {
    auto stamps = record.joined_stamps;
    stamps.push_back(record.content_stamp);
    return stamps;
  }

  // The changes the merged data stands on (decision 69): each both sides hold, or the other side has
  // not seen; one it has seen and does not hold, a later edit there covered. With none left, the side
  // whose latest change stands gives its own.
  std::vector<Stamp> join_stamps(const std::vector<Stamp>& primary, const std::vector<Stamp>& secondary) const {
    std::set<Stamp> joined;
    const auto keep = [&](const std::vector<Stamp>& mine, const std::vector<Stamp>& theirs, const HeadClock& other) {
      for (const auto& stamp : mine) {
        if (!clock_covers(other, stamp.dot) || std::find(theirs.begin(), theirs.end(), stamp) != theirs.end()) joined.insert(stamp);
      }
    };
    keep(primary, secondary, _s.clock);
    keep(secondary, primary, _p.clock);
    if (joined.empty()) {
      bool concurrent = false;
      return pick(primary.back(), secondary.back(), concurrent) == Side::primary ? primary : secondary;
    }
    return {joined.begin(), joined.end()};
  }

  // The number a side's own tree holds a file under: the one it left, where the merge moved it there.
  Ino number_on(Ino ino, Side side) const {
    const auto move = _moved.find(ino);
    return move != _moved.end() && move->second.side == side ? move->second.from : ino;
  }

  // A side's ranges of a file, whole.
  std::vector<Range> ranges_on(Ino ino, const FileRecord& record, Side side) {
    if (!record.keyed) return record.extents.ranges();
    std::vector<Range> ranges;
    pause();
    _tree.for_each_with_prefix(*(side == Side::primary ? _p : _s).root, _reader, extent_prefix(number_on(ino, side)),
                               [&](const std::string& key, const Item& item) { ranges.push_back(range_of(key, item)); });
    return ranges;
  }

  static Range range_of(const std::string& key, const Item& item) {
    const auto& entry = std::get<ExtentEntry>(item);
    const uint64_t end = extent_of_key(key)->second;
    return Range{end - entry.length, entry.length, entry.piece, entry.piece_offset, entry.stamp, entry.group, entry.laid};
  }

  // Gives each side of a file keyed on both the entries the heads differ on, and any past the smaller
  // size last set, alike or not (decision 70): a large file costs its changes alone. With `leave_run`
  // the appends alike from the first are left out of both and answered (decision 72): contiguous, they
  // end where the first that differs starts, or at the file's end.
  AppendRun give_entries(Ino ino, uint64_t size, bool leave_run, RangeSide& mine, RangeSide& theirs) {
    std::map<uint64_t, Range> p, s;
    std::set<std::string> differing;
    std::optional<Range> changed;
    const auto give = [&](std::map<uint64_t, Range>& side, const Range& range) {
      side.emplace(range.end(), range);
      if (range.appended() && (!changed || range.end() < changed->end())) changed = range;
    };
    if (const auto entries = _entries.find(ino); entries != _entries.end()) {
      for (const auto& [key, difference] : entries->second) {
        if (!extent_of_key(key)) continue;
        differing.insert(key);
        if (difference.before) give(p, range_of(key, *difference.before));
        if (difference.after) give(s, range_of(key, *difference.after));
      }
    }
    AppendRun run;
    const std::string prefix = extent_prefix(ino);
    // Gives the alike entries that end from `end` on, up to a run to leave out.
    const auto walk = [&](uint64_t end, bool leave) {
      pause();
      _tree.walk_from(*_p.root, _reader, extent_key(ino, end), [&](Tree::Item&& item) {
        if (item.first.compare(0, prefix.size(), prefix) != 0) return false;
        if (differing.count(item.first) != 0) return true;
        const Range range = range_of(item.first, item.second);
        if (leave && range.appended() && (!changed || range.end() < changed->end())) {
          run = AppendRun{range.offset, changed ? changed->offset : size};
          return false;
        }
        p.emplace(range.end(), range);
        s.emplace(range.end(), range);
        return true;
      });
    };
    walk(std::min(mine.bounds.size_set, theirs.bounds.size_set) + 1, leave_run);
    if (!run.empty() && changed) walk(changed->end(), false);
    mine.ranges.clear();
    theirs.ranges.clear();
    for (auto& [end, range] : p) mine.ranges.push_back(std::move(range));
    for (auto& [end, range] : s) theirs.ranges.push_back(std::move(range));
    return run;
  }

  // M.7a: the data of a file both sides hold, merged into `settled`, and into the version the changes
  // that makes to its 'e' entries. Nothing when the ranges do not make a file.
  std::optional<RangesMerged> merge_data(Ino ino, Version& version, FileRecord& settled) {
    const auto& primary = *version.primary;
    const auto& secondary = *version.secondary;
    RangeSide mine{{}, primary.extents.bounds(), primary.size()};
    RangeSide theirs{{}, secondary.extents.bounds(), secondary.size()};
    const auto merge_given = [&](const AppendRun& left_out) {
      return merge_ranges(
          mine, theirs, primary.born,
          [&](const Stamp& a, const Stamp& b) {
            Picked picked;
            picked.secondary = pick(a, b, picked.concurrent) == Side::secondary;
            return picked;
          },
          [&](bool secondary_saw, const Stamp& stamp) { return clock_covers(secondary_saw ? _s.clock : _p.clock, stamp.dot); }, left_out);
    };
    // What the primary stores in entries the merge is not given.
    uint64_t aside = 0;
    RangesMerged merged;
    if (primary.keyed && secondary.keyed && _moved.count(ino) == 0) {
      const AppendRun run = give_entries(ino, primary.size(), true, mine, theirs);
      if (run.to < run.from) return std::nullopt;
      merged = merge_given(run);
      if (!run.empty() && merged.appends_at != run.from) {
        give_entries(ino, primary.size(), false, mine, theirs);
        merged = merge_given({});
      }
      const uint64_t given = stored_in(mine.ranges);
      if (given > primary.stored) return std::nullopt;
      aside = primary.stored - given;
    } else {
      mine.ranges = ranges_on(ino, primary, Side::primary);
      theirs.ranges = ranges_on(ino, secondary, Side::secondary);
      merged = merge_given({});
    }

    settled.keyed = primary.keyed || secondary.keyed || merged.ranges.size() > held_extents_max;
    auto held = Ranges::of(merged.bounds, settled.keyed ? std::vector<Range>{} : merged.ranges);
    if (!held) return std::nullopt;
    settled.extents = std::move(*held);
    settled.apart_size = settled.keyed ? merged.size : 0;
    settled.stored = settled.keyed ? aside + stored_in(merged.ranges) : 0;
    auto& changes = version.data.emplace();
    if (!settled.keyed) return merged;
    // The entries the primary's tree holds under this number that the merge was given: all go, and
    // those that stand are put back over them.
    if (primary.keyed && number_on(ino, Side::primary) == ino) {
      for (const auto& range : mine.ranges) changes[extent_key(ino, range.end())] = std::nullopt;
    }
    for (const auto& range : merged.ranges) {
      const std::string key = extent_key(ino, range.end());
      Item entry = ExtentEntry{range.length, range.piece_offset, range.piece, range.stamp, range.group, range.laid};
      const auto was = changes.find(key);
      const bool alike = was != changes.end() && std::find(mine.ranges.begin(), mine.ranges.end(), range) != mine.ranges.end();
      if (alike) {
        changes.erase(was);
      } else {
        changes[key] = std::move(entry);
      }
    }
    return merged;
  }

  // The changes to the primary's tree that give a file its settled content entries: its merged data or
  // one side's, and one side's attributes. Where they are the primary's, its tree holds them already;
  // entries of a file gone are left for collection (decision 41).
  Tree::Changes content_changes(Ino ino, const Version& version) {
    Tree::Changes changes;
    const auto own = content_prefixes(ino);
    for (size_t kind = 0; kind < own.size(); ++kind) {
      const bool extents = kind == 0;
      if (extents && version.data) {
        for (const auto& [key, item] : *version.data) changes[key] = item;
        continue;
      }
      const Side side = (extents ? version.data_secondary : version.attrs_secondary) ? Side::secondary : Side::primary;
      const Ino from = number_on(ino, side);
      if (from != ino) {
        // From the side the file moved on: its entries, from under the number it left, replace any
        // the primary holds under its new one.
        pause();
        _tree.for_each_with_prefix(*_p.root, _reader, own[kind], [&](const std::string& at, const Item&) { changes[at] = std::nullopt; });
        _tree.for_each_with_prefix(*(side == Side::primary ? _p : _s).root, _reader, content_prefixes(from)[kind],
                                   [&](const std::string& at, const Item& item) { changes[content_key_for(at, ino)] = item; });
      } else if (side == Side::secondary) {
        const auto entries = _entries.find(ino);
        if (entries == _entries.end()) continue;
        for (const auto& [key, difference] : entries->second) {
          if (key.compare(0, own[kind].size(), own[kind]) == 0) changes[key] = difference.after;
        }
      }
    }
    return changes;
  }

  // The content entries a conflict's alternative keeps, under the file's keys: as its side holds them,
  // or as the merge settled the file.
  std::map<std::string, Item> alternative_entries(const FileRecord& alternative, const std::optional<Side>& side) {
    const Ino ino = alternative.ino;
    const Head& from = side == Side::secondary ? _s : _p;
    const auto prefixes = content_prefixes(side ? number_on(ino, *side) : ino);
    std::map<std::string, Item> entries;
    for (const auto& prefix : prefixes) {
      pause();
      _tree.for_each_with_prefix(*from.root, _reader, prefix, [&](const std::string& at, const Item& item) { entries[content_key_for(at, ino)] = item; });
    }
    if (!side) {
      if (const auto found = _files.find(ino); found != _files.end()) {
        for (auto& [key, item] : content_changes(ino, found->second)) {
          if (item) {
            entries[key] = std::move(*item);
          } else {
            entries.erase(key);
          }
        }
      }
    }
    // A record holding its extents has no entries of its own; any there are left from collection.
    if (!alternative.keyed) std::erase_if(entries, [&](const auto& entry) { return extent_of_key(entry.first).has_value(); });
    return entries;
  }

  // Decision 66: a further name one side alone holds was given there unseen, and stays; or the other
  // side saw it and took it away, unless its file came back from this side (M.8), bringing the names
  // this side holds. A name both hold takes its place from the side whose change stands. A name
  // standing for a file the merge would remove brings the file back, unnamed.
  std::optional<std::string> settle_names() {
    for (auto& [number, name] : _names) {
      pause();
      if (name.primary && name.secondary) {
        if (name.primary->ino != name.secondary->ino || name.primary->born != name.secondary->born) return "one name number is two names";
        bool concurrent = false;
        name.settled = pick(name.primary->name_stamp, name.secondary->name_stamp, concurrent) == Side::primary ? name.primary : name.secondary;
        continue;
      }
      if (!name.primary && !name.secondary) continue;
      const Side side = name.primary ? Side::primary : Side::secondary;
      const LinkEntry& held = side == Side::primary ? *name.primary : *name.secondary;
      const HeadClock& other = side == Side::primary ? _s.clock : _p.clock;
      const bool seen = clock_covers(other, held.born.dot) && clock_covers(other, held.name_stamp.dot);
      if (!seen || kept_from(held.ino, side)) name.settled = held;
    }
    for (const auto& [number, name] : _names) {
      if (!name.settled) continue;
      const auto found = _files.find(name.settled->ino);
      if (found == _files.end()) {
        const auto file = agreed(name.settled->ino);
        if (!file) return "a name of a file neither head holds";
        if (file->born != name.settled->file_born) return "a name of another file";
        continue;
      }
      auto& file = found->second;
      if (!file.settled) {
        if (file.primary) {
          file.settled = file.primary;
        } else {
          file.settled = file.secondary;
          file.attrs_secondary = file.data_secondary = true;
        }
        if (!file.settled) return "a name of a file neither head holds";
        // The side that removed the file saw its first name (else the file would have stayed), so
        // that name stays gone: the file comes back unnamed, under the names that stand.
        if (file.settled->ino != meta::root_ino) {
          file.settled->parent = 0;
          file.settled->name.clear();
        }
      }
      if (file.settled->born != name.settled->file_born) return "a name of another file";
    }
    return std::nullopt;
  }

  // Whether the merge keeps a file that only `side` holds.
  bool kept_from(Ino ino, Side side) const {
    const auto found = _files.find(ino);
    if (found == _files.end() || !found->second.settled) return false;
    const auto& version = found->second;
    return side == Side::primary ? version.primary && !version.secondary : version.secondary && !version.primary;
  }

  // Decision 51: two records under one number with different births are two files, the later born
  // made where the earlier was not yet seen (a node restored from a backup). The later born moves,
  // on the side that holds it, to a number derived from its number and birth; its children on that
  // side follow it, and its extents and conflicts are moved as the changes are written.
  std::optional<std::string> renumber() {
    std::vector<std::pair<Ino, Side>> collided;
    for (const auto& [ino, version] : _files) {
      if (version.primary && version.secondary && version.primary->born != version.secondary->born) {
        collided.emplace_back(ino, version.secondary->born > version.primary->born ? Side::secondary : Side::primary);
      }
    }
    std::map<std::pair<Ino, Side>, Ino> moved_to;
    for (const auto& [from, side] : collided) {
      auto& held = side == Side::primary ? _files[from].primary : _files[from].secondary;
      FileRecord record = std::move(*held);
      held.reset();
      const auto target = number_for(record.ino, record.born);
      if (!target) return "no number to move a file to";
      if (side == Side::primary) {
        _original[from] = record;
        _original[*target] = std::nullopt;
      }
      _moved[*target] = Move{from, side, record.born};
      moved_to[{from, side}] = *target;
      record.ino = *target;
      auto& there = side == Side::primary ? _files[*target].primary : _files[*target].secondary;
      if (there) return "a file under two numbers";
      there = std::move(record);
    }
    if (!moved_to.empty()) {
      for (auto& [ino, version] : _files) {
        for (const Side side : {Side::primary, Side::secondary}) {
          auto& record = side == Side::primary ? version.primary : version.secondary;
          if (!record) continue;
          const auto found = moved_to.find({record->parent, side});
          if (found == moved_to.end()) continue;
          if (side == Side::primary && _original.count(ino) == 0) _original[ino] = record;
          record->parent = found->second;
        }
      }
      follow(moved_to);
    }
    return renumber_names();
  }

  // Decision 66: a moved file's further names follow it, matched by its birth, and the names in a
  // moved directory follow it on the side it moved on. Each head's names are read, since a name the
  // heads agree on follows as well; moves are rare (a node restored from a backup).
  void follow(const std::map<std::pair<Ino, Side>, Ino>& moved_to) {
    std::map<std::pair<Ino, Stamp>, Ino> by_birth;
    for (const auto& [target, move] : _moved) by_birth[{move.from, move.born}] = target;
    const auto moved = [&](LinkEntry& link, Side side) {
      bool changed = false;
      if (const auto file = by_birth.find({link.ino, link.file_born}); file != by_birth.end()) {
        link.ino = file->second;
        changed = true;
      }
      if (const auto dir = moved_to.find({link.parent, side}); dir != moved_to.end()) {
        link.parent = dir->second;
        changed = true;
      }
      return changed;
    };
    std::set<Ino> touched;
    for (const Side side : {Side::primary, Side::secondary}) {
      const Head& head = side == Side::primary ? _p : _s;
      pause();
      _tree.for_each_with_prefix(*head.root, _reader, links_prefix(), [&](const std::string& key, const Item& item) {
        LinkEntry link = std::get<LinkEntry>(item);
        if (!moved(link, side)) return;
        if (const auto number = link_of_key(key)) touched.insert(*number);
      });
    }
    for (const Ino number : touched) {
      auto [at, added] = _names.try_emplace(number);
      auto& name = at->second;
      if (added) {
        name.primary = read_link(_p, number);
        name.secondary = read_link(_s, number);
      }
      if (name.primary) {
        const LinkEntry original = *name.primary;
        if (moved(*name.primary, Side::primary)) _original_names.try_emplace(number, original);
      }
      if (name.secondary) moved(*name.secondary, Side::secondary);
    }
  }

  // Decision 66: a further name under a number a file holds, or two names under one number with
  // different births, made where the other was not yet seen. The name moves (of two names, the later
  // born), on the side that holds it, to a number derived from its number and birth.
  std::optional<std::string> renumber_names() {
    std::vector<std::pair<Ino, Side>> collided;
    for (const auto& [number, name] : _names) {
      if (name.primary && name.secondary) {
        if (name.primary->born != name.secondary->born) {
          collided.emplace_back(number, name.secondary->born > name.primary->born ? Side::secondary : Side::primary);
        }
        continue;
      }
      if ((name.primary || name.secondary) && file_at(number)) collided.emplace_back(number, name.primary ? Side::primary : Side::secondary);
    }
    for (const auto& [from, side] : collided) {
      auto& held = side == Side::primary ? _names[from].primary : _names[from].secondary;
      LinkEntry link = std::move(*held);
      held.reset();
      const auto target = number_for(from, link.born);
      if (!target) return "no number to move a name to";
      if (side == Side::primary) {
        _original_names.try_emplace(from, link);
        _original_names.try_emplace(*target, std::nullopt);
      }
      _names_moved.insert(*target);
      auto& there = side == Side::primary ? _names[*target].primary : _names[*target].secondary;
      if (there) return "a name under two numbers";
      there = std::move(link);
    }
    return std::nullopt;
  }

  // Whether either head holds a file under the number, or the merge moved one there.
  bool file_at(Ino number) {
    if (_moved.count(number) != 0) return true;
    for (const Head* head : {&_p, &_s}) {
      pause();
      if (_tree.contains(*head->root, file_key(number), _reader)) return true;
    }
    return false;
  }

  std::optional<LinkEntry> read_link(const Head& head, Ino number) {
    pause();
    auto item = _tree.lookup(*head.root, link_key(number), _reader, false);
    if (!item) return std::nullopt;
    return std::get<LinkEntry>(std::move(*item));
  }

  // The further name under a number as the merge leaves it.
  std::optional<LinkEntry> name_at(Ino number) {
    if (const auto found = _names.find(number); found != _names.end()) return found->second.settled;
    return read_link(_p, number);
  }

  // The number a moved file or further name takes: derived from its number and birth, under the
  // same prefix, past any number either head holds for another file or name. A head holding this
  // one there already (moved by an earlier merge) is the same.
  std::optional<Ino> number_for(Ino from, const Stamp& born) {
    const uint64_t seed = move_seed(from, born);
    for (unsigned attempt = 0; attempt < moves_max; ++attempt) {
      const uint64_t counter = mix(seed + attempt) & ino_counter_max;
      if (!counter_usable(counter)) continue;
      const Ino ino = make_ino(ino_prefix(from), counter);
      if (ino == from || _moved.count(ino) != 0 || _names_moved.count(ino) != 0) continue;
      bool free = true;
      for (const Head* head : {&_p, &_s}) {
        pause();
        if (const auto item = _tree.lookup(*head->root, file_key(ino), _reader, false)) {
          if (std::get<FileRecord>(*item).born != born) free = false;
        } else if (const auto link = _tree.lookup(*head->root, link_key(ino), _reader, false)) {
          if (std::get<LinkEntry>(*link).born != born) free = false;
        } else if (holds_content(*head, ino)) {
          // An unlinked file's entries, left for collection (M.25), are not the moved file's.
          free = false;
        }
      }
      if (free) return ino;
    }
    return std::nullopt;
  }

  // Whether the head holds content entries under the number, stopping at the first.
  bool holds_content(const Head& head, Ino ino) {
    for (const auto& prefix : content_prefixes(ino)) {
      bool found = false;
      pause();
      _tree.walk_from(*head.root, _reader, prefix, [&](Tree::Item&& item) {
        found = item.first.compare(0, prefix.size(), prefix) == 0;
        return false;
      });
      if (found) return true;
    }
    return false;
  }

  // The primary's record of a file the heads agree on, read once.
  std::optional<FileRecord> agreed(Ino ino) {
    if (const auto found = _agreed.find(ino); found != _agreed.end()) return found->second;
    pause();
    std::optional<FileRecord> record;
    if (auto item = _tree.lookup(*_p.root, file_key(ino), _reader, true)) record = std::get<FileRecord>(std::move(*item));
    _agreed.emplace(ino, record);
    return record;
  }

  // A file as the merge leaves it.
  std::optional<FileRecord> settled(Ino ino) {
    if (const auto found = _files.find(ino); found != _files.end()) return found->second.settled;
    return agreed(ino);
  }

  // M.10: a directory removed on one side while a file was added beneath it on the other comes
  // back, from the side that kept it, and so on up.
  std::optional<std::string> restore_parents() {
    std::vector<Ino> work;
    // The directory a settled file or name is in, brought back if the merge would remove it.
    const auto restore = [&](Ino parent) -> std::optional<std::string> {
      if (parent == 0) return std::nullopt;
      const auto found = _files.find(parent);
      if (found == _files.end()) {
        if (!agreed(parent)) return "a file whose directory neither head holds";
        return std::nullopt;
      }
      auto& above = found->second;
      if (above.settled) return std::nullopt;
      above.settled = above.primary ? above.primary : above.secondary;
      above.attrs_secondary = above.data_secondary = !above.primary;
      if (above.settled->type != Type::directory) return "a file beneath a file";
      work.push_back(parent);
      return std::nullopt;
    };
    for (const auto& [ino, version] : _files) {
      if (version.settled) work.push_back(ino);
    }
    for (const auto& [number, name] : _names) {
      if (!name.settled) continue;
      if (auto why = restore(name.settled->parent)) return why;
    }
    while (!work.empty()) {
      pause();
      const Ino ino = work.back();
      work.pop_back();
      if (auto why = restore(_files[ino].settled->parent)) return why;
    }
    return std::nullopt;
  }

  // M.11a: two moves that form a cycle. The later stands; the earlier is undone, taking the name
  // the other side gave it, and kept as a cycle conflict. Repeated until no cycle is left; each
  // undoing settles one directory for good, so at most one round per directory.
  std::optional<std::string> undo_cycles() {
    for (size_t round = 0; round <= _files.size(); ++round) {
      std::optional<std::vector<Ino>> cycle;
      for (const auto& [ino, version] : _files) {
        if (!version.settled || version.settled->type != Type::directory) continue;
        auto found = cycle_through(ino);
        if (!found) return "a directory whose ancestors cannot be read";
        if (!found->empty()) {
          cycle = std::move(*found);
          break;
        }
      }
      if (!cycle) return std::nullopt;
      // The moves in the cycle: the directories the two sides placed differently.
      std::optional<Ino> earliest;
      Stamp latest;
      for (const Ino ino : *cycle) {
        const auto found = _files.find(ino);
        if (found == _files.end() || !found->second.primary || !found->second.secondary) continue;
        if (found->second.primary->parent == found->second.secondary->parent) continue;
        const Stamp& stamp = found->second.settled->name_stamp;
        if (!earliest || stamp < _files[*earliest].settled->name_stamp) earliest = ino;
        latest = std::max(latest, stamp);
      }
      if (!earliest) return "a cycle no move made";
      auto& undone = _files[*earliest];
      const FileRecord& other = undone.settled->name_stamp == undone.primary->name_stamp ? *undone.secondary : *undone.primary;
      Conflict conflict;
      conflict.kind = Conflict::Kind::cycle;
      conflict.installed = latest;
      conflict.yielded = undone.settled->name_stamp;
      conflict.alternative = *undone.settled;
      _made.push_back(Made{std::move(conflict), std::nullopt});
      undone.settled->parent = other.parent;
      undone.settled->name = other.name;
      undone.settled->name_stamp = other.name_stamp;
    }
    return "cycles that do not settle";
  }

  // The cycle `start` lies on, empty when its ancestors reach the root; nothing when one cannot be
  // read.
  std::optional<std::vector<Ino>> cycle_through(Ino start) {
    std::vector<Ino> path{start};
    std::set<Ino> seen{start};
    Ino at = start;
    for (;;) {
      pause();
      const auto record = settled(at);
      if (!record) return std::nullopt;
      if (record->parent == 0) return std::vector<Ino>{};
      if (record->parent == start) return path;
      // A cycle above, not through `start`: found from one of its own.
      if (!seen.insert(record->parent).second) return std::vector<Ino>{};
      at = record->parent;
      path.push_back(at);
    }
  }

  // Each directory whose entries the heads differ on, recounted: its count on the side its record
  // was taken from, moved by every file that side placed differently from the merge.
  std::optional<std::string> recount() {
    struct Count {
      int64_t entries = 0;
      int64_t subdirs = 0;
    };
    std::map<Ino, Count> in_primary, in_secondary, in_settled;
    const auto add = [](std::map<Ino, Count>& counts, const std::optional<FileRecord>& record) {
      if (!record || record->parent == 0) return;
      auto& count = counts[record->parent];
      ++count.entries;
      if (record->type == Type::directory) ++count.subdirs;
    };
    std::set<Ino> directories;
    for (const auto& [ino, version] : _files) {
      add(in_primary, version.primary);
      add(in_secondary, version.secondary);
      add(in_settled, version.settled);
      for (const auto* record : {&version.primary, &version.secondary, &version.settled}) {
        if (*record && (*record)->parent != 0) directories.insert((*record)->parent);
      }
    }
    // A further name is an entry of its directory, never a subdirectory, and one of its file's names.
    std::map<Ino, int64_t> links_primary, links_secondary, links_settled;
    std::set<Ino> linked;
    const auto add_name = [&](std::map<Ino, Count>& counts, std::map<Ino, int64_t>& links, const std::optional<LinkEntry>& link) {
      if (!link) return;
      ++counts[link->parent].entries;
      ++links[link->ino];
      directories.insert(link->parent);
      linked.insert(link->ino);
    };
    for (const auto& [number, name] : _names) {
      add_name(in_primary, links_primary, name.primary);
      add_name(in_secondary, links_secondary, name.secondary);
      add_name(in_settled, links_settled, name.settled);
    }
    for (const Ino ino : linked) {
      pause();
      const auto found = _files.find(ino);
      const bool from_primary = found == _files.end() || found->second.primary;
      std::optional<FileRecord> base;
      if (found == _files.end()) {
        base = agreed(ino);
      } else {
        if (!found->second.settled) continue;
        base = from_primary ? found->second.primary : found->second.secondary;
      }
      if (!base) return "a name of a file neither head holds";
      const int64_t links = static_cast<int64_t>(base->links) + links_settled[ino] - (from_primary ? links_primary[ino] : links_secondary[ino]);
      if (links < 0 || links > static_cast<int64_t>(meta::link_max)) return "a file's further names that do not add up";
      if (found != _files.end()) {
        found->second.settled->links = static_cast<uint32_t>(links);
      } else if (static_cast<uint32_t>(links) != base->links) {
        FileRecord counted = *base;
        counted.links = static_cast<uint32_t>(links);
        _files[ino] = Version{base, base, std::move(counted)};
      }
    }
    // A file left with no name, its first gone and its further names with it, is removed (M.14).
    for (auto& [ino, version] : _files) {
      if (version.settled && ino != meta::root_ino && version.settled->parent == 0 && version.settled->links == 0) version.settled.reset();
    }
    for (const Ino dir : directories) {
      pause();
      const auto found = _files.find(dir);
      const bool from_primary = found == _files.end() || found->second.primary;
      std::optional<FileRecord> base;
      if (found == _files.end()) {
        base = agreed(dir);
      } else {
        if (!found->second.settled) continue;
        base = from_primary ? found->second.primary : found->second.secondary;
      }
      if (!base) return "a directory neither head holds";
      const Count was = from_primary ? in_primary[dir] : in_secondary[dir];
      const Count now = in_settled[dir];
      const int64_t entries = static_cast<int64_t>(base->entries) + now.entries - was.entries;
      const int64_t subdirs = static_cast<int64_t>(base->subdirs) + now.subdirs - was.subdirs;
      if (entries < 0 || subdirs < 0 || subdirs > entries) return "a directory's counts that do not add up";
      if (found != _files.end()) {
        found->second.settled->entries = static_cast<uint64_t>(entries);
        found->second.settled->subdirs = static_cast<uint32_t>(subdirs);
      } else if (static_cast<uint64_t>(entries) != base->entries || static_cast<uint32_t>(subdirs) != base->subdirs) {
        FileRecord counted = *base;
        counted.entries = static_cast<uint64_t>(entries);
        counted.subdirs = static_cast<uint32_t>(subdirs);
        _files[dir] = Version{base, base, std::move(counted)};
      }
    }
    return std::nullopt;
  }

  // The merge's version of a file it will change, made from the primary's record where the heads
  // agree on it; nothing when the merge leaves no such file.
  Version* version_of(Ino ino) {
    auto& version = _files[ino];
    if (!version.primary && !version.secondary) version.primary = version.secondary = version.settled = agreed(ino);
    return version.settled ? &version : nullptr;
  }

  // A further name the merge gives up: its file and its directory each count one name fewer.
  std::optional<std::string> drop_further(Ino number) {
    auto& name = _names[number];
    if (!name.primary && !name.secondary) name.primary = name.secondary = name.settled = read_link(_p, number);
    if (!name.settled) return "a name neither head holds";
    const LinkEntry link = *name.settled;
    name.settled.reset();
    auto* file = version_of(link.ino);
    if (!file || file->settled->links == 0) return "a file's further names that do not add up";
    --file->settled->links;
    auto* above = version_of(link.parent);
    if (!above || above->settled->entries == 0) return "a name in a directory neither head holds";
    --above->settled->entries;
    return std::nullopt;
  }

  // M.7, M.11: two files for one name. A directory holding entries keeps it over anything else, else
  // the later name stamp; a directory holding entries that gives way is renamed beside it. A name of
  // a file holding others gives way alone (decision 66): a further name is dropped, a first name
  // leaves the record unnamed. Anything else that gives way leaves the namespace, kept whole as a
  // name conflict; so does the name a file holding others gives up, its alternative the file at that
  // name. Two names of one file at one place are one: its first, else the earlier born.
  std::optional<std::string> resolve_clashes() {
    // A file's first name (link 0), or a further name by its number.
    struct Claimant {
      Ino ino = 0;
      Ino link = 0;
    };
    std::map<std::pair<Ino, std::string>, std::vector<Claimant>> claims;
    for (const auto& [ino, version] : _files) {
      if (version.settled && version.settled->parent != 0) claims[{version.settled->parent, version.settled->name}].push_back({ino, 0});
    }
    for (const auto& [number, name] : _names) {
      if (name.settled) claims[{name.settled->parent, name.settled->name}].push_back({name.settled->ino, number});
    }
    for (auto& [place, claimants] : claims) {
      pause();
      if (auto item = _tree.lookup(*_p.root, name_key(place.first, place.second), _reader, false)) {
        const auto& holder = std::get<NameLink>(*item);
        const bool differs = holder.link == 0 ? _files.count(holder.ino) != 0 : _names.count(holder.link) != 0;
        if (!differs) claimants.push_back({holder.ino, holder.link});
      }
    }
    for (const auto& [place, claimants] : claims) {
      if (claimants.size() < 2) continue;
      std::map<Ino, Claimant> by_file;
      for (const auto& claimant : claimants) {
        auto [at, added] = by_file.try_emplace(claimant.ino, claimant);
        if (added) continue;
        Claimant drop = claimant;
        if (at->second.link != 0) {
          const auto kept = name_at(at->second.link);
          const auto other = claimant.link != 0 ? name_at(claimant.link) : std::nullopt;
          if (!kept) return "a name neither head holds";
          if (claimant.link == 0 || (other && other->born < kept->born)) std::swap(at->second, drop);
        }
        if (auto why = drop_further(drop.link)) return why;
      }
      if (by_file.size() < 2) continue;
      std::vector<std::pair<Claimant, FileRecord>> records;
      for (const auto& [ino, claimant] : by_file) {
        auto record = settled(ino);
        if (!record) return "a name held by a file neither head holds";
        if (claimant.link != 0) {
          const auto link = name_at(claimant.link);
          if (!link) return "a name neither head holds";
          record->parent = link->parent;
          record->name = link->name;
          record->name_stamp = link->name_stamp;
        }
        records.emplace_back(claimant, std::move(*record));
      }
      const auto holding = [](const FileRecord& record) { return record.type == Type::directory && record.entries > 0; };
      const auto winner = std::max_element(records.begin(), records.end(), [&](const auto& a, const auto& b) {
        return std::make_pair(holding(a.second), a.second.name_stamp) < std::make_pair(holding(b.second), b.second.name_stamp);
      });
      const Ino winner_ino = winner->first.ino;
      const Stamp installed = winner->second.name_stamp;
      for (auto& [claimant, loser] : records) {
        if (claimant.ino == winner_ino) continue;
        auto* version = version_of(claimant.ino);
        if (!version) return "a name held by a file neither head holds";
        if (claimant.link == 0 && holding(loser)) {
          loser.name = beside_name(loser.name, loser.ino);
          if (claims.count({loser.parent, loser.name}) != 0 || _tree.contains(*_p.root, name_key(loser.parent, loser.name), _reader)) {
            return "a directory that gave way has no name to take";
          }
          version->settled = loser;
          continue;
        }
        Conflict conflict;
        conflict.kind = Conflict::Kind::name;
        conflict.installed = installed;
        conflict.yielded = loser.name_stamp;
        conflict.alternative = loser;
        _made.push_back(Made{std::move(conflict), std::nullopt});
        const FileRecord& file = *version->settled;
        const uint64_t names = (file.parent != 0 ? 1u : 0u) + file.links;
        if (claimant.link != 0) {
          if (auto why = drop_further(claimant.link)) return why;
          // The file's last name: it leaves the namespace whole.
          if (names <= 1) version->settled.reset();
          continue;
        }
        auto* above = version_of(loser.parent);
        if (!above || above->settled->entries == 0) return "a name in a directory neither head holds";
        --above->settled->entries;
        if (names > 1) {
          version->settled->parent = 0;
          version->settled->name.clear();
          continue;
        }
        if (loser.type == Type::directory) --above->settled->subdirs;
        version->settled.reset();
      }
    }
    return std::nullopt;
  }

  // Whether `b` stands over `a`, two alternatives under one conflict key: the one holding the later
  // change to the file. A name conflict's key is its file's name stamp, so a file that came back
  // with a change the conflict had not seen, and gave way again, keys alike; its change stands. So
  // does a side's file that changed on after the change it yielded (decision 69).
  static bool supersedes(const Conflict& b, const Conflict& a) {
    const auto order = [](const Conflict& c) {
      const FileRecord& file = c.alternative;
      return std::tie(file.changed(), file.content_stamp, file.joined_stamps, file.attr_stamp, file.name_stamp, c.installed);
    };
    return order(a) < order(b);
  }

  // Conflicts: the union, but one side alone carries a conflict the other has seen both halves of
  // and so resolved or rewrote (M.12), and a content or cycle conflict goes with its file. Two
  // sides holding one key differently keep the later alternative. The ones this merge made are
  // added, each replacing an earlier alternative under its key.
  void settle_conflicts(const std::map<std::string, Tree::Difference>& differences) {
    // A conflict keeps its file whole (M.7a, M.11): a change to that file the other side has not seen
    // is a half it has not seen.
    const auto seen = [](const HeadClock& clock, const Conflict& conflict) {
      return clock_covers(clock, conflict.installed.dot) && clock_covers(clock, conflict.yielded.dot) && has_seen(clock, conflict.alternative);
    };
    for (const auto& [key, difference] : differences) {
      if (difference.before && difference.after) {
        const auto& theirs = std::get<Conflict>(*difference.after);
        if (!supersedes(theirs, std::get<Conflict>(*difference.before))) continue;
        _conflicts[key] = theirs;
        // Its extents, if keyed, become the secondary's.
        auto& kept = _kept[key];
        if (const auto held = _held.find(key); held != _held.end()) {
          for (const auto& [at, entry] : held->second) kept[at] = entry.after;
        }
        continue;
      }
      if (difference.before) {
        if (seen(_s.clock, std::get<Conflict>(*difference.before))) {
          _conflicts[key] = std::nullopt;
          ++_superseded;
        }
      } else if (!seen(_p.clock, std::get<Conflict>(*difference.after))) {
        _conflicts[key] = std::get<Conflict>(*difference.after);
        // Its extents, if keyed, are the secondary's entries under its key the primary lacks.
        auto& kept = _kept[key];
        if (const auto held = _held.find(key); held != _held.end()) {
          for (const auto& [at, entry] : held->second) {
            if (entry.after) kept[at] = *entry.after;
          }
        }
      }
    }
    for (auto& [conflict, side] : _made) {
      const std::string key = conflict_key(conflict);
      // One pair is one conflict however many heads carry it (M.7); an alternative made again with
      // a later change replaces it.
      if (const auto found = _conflicts.find(key); found != _conflicts.end()) {
        if (!found->second || !supersedes(conflict, *found->second)) continue;
      } else if (auto item = _tree.lookup(*_p.root, key, _reader, true)) {
        if (!supersedes(conflict, std::get<Conflict>(*item))) continue;
      }
      // The alternative keeps its content entries: its attributes (M.27), and its extents when keyed
      // (decision 43). Those of one it replaces go, whichever side brought it.
      _replaced.insert(key);
      auto& kept = _kept[key];
      kept.clear();
      for (auto& [at, item] : alternative_entries(conflict.alternative, side)) kept[conflict_content_key(key, at)] = std::move(item);
      _conflicts[key] = std::move(conflict);
      ++_created;
    }
    move_conflicts();
    // A file gone takes its content and cycle conflicts with it.
    std::set<Ino> gone;
    for (const auto& [ino, version] : _files) {
      if (version.settled) continue;
      gone.insert(ino);
      if (!version.primary) continue;
      pause();
      _tree.for_each_with_prefix(*_p.root, _reader, conflict_prefix(ino), [&](const std::string& key, const Item& item) {
        if (std::get<Conflict>(item).kind != Conflict::Kind::name) _conflicts[key] = std::nullopt;
      });
    }
    for (auto& [key, conflict] : _conflicts) {
      if (conflict && conflict->kind != Conflict::Kind::name && gone.count(conflict->alternative.ino) != 0) conflict.reset();
    }
    stand_over();
  }

  // M.3: a conflict's `installed` is the stamp standing over its alternative once the merge is done,
  // so the same heads give the same conflicts in whatever order they were merged: a content
  // conflict's is the latest change to its file's data or attributes, a name conflict's the name stamp of the file holding the
  // name. A cycle's stays the latest move of the cycle that made it.
  void stand_over() {
    // Each name the merge settles, by its place, with the stamp of the change that put it there: a
    // file's first name or a further name (decision 66).
    std::map<std::pair<Ino, std::string>, Stamp> holders;
    for (const auto& [ino, version] : _files) {
      if (version.settled && version.settled->parent != 0) holders[{version.settled->parent, version.settled->name}] = version.settled->name_stamp;
    }
    for (const auto& [number, name] : _names) {
      if (name.settled) holders[{name.settled->parent, name.settled->name}] = name.settled->name_stamp;
    }
    const auto standing = [&](const Conflict& conflict) -> std::optional<Stamp> {
      if (conflict.kind == Conflict::Kind::content) {
        const auto file = settled(conflict.alternative.ino);
        if (!file) return std::nullopt;
        return file->changed();
      }
      if (conflict.kind != Conflict::Kind::name) return std::nullopt;
      if (const auto found = holders.find({conflict.alternative.parent, conflict.alternative.name}); found != holders.end()) return found->second;
      pause();
      const auto item = _tree.lookup(*_p.root, name_key(conflict.alternative.parent, conflict.alternative.name), _reader, false);
      if (!item) return std::nullopt;
      const auto& holder = std::get<NameLink>(*item);
      const Ino ino = holder.ino;
      // A holder the heads differ on that holds the name still is among the holders above.
      if (holder.link != 0) {
        if (_names.count(holder.link) != 0) return std::nullopt;
        const auto link = read_link(_p, holder.link);
        if (!link) return std::nullopt;
        return link->name_stamp;
      }
      if (_files.count(ino) != 0) return std::nullopt;
      const auto file = agreed(ino);
      if (!file) return std::nullopt;
      return file->name_stamp;
    };
    for (auto& [key, conflict] : _conflicts) {
      if (!conflict) continue;
      if (const auto stamp = standing(*conflict)) conflict->installed = *stamp;
    }
    std::vector<std::pair<std::string, Conflict>> carried;
    pause();
    _tree.for_each_with_prefix(*_p.root, _reader, conflicts_prefix(), [&](const std::string& key, const Item& item) {
      if (_conflicts.count(key) == 0) carried.emplace_back(key, std::get<Conflict>(item));
    });
    for (auto& [key, conflict] : carried) {
      const auto stamp = standing(conflict);
      if (!stamp || *stamp == conflict.installed) continue;
      conflict.installed = *stamp;
      _conflicts[key] = std::move(conflict);
    }
  }

  // A moved file's conflicts, from the side it moved on, go with it to its new number, each with its
  // extents; under the number it left, the primary's are erased and the secondary's not taken.
  void move_conflicts() {
    for (const auto& [ino, move] : _moved) {
      const Head& from = move.side == Side::primary ? _p : _s;
      std::vector<std::pair<std::string, Conflict>> found;
      pause();
      _tree.for_each_with_prefix(*from.root, _reader, conflict_prefix(move.from), [&](const std::string& key, const Item& item) {
        const auto& conflict = std::get<Conflict>(item);
        if (conflict.alternative.born == move.born) found.emplace_back(key, conflict);
      });
      for (auto& [old, conflict] : found) {
        if (move.side == Side::primary) {
          _conflicts[old] = std::nullopt;
        } else {
          _conflicts.erase(old);
          _kept.erase(old);
        }
        conflict.alternative.ino = ino;
        const std::string key = conflict_key(conflict);
        if (const auto there = _conflicts.find(key); there != _conflicts.end()) {
          if (there->second && !supersedes(conflict, *there->second)) continue;
        } else if (auto item = _tree.lookup(*_p.root, key, _reader, true)) {
          if (!supersedes(conflict, std::get<Conflict>(*item))) continue;
        }
        _replaced.insert(key);
        auto& kept = _kept[key];
        kept.clear();
        for (const auto& prefix : conflict_content_prefixes(old)) {
          pause();
          _tree.for_each_with_prefix(*from.root, _reader, prefix,
                                     [&](const std::string& at, const Item& item) { kept[conflict_content_moved(at, key)] = item; });
        }
        _conflicts[key] = std::move(conflict);
      }
    }
  }

  void claim(const data::PieceRef& piece) {
    std::array<uint8_t, object_id_size> raw{};
    if (piece.object.size() != raw.size()) throw dannan::net::DecodeError("merged merge: a piece id of the wrong size");
    std::copy(piece.object.begin(), piece.object.end(), raw.begin());
    _claimed.insert(ObjectId{raw});
  }

  void claim(const FileRecord& record) {
    for (const auto& range : record.extents.ranges()) {
      if (range.piece) claim(*range.piece);
    }
  }

  // A content entry's piece, when it is an extent holding one; an attribute or a punched range names
  // none.
  void claim(const Item& entry) {
    if (const auto* extent = std::get_if<ExtentEntry>(&entry); extent != nullptr && extent->piece) claim(*extent->piece);
  }

  // The settled files and conflicts as changes to the primary's tree: erasures first, so a name
  // another file now holds is written after the old holder's is cleared.
  void changes() {
    Tree::Changes erase;
    Tree::Changes put;
    for (const auto& [ino, version] : _files) {
      // The primary's tree as it is, where a move changed what the merge holds for it.
      const auto original = _original.find(ino);
      const auto& was = original != _original.end() ? original->second : version.primary;
      const auto& now = version.settled;
      if (was && !now) erase[file_key(ino)] = std::nullopt;
      if (was && was->parent != 0 && (!now || now->parent != was->parent || now->name != was->name)) {
        erase[name_key(was->parent, was->name)] = std::nullopt;
        erase[listing_key(was->parent, ino)] = std::nullopt;
      }
      if (!now) continue;
      if (!was || *now != *was) {
        put[file_key(ino)] = *now;
        claim(*now);
      }
      for (auto& [key, item] : content_changes(ino, version)) {
        if (!item) {
          erase[key] = std::nullopt;
          continue;
        }
        claim(*item);
        put[key] = std::move(*item);
      }
      if (now->parent != 0 && (!was || now->parent != was->parent || now->name != was->name)) {
        put[name_key(now->parent, now->name)] = NameLink{ino};
        put[listing_key(now->parent, ino)] = Listed{};
      }
    }
    // Each further name the merge changed (decision 66): its entry, and its name and listing under
    // its number where its place or file changed.
    for (const auto& [number, name] : _names) {
      const auto original = _original_names.find(number);
      const auto& was = original != _original_names.end() ? original->second : name.primary;
      const auto& now = name.settled;
      const bool placed = was && now && now->parent == was->parent && now->name == was->name;
      if (was && !now) erase[link_key(number)] = std::nullopt;
      if (was && !placed) {
        erase[name_key(was->parent, was->name)] = std::nullopt;
        erase[listing_key(was->parent, number)] = std::nullopt;
      }
      if (!now) continue;
      if (!was || *now != *was) put[link_key(number)] = *now;
      if (!placed || now->ino != was->ino) {
        put[name_key(now->parent, now->name)] = NameLink{now->ino, number};
        put[listing_key(now->parent, number)] = Listed{};
      }
    }
    for (auto& [key, conflict] : _conflicts) {
      if (!conflict) {
        // A conflict dropped takes the content entries it held in the primary's tree with it.
        erase[key] = std::nullopt;
        for (const auto& prefix : conflict_content_prefixes(key)) {
          pause();
          _tree.for_each_with_prefix(*_p.root, _reader, prefix, [&](const std::string& at, const Item&) { erase[at] = std::nullopt; });
        }
        continue;
      }
      claim(conflict->alternative);
      put[key] = *conflict;
      if (_replaced.count(key) != 0) {
        // The alternative replaced takes its entries with it; the new one's are put below.
        for (const auto& prefix : conflict_content_prefixes(key)) {
          pause();
          _tree.for_each_with_prefix(*_p.root, _reader, prefix, [&](const std::string& at, const Item&) { erase[at] = std::nullopt; });
        }
      }
      if (const auto kept = _kept.find(key); kept != _kept.end()) {
        for (const auto& [at, item] : kept->second) {
          if (!item) {
            erase[at] = std::nullopt;
            continue;
          }
          claim(*item);
          put[at] = *item;
        }
      }
    }
    _changes = std::move(erase);
    for (auto& [key, value] : put) _changes[key] = std::move(value);
  }

  const Tree& _tree;
  const Head& _p;
  const Head& _s;
  const dagda::heads::TreeNodeStore& _reader;
  const dagda::heads::TreePause& _pause;
  std::map<Ino, Version> _files;
  // Files moved to a new number, by that number (decision 51).
  std::map<Ino, Move> _moved;
  // The primary's record of a file as its tree holds it, where a move changed it: the file that left
  // a number, nothing under the number it took, a child whose parent moved.
  std::map<Ino, std::optional<FileRecord>> _original;
  // The further names the heads differ on, or a move changed, by number (decision 66); the primary's
  // as its tree holds it, where a move changed it; and the numbers names were moved to.
  std::map<Ino, NameVersion> _names;
  std::map<Ino, std::optional<LinkEntry>> _original_names;
  std::set<Ino> _names_moved;
  // The content entries (extents and attributes) the heads differ on, by file.
  std::map<Ino, std::vector<std::pair<std::string, Tree::Difference>>> _entries;
  std::map<Ino, std::optional<FileRecord>> _agreed;
  // The content entries of a conflict's alternative the heads differ on, by conflict key.
  std::map<std::string, std::vector<std::pair<std::string, Tree::Difference>>> _held;
  std::vector<Made> _made;
  std::map<std::string, std::optional<Conflict>> _conflicts;
  // The content entries a conflict written by this merge brings, by conflict key (decision 43, M.27).
  std::map<std::string, Tree::Changes> _kept;
  // The conflicts in the primary's tree a made conflict replaces.
  std::set<std::string> _replaced;
  Tree::Changes _changes;
  std::set<ObjectId> _claimed;
  uint64_t _created = 0;
  uint64_t _superseded = 0;
};

// Every prefix either head gives (decision 64: a node may hold several); one prefix given to two
// nodes cannot stand.
std::optional<std::string> join_prefixes(const Head& a, const Head& b, std::map<Prefix, NodeId>& out) {
  out = a.prefixes;
  for (const auto& [prefix, node] : b.prefixes) {
    const auto [at, added] = out.emplace(prefix, node);
    if (!added && at->second != node) return "one prefix given to two nodes";
  }
  return std::nullopt;
}

}  // namespace

Placement merge_placement(const Placement& primary, const HeadClock& primary_clock, const Placement& secondary, const HeadClock& secondary_clock) {
  if (primary == secondary) return primary;
  const auto saw = [](const HeadClock& clock, const Placement& other) {
    return std::all_of(other.stamps.begin(), other.stamps.end(), [&](const Stamp& stamp) { return clock_covers(clock, stamp.dot); });
  };
  const bool primary_saw = saw(primary_clock, secondary);
  const bool secondary_saw = saw(secondary_clock, primary);
  if (primary_saw != secondary_saw) return primary_saw ? primary : secondary;

  Placement out;
  out.state = primary.state == secondary.state ? primary.state : Placement::State::filling;
  out.copies = std::max(primary.copies, secondary.copies);
  std::set<Stamp> all;
  std::set<Stamp> standing;
  const auto take = [&](const Placement& side, const Placement& other, const HeadClock& other_clock) {
    for (const auto& stamp : side.stamps) {
      all.insert(stamp);
      const bool held = std::find(other.stamps.begin(), other.stamps.end(), stamp) != other.stamps.end();
      if (held || !clock_covers(other_clock, stamp.dot)) standing.insert(stamp);
    }
  };
  take(primary, secondary, secondary_clock);
  take(secondary, primary, primary_clock);
  // Each side left the other's behind: all are kept, since a placement on no change is as founded,
  // which any change overrides.
  const auto& stamps = standing.empty() ? all : standing;
  out.stamps.assign(stamps.begin(), stamps.end());
  return out;
}

CapabilityEntry merge_capability(const CapabilityEntry& primary, const CapabilityEntry& secondary) {
  // Chosen by what was issued, so that a revocation does not change which of two it is.
  const auto issued = [](CapabilityEntry entry) {
    entry.revoked = false;
    Writer out;
    write_flat_item(out, entry);
    return out.take();
  };
  CapabilityEntry out = issued(secondary) < issued(primary) ? secondary : primary;
  out.revoked = primary.revoked || secondary.revoked;
  return out;
}

Merge::Result Merge::merge(const std::optional<State>&, const dagda::heads::MergeHeads& heads) const {
  const Head& p = Codec::head_of(heads.primary_state);
  const Head& s = Codec::head_of(heads.secondary_state);
  Result result;

  Head head;
  head.floor = std::max(p.floor, s.floor);
  head.clock = p.clock;
  for (const auto& [author, sequence] : s.clock) head.clock[author] = std::max(head.clock[author], sequence);
  head.merge_parents = {heads.secondary.hash};
  if (auto why = join_prefixes(p, s, head.prefixes)) {
    result.why = "merged merge: " + *why;
    return result;
  }
  // M.11c: no application hook is given yet; the larger root stands, so the choice is the heads'.
  head.application = std::max(p.application, s.application);

  std::optional<Tree::Changes> changes;
  if (!p.root || !s.root || *p.root == *s.root) {
    head.root = p.root ? p.root : s.root;
  } else {
    Merging merging(_tree, p, s, heads.reader, heads.pause);
    if (auto why = merging.run()) {
      result.why = "merged merge: " + *why;
      return result;
    }
    head.root = _tree.update(*p.root, heads.nodes, merging.result());
    changes = merging.result();
    result.claims.data.assign(merging.claimed().begin(), merging.claimed().end());
    result.conflicts_created = merging.created();
    result.conflicts_superseded = merging.superseded();
  }

  // The change against the primary, when a delta can say it: the same floor, prefixes and tree
  // base, and no more changes than a delta carries.
  const bool same_tree = head.root == p.root;
  if (p.floor != 0 && p.floor == head.floor && p.prefixes == head.prefixes && (same_tree || (changes && p.root)) &&
      (!changes || changes->size() <= delta_changes_max)) {
    HeadDelta delta;
    for (const auto& [author, sequence] : head.clock) {
      const auto found = p.clock.find(author);
      if (found == p.clock.end() || found->second != sequence) delta.clock[author] = sequence;
    }
    delta.merge_parents = head.merge_parents;
    if (head.application != p.application) delta.application = head.application;
    if (changes) {
      for (const auto& [key, value] : *changes) {
        if (value) {
          delta.upsert.emplace(key, *value);
        } else {
          delta.erase.push_back(key);
        }
      }
    }
    result.delta = encode_delta(delta);
  }
  result.state = std::make_shared<const Head>(std::move(head));
  return result;
}

}  // namespace ath::merged
