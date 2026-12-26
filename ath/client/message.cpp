//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "ath/client/message.h"

#include <algorithm>
#include <array>
#include <type_traits>
#include <utility>

#include "ath/meta/rules.h"
#include "dannan/net/codec.h"

// Each message's fields are listed once, in carry(), for both directions: Writing puts them out and
// Reading takes them in, checking each against its bound.

namespace ath::client {
namespace {

using dannan::net::DecodeError;
using data::Bytes;

class Writing {
 public:
  template <typename T>
  using Of = const T;

  template <typename T>
  void number(T value) {
    if constexpr (std::is_same_v<T, uint32_t>) {
      _out.u32(value);
    } else {
      static_assert(sizeof(T) == sizeof(uint64_t));
      _out.u64(static_cast<uint64_t>(value));
    }
  }
  void flag(bool value) { _out.u8(value ? 1 : 0); }
  template <typename E>
  void kind(E value, E, E) {
    _out.u8(static_cast<uint8_t>(value));
  }
  void text(const std::string& value, size_t) { _out.string(value); }
  void blob(const Bytes& value, size_t, size_t) { _out.bytes(value); }
  template <size_t Size>
  void fixed(const std::array<uint8_t, Size>& value) {
    _out.fixed(value);
  }
  void clock(const HeadClock& value) { dagda::heads::encode_clock(_out, value); }
  template <typename T, typename One>
  void maybe(const std::optional<T>& value, One one) {
    flag(value.has_value());
    if (value) one(*value);
  }
  template <typename T, typename One>
  void list(const std::vector<T>& values, size_t, One one) {
    _out.u32(static_cast<uint32_t>(values.size()));
    for (const T& value : values) one(value);
  }
  template <typename... Kinds>
  void either(const std::variant<Kinds...>& value) {
    _out.u8(static_cast<uint8_t>(value.index()));
    std::visit([this](const auto& chosen) { carry(*this, chosen); }, value);
  }
  template <typename Names>
  void proofs(const std::vector<Proof>& values, const Names&) {
    for (const Proof& value : values) _out.fixed(value);
  }
  void require(bool, const char*) {}

  Bytes take() { return _out.take(); }

 private:
  dannan::net::Writer _out;
};

class Reading {
 public:
  template <typename T>
  using Of = T;

  explicit Reading(std::span<const uint8_t> bytes) : _bytes(bytes), _in(bytes) {}

  template <typename T>
  void number(T& value) {
    if constexpr (std::is_same_v<T, uint32_t>) {
      value = _in.u32();
    } else {
      static_assert(sizeof(T) == sizeof(uint64_t));
      value = static_cast<T>(_in.u64());
    }
  }
  void flag(bool& value) {
    const uint8_t got = _in.u8();
    require(got <= 1, "a flag neither set nor clear");
    value = got == 1;
  }
  template <typename E>
  void kind(E& value, E first, E last) {
    const uint8_t got = _in.u8();
    require(got >= static_cast<uint8_t>(first) && got <= static_cast<uint8_t>(last), "a value of no known kind");
    value = static_cast<E>(got);
  }
  void text(std::string& value, size_t most) { value = _in.string(most); }
  void blob(Bytes& value, size_t least, size_t most) {
    const auto got = _in.view_bytes(most);
    require(got.size() >= least, "bytes too few");
    value.assign(got.begin(), got.end());
  }
  template <size_t Size>
  void fixed(std::array<uint8_t, Size>& value) {
    value = _in.fixed<Size>();
  }
  // A clock is read in any order of its authors, so its bytes are compared with the one order written.
  // All else has one form by how it is read, and a piece's bytes are not written again to learn it.
  void clock(HeadClock& value) {
    const auto from = _bytes.last(_in.remaining());
    value = dagda::heads::decode_clock(_in);
    dannan::net::Writer again;
    dagda::heads::encode_clock(again, value);
    require(std::ranges::equal(again.data(), from.first(from.size() - _in.remaining())), "a clock out of order");
  }
  template <typename T, typename One>
  void maybe(std::optional<T>& value, One one) {
    bool there = false;
    flag(there);
    if (there) one(value.emplace());
  }
  // Grows with what is read, never by the count alone.
  template <typename T, typename One>
  void list(std::vector<T>& values, size_t most, One one) {
    const uint32_t count = _in.u32();
    require(count <= most, "a list too long");
    for (uint32_t i = 0; i < count; ++i) one(values.emplace_back());
  }
  template <typename... Kinds>
  void either(std::variant<Kinds...>& value) {
    choose(value, _in.u8());
    std::visit([this](auto& chosen) { carry(*this, chosen); }, value);
  }
  // As many as `names`, already read, has inodes: too few or too many leave the message cut or too long.
  template <typename Names>
  void proofs(std::vector<Proof>& values, const Names& names) {
    values.resize(inodes_of(names).size());
    for (Proof& value : values) fixed(value);
  }
  void require(bool holds, const char* why) {
    if (!holds) throw DecodeError(why);
  }

