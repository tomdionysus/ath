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
  // Set when the settled content is the secondary's: the file then takes the secondary's content
  // entries ('e' and 'a', M.27), the primary's tree holding its own.
  bool content_secondary = false;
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
    for (const auto& [key, difference] : differences) {
      if (key.empty()) continue;
      if (key[0] == 'f') {
        const Item& item = difference.before ? *difference.before : *difference.after;
        const Ino ino = std::get<FileRecord>(item).ino;
        auto& version = _files[ino];
        if (difference.before) version.primary = std::get<FileRecord>(*difference.before);
        if (difference.after) version.secondary = std::get<FileRecord>(*difference.after);
      } else if (key[0] == 'x') {
        conflicts.emplace(key, difference);
      } else if (key == volume_key()) {
        // One volume's heads hold one record from founding on (decision 45).
        return "the heads are of two volumes";
      } else if (const auto content = content_of_key(key)) {
        _entries[*content].emplace_back(key, difference);
      } else if (const auto held = conflict_content_of_key(key)) {
        _held[*held].emplace_back(key, difference);
      }
    }
    if (auto why = renumber()) return why;
    for (auto& [ino, version] : _files) {
      if (auto why = settle(version)) return why;
    }
    if (auto why = restore_parents()) return why;
    if (auto why = undo_cycles()) return why;
    if (auto why = recount()) return why;
    if (auto why = resolve_clashes()) return why;
    if (const auto root = _files.find(meta::root_ino); root != _files.end() && !root->second.settled) return "the merge would lose the root";
    settle_conflicts(conflicts);
    changes();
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
  // to it and removed it (M.8). A file both hold takes its name and its content each from one side
  // (M.9), the content's loser kept as a conflict when neither saw the other (M.7).
  std::optional<std::string> settle(Version& version) {
    if (version.primary && !version.secondary) {
      const auto& record = *version.primary;
      const bool seen = clock_covers(_s.clock, record.name_stamp.dot) && clock_covers(_s.clock, record.content_stamp.dot);
      if (!seen) version.settled = record;
      return std::nullopt;
    }
    if (version.secondary && !version.primary) {
      const auto& record = *version.secondary;
      const bool seen = clock_covers(_p.clock, record.name_stamp.dot) && clock_covers(_p.clock, record.content_stamp.dot);
      if (!seen) {
        version.settled = record;
        version.content_secondary = true;
      }
      return std::nullopt;
    }
    const auto& primary = *version.primary;
    const auto& secondary = *version.secondary;
    if (primary.type != secondary.type) return "one inode is two types";
    bool concurrent = false;
    const Side content = pick(primary.content_stamp, secondary.content_stamp, concurrent);
    FileRecord settled = content == Side::primary ? primary : secondary;
    version.content_secondary = content == Side::secondary;
    if (concurrent) {
      // A keyed loser's extents go with it, from the side that holds them (decision 43).
      Conflict conflict;
      conflict.kind = Conflict::Kind::content;
      conflict.installed = settled.content_stamp;
      conflict.alternative = content == Side::primary ? secondary : primary;
      _made.emplace_back(std::move(conflict), content == Side::primary ? Side::secondary : Side::primary);
    }
    bool renamed_on_both = false;
    const FileRecord& named = pick(primary.name_stamp, secondary.name_stamp, renamed_on_both) == Side::primary ? primary : secondary;
    settled.parent = named.parent;
    settled.name = named.name;
    settled.name_stamp = named.name_stamp;
    if (settled.type == Type::directory) {
      // A directory's times move with its entries, which leave its stamps alone: the later stand.
      settled.mtime = std::max(primary.mtime, secondary.mtime);
      settled.ctime = std::max(primary.ctime, secondary.ctime);
    }
    version.settled = std::move(settled);
    return std::nullopt;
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
      const auto target = number_for(record);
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
    if (moved_to.empty()) return std::nullopt;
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
    return std::nullopt;
  }

  // The number a moved file takes: derived from its number and birth, under the same prefix, past
  // any number either head holds for another file. A head holding this file there already (moved by
  // an earlier merge) is the same file.
  std::optional<Ino> number_for(const FileRecord& record) {
    const uint64_t seed = move_seed(record.ino, record.born);
    for (unsigned attempt = 0; attempt < moves_max; ++attempt) {
      const uint64_t counter = mix(seed + attempt) & ino_counter_max;
      if (!counter_usable(counter)) continue;
      const Ino ino = make_ino(ino_prefix(record.ino), counter);
      if (ino == record.ino || _moved.count(ino) != 0) continue;
      bool free = true;
      for (const Head* head : {&_p, &_s}) {
        pause();
        const auto item = _tree.lookup(*head->root, file_key(ino), _reader, false);
        if (item) {
          if (std::get<FileRecord>(*item).born != record.born) free = false;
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
    for (const auto& [ino, version] : _files) {
      if (version.settled) work.push_back(ino);
    }
    while (!work.empty()) {
      pause();
      const Ino ino = work.back();
      work.pop_back();
      const Ino parent = _files[ino].settled->parent;
      if (parent == 0) continue;
      const auto found = _files.find(parent);
      if (found == _files.end()) {
        if (!agreed(parent)) return "a file whose directory neither head holds";
        continue;
      }
      auto& above = found->second;
      if (above.settled) continue;
      above.settled = above.primary ? above.primary : above.secondary;
      if (above.settled->type != Type::directory) return "a file beneath a file";
      work.push_back(parent);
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
      conflict.alternative = *undone.settled;
      _made.emplace_back(std::move(conflict), undone.content_secondary ? Side::secondary : Side::primary);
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

  // M.7, M.11: two files for one name. A directory holding entries keeps it over anything else, else
  // the later name stamp; a directory holding entries that gives way is renamed beside it, and
  // anything else that gives way leaves the namespace, kept whole as a name conflict.
  std::optional<std::string> resolve_clashes() {
    std::map<std::pair<Ino, std::string>, std::vector<Ino>> claims;
    for (const auto& [ino, version] : _files) {
      if (version.settled && version.settled->parent != 0) claims[{version.settled->parent, version.settled->name}].push_back(ino);
    }
    for (auto& [name, claimants] : claims) {
      pause();
      if (auto item = _tree.lookup(*_p.root, name_key(name.first, name.second), _reader, false)) {
        const Ino holder = std::get<NameLink>(*item).ino;
        if (_files.find(holder) == _files.end()) claimants.push_back(holder);
      }
    }
    for (const auto& [name, claimants] : claims) {
      if (claimants.size() < 2) continue;
      std::vector<FileRecord> records;
      for (const Ino ino : claimants) {
        auto record = settled(ino);
        if (!record) return "a name held by a file neither head holds";
        records.push_back(std::move(*record));
      }
      const auto holding = [](const FileRecord& record) { return record.type == Type::directory && record.entries > 0; };
      const auto winner = std::max_element(records.begin(), records.end(), [&](const FileRecord& a, const FileRecord& b) {
        return std::make_pair(holding(a), a.name_stamp) < std::make_pair(holding(b), b.name_stamp);
      });
      for (auto& loser : records) {
        if (loser.ino == winner->ino) continue;
        auto& version = _files[loser.ino];
        if (!version.primary && !version.secondary) version.primary = version.secondary = loser;
        if (holding(loser)) {
          loser.name = beside_name(loser.name, loser.ino);
          if (claims.count({loser.parent, loser.name}) != 0 || _tree.contains(*_p.root, name_key(loser.parent, loser.name), _reader)) {
            return "a directory that gave way has no name to take";
          }
          version.settled = loser;
          continue;
        }
        Conflict conflict;
        conflict.kind = Conflict::Kind::name;
        conflict.installed = winner->name_stamp;
        conflict.alternative = loser;
        _made.emplace_back(std::move(conflict), version.content_secondary ? Side::secondary : Side::primary);
        version.settled.reset();
        auto above = settled(loser.parent);
        if (!above) return "a name in a directory neither head holds";
        --above->entries;
        if (loser.type == Type::directory) --above->subdirs;
        auto& parent = _files[loser.parent];
        if (!parent.primary && !parent.secondary) parent.primary = parent.secondary = agreed(loser.parent);
        parent.settled = std::move(above);
      }
    }
    return std::nullopt;
  }

  // Whether `b` stands over `a`, two alternatives under one conflict key: the one holding the later
  // change to the file. A name conflict's key is its file's name stamp, so a file that came back
  // with a change the conflict had not seen, and gave way again, keys alike; its change stands.
  static bool supersedes(const Conflict& b, const Conflict& a) {
    return std::tie(a.alternative.content_stamp, a.alternative.name_stamp, a.installed) <
           std::tie(b.alternative.content_stamp, b.alternative.name_stamp, b.installed);
  }

  // Conflicts: the union, but one side alone carries a conflict the other has seen both halves of
  // and so resolved or rewrote (M.12), and a content or cycle conflict goes with its file. Two
  // sides holding one key differently keep the later alternative. The ones this merge made are
  // added, each replacing an earlier alternative under its key.
  void settle_conflicts(const std::map<std::string, Tree::Difference>& differences) {
    // A name conflict keeps its file whole (M.11): a change to that file the other side has not
    // seen is a half it has not seen.
    const auto seen = [](const HeadClock& clock, const Conflict& conflict) {
      const Stamp& alternative = conflict.kind == Conflict::Kind::content ? conflict.alternative.content_stamp : conflict.alternative.name_stamp;
      if (conflict.kind == Conflict::Kind::name && !clock_covers(clock, conflict.alternative.content_stamp.dot)) return false;
      return clock_covers(clock, conflict.installed.dot) && clock_covers(clock, alternative.dot);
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
        _replaced.insert(key);
      }
      // The alternative keeps the content entries of the side its content came from: its attributes
      // (M.27), and its extents when keyed (decision 43).
      auto& kept = _kept[key];
      const Head& from = side == Side::primary ? _p : _s;
      const auto prefixes = content_prefixes(conflict.alternative.ino);
      for (size_t i = 0; i < prefixes.size(); ++i) {
        if (i == 0 && !conflict.alternative.keyed) continue;
        pause();
        _tree.for_each_with_prefix(*from.root, _reader, prefixes[i],
                                   [&](const std::string& at, const Item& item) { kept[conflict_content_key(key, at)] = item; });
      }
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
  // conflict's is its file's content stamp, a name conflict's the name stamp of the file holding the
  // name. A cycle's stays the latest move of the cycle that made it.
  void stand_over() {
    std::map<std::pair<Ino, std::string>, Ino> holders;
    for (const auto& [ino, version] : _files) {
      if (version.settled && version.settled->parent != 0) holders[{version.settled->parent, version.settled->name}] = ino;
    }
    const auto standing = [&](const Conflict& conflict) -> std::optional<Stamp> {
      if (conflict.kind == Conflict::Kind::content) {
        const auto file = settled(conflict.alternative.ino);
        if (!file) return std::nullopt;
        return file->content_stamp;
      }
      if (conflict.kind != Conflict::Kind::name) return std::nullopt;
      if (const auto found = holders.find({conflict.alternative.parent, conflict.alternative.name}); found != holders.end()) {
        return _files[found->second].settled->name_stamp;
      }
      pause();
      const auto item = _tree.lookup(*_p.root, name_key(conflict.alternative.parent, conflict.alternative.name), _reader, false);
      if (!item) return std::nullopt;
      const Ino ino = std::get<NameLink>(*item).ino;
      // A holder the heads differ on that holds the name still is among the holders above.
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
          _replaced.insert(key);
        }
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
    for (const auto& piece : record.extents.pieces()) claim(piece);
  }

  // A content entry's piece, when it is an extent; an attribute names none.
  void claim(const Item& entry) {
    if (const auto* extent = std::get_if<ExtentEntry>(&entry)) claim(extent->piece);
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
      // Content is whole-file (M.7): a file whose content is the secondary's takes the secondary's
      // content entries, extents and attributes (M.27), where the heads differ; where they agree,
      // the primary's tree holds them already. Entries of a file gone, or whose record the heads
      // agree on, are left for collection (decision 41).
      const auto move = _moved.find(ino);
      if (move != _moved.end() && (move->second.side == Side::secondary) == version.content_secondary) {
        // A moved file's content from the side it moved on: its entries, from under the number it
        // left, replace any the primary holds under its new one.
        const Head& from = move->second.side == Side::primary ? _p : _s;
        for (const auto& prefix : content_prefixes(ino)) {
          pause();
          _tree.for_each_with_prefix(*_p.root, _reader, prefix, [&](const std::string& at, const Item&) { erase[at] = std::nullopt; });
        }
        for (const auto& prefix : content_prefixes(move->second.from)) {
          pause();
          _tree.for_each_with_prefix(*from.root, _reader, prefix, [&](const std::string& at, const Item& item) {
            claim(item);
            put[content_key_for(at, ino)] = item;
          });
        }
      } else if (version.content_secondary) {
        if (const auto entries = _entries.find(ino); entries != _entries.end()) {
          for (const auto& [key, difference] : entries->second) {
            if (!difference.after) {
              erase[key] = std::nullopt;
              continue;
            }
            claim(*difference.after);
            put[key] = *difference.after;
          }
        }
      }
      if (now->parent != 0 && (!was || now->parent != was->parent || now->name != was->name)) {
        put[name_key(now->parent, now->name)] = NameLink{ino};
        put[listing_key(now->parent, ino)] = Listed{};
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
  // The content entries (extents and attributes) the heads differ on, by file.
  std::map<Ino, std::vector<std::pair<std::string, Tree::Difference>>> _entries;
  std::map<Ino, std::optional<FileRecord>> _agreed;
  // The content entries of a conflict's alternative the heads differ on, by conflict key.
  std::map<std::string, std::vector<std::pair<std::string, Tree::Difference>>> _held;
  // Conflicts this merge made, each with the side its alternative's content came from.
  std::vector<std::pair<Conflict, Side>> _made;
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
