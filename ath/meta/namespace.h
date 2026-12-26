//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// A filesystem's namespace held whole in memory, with the operation rules of docs/operations.md
// decided on it: the rules an engine owes behind the metadata port (ath/meta/ports.h), as plain
// code, the rules on one inode being ath/meta/rules.h's. Each member is one atomic step: it checks every rule first and changes nothing when it
// refuses. The metadata port's fake answers from it, and the merged engine applies its commits to
// one.
//
// Plain code: no I/O. Its one outside input is the wall clock it is given, which stamps the times
// a change sets (C.3). Not thread-safe; its owner guards it. Memory grows with the filesystem, which
// the quota bounds (C.4).

#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "ath/data/extent_map.h"
#include "ath/meta/ports.h"
#include "ath/meta/rules.h"
#include "dannan/contract/time_source.h"

namespace ath::meta {

class Namespace {
 public:
  // The root directory's owner and permission bits.
  struct Root {
    uint32_t uid = 0;
    uint32_t gid = 0;
    uint32_t mode = 0755;
  };

  // Judged by `limits` (M.26): the filesystem's, the defaults unless it set others.
  Namespace(const dannan::contract::WallClock& wall, Root root, Limits limits = Limits{});

  // Every inode's generation: a number is never reused here (C.2), so it names one file for ever.
  // Its caller refuses a ref of another (decision 52).
  static constexpr Generation generation = 1;

  Reply<Attr> getattr(Ino ino) const;
  Reply<Attr> lookup(Ino parent, const std::string& name) const;
  Reply<DirPage> readdir(Ino dir, uint64_t after, size_t max) const;
  Reply<std::string> readlink(Ino ino) const;

  Reply<Attr> make(Ino parent, const std::string& name, const NewNode& node, const Caller& caller);
  Reply<Attr> link(Ino ino, Ino parent, const std::string& name, const Caller& caller);
  Reply<> unlink(Ino parent, const std::string& name, const Caller& caller);
  Reply<> rmdir(Ino parent, const std::string& name, const Caller& caller);
  Reply<> rename(Ino parent, const std::string& name, Ino new_parent, const std::string& new_name, RenameFlag flag, const Caller& caller);
  Reply<Attr> setattr(Ino ino, const SetAttr& set, const Caller& caller);
  Reply<> note_read(Ino ino);

  Reply<Bytes> getxattr(Ino ino, const std::string& name, const Caller& caller) const;
  Reply<std::vector<std::string>> listxattr(Ino ino, const Caller& caller) const;
  Reply<> setxattr(Ino ino, const std::string& name, const Bytes& value, XattrFlag flag, const Caller& caller);
  Reply<> removexattr(Ino ino, const std::string& name, const Caller& caller);

  Reply<data::ExtentRange> extents(Ino ino, uint64_t offset, uint64_t length) const;
  Reply<Sought> seek(Ino ino, uint64_t offset, Seek what) const;
  Reply<Attr> write(Ino ino, uint64_t offset, const data::PieceRef& piece, uint64_t piece_offset, uint64_t length, const Caller& caller);
  // At the file's end: write's rules there.
  Reply<Attr> append(Ino ino, const data::PieceRef& piece, uint64_t piece_offset, uint64_t length, const Caller& caller);
  Reply<Attr> punch(Ino ino, uint64_t offset, uint64_t length, const Caller& caller);

  Reply<> hold(Ino ino, SessionId session);
  Reply<> release(Ino ino, SessionId session);
  Reply<> end_session(SessionId session);

  StatFs statfs() const;

  // Whether the namespace still has the inode, named or held.
  bool has(Ino ino) const { return _nodes.count(ino) != 0; }

 private:
  struct Entry {
    Ino ino = 0;
    uint64_t cookie = 0;
  };

  struct Node {
    // The kept fields; nlink, size and blocks are worked out by attr_of().
    Attr attr;
    // A non-directory's names; a directory's is 1 while it has its name, then 0.
    uint32_t links = 0;
    // A directory's.
    Ino parent = 0;
    uint32_t subdirs = 0;
    std::map<std::string, Entry> names;
    std::map<uint64_t, std::string> by_cookie;
    uint64_t next_cookie = 3;
    // A regular file's.
    data::ExtentMap extents;
    // A symbolic link's.
    std::string target;
    std::map<std::string, Bytes> xattrs;
    std::map<SessionId, uint64_t> holds;
  };

  int64_t now() const;
  Node* find(Ino ino);
  const Node* find(Ino ino) const;
  Attr attr_of(const Node& node) const;
  // The attribute `name` the inode holds, or nothing.
  static std::optional<Bytes> xattr_value(const Node& node, const std::string& name);
  // A directory that exists: stale when the inode is gone, not_directory when it is not one.
  Error directory(Ino ino) const;
  // Whether `dir` is `ancestor` or lies below it.
  bool within(Ino ancestor, Ino dir) const;
  void add_entry(Node& dir, const std::string& name, Ino ino);
  void drop_entry(Node& dir, const std::string& name);
  // Frees an inode with no names and no holds.
  void settle(Ino ino);

  const dannan::contract::WallClock& _wall;
  const Limits _limits;
  std::map<Ino, Node> _nodes;
  Ino _next_ino = root_ino + 1;
};

}  // namespace ath::meta
