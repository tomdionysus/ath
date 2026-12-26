//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// The kernel's side of one request (design 4.12): the port through which the mount answers it. The
// FUSE adapter's reply wraps a request of libfuse's low-level API; a test's records what it is told.
//
// A request is answered exactly once, by one of the members below, after which the reply is not
// used again. Every member may be called from any thread. Bytes given to a member are copied
// before it returns: the kernel's buffer is the adapter's, live only for the call.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "ath/data/ports.h"
#include "ath/lock/table.h"
#include "ath/meta/ports.h"

namespace ath::mount {

// What statfs tells the kernel, in its units.
struct Usage {
  uint32_t block_size = 4096;
  uint64_t blocks = 0;
  uint64_t blocks_free = 0;
  uint64_t files = 0;
  uint64_t files_free = 0;
  uint32_t max_name = static_cast<uint32_t>(meta::name_max);
};

class Reply {
 public:
  virtual ~Reply() = default;

  // An errno, or 0 for a success that carries nothing (unlink, flush, release, setxattr).
  virtual void error(int errnum) = 0;
  // A name the kernel now knows: lookup, the makes, link. The kernel's lookup count rises by one.
  virtual void entry(const meta::Attr& attr) = 0;
  virtual void attr(const meta::Attr& attr) = 0;
  virtual void open(uint64_t handle) = 0;
  // create: an entry and an open file at once.
  virtual void create(const meta::Attr& attr, uint64_t handle) = 0;
  virtual void written(uint64_t count) = 0;
  virtual void data(const data::Bytes& bytes) = 0;
  virtual void link_target(const std::string& target) = 0;
  virtual void usage(const Usage& usage) = 0;
  // An extended attribute's size, or a listing's, for a request that gave a size of 0 (X.4).
  virtual void xattr_size(size_t size) = 0;
  // As many of `entries` as fit the kernel's buffer, in order, with their attributes when `plus`
  // (readdirplus); answers how many were sent. Each entry's offset is its cookie.
  virtual size_t directory(const std::vector<meta::DirEntry>& entries, bool plus) = 0;
  // F_GETLK: the lock in the way, or that there is none.
  virtual void lock(const std::optional<lock::Table::Conflict>& conflict) = 0;
  // lseek: where the data or the hole begins.
  virtual void position(uint64_t offset) = 0;
  // forget: no answer is sent.
  virtual void none() = 0;

  // `interrupted` is called, on any thread, if the kernel interrupts the request before it is
  // answered; it may be called at once, when the request was interrupted already.
  virtual void on_interrupt(std::function<void()> interrupted) = 0;
};

}  // namespace ath::mount