  void finish() { _in.finish(); }

 private:
  template <size_t Index = 0, typename... Kinds>
  void choose(std::variant<Kinds...>& value, size_t index) {
    if constexpr (Index < sizeof...(Kinds)) {
      if (index == Index) {
        value.template emplace<Index>();
      } else {
        choose<Index + 1>(value, index);
      }
    } else {
      throw DecodeError("a message of no known kind");
    }
  }

  std::span<const uint8_t> _bytes;
  dannan::net::Reader _in;
};

// `T`, as the direction `C` has it.
template <typename C, typename T>
using Of = typename C::template Of<T>;

template <typename C>
void carry(C& c, Of<C, meta::InodeRef>& v) {
  c.number(v.ino);
  c.number(v.generation);
}

template <typename C>
void carry(C& c, Of<C, meta::Caller>& v) {
  c.number(v.uid);
  c.number(v.gid);
  c.list(v.groups, groups_max, [&](auto& group) { c.number(group); });
}

template <typename C>
void carry(C& c, Of<C, meta::Attr>& v) {
  c.number(v.ino);
  c.number(v.generation);
  c.kind(v.type, meta::Type::regular, meta::Type::block_device);
  c.number(v.mode);
  c.number(v.uid);
  c.number(v.gid);
  c.number(v.nlink);
  c.number(v.size);
  c.number(v.blocks);
  c.number(v.rdev);
  c.number(v.atime);
  c.number(v.mtime);
  c.number(v.ctime);
}

template <typename C>
void carry(C& c, Of<C, meta::NewNode>& v) {
  c.kind(v.type, meta::Type::regular, meta::Type::block_device);
  c.number(v.mode);
  c.number(v.rdev);
  c.text(v.target, text_max);
  c.number(v.umask);
}

template <typename C>
void carry(C& c, Of<C, meta::TimeSet>& v) {
  using Kind = meta::TimeSet::Kind;
  c.kind(v.kind, Kind::omit, Kind::given);
  if (v.kind == Kind::given) c.number(v.ns);
}

template <typename C>
void carry(C& c, Of<C, meta::SetAttr>& v) {
  const auto number = [&](auto& value) { c.number(value); };
  c.maybe(v.mode, number);
  c.maybe(v.uid, number);
  c.maybe(v.gid, number);
  c.maybe(v.size, number);
  carry(c, v.atime);
  carry(c, v.mtime);
}

template <typename C>
void carry_object(C& c, Of<C, Bytes>& v) {
  c.blob(v, 1, data::max_object_id_size);
}

template <typename C>
void carry(C& c, Of<C, data::PieceRef>& v) {
  c.blob(v.name, data::piece_name_size, data::piece_name_size);
  carry_object(c, v.object);
  c.number(v.size);
  c.require(v.size > 0, "a piece of no bytes");
}

template <typename C>
void carry(C& c, Of<C, lock::Range>& v) {
  c.number(v.first);
  c.number(v.last);
  c.require(v.first <= v.last && v.last <= lock::last_byte, "a lock of no range");
  c.kind(v.mode, lock::Mode::read, lock::Mode::write);
}

// A file a lock is on: its register is named by the generation too, so none may be left out.
template <typename C>
void carry_locked(C& c, Of<C, meta::InodeRef>& v) {
  carry(c, v);
  c.require(v.generation != 0, "a lock on no one file");
}

template <typename C>
void carry(C& c, Of<C, lock::Place>& v) {
  carry_locked(c, v.inode);
  c.text(v.name, meta::name_max);
  c.require(v.name.empty() || meta::check_name(v.name, meta::Limits{}) == meta::Error::none, "a lock on no name");
}

template <typename C>
void carry(C& c, Of<C, lock::Holder>& v) {
  c.kind(v.kind, lock::Kind::record, lock::Kind::flock);
  c.number(v.id);
}

template <typename C>
void carry(C& c, Of<C, lock::Want>& v) {
  carry(c, v.place);
  carry(c, v.holder);
  c.number(v.pid);
  carry(c, v.range);
}

template <typename C>
void carry(C& c, Of<C, Begin>& v) {
  c.fixed(v.session);
  c.clock(v.seen);
}
template <typename C>
void carry(C&, Of<C, Renew>&) {}
template <typename C>
void carry(C&, Of<C, End>&) {}

template <typename C>
void carry(C& c, Of<C, Getattr>& v) {
  carry(c, v.ino);
}
template <typename C>
void carry(C& c, Of<C, Lookup>& v) {
  carry(c, v.parent);
  c.text(v.name, text_max);
}
template <typename C>
void carry(C& c, Of<C, Readdir>& v) {
  carry(c, v.dir);
  c.number(v.after);
  c.number(v.max);
}
template <typename C>
void carry(C& c, Of<C, Readlink>& v) {
  carry(c, v.ino);
}
template <typename C>
void carry(C& c, Of<C, Make>& v) {
  carry(c, v.parent);
  c.text(v.name, text_max);
  carry(c, v.node);
  carry(c, v.caller);
}
template <typename C>
void carry(C& c, Of<C, Link>& v) {
  carry(c, v.ino);
  carry(c, v.parent);
  c.text(v.name, text_max);
  carry(c, v.caller);
}
template <typename C>
void carry(C& c, Of<C, Unlink>& v) {
  carry(c, v.parent);
  c.text(v.name, text_max);
  carry(c, v.caller);
}
template <typename C>
void carry(C& c, Of<C, Rmdir>& v) {
  carry(c, v.parent);
  c.text(v.name, text_max);
  carry(c, v.caller);
}
template <typename C>
void carry(C& c, Of<C, Rename>& v) {
  carry(c, v.parent);
  c.text(v.name, text_max);
  carry(c, v.new_parent);
  c.text(v.new_name, text_max);
  c.kind(v.flag, meta::RenameFlag::none, meta::RenameFlag::whiteout);
  carry(c, v.caller);
}
template <typename C>
void carry(C& c, Of<C, Setattr>& v) {
  carry(c, v.ino);
  carry(c, v.set);
  carry(c, v.caller);
}
template <typename C>
void carry(C& c, Of<C, Getxattr>& v) {
  carry(c, v.ino);
  c.text(v.name, text_max);
  carry(c, v.caller);
}
template <typename C>
void carry(C& c, Of<C, Listxattr>& v) {
  carry(c, v.ino);
  carry(c, v.caller);
}
template <typename C>
void carry(C& c, Of<C, Setxattr>& v) {
  carry(c, v.ino);
  c.text(v.name, text_max);
  c.blob(v.value, 0, meta::xattr_value_max);
  c.kind(v.flag, meta::XattrFlag::either, meta::XattrFlag::replace);
  carry(c, v.caller);
}
template <typename C>
void carry(C& c, Of<C, Removexattr>& v) {
  carry(c, v.ino);
  c.text(v.name, text_max);
  carry(c, v.caller);
}
template <typename C>
void carry(C& c, Of<C, Hold>& v) {
  carry(c, v.ino);
}
template <typename C>
void carry(C& c, Of<C, Release>& v) {
  carry(c, v.ino);
}
template <typename C>
void carry(C&, Of<C, Statfs>&) {}

template <typename C>
void carry(C& c, Of<C, Extents>& v) {
  carry(c, v.ino);
  c.number(v.offset);
  c.number(v.length);
}
template <typename C>
void carry(C& c, Of<C, Get>& v) {
  carry(c, v.file);
  c.number(v.at);
  carry_object(c, v.object);
  c.number(v.offset);
  c.number(v.length);
  c.require(v.length <= piece_max, "more than a piece asked for");
}
template <typename C>
void carry(C& c, Of<C, Put>& v) {
  c.blob(v.bytes, 1, piece_max);
}
template <typename C>
void carry(C& c, Of<C, Unstage>& v) {
  carry_object(c, v.object);
}
template <typename C>
void carry(C& c, Of<C, Write>& v) {
  carry(c, v.ino);
  c.number(v.offset);
  carry(c, v.piece);
  c.number(v.piece_offset);
  c.number(v.length);
  carry(c, v.caller);
  c.maybe(v.first_sent, [&](auto& clock) { c.clock(clock); });
}
template <typename C>
void carry(C& c, Of<C, Append>& v) {
  carry(c, v.ino);
  c.number(v.sequence);
  c.blob(v.group, 0, group_max);
  carry(c, v.piece);
  c.number(v.piece_offset);
  c.number(v.length);
  carry(c, v.caller);
}
template <typename C>
void carry(C& c, Of<C, Punch>& v) {
  carry(c, v.ino);
  c.number(v.offset);
  c.number(v.length);
  carry(c, v.caller);
}

template <typename C>
void carry(C& c, Of<C, TakeLock>& v) {
  carry(c, v.want);
  c.kind(v.waits, Waits::no, Waits::for_ever);
}
template <typename C>
void carry(C& c, Of<C, InterruptLock>& v) {
  c.number(v.request);
}
template <typename C>
void carry(C& c, Of<C, Unlock>& v) {
  carry(c, v.place);
  carry(c, v.holder);
  c.number(v.first);
  c.number(v.last);
  c.require(v.first <= v.last && v.last <= lock::last_byte, "a lock of no range");
}
template <typename C>
void carry(C& c, Of<C, ForgetHolder>& v) {
  carry(c, v.place);
  carry(c, v.holder);
}
template <typename C>
void carry(C& c, Of<C, TestLock>& v) {
  carry(c, v.want);
}
template <typename C>
void carry(C& c, Of<C, RecordFlush>& v) {
  carry_locked(c, v.file);
}
template <typename C>
void carry(C& c, Of<C, ConfirmChange>& v) {
  carry(c, v.place);
  carry(c, v.holder);
}
template <typename C>
void carry(C& c, Of<C, LockStands>& v) {
  carry_locked(c, v.file);
  carry(c, v.holder);
}
template <typename C>
void carry(C& c, Of<C, ProvenLease>& v) {
  c.fixed(v.lease);
  c.fixed(v.proof);
}
template <typename C>
void carry(C& c, Of<C, TakeOver>& v) {
  carry(c, v.place);
  carry(c, v.holder);
  c.number(v.pid);
  carry(c, v.under);
}
template <typename C>
void carry(C& c, Of<C, NoteRead>& v) {
  carry(c, v.ino);
}
template <typename C>
void carry(C& c, Of<C, Seek>& v) {
  carry(c, v.ino);
  c.number(v.offset);
  c.kind(v.what, meta::Seek::data, meta::Seek::hole);
}
template <typename C>
void carry(C& c, Of<C, Spread>& v) {
  carry(c, v.file);
  c.list(v.pieces, data::spread_pieces_max, [&](auto& piece) {
    c.number(piece.offset);
    c.number(piece.size);
    carry_object(c, piece.object);
    c.require(piece.size > 0 && piece.size <= piece_max, "a piece of no size a piece has");
    c.require(piece.offset <= data::max_file_size && piece.size <= data::max_file_size - piece.offset, "a piece past the largest file");
  });
  c.require(!v.pieces.empty(), "a wait for no piece");
}
template <typename C>
void carry(C& c, Of<C, meta::Sought>& v) {
  c.number(v.offset);
  c.require(v.offset <= data::max_file_size, "a place past the largest file");
  c.flag(v.found);
}
template <typename C>
void carry(C& c, Of<C, TakenOver>& v) {
  carry(c, v.under);
  std::optional<lock::Range> before;
  c.list(v.ranges, ranges_max, [&](auto& range) {
    carry(c, range);
    c.require(!before || range.first > before->last, "a holder's ranges out of order");
    c.require(!before || range.first > before->last + 1 || range.mode != before->mode, "a holder's range in two");
    before = range;
  });
  c.require(before.has_value(), "a lock of no range");
}

template <typename C>
void carry(C&, Of<C, Nothing>&) {}
template <typename C>
void carry(C& c, Of<C, meta::DirPage>& v) {
  c.list(v.entries, meta::readdir_page_max, [&](auto& entry) {
    c.text(entry.name, meta::name_max);
    carry(c, entry.attr);
    c.number(entry.cookie);
  });
  c.flag(v.end);
}
template <typename C>
void carry(C& c, Of<C, std::string>& v) {
  c.text(v, text_max);
}
template <typename C>
void carry(C& c, Of<C, Bytes>& v) {
  c.blob(v, 0, piece_max);
}
template <typename C>
void carry(C& c, Of<C, std::vector<std::string>>& v) {
  size_t listed = 0;
  c.list(v, meta::xattr_list_max, [&](auto& name) {
    c.text(name, meta::xattr_name_max);
    listed += name.size() + 1;
    c.require(listed <= meta::xattr_list_max, "an attribute listing too long");
  });
}
template <typename C>
void carry(C& c, Of<C, meta::StatFs>& v) {
  c.number(v.inodes);
  c.number(v.bytes);
  c.number(v.max_name);
  c.number(v.quota.bytes);
  c.number(v.quota.inodes);
}
template <typename C>
void carry(C& c, Of<C, data::ExtentRange>& v) {
  c.number(v.size);
  c.require(v.size <= data::max_file_size, "a file too large");
  uint64_t end = 0;
  c.list(v.extents, meta::extents_range_max, [&](auto& extent) {
    c.number(extent.offset);
    c.number(extent.length);
    carry(c, extent.piece);
    c.number(extent.piece_offset);
    c.require(extent.length > 0 && extent.offset >= end && extent.offset <= data::max_file_size && extent.length <= data::max_file_size - extent.offset,
              "an extent out of its place");
    c.require(extent.piece_offset <= extent.piece.size && extent.length <= extent.piece.size - extent.piece_offset, "an extent past its piece");
    end = extent.offset + extent.length;
  });
}
template <typename C>
void carry(C& c, Of<C, meta::Appended>& v) {
  carry(c, v.attr);
  c.blob(v.group, 0, group_max);
}
template <typename C>
void carry(C& c, Of<C, Tested>& v) {
  c.maybe(v.blocking, [&](auto& blocking) {
    c.number(blocking.pid);
    carry(c, blocking.range);
  });
}

// The inodes an operation names. Each operation is named, so that a new one does not compile until it is
// decided here. `C` is Writing for one that is only read, and Reading for one that may be changed.
template <typename C>
struct NamedBy {
  using Inodes = std::vector<Of<C, meta::InodeRef>*>;
  Inodes operator()(const Begin&) const { return {}; }
  Inodes operator()(const Renew&) const { return {}; }
  Inodes operator()(const End&) const { return {}; }
  Inodes operator()(Of<C, Getattr>& v) const { return {&v.ino}; }
  Inodes operator()(Of<C, Lookup>& v) const { return {&v.parent}; }
  Inodes operator()(Of<C, Readdir>& v) const { return {&v.dir}; }
  Inodes operator()(Of<C, Readlink>& v) const { return {&v.ino}; }
  Inodes operator()(Of<C, Make>& v) const { return {&v.parent}; }
  Inodes operator()(Of<C, Link>& v) const { return {&v.ino, &v.parent}; }
  Inodes operator()(Of<C, Unlink>& v) const { return {&v.parent}; }
  Inodes operator()(Of<C, Rmdir>& v) const { return {&v.parent}; }
  Inodes operator()(Of<C, Rename>& v) const { return {&v.parent, &v.new_parent}; }
  Inodes operator()(Of<C, Setattr>& v) const { return {&v.ino}; }
  Inodes operator()(Of<C, Getxattr>& v) const { return {&v.ino}; }
  Inodes operator()(Of<C, Listxattr>& v) const { return {&v.ino}; }
  Inodes operator()(Of<C, Setxattr>& v) const { return {&v.ino}; }
  Inodes operator()(Of<C, Removexattr>& v) const { return {&v.ino}; }
  Inodes operator()(Of<C, Hold>& v) const { return {&v.ino}; }
  Inodes operator()(Of<C, Release>& v) const { return {&v.ino}; }
  Inodes operator()(const Statfs&) const { return {}; }
  Inodes operator()(Of<C, Extents>& v) const { return {&v.ino}; }
  Inodes operator()(Of<C, Get>& v) const { return {&v.file}; }
  Inodes operator()(const Put&) const { return {}; }
  Inodes operator()(const Unstage&) const { return {}; }
  Inodes operator()(Of<C, Write>& v) const { return {&v.ino}; }
  Inodes operator()(Of<C, Append>& v) const { return {&v.ino}; }
  Inodes operator()(Of<C, Punch>& v) const { return {&v.ino}; }
  Inodes operator()(Of<C, TakeLock>& v) const { return {&v.want.place.inode}; }
  Inodes operator()(const InterruptLock&) const { return {}; }
  Inodes operator()(Of<C, Unlock>& v) const { return {&v.place.inode}; }
  Inodes operator()(Of<C, ForgetHolder>& v) const { return {&v.place.inode}; }
  Inodes operator()(Of<C, TestLock>& v) const { return {&v.want.place.inode}; }
  Inodes operator()(Of<C, RecordFlush>& v) const { return {&v.file}; }
  Inodes operator()(Of<C, ConfirmChange>& v) const { return {&v.place.inode}; }
  Inodes operator()(Of<C, LockStands>& v) const { return {&v.file}; }
  Inodes operator()(Of<C, TakeOver>& v) const { return {&v.place.inode}; }
  Inodes operator()(Of<C, NoteRead>& v) const { return {&v.ino}; }
  Inodes operator()(Of<C, Seek>& v) const { return {&v.ino}; }
  Inodes operator()(Of<C, Spread>& v) const { return {&v.file}; }
};

// The attributes an answer gives, each named likewise.
template <typename C>
struct GivenBy {
  using Attributes = std::vector<Of<C, meta::Attr>*>;
  Attributes operator()(const Nothing&) const { return {}; }
  Attributes operator()(Of<C, meta::Attr>& v) const { return {&v}; }
  Attributes operator()(Of<C, meta::DirPage>& v) const {
    Attributes out;
    out.reserve(v.entries.size());
    for (auto& entry : v.entries) out.push_back(&entry.attr);
    return out;
  }
  Attributes operator()(const std::string&) const { return {}; }
  Attributes operator()(const Bytes&) const { return {}; }
  Attributes operator()(const std::vector<std::string>&) const { return {}; }
  Attributes operator()(const meta::StatFs&) const { return {}; }
  Attributes operator()(const data::ExtentRange&) const { return {}; }
  Attributes operator()(Of<C, meta::Appended>& v) const { return {&v.attr}; }
  Attributes operator()(const data::PieceRef&) const { return {}; }
  Attributes operator()(const Tested&) const { return {}; }
  Attributes operator()(const ProvenLease&) const { return {}; }
  Attributes operator()(const TakenOver&) const { return {}; }
  Attributes operator()(const meta::Sought&) const { return {}; }
};

template <typename C>
void carry(C& c, Of<C, Request>& v) {
  c.number(v.number);
  c.number(v.slot);
  c.require(v.slot < slots_max, "a slot no session has");
  c.number(v.within_ms);
  c.either(v.operation);
  c.proofs(v.proofs, v.operation);
}

template <typename C>
void carry(C& c, Of<C, Response>& v) {
  c.number(v.number);
  c.kind(v.fault, Fault::none, Fault::cancelled);
  if (v.fault == Fault::none) c.kind(v.error, meta::Error::none, meta::error_last);
  c.clock(v.seen);
  if (v.fault != Fault::none || v.error != meta::Error::none) return;
  c.either(v.result);
  c.proofs(v.proofs, v.result);
}

template <typename Message>
Bytes write(const Message& message) {
  Writing out;
  out.kind(protocol_version, protocol_version, protocol_version);
  carry(out, message);
  return out.take();
}

template <typename Message>
std::optional<Message> read(std::span<const uint8_t> bytes) {
  try {
    Reading in(bytes);
    uint8_t version = 0;
    in.kind(version, protocol_version, protocol_version);
    Message message;
    carry(in, message);
    in.finish();
    return message;
  } catch (const DecodeError&) {
    return std::nullopt;
  }
}

}  // namespace

std::vector<meta::InodeRef> inodes_of(const Operation& operation) {
  std::vector<meta::InodeRef> out;
  for (const meta::InodeRef* ino : std::visit(NamedBy<Writing>{}, operation)) out.push_back(*ino);
  return out;
}
std::vector<meta::InodeRef*> inodes_in(Operation& operation) { return std::visit(NamedBy<Reading>{}, operation); }

std::vector<meta::InodeRef> inodes_of(const Result& result) {
  const auto given = std::visit(GivenBy<Writing>{}, result);
  std::vector<meta::InodeRef> out;
  out.reserve(given.size());
  for (const meta::Attr* attr : given) out.emplace_back(attr->ino, attr->generation);
  return out;
}
std::vector<meta::Attr*> attributes_in(Result& result) { return std::visit(GivenBy<Reading>{}, result); }

Bytes encode(const Request& request) { return write(request); }
Bytes encode(const Response& response) { return write(response); }
std::optional<Request> decode_request(std::span<const uint8_t> bytes) { return read<Request>(bytes); }
std::optional<Response> decode_response(std::span<const uint8_t> bytes) { return read<Response>(bytes); }

}  // namespace ath::client
