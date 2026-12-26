//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#define FUSE_USE_VERSION 317

#include "ath/adapters/fuse_session.h"

#include <fcntl.h>
#include <fuse_lowlevel.h>
#include <linux/fs.h>
#include <poll.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/xattr.h>
#include <unistd.h>

#include <algorithm>
#include <boost/asio/post.hpp>
#include <cerrno>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>
#include <vector>

#include "ath/meta/acl.h"
#include "ath/mount/mount_table.h"

namespace ath::adapters {

// The kernel's session, destroyed when the adapter and the last reply let it go.
struct FuseSession::Live {
  fuse_session* session = nullptr;

  ~Live() {
    if (session != nullptr) fuse_session_destroy(session);
  }
};

namespace {

constexpr std::string_view ath_type = "fuse.ath";
constexpr const char* mount_table_path = "/proc/self/mountinfo";
// The most of the mount table read; a table past it is taken as unreadable.
constexpr size_t table_max = 16u << 20;
// The most supplementary groups read for a caller (NGROUPS_MAX on Linux).
constexpr int groups_max = 65536;

std::string errno_text(int errnum) { return std::strerror(errnum); }

// The mount table, or none when it cannot be read.
std::optional<std::string> read_table(int fd) {
  if (::lseek(fd, 0, SEEK_SET) != 0) return std::nullopt;
  std::string table;
  char buffer[65536];
  for (;;) {
    const ssize_t got = ::read(fd, buffer, sizeof buffer);
    if (got < 0) {
      if (errno == EINTR) continue;
      return std::nullopt;
    }
    if (got == 0) return table;
    if (table.size() + static_cast<size_t>(got) > table_max) return std::nullopt;
    table.append(buffer, static_cast<size_t>(got));
  }
}

std::optional<std::string> read_table() {
  const int fd = ::open(mount_table_path, O_RDONLY | O_CLOEXEC);
  if (fd < 0) return std::nullopt;
  auto table = read_table(fd);
  ::close(fd);
  return table;
}

// Ends the kernel's connection of the FUSE mount on `device`, through fusectl, without touching the
// path: what is on top of it is not ours. The connection is named by the kernel's dev_t.
bool abort_connection(const mount::MountEntry& device) {
  const uint64_t id = (static_cast<uint64_t>(device.major) << 20) | device.minor;
  std::ofstream abort("/sys/fs/fuse/connections/" + std::to_string(id) + "/abort");
  if (!abort) return false;
  abort << "1";
  return static_cast<bool>(abort.flush());
}

// Where this session's mount stands at its path: at the top, covered by another mount, or gone. Its
// own mount is the one on its device; without the device, any mount of Ath's type at the top is taken.
enum class Place : uint8_t { top, covered, gone };

Place place_of(std::string_view table, const std::string& path, const std::optional<mount::MountEntry>& own) {
  const auto all = mount::mounts_at(table, path);
  if (all.empty()) return Place::gone;
  if (!own) return all.back().type == ath_type ? Place::top : Place::covered;
  if (all.back() == *own) return Place::top;
  return std::find(all.begin(), all.end(), *own) != all.end() ? Place::covered : Place::gone;
}

mode_t type_bits(meta::Type type) noexcept {
  switch (type) {
    case meta::Type::regular:
      return S_IFREG;
    case meta::Type::directory:
      return S_IFDIR;
    case meta::Type::symlink:
      return S_IFLNK;
    case meta::Type::fifo:
      return S_IFIFO;
    case meta::Type::socket:
      return S_IFSOCK;
    case meta::Type::char_device:
      return S_IFCHR;
    case meta::Type::block_device:
      return S_IFBLK;
  }
  return S_IFREG;
}

// Nanoseconds since the epoch, signed (C.3), as a timespec whose nanoseconds are never negative.
timespec time_of(int64_t ns) noexcept {
  constexpr int64_t second = 1'000'000'000;
  int64_t sec = ns / second;
  int64_t rest = ns % second;
  if (rest < 0) {
    rest += second;
    --sec;
  }
  return timespec{static_cast<time_t>(sec), static_cast<long>(rest)};
}

int64_t ns_of(const timespec& time) noexcept { return static_cast<int64_t>(time.tv_sec) * 1'000'000'000 + time.tv_nsec; }

struct stat stat_of(const meta::Attr& attr) noexcept {
  struct stat st{};
  st.st_ino = attr.ino;
  st.st_mode = type_bits(attr.type) | (attr.mode & meta::mode_bits);
  st.st_nlink = attr.nlink;
  st.st_uid = attr.uid;
  st.st_gid = attr.gid;
  st.st_size = static_cast<off_t>(attr.size);
  st.st_blocks = static_cast<blkcnt_t>(attr.blocks);
  st.st_rdev = attr.rdev;
  st.st_blksize = 4096;
  st.st_atim = time_of(attr.atime);
  st.st_mtim = time_of(attr.mtime);
  st.st_ctim = time_of(attr.ctime);
  return st;
}

// No timeouts: every node sees one filesystem, so the kernel keeps neither the name nor the attributes.
fuse_entry_param entry_of(const meta::Attr& attr) noexcept {
  fuse_entry_param entry{};
  entry.ino = attr.ino;
  // The file under the number (decision 52): a file renumbered onto it at a merge has another.
  entry.generation = attr.generation;
  entry.attr = stat_of(attr);
  entry.attr_timeout = 0;
  entry.entry_timeout = 0;
  return entry;
}

// One request's answer. Before it answers it takes back its interrupt function: libfuse serialises the
// two on the request's lock, and the mount's interrupt handler only posts, so neither waits long.
class FuseReply final : public mount::Reply {
 public:
  enum class Opens : uint8_t { file, directory };

  FuseReply(fuse_req_t request, std::shared_ptr<FuseSession::Live> live, size_t size, Opens opens)
      : _request(request), _live(std::move(live)), _size(size), _opens(opens) {}
  ~FuseReply() override {
    // A request the mount let go of unanswered is answered, so the kernel's caller is not left waiting.
    if (begin()) fuse_reply_err(_request, EIO);
  }
  FuseReply(const FuseReply&) = delete;
  FuseReply& operator=(const FuseReply&) = delete;

  void error(int errnum) override {
    if (begin()) fuse_reply_err(_request, errnum);
  }
  void entry(const meta::Attr& attr) override {
    if (!begin()) return;
    const auto entry = entry_of(attr);
    fuse_reply_entry(_request, &entry);
  }
  void attr(const meta::Attr& attr) override {
    if (!begin()) return;
    const auto st = stat_of(attr);
    fuse_reply_attr(_request, &st, 0.0);
  }
  void open(uint64_t handle) override {
    if (!begin()) return;
    const auto info = info_of(handle);
    fuse_reply_open(_request, &info);
  }
  void create(const meta::Attr& attr, uint64_t handle) override {
    if (!begin()) return;
    const auto entry = entry_of(attr);
    const auto info = info_of(handle);
    fuse_reply_create(_request, &entry, &info);
  }
  void written(uint64_t count) override {
    if (begin()) fuse_reply_write(_request, count);
  }
  void data(const data::Bytes& bytes) override {
    if (begin()) fuse_reply_buf(_request, reinterpret_cast<const char*>(bytes.data()), bytes.size());
  }
  void link_target(const std::string& target) override {
    if (begin()) fuse_reply_readlink(_request, target.c_str());
  }
  void usage(const mount::Usage& usage) override {
    if (!begin()) return;
    struct statvfs st{};
    st.f_bsize = usage.block_size;
    st.f_frsize = usage.block_size;
    st.f_blocks = usage.blocks;
    st.f_bfree = usage.blocks_free;
    st.f_bavail = usage.blocks_free;
    st.f_files = usage.files;
    st.f_ffree = usage.files_free;
    st.f_favail = usage.files_free;
    st.f_namemax = usage.max_name;
    fuse_reply_statfs(_request, &st);
  }
  void xattr_size(size_t size) override {
    if (begin()) fuse_reply_xattr(_request, size);
  }
  size_t directory(const std::vector<meta::DirEntry>& entries, bool plus) override {
    if (_answered.load()) return 0;
    std::vector<char> buffer(_size);
    size_t used = 0;
    size_t sent = 0;
    for (const auto& entry : entries) {
      const size_t room = _size - used;
      size_t need = 0;
      if (plus) {
        const auto param = entry_of(entry.attr);
        need = fuse_add_direntry_plus(_request, buffer.data() + used, room, entry.name.c_str(), &param, static_cast<off_t>(entry.cookie));
      } else {
        const auto st = stat_of(entry.attr);
        need = fuse_add_direntry(_request, buffer.data() + used, room, entry.name.c_str(), &st, static_cast<off_t>(entry.cookie));
      }
      if (need > room) break;
      used += need;
      ++sent;
    }
    if (!begin()) return 0;
    fuse_reply_buf(_request, buffer.data(), used);
    return sent;
  }
  void lock(const std::optional<lock::Table::Conflict>& conflict) override {
    if (!begin()) return;
    struct flock found{};
    found.l_type = F_UNLCK;
    found.l_whence = SEEK_SET;
    if (conflict) {
      const lock::Range& range = conflict->range;
      found.l_type = range.mode == lock::Mode::write ? F_WRLCK : F_RDLCK;
      found.l_start = static_cast<off_t>(range.first);
      // A length of 0 reaches the end of the file, however far it grows.
      found.l_len = range.last == lock::last_byte ? 0 : static_cast<off_t>(range.last - range.first + 1);
      found.l_pid = static_cast<pid_t>(conflict->pid);
    }
    fuse_reply_lock(_request, &found);
  }
  void position(uint64_t offset) override {
    if (begin()) fuse_reply_lseek(_request, static_cast<off_t>(offset));
  }
  void none() override {
    if (begin()) fuse_reply_none(_request);
  }
  void on_interrupt(std::function<void()> interrupted) override {
    if (_answered.load()) return;
    _interrupted = std::move(interrupted);
    fuse_req_interrupt_func(_request, &FuseReply::interrupted, this);
  }

 private:
  // True for the one answer; the interrupt function is taken back first.
  bool begin() {
    if (_answered.exchange(true)) return false;
    fuse_req_interrupt_func(_request, nullptr, nullptr);
    return true;
  }
  fuse_file_info info_of(uint64_t handle) const noexcept {
    fuse_file_info info{};
    info.fh = handle;
    // A file's pages are not kept by the kernel; a directory's listing is not cached either.
    info.direct_io = _opens == Opens::file ? 1 : 0;
    info.keep_cache = 0;
    return info;
  }
  static void interrupted(fuse_req_t, void* data) {
    auto* self = static_cast<FuseReply*>(data);
    if (self->_interrupted) self->_interrupted();
  }

  const fuse_req_t _request;
  // Keeps the session, so an answer after stop() writes to a closed channel, not freed memory.
  const std::shared_ptr<FuseSession::Live> _live;
  // The kernel's buffer for a listing.
  const size_t _size;
  const Opens _opens;
  std::atomic<bool> _answered{false};
  std::function<void()> _interrupted;
};

FuseSession& session_of(fuse_req_t request) { return *static_cast<FuseSession*>(fuse_req_userdata(request)); }

std::shared_ptr<FuseReply> reply_of(fuse_req_t request, size_t size = 0, FuseReply::Opens opens = FuseReply::Opens::file) {
  return std::make_shared<FuseReply>(request, session_of(request).live(), size, opens);
}

// Who asks. Supplementary groups cost a read of /proc, so only a setattr (T.3, T.4) and the setting of
// an ACL (X.7) ask for them.
meta::Caller caller_of(fuse_req_t request, bool groups) {
  const fuse_ctx* context = fuse_req_ctx(request);
  meta::Caller caller{context->uid, context->gid, {}};
  if (!groups) return caller;
  std::vector<gid_t> list(32);
  int count = fuse_req_getgroups(request, static_cast<int>(list.size()), list.data());
  if (count > static_cast<int>(list.size()) && count <= groups_max) {
    list.resize(static_cast<size_t>(count));
    count = fuse_req_getgroups(request, static_cast<int>(list.size()), list.data());
  }
  for (int i = 0; i < std::min(count, static_cast<int>(list.size())); ++i) caller.groups.push_back(list[static_cast<size_t>(i)]);
  return caller;
}

void op_init(void* userdata, fuse_conn_info* connection) {
  auto& session = *static_cast<FuseSession*>(userdata);
  fuse_unset_feature_flag(connection, FUSE_CAP_WRITEBACK_CACHE);
  // The kernel checks access by the ACLs (C.4), and leaves the umask to the engine, which alone knows
  // of a parent's default ACL (K.3).
  fuse_set_feature_flag(connection, FUSE_CAP_POSIX_ACL);
  fuse_set_feature_flag(connection, FUSE_CAP_DONT_MASK);
  // Without these the kernel keeps locks to this node (P.1).
  fuse_set_feature_flag(connection, FUSE_CAP_POSIX_LOCKS);
  fuse_set_feature_flag(connection, FUSE_CAP_FLOCK_LOCKS);
  fuse_set_feature_flag(connection, FUSE_CAP_ATOMIC_O_TRUNC);
  fuse_set_feature_flag(connection, FUSE_CAP_PARALLEL_DIROPS);
  fuse_set_feature_flag(connection, FUSE_CAP_READDIRPLUS);
  connection->time_gran = 1;
  connection->max_write = session.options().max_write;
#ifdef __linux__
  // libfuse refuses an init that disagrees with the max_read mount option.
  connection->max_read = session.options().max_read;
#endif
}

void op_lookup(fuse_req_t request, fuse_ino_t parent, const char* name) { session_of(request).mount().lookup(parent, name, reply_of(request)); }

void op_forget(fuse_req_t request, fuse_ino_t ino, uint64_t count) {
  session_of(request).mount().forget(ino, count);
  fuse_reply_none(request);
}

void op_forget_multi(fuse_req_t request, size_t count, fuse_forget_data* forgets) {
  auto& mount = session_of(request).mount();
  for (size_t i = 0; i < count; ++i) mount.forget(forgets[i].ino, forgets[i].nlookup);
  fuse_reply_none(request);
}

void op_getattr(fuse_req_t request, fuse_ino_t ino, fuse_file_info*) { session_of(request).mount().getattr(ino, reply_of(request)); }

void op_setattr(fuse_req_t request, fuse_ino_t ino, struct stat* attr, int to_set, fuse_file_info* info) {
  meta::SetAttr set;
  if ((to_set & FUSE_SET_ATTR_MODE) != 0) set.mode = attr->st_mode & meta::mode_bits;
  if ((to_set & FUSE_SET_ATTR_UID) != 0) set.uid = attr->st_uid;
  if ((to_set & FUSE_SET_ATTR_GID) != 0) set.gid = attr->st_gid;
  if ((to_set & FUSE_SET_ATTR_SIZE) != 0) set.size = static_cast<uint64_t>(attr->st_size);
  if ((to_set & FUSE_SET_ATTR_ATIME_NOW) != 0) {
    set.atime.kind = meta::TimeSet::Kind::now;
  } else if ((to_set & FUSE_SET_ATTR_ATIME) != 0) {
    set.atime = {meta::TimeSet::Kind::given, ns_of(attr->st_atim)};
  }
  if ((to_set & FUSE_SET_ATTR_MTIME_NOW) != 0) {
    set.mtime.kind = meta::TimeSet::Kind::now;
  } else if ((to_set & FUSE_SET_ATTR_MTIME) != 0) {
    set.mtime = {meta::TimeSet::Kind::given, ns_of(attr->st_mtim)};
  }
  // Given only when the change is asked through an open file (ftruncate, not truncate).
  const auto through = info == nullptr ? std::nullopt : std::optional<fs::Handle>(info->fh);
  session_of(request).mount().setattr(ino, set, caller_of(request, true), reply_of(request), through);
}

void op_readlink(fuse_req_t request, fuse_ino_t ino) { session_of(request).mount().readlink(ino, reply_of(request)); }

void op_mknod(fuse_req_t request, fuse_ino_t parent, const char* name, mode_t mode, dev_t rdev) {
  const auto type = mount::type_of_mode(mode);
  if (!type) return static_cast<void>(fuse_reply_err(request, EINVAL));
  session_of(request).mount().make(parent, name, meta::NewNode{*type, mode & meta::mode_bits, rdev, {}, fuse_req_ctx(request)->umask},
                                   caller_of(request, false), reply_of(request));
}

void op_mkdir(fuse_req_t request, fuse_ino_t parent, const char* name, mode_t mode) {
  session_of(request).mount().make(parent, name, meta::NewNode{meta::Type::directory, mode & meta::mode_bits, 0, {}, fuse_req_ctx(request)->umask},
                                   caller_of(request, false), reply_of(request));
}

void op_symlink(fuse_req_t request, const char* target, fuse_ino_t parent, const char* name) {
  session_of(request).mount().make(parent, name, meta::NewNode{meta::Type::symlink, 0777, 0, target}, caller_of(request, false), reply_of(request));
}

void op_unlink(fuse_req_t request, fuse_ino_t parent, const char* name) {
  session_of(request).mount().unlink(parent, name, caller_of(request, false), reply_of(request));
}

void op_rmdir(fuse_req_t request, fuse_ino_t parent, const char* name) {
  session_of(request).mount().rmdir(parent, name, caller_of(request, false), reply_of(request));
}

void op_rename(fuse_req_t request, fuse_ino_t parent, const char* name, fuse_ino_t new_parent, const char* new_name, unsigned int flags) {
  const auto flag = mount::rename_flag_of(flags);
  if (!flag) return static_cast<void>(fuse_reply_err(request, EINVAL));
  session_of(request).mount().rename(parent, name, new_parent, new_name, *flag, caller_of(request, false), reply_of(request));
}

void op_link(fuse_req_t request, fuse_ino_t ino, fuse_ino_t new_parent, const char* new_name) {
  session_of(request).mount().link(ino, new_parent, new_name, caller_of(request, false), reply_of(request));
}

void op_open(fuse_req_t request, fuse_ino_t ino, fuse_file_info* info) {
  session_of(request).mount().open(ino, info->flags, caller_of(request, false), reply_of(request));
}

void op_create(fuse_req_t request, fuse_ino_t parent, const char* name, mode_t mode, fuse_file_info* info) {
  session_of(request).mount().create(parent, name, mode, fuse_req_ctx(request)->umask, info->flags, caller_of(request, false), reply_of(request));
}

void op_read(fuse_req_t request, fuse_ino_t, size_t size, off_t offset, fuse_file_info* info) {
  session_of(request).mount().read(info->fh, static_cast<uint64_t>(offset), size, reply_of(request));
}

// The kernel answers every other whence itself.
void op_lseek(fuse_req_t request, fuse_ino_t, off_t offset, int whence, fuse_file_info* info) {
  if (whence != SEEK_DATA && whence != SEEK_HOLE) return static_cast<void>(fuse_reply_err(request, EINVAL));
  if (offset < 0) return static_cast<void>(fuse_reply_err(request, ENXIO));
  const auto what = whence == SEEK_DATA ? meta::Seek::data : meta::Seek::hole;
  session_of(request).mount().seek(info->fh, static_cast<uint64_t>(offset), what, reply_of(request));
}

void op_write(fuse_req_t request, fuse_ino_t, const char* buffer, size_t size, off_t offset, fuse_file_info* info) {
  const auto* bytes = reinterpret_cast<const uint8_t*>(buffer);
  session_of(request).mount().write(info->fh, static_cast<uint64_t>(offset), data::Bytes(bytes, bytes + size), reply_of(request));
}

// One close(2) of the file, by the process the lock owner names.
void op_flush(fuse_req_t request, fuse_ino_t, fuse_file_info* info) { session_of(request).mount().close(info->fh, info->lock_owner, reply_of(request)); }

void op_release(fuse_req_t request, fuse_ino_t, fuse_file_info* info) { session_of(request).mount().release(info->fh, reply_of(request)); }

// fsync and fdatasync alike commit the file's buffer (D.7).
void op_fsync(fuse_req_t request, fuse_ino_t, int, fuse_file_info* info) { session_of(request).mount().flush(info->fh, reply_of(request)); }

void op_fallocate(fuse_req_t request, fuse_ino_t ino, int mode, off_t offset, off_t length, fuse_file_info* info) {
  const auto how = mount::allocate_of_mode(static_cast<uint32_t>(mode));
  if (!how) return static_cast<void>(fuse_reply_err(request, EOPNOTSUPP));
  if (offset < 0 || length <= 0) return static_cast<void>(fuse_reply_err(request, EINVAL));
  session_of(request).mount().fallocate(ino, *how, static_cast<uint64_t>(offset), static_cast<uint64_t>(length), caller_of(request, false), reply_of(request),
                                        info->fh);
}

// The range of a record lock: libfuse gives the start from the file's beginning, and a length of 0 for
// one that reaches the end of the file.
lock::Range range_of(const struct flock& lock) noexcept {
  const auto first = static_cast<uint64_t>(lock.l_start);
  const uint64_t last = lock.l_len == 0 ? lock::last_byte : first + static_cast<uint64_t>(lock.l_len) - 1;
  return {first, last, lock.l_type == F_WRLCK ? lock::Mode::write : lock::Mode::read};
}

void op_getlk(fuse_req_t request, fuse_ino_t, fuse_file_info* info, struct flock* lock) {
  const fs::LockAsk ask{{lock::Kind::record, info->lock_owner}, static_cast<uint32_t>(lock->l_pid), range_of(*lock)};
  session_of(request).mount().test_lock(info->fh, ask, reply_of(request));
}

void op_setlk(fuse_req_t request, fuse_ino_t, fuse_file_info* info, struct flock* lock, int sleep) {
  auto& mount = session_of(request).mount();
  const lock::Holder holder{lock::Kind::record, info->lock_owner};
  const lock::Range range = range_of(*lock);
  if (lock->l_type == F_UNLCK) return mount.drop_lock(info->fh, holder, range.first, range.last, reply_of(request));
  mount.set_lock(info->fh, {holder, static_cast<uint32_t>(lock->l_pid), range}, sleep != 0, reply_of(request));
}

// The whole file, held by the open file description.
void op_flock(fuse_req_t request, fuse_ino_t, fuse_file_info* info, int operation) {
  auto& mount = session_of(request).mount();
  const lock::Holder holder{lock::Kind::flock, info->lock_owner};
  const int what = operation & ~LOCK_NB;
  if (what == LOCK_UN) return mount.drop_lock(info->fh, holder, 0, lock::last_byte, reply_of(request));
  if (what != LOCK_SH && what != LOCK_EX) return static_cast<void>(fuse_reply_err(request, EINVAL));
  const lock::Range range{0, lock::last_byte, what == LOCK_EX ? lock::Mode::write : lock::Mode::read};
  const auto pid = static_cast<uint32_t>(fuse_req_ctx(request)->pid);
  mount.set_lock(info->fh, {holder, pid, range}, (operation & LOCK_NB) == 0, reply_of(request));
}

void op_opendir(fuse_req_t request, fuse_ino_t ino, fuse_file_info*) {
  session_of(request).mount().opendir(ino, reply_of(request, 0, FuseReply::Opens::directory));
}

void op_readdir(fuse_req_t request, fuse_ino_t ino, size_t size, off_t offset, fuse_file_info*) {
  session_of(request).mount().readdir(ino, static_cast<uint64_t>(offset), size, false, reply_of(request, size));
}

void op_readdirplus(fuse_req_t request, fuse_ino_t ino, size_t size, off_t offset, fuse_file_info*) {
  session_of(request).mount().readdir(ino, static_cast<uint64_t>(offset), size, true, reply_of(request, size));
}

void op_releasedir(fuse_req_t request, fuse_ino_t, fuse_file_info*) { session_of(request).mount().directory_done(reply_of(request)); }

void op_fsyncdir(fuse_req_t request, fuse_ino_t, int, fuse_file_info*) { session_of(request).mount().directory_done(reply_of(request)); }

void op_statfs(fuse_req_t request, fuse_ino_t) { session_of(request).mount().statfs(reply_of(request)); }

void op_setxattr(fuse_req_t request, fuse_ino_t ino, const char* name, const char* value, size_t size, int flags) {
  meta::XattrFlag flag = meta::XattrFlag::either;
  if (flags == XATTR_CREATE) {
    flag = meta::XattrFlag::create;
  } else if (flags == XATTR_REPLACE) {
    flag = meta::XattrFlag::replace;
  } else if (flags != 0) {
    return static_cast<void>(fuse_reply_err(request, EINVAL));
  }
  const auto* bytes = reinterpret_cast<const uint8_t*>(value);
  session_of(request).mount().setxattr(ino, name, data::Bytes(bytes, bytes + size), flag, caller_of(request, meta::is_acl_name(name)), reply_of(request));
}

void op_getxattr(fuse_req_t request, fuse_ino_t ino, const char* name, size_t size) {
  session_of(request).mount().getxattr(ino, name, size, caller_of(request, false), reply_of(request));
}

void op_listxattr(fuse_req_t request, fuse_ino_t ino, size_t size) {
  session_of(request).mount().listxattr(ino, size, caller_of(request, false), reply_of(request));
}

void op_removexattr(fuse_req_t request, fuse_ino_t ino, const char* name) {
  session_of(request).mount().removexattr(ino, name, caller_of(request, false), reply_of(request));
}

// What Ath serves; every other member is left empty, and libfuse answers it ENOSYS.
fuse_lowlevel_ops operations() {
  fuse_lowlevel_ops ops{};
  ops.init = op_init;
  ops.lookup = op_lookup;
  ops.forget = op_forget;
  ops.forget_multi = op_forget_multi;
  ops.getattr = op_getattr;
  ops.setattr = op_setattr;
  ops.readlink = op_readlink;
  ops.mknod = op_mknod;
  ops.mkdir = op_mkdir;
  ops.symlink = op_symlink;
  ops.unlink = op_unlink;
  ops.rmdir = op_rmdir;
  ops.rename = op_rename;
  ops.link = op_link;
  ops.open = op_open;
  ops.create = op_create;
  ops.read = op_read;
  ops.lseek = op_lseek;
  ops.write = op_write;
  ops.flush = op_flush;
  ops.release = op_release;
  ops.fsync = op_fsync;
  ops.fallocate = op_fallocate;
  ops.getlk = op_getlk;
  ops.setlk = op_setlk;
  ops.flock = op_flock;
  ops.opendir = op_opendir;
  ops.readdir = op_readdir;
  ops.readdirplus = op_readdirplus;
  ops.releasedir = op_releasedir;
  ops.fsyncdir = op_fsyncdir;
  ops.statfs = op_statfs;
  ops.setxattr = op_setxattr;
  ops.getxattr = op_getxattr;
  ops.listxattr = op_listxattr;
  ops.removexattr = op_removexattr;
  return ops;
}

// Whether /etc/fuse.conf lets a user mount with allow_other.
bool user_allow_other() {
  std::ifstream conf("/etc/fuse.conf");
  std::string line;
  while (std::getline(conf, line)) {
    const size_t start = line.find_first_not_of(" \t");
    if (start != std::string::npos && line.compare(start, 16, "user_allow_other") == 0) return true;
  }
  return false;
}

// The directory's inode flags (FS_IOC_GETFLAGS), or an errno.
std::optional<int> directory_flags(const std::string& path, int& errnum) {
  const int fd = ::open(path.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  if (fd < 0) {
    errnum = errno;
    return std::nullopt;
  }
  int flags = 0;
  const int rc = ::ioctl(fd, FS_IOC_GETFLAGS, &flags);
  errnum = errno;
  ::close(fd);
  if (rc != 0) return std::nullopt;
  return flags;
}

// Sets the directory's inode flags; 0 or an errno.
int set_directory_flags(const std::string& path, int flags) {
  const int fd = ::open(path.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  if (fd < 0) return errno;
  const int rc = ::ioctl(fd, FS_IOC_SETFLAGS, &flags);
  const int errnum = rc == 0 ? 0 : errno;
  ::close(fd);
  return errnum;
}

}  // namespace

FuseSession::FuseSession(mount::Mount& mount, FuseOptions options, dannan::contract::Executor executor, std::function<void()> lost,
                         dannan::status::ScopedLogger log)
    : _mount(mount), _options(std::move(options)), _executor(std::move(executor)), _lost(std::move(lost)), _log(std::move(log)) {}

FuseSession::~FuseSession() { stop(); }

std::optional<std::string> FuseSession::start() {
  if (_live) return "the session is started already";
  const std::string& path = _options.path;
  const bool root = ::geteuid() == 0;

  // What is at the path already: nothing, a stale mount of Ath's, or another filesystem.
  auto table = read_table();
  if (!table) return "the mount table cannot be read";
  switch (mount::mount_state(*table, path, ath_type)) {
    case mount::MountState::missing:
      break;
    case mount::MountState::other:
      return path + " is covered by another filesystem";
    case mount::MountState::ours:
      if (!_options.recover_stale) return path + " has a stale mount of Ath's and recovery is off";
      _log.warn("detaching a stale mount of Ath's at " + path);
      if (::umount2(path.c_str(), MNT_DETACH) != 0) return "the stale mount at " + path + " cannot be detached: " + errno_text(errno);
      table = read_table();
      if (!table || mount::mount_state(*table, path, ath_type) != mount::MountState::missing) return "the stale mount at " + path + " is still there";
      break;
  }
  if (_options.allow_other && !root && !user_allow_other()) return "allow_other needs root, or user_allow_other in /etc/fuse.conf";

  std::error_code error;
  std::filesystem::create_directories(path, error);
  if (error) return "the mount point " + path + " cannot be made: " + error.message();

  // Fail closed: the covered directory takes no writes while nothing is mounted over it.
  if (_options.fail_closed) {
    if (!root) {
      _log.warn("fail-closed needs root; " + path + " is not made immutable");
    } else {
      int errnum = 0;
      const auto flags = directory_flags(path, errnum);
      if (!flags) return "the flags of " + path + " cannot be read: " + errno_text(errnum);
      _restore_flags = *flags;
      if ((*flags & FS_IMMUTABLE_FL) == 0) {
        if (const int failed = set_directory_flags(path, *flags | FS_IMMUTABLE_FL); failed != 0)
          return path + " cannot be made immutable: " + errno_text(failed);
      }
      if (std::filesystem::directory_iterator(path, error) != std::filesystem::directory_iterator())
        _log.warn(path + " holds entries of its own, hidden while Ath is mounted over it");
    }
  }

  std::string options = "fsname=" + _options.fsname + ",subtype=ath,default_permissions";
  if (_options.allow_other) options += ",allow_other";
#ifdef __linux__
  options += ",max_read=" + std::to_string(_options.max_read);
#endif
  std::vector<std::string> storage{"athd", "-o", options};
  std::vector<char*> argv;
  for (auto& arg : storage) argv.push_back(arg.data());
  fuse_args args = FUSE_ARGS_INIT(static_cast<int>(argv.size()), argv.data());
  const auto ops = operations();
  auto live = std::make_shared<Live>();
  live->session = fuse_session_new(&args, &ops, sizeof ops, this);
  fuse_opt_free_args(&args);
  if (live->session == nullptr) return "libfuse refused the session's options";
  if (fuse_session_mount(live->session, path.c_str()) != 0) return "the kernel refused the mount at " + path;
  _live = std::move(live);
  // The connection is named by the mount's device, read once while it is ours at the top.
  if (const auto mounted = read_table()) {
    if (auto top = mount::topmost_mount(*mounted, path); top && top->type == ath_type) _device = std::move(top);
  }
  if (!_device) _log.warn("the device of the mount at " + path + " is not in the mount table");

  if (::pipe2(_wake, O_CLOEXEC) != 0) {
    const std::string why = errno_text(errno);
    fuse_session_unmount(_live->session);
    _live.reset();
    return "the watch's wake cannot be made: " + why;
  }
  _loop = std::thread([this] { run_loop(); });
  _watch = std::thread([this] { watch_table(); });
  _log.info("mounted " + _options.fsname + " at " + path);
  return std::nullopt;
}

void FuseSession::run_loop() {
  fuse_loop_config* config = fuse_loop_cfg_create();
  fuse_loop_cfg_set_clone_fd(config, 1);
  fuse_loop_cfg_set_max_threads(config, _options.max_threads);
  fuse_loop_cfg_set_idle_threads(config, _options.idle_threads);
  const int rc = fuse_session_loop_mt(_live->session, config);
  fuse_loop_cfg_destroy(config);
  if (_stopping.load()) return;
  _log.error("the FUSE loop at " + _options.path + " ended unasked (" + std::to_string(rc) + ")");
  ended();
}

// Waits on the table's change events and on stop()'s wake; stop() is its end, so it waits on no
// deadline. A table that cannot be read keeps the last state rather than calling the mount lost.
void FuseSession::watch_table() {
  const int fd = ::open(mount_table_path, O_RDONLY | O_CLOEXEC);
  if (fd < 0) {
    _log.warn("the mount table cannot be watched: " + errno_text(errno));
    return;
  }
  pollfd waits[2] = {{fd, POLLPRI, 0}, {_wake[0], POLLIN, 0}};
  while (!_stopping.load()) {
    if (const auto table = read_table(fd)) {
      const Place place = place_of(*table, _options.path, _device);
      if (place == Place::gone) {
        // Our mount is gone: the kernel's channel ends the loop itself, which tells the root.
        _log.warn("the mount at " + _options.path + " is gone");
        break;
      }
      if (place == Place::covered) {
        // Covered by another filesystem: never unmount the path, which is not ours at its top. The
        // connection is ended, which ends the loop.
        _log.error(_options.path + " is covered by another filesystem; the mount is lost");
        _covered = true;
        fuse_session_exit(_live->session);
        if (!_device || !abort_connection(*_device)) _log.error("the FUSE connection cannot be ended; stop the node to end it");
        break;
      }
    }
    if (::poll(waits, 2, -1) < 0 && errno != EINTR) {
      _log.warn("the mount table's watch failed: " + errno_text(errno));
      break;
    }
    if ((waits[1].revents & POLLIN) != 0) break;
  }
  ::close(fd);
}

void FuseSession::ended() {
  if (_told.exchange(true) || !_lost) return;
  boost::asio::post(_executor, _lost);
}

void FuseSession::stop() {
  if (!_live || _stopping.exchange(true)) return;
  fuse_session_exit(_live->session);
  // Unmounting wakes the threads blocked reading the channel. Only this session's own mount, at the top
  // of the path, is unmounted; one covered is ended through its connection, one gone needs nothing.
  const auto table = read_table();
  const Place place = table ? place_of(*table, _options.path, _device) : Place::gone;
  if (place == Place::top) {
    fuse_session_unmount(_live->session);
  } else if (place == Place::covered && _device && !abort_connection(*_device)) {
    _log.error("the FUSE connection at " + _options.path + " cannot be ended");
  }
  if (_wake[1] >= 0) {
    const char wake = 1;
    [[maybe_unused]] const ssize_t written = ::write(_wake[1], &wake, 1);
  }
  if (_watch.joinable()) _watch.join();
  if (_loop.joinable()) _loop.join();
  for (int& end : _wake) {
    if (end >= 0) ::close(end);
    end = -1;
  }
  // A clean stop gives the directory its flags back; a lost or covered mount leaves it immutable.
  if (_restore_flags && !_told.load() && !_covered.load()) {
    if (const int failed = set_directory_flags(_options.path, *_restore_flags); failed != 0)
      _log.warn("the flags of " + _options.path + " cannot be restored: " + errno_text(failed));
  }
  _live.reset();
  _log.info("unmounted " + _options.path);
}

}  // namespace ath::adapters
