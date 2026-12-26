# Ath operation tables

This is the required behaviour of every filesystem operation Ath serves, through FUSE and through libath. Tests are
written from these rules, not from what the code does: each rule has an identifier, and a test cites the identifiers
it proves. A rule changes only by changing this document first.

Part 1 holds what both engines share. Part 2 is the agreed engine, which is POSIX (IEEE Std 1003.1-2024, with Linux's
choices where POSIX leaves one open). Part 3 is the merged engine: it gives Part 2 except where Part 3 says otherwise.

## Part 1: common rules

### Limits

Fixed in the filesystem's record at creation (M.26) and never changed after it. A limit that can be set takes any value
in its range: from POSIX's least (one byte for an attribute value, which POSIX does not bound) to the kernel's most,
or for links to XFS's. A filesystem created without one takes the default.

| Limit | Default | Can be set | Error past it |
| --- | --- | --- | --- |
| Name length (`NAME_MAX`) | 255 bytes | 14 to 255 (the kernel's most) | `ENAMETOOLONG` |
| Symbolic link target | 4,095 bytes | 255 to 4,095 (`PATH_MAX` - 1) | `ENAMETOOLONG` |
| File size | 2^63 - 1 bytes | no | `EFBIG` |
| Extended attribute name | 255 bytes | no | `ERANGE` |
| Extended attribute value | 65,536 bytes | 1 to 65,536 (`XATTR_SIZE_MAX`) | `E2BIG` |
| Extended attributes per file | none but the space (XFS's) | no | `ENOSPC` |
| Extended attribute names one listing returns | 65,536 bytes, each name and its NUL (`XATTR_LIST_MAX`) | no | `E2BIG` |
| Link count (`LINK_MAX`) | 65,000 | 8 to 2^32 - 1 | `EMLINK` |
| Files | 2^64 less a few reserved numbers, shared with names beyond a file's first (M.18) | no | `ENOSPC` |

### Rules for every operation

- **C.1** A name is any byte string without `/` or NUL, of 1 to `NAME_MAX` bytes, other than `.` and `..`. Names
  compare as bytes. On a filesystem created with macOS canonical-name matching, names compare after canonical
  composition and are listed decomposed.
- **C.2** Inode numbers are 64-bit, unique in the filesystem, never reused, and the same on every node and across
  remounts. A file keeps its number through rename.
- **C.3** Times have nanosecond resolution. A change sets the times it touches from the clock of the node making it.
- **C.4** Mode-bit and ACL checks are made by the mount's kernel against the caller's credentials.
  The capability's limits (filesystem, subtree, read-only, quota) are enforced on a store node and hold whatever
  the client claims. A change outside the capability fails with `EACCES`; any write under a read-only capability
  fails with `EROFS`; a write past the quota fails with `EDQUOT`.
- **C.5** A request that is interrupted before its change commits fails with `EINTR` and changes nothing. A request
  whose change has committed reports success, even if it was interrupted.
- **C.6** A request reaching an inode the filesystem no longer has (removed and released elsewhere) fails with
  `ESTALE`.
- **C.7** When the cluster cannot be reached, a request waits and retries until the cluster returns, it is
  interrupted (C.5), or the mount's bound has passed since it first waited; then it fails with `EIO`. The bound is
  30 seconds unless the mount sets another. It may be nought, which fails the request at once, and is never without
  end. A call already made when the bound passes is left to end, by its own deadline, and its answer stands. A
  blocking request for a lock has no bound: it waits until it is granted or interrupted (P.4, M.16).
- **C.8** When the dispatch pool for a request's class is full, the request fails at once with `EAGAIN`; nothing
  queues without bound.
- **C.9** No operation does replica I/O on the kernel's thread. A request needing remote bytes waits, with a
  deadline, on a fetch run as loader work.
- **C.10** Operations FUSE offers that Ath does not (`ioctl`, `poll`, `bmap`, `retrieve_reply`) fail with `ENOSYS`.
- **C.11** Reading bytes whose copies are all out of reach waits by C.7 and then fails with `EIO`; a later read asks
  again. Reading bytes that no node of the cluster holds, though the file still names them, fails with `EIO` at once,
  and the node logs it once, naming the inode, the offset and the object. The file stays, the rest of it reads and writes as
  before, and a write over those bytes makes them readable again.

## Part 2: the agreed engine (POSIX)

### Consistency and durability

- **A.1** Every acknowledged operation is linearizable: once a request has been answered, every request that begins
  afterwards on any client or node sees its effect. This holds with delegations and caches on.
- **A.2** Operations on one file are seen by all clients in one order. A read that begins after a write has returned
  sees that write's bytes.
- **A.3** A `write` of up to the mount's maximum write size is seen whole or not at all by any read.
- **A.4** `fsync` returns only when the file's data is on a majority of its replication set and its metadata is
  committed by durable acceptors. `fdatasync` may leave out the times, but not the size.
- **A.5** Every metadata change is committed when it is acknowledged, so `fsyncdir` has nothing left to do and
  returns once earlier changes to the directory are durable.
- **A.6** A failure writing back buffered data is reported by the next `fsync` on that file, or by `close` if there
  is no `fsync`, once for each open file description.
- **A.7** On a minority side of a split, a filesystem in "refuse" mode refuses every write, and every read a
  delegation no longer covers, by C.7. In "stale reads" mode it serves reads from what it holds and marks them as
  possibly old in libath's Status; writes are refused.

### Names and lookup

| Id | Operation | Rule |
| --- | --- | --- |
| N.1 | lookup | Returns the entry's attributes and raises its lookup count by one. A missing name gives `ENOENT`. |
| N.2 | lookup | A parent that is not a directory gives `ENOTDIR`; a parent without search permission gives `EACCES`. |
| N.3 | forget | Lowers the lookup count; it has no reply. An inode with no lookups, opens or names left is released. |
| N.4 | readlink | Returns the target as stored, byte for byte. A non-link gives `EINVAL`. |

### Attributes

| Id | Operation | Rule |
| --- | --- | --- |
| T.1 | getattr | `st_nlink` is the number of names (for a directory, 2 plus its subdirectories). `st_blocks` counts 512-byte units of stored data, so a sparse file shows fewer. |
| T.2 | setattr, mode | Only the owner or a privileged caller may change the mode (`EPERM`). An unprivileged caller who is not in the file's group loses `S_ISGID`. ctime is set. |
| T.3 | setattr, owner | Only a privileged caller may change the owner (`EPERM`). The owner may change the group to one it is in. A change of owner or group by an unprivileged caller clears `S_ISUID`, and `S_ISGID` on a group-executable file. ctime is set. |
| T.4 | setattr, size | A shorter size drops the bytes past it; a longer size adds a hole that reads as zeros. If the size changes, mtime and ctime are set. A directory gives `EISDIR`; past the size limit gives `EFBIG`. |
| T.5 | setattr, times | atime and mtime are set independently as given, `UTIME_NOW` and `UTIME_OMIT` included; ctime is set to now. Setting both to now needs ownership or write permission, by the access ACL where there is one (X.6); anything else needs ownership (`EPERM`). |
| T.6 | (any read) | atime follows `relatime`: a read of a file, a listing of a directory or a readlink sets it to now, only when it is not later than mtime or ctime, or is at least 24 hours old. Nothing else changes, ctime included. An `O_NOATIME` open never does it. |

### Creating and removing

| Id | Operation | Rule |
| --- | --- | --- |
| K.1 | create, mknod, mkdir, symlink, link | An existing name gives `EEXIST`, decided atomically with the creation. The parent's mtime and ctime are set. |
| K.2 | create, mknod, mkdir, symlink | The new inode's owner is the caller's; its group is the caller's, or the parent's when the parent has `S_ISGID`, and a new directory then inherits `S_ISGID`. All three times are now. |
| K.3 | create, mknod, mkdir | A parent with a default ACL gives it to the new inode as its access ACL, and the umask is not applied: the owner's, the others' and the mask's entries (the group's, where there is no mask) keep only what the mode asks for, and the mode keeps only what they allow. A new directory takes the default ACL as its own too. With no default ACL, the umask is taken from the mode. A symbolic link takes neither. |
| K.4 | mknod | Regular files, FIFOs, sockets and character and block devices, with their device numbers kept. |
| K.5 | mkdir | The new directory has link count 2; the parent's rises by one, and past `LINK_MAX` gives `EMLINK`. |
| K.6 | symlink | The mode is 0777; the size is the target's length. |
| K.7 | link | A directory gives `EPERM`. The link count rises by one, and past `LINK_MAX` gives `EMLINK`. The file's ctime is set. |
| K.8 | unlink | A directory gives `EISDIR`. In a sticky directory only the file's owner, the directory's owner or a privileged caller may remove it (`EPERM`). The link count falls by one and the file's ctime is set. |
| K.9 | unlink, rename | A file whose last name goes while it is open keeps working, reads, writes and attributes included, through every open file description, and its space is freed when the last of them closes, or when the session holding it ends. |
| K.10 | rmdir | A directory with entries gives `ENOTEMPTY`; the root gives `EBUSY`, and so does a directory something is mounted on, on the machine where it is mounted. Another machine does not know of that mount, and may remove the directory. The parent's link count falls by one. |

### Rename

| Id | Rule |
| --- | --- |
| R.1 | Rename is atomic: while it runs, the new name always names either the old file or the new one, never nothing, on every client. |
| R.2 | When both names already name the same inode, rename succeeds and changes nothing. |
| R.3 | A directory onto an empty directory replaces it; onto a non-empty one gives `ENOTEMPTY`; onto a non-directory gives `ENOTDIR`. A non-directory onto a directory gives `EISDIR`. |
| R.4 | Moving a directory into itself or below itself gives `EINVAL`, and this holds against concurrent renames anywhere in the cluster. |
| R.5 | The moved inode's ctime and both parents' mtime and ctime are set. A directory moved to a new parent moves one link count with it. |
| R.6 | `RENAME_NOREPLACE`: an existing new name gives `EEXIST`, decided atomically. |
| R.7 | `RENAME_EXCHANGE`: both names must exist (`ENOENT`) and are swapped atomically. |
| R.8 | `RENAME_WHITEOUT` gives `EINVAL`. |
| R.9 | The sticky-directory rule of K.8 applies to the name moved and to any name replaced. |
| R.10 | A name something is mounted on, whether moved or replaced, gives `EBUSY`, on the machine where it is mounted, as K.10. |

### Open files and data

| Id | Operation | Rule |
| --- | --- | --- |
| D.1 | open, create | `O_TRUNC` on a writable open truncates as T.4. `O_CREAT` with `O_EXCL` creates atomically or gives `EEXIST`. Opening a directory for writing gives `EISDIR`. |
| D.2 | write | With `O_APPEND` every write goes at the end of the file, atomically with respect to every other appender on every client. |
| D.3 | write | With `O_SYNC` a write returns only when it meets A.4; with `O_DSYNC`, when it meets `fdatasync`. |
| D.4 | read | A read returns fewer bytes than asked only at end of file. Holes read as zeros. |
| D.5 | write | A write past the end extends the file, leaving any gap as a hole. mtime and ctime are set. A write by an unprivileged caller clears `S_ISUID` and `S_ISGID`. |
| D.6 | write | A full quota gives `EDQUOT` and a full cluster `ENOSPC`, at write or at the write-back that A.6 reports. Past the size limit gives `EFBIG`. |
| D.7 | flush | Called at each close; reports errors under A.6. It does not by itself make data durable, and waits for no further copy of it. |
| D.8 | release | Has no error to report. The last release of an unlinked file frees it (K.9). |
| D.9 | fallocate | Mode 0 extends the size unless `FALLOC_FL_KEEP_SIZE` is set, and reserves both quota and stored space for the range, so later writes in it never give `EDQUOT` or `ENOSPC`. `FALLOC_FL_PUNCH_HOLE` (with `KEEP_SIZE`) and `FALLOC_FL_ZERO_RANGE` leave the range reading as zeros. Every other mode gives `EOPNOTSUPP`. |
| D.10 | lseek | `SEEK_DATA` and `SEEK_HOLE` report holes at least wherever no piece is stored; the end of the file is a hole. An offset at or past the end gives `ENXIO`, as does `SEEK_DATA` with no data after the offset. The bytes this node has buffered for the file are committed first, so the answer counts them, and their failure is the answer. A search through very many extents is done in several steps, so it is not one snapshot of a file that others change meanwhile. |
| D.11 | copy_file_range | Within one filesystem, the destination range reads as the source range did. Pieces are shared rather than copied where they can be. Overlapping ranges in one file give `EINVAL`. Another filesystem gives `EXDEV`, and the kernel falls back to copying. |
| D.12 | (shared mmap) | A shared writable mapping's changes reach the file through the kernel's write-back, under A.6, and `msync` gives A.4. |

### Directories

| Id | Rule |
| --- | --- |
| L.1 | A listing returns `.` and `..` and every entry present for the whole listing, exactly once each; an entry added or removed while it runs may appear or not. |
| L.2 | A listing's offsets stay valid for seeking back to them across shard splits, for as long as the directory is open. |
| L.3 | Every entry carries its type. `readdirplus` carries its attributes and raises its lookup count, except for `.` and `..`. |

### Extended attributes and ACLs

| Id | Rule |
| --- | --- |
| X.1 | The `user.`, `trusted.` and `security.` namespaces and the POSIX ACL names are kept. `trusted.` needs a privileged caller. Another namespace gives `EOPNOTSUPP`, and so do the ACL names on a symbolic link. |
| X.2 | `user.` attributes exist only on regular files and directories; elsewhere they give `EPERM`. |
| X.3 | `XATTR_CREATE` on an existing name gives `EEXIST`; `XATTR_REPLACE` on a missing one gives `ENODATA`; a missing name read gives `ENODATA`. |
| X.4 | A size of 0 asks for the length needed; a buffer too small gives `ERANGE`. |
| X.5 | A change sets ctime. |
| X.6 | Access to an inode with an access ACL follows the ACL. The mode and the ACL always agree: `chmod` changes the owner's, the others' and the mask's entries, and the group's only where there is no mask; setting the ACL sets the mode from the same entries. |
| X.7 | Setting or removing an ACL needs ownership or privilege (`EPERM`). A malformed ACL gives `EINVAL`; a default ACL on anything but a directory gives `EACCES`. Setting an access ACL clears `S_ISGID` when an unprivileged caller is not in the file's group. An access ACL that says no more than the mode is kept as the mode alone, and an ACL with no entries removes the one there. Removing an access ACL leaves the mode as it is; removing an ACL that is not there succeeds. |

### Locks

| Id | Rule |
| --- | --- |
| P.1 | `fcntl` record locks, open-file-description locks and `flock` exclude across every client of the filesystem. |
| P.2 | A record lock belongs to its process: any close of the file by that process releases its record locks on the file. An open-file-description lock, and an `flock`, is released when the last descriptor of its open file description closes. |
| P.3 | Locks over ranges merge and split as POSIX says. `F_GETLK` reports one conflicting lock, or `F_UNLCK`. |
| P.4 | A conflicting non-blocking request gives `EAGAIN` (`EWOULDBLOCK` for `flock`). A blocking request waits until granted or interrupted (`EINTR`). |
| P.5 | A lock goes when its holder's session ends. After that, every operation on the descriptors that held it gives `EIO`, until they are closed. |
| P.6 | Deadlock detection (`EDEADLK`) is not provided. |

### Filesystem

| Id | Rule |
| --- | --- |
| F.1 | `statfs` reports the capability's quota where it has one, with what is counted against it, else the cluster's capacity, approximately. `f_namemax` is `NAME_MAX`. |

## Part 3: the merged engine

The merged engine is Macha's model (decision 5). It gives Part 2, with these rules in place of A.1 to A.7, K.7,
P.1 and P.5, T.6 only where a mount asks for it (M.19), and these additions.

### Consistency and durability

- **M.1** A change is committed and acknowledged on the node that makes it, without asking any other node, on every
  side of a split.
- **M.2** Every node sees its own acknowledged changes at once (read-your-writes). Another node sees them once their
  head has reached it and been merged; nothing bounds when that is.
- **M.3** Convergence: any two nodes that hold the same heads hold the same namespace, whatever order the heads
  arrived in. The merge is deterministic and reads only the two heads.
- **M.4** A write returns once its bytes are in the node's local spool, before they are durable, as on a local
  filesystem; a group commit makes them durable on the node's disk within a bound. Bytes a mount buffers are written
  back once the oldest of a file's is `dirty_age` old (30 s by default, Linux's; zero is refused), whether or not
  the file is ever synced or closed, and later writes do not put it off. A write-back that fails is tried again, the
  wait doubling up to `dirty_retry_longest` (5 minutes by default), and what is dropped is told as A.6 says. A
  write-back stores each piece on one node's disk and commits the change, and waits for no further copy, so a node
  cut off goes on writing back. `fsync` returns once the file's data and every change to it (its creation and
  renames included) are durable and published: the change committed in the namespace, and each piece the mount wrote
  to the file on a majority of its copies. For a file the mount does not remember, such as after a restart, that is
  each piece the file has. Short of that by C.7 it gives `EIO`; the data and the change stay, and every later
  `fsync` gives `EIO` too until the copies are there. A mount set to the one-node level has `fsync` wait for no
  further copy, and can lose what it answered with the node. `fsync` does not wait for other nodes to receive the
  change. So a node lost for good, before another has received it, can lose a change whose `fsync` had answered.
  `fdatasync` and `O_SYNC` follow A.4's split between data and times. `flush` asks for publication and waits for
  nothing. Every release of a writable handle waits for local durability.
