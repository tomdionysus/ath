//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "ath/mount/errno.h"

#include <cerrno>

namespace ath::mount {

namespace {

#if defined(ENOATTR)
constexpr int no_attribute = ENOATTR;
#else
constexpr int no_attribute = ENODATA;
#endif

}  // namespace

int errno_of(meta::Error error) noexcept {
  using meta::Error;
  switch (error) {
    case Error::none:
      // A success is never an errno; a caller that gets here has a defect, and the kernel is told EIO.
      return EIO;
    case Error::no_entry:
      return ENOENT;
    case Error::exists:
      return EEXIST;
    case Error::not_directory:
      return ENOTDIR;
    case Error::is_directory:
      return EISDIR;
    case Error::not_empty:
      return ENOTEMPTY;
    case Error::invalid:
      return EINVAL;
    case Error::too_many_links:
      return EMLINK;
    case Error::name_too_long:
      return ENAMETOOLONG;
    case Error::no_data:
      return no_attribute;
    case Error::range:
      return ERANGE;
    case Error::too_big:
      return E2BIG;
    case Error::file_too_big:
      return EFBIG;
    case Error::stale:
      return ESTALE;
    case Error::not_permitted:
      return EPERM;
    case Error::access:
      return EACCES;
    case Error::busy:
      return EBUSY;
    case Error::not_supported:
      return EOPNOTSUPP;
    case Error::cross_device:
      return EXDEV;
    case Error::no_space:
      return ENOSPC;
    case Error::quota:
      return EDQUOT;
    case Error::read_only:
      return EROFS;
    case Error::again:
      return EAGAIN;
    case Error::too_many_files:
      return ENFILE;
    case Error::bad_handle:
      return EBADF;
    case Error::io:
      return EIO;
    case Error::no_address:
      return ENXIO;
  }
  return EIO;
}

}  // namespace ath::mount
