//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// The FUSE adapter (design 4.12): one filesystem mounted at a path through libfuse 3's low-level API,
// each kernel request handed to the mount (ath/mount/mount.h) as a value and answered through a
// mount::Reply that wraps the request. It decides nothing about the filesystem; it is the kernel's
// side of the port.
//
// What it sets up (3d-2):
// - Mount options fsname=<name>,subtype=ath,default_permissions, and allow_other when asked (which
//   needs root or user_allow_other in /etc/fuse.conf). The kernel checks mode bits and
//   ACLs (C.4).
// - Entry and attribute timeouts of 0, and files opened with direct_io: every node of the cluster sees
//   one filesystem, so the kernel caches neither names, attributes nor pages.
// - At init: no writeback cache; POSIX ACLs checked by the kernel; the umask handed on with each make,
//   not applied by the kernel (K.3); record locks and flock asked of the mount, so they hold across the cluster (P.1); atomic O_TRUNC, parallel directory
//   operations, readdirplus; time granularity of 1 ns and the largest write as configured.
// - Requests Ath does not serve (lseek's SEEK_DATA and SEEK_HOLE, copy_file_range, ioctl, poll, bmap)
//   are left to libfuse, which answers ENOSYS.
//
// The mount's lifecycle, from Macha's (0.97.2):
// - Before mounting it reads the mount table: a stale mount of Ath's at the path is detached and
//   confirmed gone when recovery is asked, and a path covered by any other filesystem is refused.
// - Fail closed, when asked and run as root: the covered directory is marked immutable, so nothing is
//   written into it while the filesystem is not mounted over it; entries already in it are warned of.
// - The session loop runs on threads of the adapter's own. A second thread waits on the mount table's
//   change events (POLLPRI on /proc/self/mountinfo, never polling) and, when the topmost mount at the
//   path is no longer Ath's, ends the loop.
// - A loop that ends unasked (the mount lost, unmounted from outside, or the kernel's channel closed)
//   is told to the root once, through `lost`, posted to the executor the root gave.
// - stop() ends the loop, unmounts, which wakes the threads blocked reading the channel, and joins
//   them. Signals stay the node program's.
//
// The session lives while any reply holds it, so a request the mount answers after stop() is
// written to a closed channel and dropped, never to freed memory.
//
// Linux only for now; macFUSE is a later item.
//
// Thread safety: start() and stop() are the owner's, called once each from one thread. Requests
// arrive on the loop's threads and are answered from any thread.

#include <atomic>
#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <thread>

#include "ath/mount/mount.h"
#include "ath/mount/mount_table.h"
#include "dannan/contract/completion.h"
#include "dannan/status/log.h"

namespace ath::adapters {

struct FuseOptions {
  // The directory the filesystem is mounted over.
  std::string path;
  // What the mount table names as its source: "ath:<volume>".
  std::string fsname;
  bool allow_other = false;
  // Detach a stale mount of Ath's at the path before mounting.
  bool recover_stale = true;
  // Mark the covered directory immutable (as root).
  bool fail_closed = true;
  // The loop's threads: at most, and kept idle.
  unsigned max_threads = 16;
  unsigned idle_threads = 4;
  // The largest write the kernel sends, in bytes.
  unsigned max_write = 1u << 20;
  // The largest read the kernel asks for, in bytes (Linux): no more than a read answers whole, since
  // the kernel takes a short read as the end of the file (meta::extents_range_max, D.4).
  unsigned max_read = 1u << 20;
};

class FuseSession {
 public:
  // `mount` outlives this. `lost` is posted to `executor` at most once, if the loop ends before stop().
  FuseSession(mount::Mount& mount, FuseOptions options, dannan::contract::Executor executor, std::function<void()> lost, dannan::status::ScopedLogger log);
  ~FuseSession();
  FuseSession(const FuseSession&) = delete;
  FuseSession& operator=(const FuseSession&) = delete;

  // Mounts and starts the loop; on failure, nothing is left mounted and the reason is answered.
  // Waits on the kernel's mount and on the mount table.
  std::optional<std::string> start();
  // Ends the loop, unmounts and joins the threads. Waits on the kernel and on requests the loop's
  // threads are handing to the mount, never on the cluster. Idempotent.
  void stop();

  // Called by the request callbacks; public for them alone.
  mount::Mount& mount() noexcept { return _mount; }
  const FuseOptions& options() const noexcept { return _options; }
  // The live session, shared with every reply.
  struct Live;
  std::shared_ptr<Live> live() const noexcept { return _live; }

 private:
  void run_loop();
  void watch_table();
  // The loop ended unasked: told once.
  void ended();

  mount::Mount& _mount;
  const FuseOptions _options;
  const dannan::contract::Executor _executor;
  const std::function<void()> _lost;
  const dannan::status::ScopedLogger _log;

  std::shared_ptr<Live> _live;
  std::thread _loop;
  std::thread _watch;
  // The watch's wake: written by stop().
  int _wake[2] = {-1, -1};
  // Set by start() before the threads begin, read after.
  std::optional<int> _restore_flags;
  std::optional<mount::MountEntry> _device;
  std::atomic<bool> _stopping{false};
  std::atomic<bool> _told{false};
  std::atomic<bool> _covered{false};
};

}  // namespace ath::adapters