- **M.5** A full spool makes a write wait, by C.7, until there is room. The disk's free-space reserve and the
  journal's limit give `ENOSPC`. A single write larger than the whole spool is never refused for its size: it
  takes the spool in parts, each waiting for room, and its bytes are taken whole. A failed durability sync
  makes every later write on the node give `EIO` until the node has recovered.
- **M.6** After a crash, everything made durable and not yet published is replayed from the spool and journal
  and published, without an operator. A write not yet made durable may be lost, as M.4 says.

### What a merge does

- **M.7** Two sides changing the same name to different content: the later change is installed and the other is
  kept as a conflict record. "Later" is the order of commit time, the committing node's bounded clock, with the
  node's id breaking ties; a file's own times play no part, so a client cannot steer a merge. One pair of
  alternatives is one conflict, however many heads carry it. A conflict names the change that stands over its alternative as the merge
  leaves it (the file's content, or the holder of the name), not the one it first lost to, so the order of the
  merges plays no part (M.3).
- **M.7a** Two sides changing different ranges of one file: both stand, and there is no conflict. A write changes the
  range it covers, a punch the range it punches, and a truncate that shrinks everything from the new size on. Each
  range comes from the side M.8 and M.7 give it. Where both changed one range, neither having seen the other, the
  later change stands there, every other range still merges, and the file as the other side left it is kept whole as
  the conflict's alternative. Where each side has a range that lost, each side's file is kept, as a conflict of its
  own. A truncate that grows a file changes its size alone. The size is the
  one set by the change to it that stands, the later of two unseen, and never less than the end of the data that
  stands. So two sides each rewriting a file from empty
  conflict over all of it, and their contents are never mixed.
- **M.7b** Appends (`O_APPEND`, D.2) made on two sides of one file all stand, and there is no conflict. An append has no
  offset of its own: it goes after the file's other content, in M.7's order of the appends, so a merge may move an
  append, never drop it. The bytes of one `write` stay together. An append goes at the end the file has when it is
  committed, so one written before a merge and committed after it overwrites nothing. A side that shrank the file
  removes the appends it had seen, and those it had not stand at the end of what it left. A write, punch or shrink at
  an offset inside the appended part fixes that part in place as its caller saw it, from its start to the end of the
  last append touched, and is a change to all of it under M.7a; a write past the end, or a truncate that grows the
  file, fixes the whole.
- **M.8** A change on one side yields to a change on the other that has already seen it; only changes that have not
  seen each other conflict.
- **M.9** A rename is followed by the file's identity, so a file renamed on one side and changed on the other ends
  under its new name with its new content. This holds however many times either side renamed it. An open file
  follows its renames.
- **M.10** A directory removed on one side while an entry was added beneath it on the other comes back, holding that
  entry.
- **M.11** A file whose name clashes with a directory holding entries gives way to the directory and is kept as the
  conflict's alternative. The alternative is the file whole: a change made to it where the conflict was not yet
  seen brings it back, and when it gives way again the conflict holds that change. A head that has not seen every
  change to the alternative has not seen the conflict, and does not resolve it by lacking it.
- **M.11a** Two directory moves that would form a cycle (one side moves x under y, the other y under x): the later
  move, by M.7's order, stands; the other is undone and kept as a conflict. No directory ever has two names.
- **M.11b** A merge that would lose the root or a directory, rather than move or keep it, is refused: the heads are
  set aside, not merged, and the refusal is logged and counted.
- **M.11c** The application root carried in each commit (decision 12) is merged by the application's hook, which
  may record its own conflicts.
- **M.12** A conflict stays until it is resolved through libath or `ath`, or its subject is rewritten. Resolving it
  chooses one side, the other, or the common base, and is itself a change, so a head that has not seen the
  resolution cannot bring it back.
- **M.12a** A namespace operation that cannot be published is parked visibly with its reason, and retried by
  discipline 2. An operator can retry or abandon a parked publication, and skip a blocked operation, through libath
  or `ath`.
- **M.13** A piece named by a conflict's alternative stays alive until the conflict is gone.

### Rules that differ

- **M.14** Any file but a directory may have several names, up to the link limit (K.7), and its link count is the
  number it holds; a directory's follows T.1. Each name is merged on its own:
  - A rename moves the one name it names, and two renames of one name follow M.9: the later stands.
  - A name added on one side stays unless the other side saw it and removed it (M.8). A name removed on one side
    while the other renamed it, unseen, stays, as a file does.
  - A file whose last name one side removed, while the other gave it a name the first had not seen, comes back
    holding that name.
  - Two names given one place follow M.7 and M.11. A name of a file holding others gives way alone, and is kept
    as a name conflict on that file. Two names of one file at one place are one name.
  - A file the merge leaves with no name is removed, as an unlink of its last name would.
- **M.15** `O_EXCL`, `RENAME_NOREPLACE`, `RENAME_EXCHANGE` and every other "fails if it exists" check is decided
  on the node making the change only; two sides may each succeed, and the merge then follows M.7.
  - A mount may be set to decide `O_EXCL` and `RENAME_NOREPLACE` across the cluster. Each then holds a lock on the
    name, its directory and the name in it, taken as M.16 takes one: it is granted once this node's head has come as
    far as the last holder's, so a name made under the lock on any node gives `EEXIST` here.
  - It succeeds only when a majority of the nodes hold this node's head with the change in it, and the lock was still
    held then. So of two such requests for one name, on any two nodes, at most one is told it made the name.
  - Without a majority it waits to the mount's deadline, then gives `EIO`; when the lock was never granted, nothing
    was made. When the lock was lost, or the majority went, after the change was made, it gives `EIO` too, and the
    name may exist, as after any change that timed out.
  - Nothing else takes this lock: not `mkdir`, `mknod`, `symlink`, `link`, an `O_CREAT` without `O_EXCL` or another
    rename, and no request on a mount without the option. One of these on another node may make the same name at the
    same moment, and the merge then follows M.7.
- **M.16** Locks follow P.1 to P.6 across every node of the cluster, and a lock is a fence: what was written under a
  write lock is read by whoever holds the range next, on any node.
  - A lock is taken and given up through Dannan's agreement, so on a side of a split without a majority none is
    granted. A blocking request there waits until it is granted or interrupted. A non-blocking one waits to the
    mount's deadline, then gives `EAGAIN`.
  - Giving up a write lock, or turning it into a read lock, first commits what the file has buffered, waits until a
    majority of the nodes hold this node's head, and records with the lock how far that head goes. A request is
    granted only once its own node's head has come that far.
  - The same holds after the lock's register has been removed: how far the heads of all removed locks went is kept in
    one place, the floor. A request on a lock with no record of its own that covers the floor waits until its node's
    head has come as far as that too, so it may wait for a write it did not need.
  - `fsync` of a file on which the mount holds a write lock does and records the same before it returns, so what it
    made durable is read by the next holder even if this one dies.
  - A mount holds its locks by a lease it renews while it has any. A lease not renewed for its period, and a margin,
    on the clock of the node waiting for the lock, is ended through the agreement, and its locks go (P.5). The
    holder counts its period from before it asked for the renewal, so it always stops first.
  - A mount whose lease has run out does not know whether its locks stand. Every operation on a descriptor that
    holds one waits, by C.7, until the lease is renewed, and then goes on, or is found ended, and then gives `EIO`.
  - What was written in a range under a write lock is never committed after that lock has gone. When the lock is
    lost, or the file is closed and what it buffered cannot be committed, the bytes still buffered in the range are
    dropped, and the next `fsync` or close of each descriptor open on the file gives `EIO`. Bytes outside the range
    are kept. Appended bytes are dropped only when the lock reaches the end of the file.
  - What a holder committed on its own node and had neither released nor made durable by `fsync` when its lease ended
    reaches the others later, and merges as any change made on another side of a split does.
  - `flock` locks and record locks do not exclude each other, as on a local Linux filesystem. No order is promised
    among requests waiting for one lock. `F_GETLK` gives the holder's process id when it is on the same mount, and 0
    when it is not.
- **M.17** Quota is enforced on each side of a split. After a merge the total may be over; further writes then give
  `EDQUOT` until it is under.
- **M.18** Inode numbers follow C.2. A number is a 24-bit prefix the making node holds above a 40-bit counter
  drawn at random, drawn again past any number the node's head holds, as a file or as entries an unlinked file left
  for collection (M.25). A node holds the prefixes its founding and
  its claims gave it, each its own alone and never reused, and numbers under the newest. When every one of a
  bounded number of draws under it finds a number held, the node claims one more prefix, through Dannan's agreement,
  and the make numbers under that; only when no prefix is left to claim does a make give `ENOSPC`. A make on a node
  that cannot reach a majority for its claim gives `EROFS`, as a node holding no prefix does. Each file carries the
  stamp of the change that made it. Two files a merge finds under one number with different births both stand: the later born moves, with its
  entries, extents and conflicts, to a number derived from its number and birth under the same prefix, the same on
  every node that merges.
  A name beyond a file's first takes a number the same way, which no file then takes; it is the name's key in its
  directory's listing, so two names of one file in one directory list apart. Two names a merge finds under one
  number with different births both stand, the later born moved the same way. A number held by a file and by a
  name moves the name.
  A file's generation is derived from its birth and is never 0; every inode a request names carries the generation
  the caller was given (in the kernel's entry, or at the open), and the engine refuses one of another generation
  stale, at the commit. A handle or a kernel entry on the number the later born left therefore gets `ESTALE` (C.6),
  and what it had buffered is dropped, never written to the file born there; a fresh lookup finds the file under its
  new number. The agreed engine never reuses a number, and every inode there has generation 1.
- **M.19** A read commits a change only on a mount set to `relatime`, which is off by default: each atime moved is a
  commit, sent to every node. Without it T.6 does not apply. atime shows mtime until a caller sets a time (T.5) or a
  read moves it; from then on atime is what was last set, and a write moves only the mtime. With it, T.6 is decided
  on the node, by its clock, after the read is answered: the read neither waits for it nor fails with it, and one
  that fails is not tried again until the next read. A read the kernel answers from its own cache does not reach the
  mount and moves nothing. A merge takes atime with the attributes that stand (M.24); where both sides hold the same
  attributes, the later atime. An atime a read moved never makes a conflict, and never keeps a file the other side
  removed.
- **M.20** A listing carries no extent lists; libath gives a file's extent list (offset, length, hole, piece id) on
  request.

### A file's extents

- **M.21** A file may hold any number of extents, up to the size limit. A file of up to 64 extents holds them in its
  own record; past that, each extent is a namespace entry of its own, keyed by the file and the extent's end offset,
  so a change rewrites only the entries its range touches.
- **M.22** A write, truncate or hole punch of any length is one atomic commit; none is refused for its size.
- **M.23** A read is planned in parts of up to 1 MiB, each from one snapshot of the extents its range overlaps, so a
  part sees a change whole or not at all; `read(2)` promises no more past a page. Through libath, a read asked for
  more reads part by part to its end or the end of the file, up to 2 GiB less a page (Linux's largest), configurable;
  a part that fails after others have read answers the bytes read, as a short count. The kernel never asks a mount for
  more than one part.
- **M.24** A merge takes a file's data range by range (M.7a), and its attributes (mode, owner, times set by a caller
  and extended attributes) as one whole beside its data, from the side whose change to them stands: a change to the
  attributes on one side and to the data on the other both stand. Two unseen changes to the attributes conflict as
  M.7 says. The mtime and ctime are the later of the two sides' unless a caller set them. A conflict's alternative keeps its
  extents and attributes, however many, as entries under the conflict, and they go with it when it is resolved or
  dropped.
- **M.25** An unlinked file's extent and attribute entries are left for collection rather than removed in the commit
  that unlinks it.
- **M.26** A volume is known by its identity, never by its name, and one node makes it. It holds one record, written
  then and never changed: its extent size, the largest piece and
  every node's store extent size, a power of two from 4 KiB to 64 MiB; and the limits of Part 1 that can be set.
  Every node judges an operation by the record's limits. A node whose configured extent size differs
  from the record refuses to start, and two heads holding different records are of two volumes and never merge.
  Only the node that makes a volume writes its first head: a second one made elsewhere would give one inode prefix to two
  nodes (M.18), and would show an empty root for files that are only out of reach. The cost: a node that knows of a volume
  and has never held a head of it cannot serve it until it reaches a node that has one. Cut off from the rest, it goes on
  serving every volume it holds.
- **M.27** A file holds any number of extended attributes, each an entry of its own keyed by the file and the name,
  so a change rewrites only the attribute it names. They merge with the file's
  other attributes (M.24).
- **M.28** A volume's metadata placement is an entry of its own, written at founding: its state, the copies kept of
  each part of the metadata where it is spread, and the changes it stands on. `whole`, every store node holding all the
  metadata, is the only state served; `filling` and `spread` are refused by name. Of two placements, the one whose side
  had seen the other's change stands, whatever their times. Where neither side had, or both had, the merge takes
  what holds more: equal states stay, differing ones become `filling`, and the copies are the larger number. Heads of
  which one holds no placement, or whose placements differ with no change made to either, are of two volumes and never
  merge.
- **M.29** Under `whole` a volume holds no more metadata than its smallest store node has room for. Each store node
  judges its own room, the less of what its metadata limit and its device leave, and logs a warning when that would fit
  fewer files than `storage.metadata.warn_files` (1,000,000 unless set; 0 never warns), once until the room has risen an
  eighth above it. The count of files is an estimate: a file of one piece measures about 710 bytes in the volume's
  tree, which leaves out what the store adds to each tree node and the superseded nodes not yet collected, so it is
  doubled to allow for them. The placement is never changed for this reason.

### A client

A client mounts a volume and stores none of it. It connects to any one store node, under a capability, and may move to
another. It is not a member of the cluster: it has no vote and counts in no majority. Its mount gives the rules above,
with these. "Its store node" is the one it is connected to.

- **M.30** A client's change is committed on its store node, and M.1 and M.2 hold as that node gives them. After a move
  the client is served nothing until the new node's head has come as far as the client had seen, so its own changes never
  disappear. Until then its requests wait by C.7.
- **M.31** A client's `write` returns once its bytes are in the client's memory, within a bound; when that is full, a
  write waits as M.5 says. A client that crashes loses what it had not flushed. Its `fsync` returns once its store node
  has the file's data and changes as M.4 says, at the level the client's own mount is set to, and waits for no other
  node to receive the change. **So a store node lost
  for good, before another has received it, can lose a change that a client was told was saved**, though the client and
  its programs are still running.
- **M.32** A client reaches only what lies under its capability's root, which is its mount's root: `..` there is that
  root. It may name an inode only with the proof its answers gave it, which any store node can check; without it the
  request fails with `ESTALE`. A directory is also checked at each use to lie under the root, and one moved out gives
  `ESTALE`, as does each directory below it.
- **M.33** A file is not checked so, since it may have several names. **A file a client has once reached stays within its
  reach until its capability ends, even when it is moved out from under the capability's root.** To end that sooner,
  end the capability.
- **M.34** The store node holds a client to its capability's users and groups. Within them it believes the client about
  who is asking, and the client's kernel checks mode bits and ACLs (C.4). **A capability that allows any user, or
  user 0, is therefore equal to root under its root directory**, and a store node issues one only where it is set to.
  Every store node serves one that was issued, whatever its own setting.
- **M.35** A client writes into a file only pieces it has put in this session, and reads a piece only as part of a file it
  may read. Knowing a piece's name gives no access to it.
- **M.36** A change sent twice to one store node is made once. When the answer to a change is lost with its store node:
  - A write at an offset is sent again to the next node, and lands only where nothing newer than what its writer had
    seen at the first sending stands. Newer bytes, holes and sizes are left as they are, and the write succeeds.
    The same holds for a client's write whose answer did not come in time: the next flush sends it again so, before
    anything written over it since, which is a new write and lies on top.
  - Where it meets an append its writer had not seen, it gives `EIO` and changes nothing: either choice of bytes there
    would lose some that a program was told were written. It does the same where it meets a change made to a file
    after the file's last name went (K.9).
  - An append, and any change of names or attributes, is not sent again. It gives `EIO`, and the change may have been
    made.
  - Written bytes that got `EIO` by these rules are dropped, and no later flush sends them. Each descriptor open on the
    file is told once, by its next `fsync` or `close`.
- **M.37** A client holds its locks by M.16's lease, which its store node renews only when the client asks. A move keeps
  them when the new node renews the lease within its period; otherwise they are lost, as M.16 says.
  - A lock whose answer was lost with the old node, asked for by a holder that had none on the file, is not moved. Its
    range may stay blocked by the client's own old lease until that lease ends: the configured period and margin,
    counted from when the new node first looks at it. A blocking request waits for that. One that does not block gives
    `EAGAIN`.
- **M.38** **A file whose last name goes while a client has it open is lost to that client when the client moves to
  another store node, or its store node restarts**: its descriptors then give `ESTALE`. K.9 holds only until then.
- **M.39** A client that reaches no store node waits by C.7, and serves nothing it remembers as if it were current. One
  connected to a store node on the smaller side of a split has what that node has: reads and changes go on, and locks
  and M.15's cluster-wide checks do not.
- **M.40** A store node that does not hold the cluster's key cannot make or check the proofs of M.32. It serves no
  clients, and says so at its start.
- **M.41** A client's capability is an entry of the volume's metadata, so every store node has it with the head: the
  thumbprint of the client's certificate, the root directory with its generation, read-only or not, the users and the
  groups or any (8192 of each at most), when it ends, a quota in bytes and in files (0 for no bound; M.42), a proof
  over all of these, the change that issued it, and whether it is revoked. Every capability ends. A merge never gives back what either side took: revoked on one side is revoked,
  and one that a side had seen and removed stays removed. One that a side had not seen stands. Of two that differ under
  one id in anything else, the merge takes the same one on every node.
  - **Issuing one** needs an id that no capability has, revoked and ended ones included, and a root that is a directory
    of that generation. A capability is not changed once issued: other terms are another capability. Revoking is for good.
    Issuing one also removes up to 16 of those that ended a day ago or more, by the issuing node's clock.
  - **A client names the volume it is for by the volume's identity**, never by its name. A store node that does not serve
    that volume answers that it cannot serve the client now, and the client tries another. One that knows the volume has
    ended refuses the client. A volume made or ended while the node runs is served, or refused, from then on.
  - **A client is admitted** only with the certificate the capability was issued to, while it is neither revoked nor
    ended and its proof is right. The proof is over the volume's identity too, so one volume's capability is no use on
    another, one of the same name included.
    A client refused is told only that it may not connect; the store node's log says why.
  - **A revocation holds on a store node once that node has the change**, and ends the sessions open there under that
    capability, with any lock they wait for. A node cut off by a split does not have it until it is rejoined, so there
    only the capability's end bounds it. A session also ends when its capability does. While a node cannot read its
    capabilities it ends no session for a revocation, and reads them again, 10 s apart at most.
- **M.42** A client's quota bounds its root directory and every file with a name below it, each counted once however
  many names it has there: how many there are, and their stored bytes with the names and values of their extended
  attributes.
  - **Refused with `EDQUOT`**, before anything is changed, is a make, a write, an append or the setting of an attribute
    that would take the count past the quota, by what it adds: over older bytes, or an older value, only what is more.
    Nothing else is refused for a quota, a rename or a second name that brings a file under the root included.
  - **An append sent again** to the same store node, its answer having been lost, is not refused for what it filled
    itself. A store node remembers this for the last 1024 files of a client.
  - **The count is each store node's own**, made from the volume's head and kept in memory. While it is first made
    nothing is refused. Clients at several store nodes may together pass the quota before each head has the other's
    changes, as in a split (M.17).
  - **Not counted** are a file unlinked while it is open and what a conflict keeps aside. Of a piece that a file keeps
    only a part of, only that part is counted.
