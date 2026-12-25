# Ath and POSIX: what is realistic

An audit, 2026-12-13, under the capability principle (`../lir-develop-cluster/docs/capability-principle.md`):
what a product claims to be sets its floor, our internals never become the user's limits, and the only limits are
the reference system's own. Tom asked for a review of what that means, realistically, for Ath. Tom ruled on
section 6 the same day: the recommended reference, fencing locks, hard links, the range and append merges,
cluster-wide `O_EXCL` and the limit fixes all in 0.1.0 (`TODO/ACTIVE.md`, decisions 60 to 63).

Sources: `docs/operations.md` (the tables), `TODO/2026-12-06-design.md`, the code on `feature/athd-node`, and
answers from Dagda (2026-12-13) on what sits under Ath's bounds.

## 1. The reference

"A POSIX filesystem" is not one reference. There are three, and they promise different things across machines:

| Reference | What it promises across machines | What it costs |
| --- | --- | --- |
| ext4 or XFS | Nothing: one machine. Every read sees the last write at once. | No distribution. |
| NFSv4 | Close-to-open: a client that opens a file after another closed it sees its writes. Locks and `O_EXCL` across clients. Hard links. | One server: no writes while it is away. |
| CephFS | Effectively strict POSIX across clients (capabilities from the MDS), locks, hard links, `O_EXCL`. | No writes on a minority side of a split. |

Ath has two engines (design 4.4), and they answer to different references:

- **The agreed engine** (modes "refuse" and "stale reads") is POSIX, linearizable across the cluster
  (operations.md Part 2). Its reference is CephFS, and the design claims to meet it. Decision 31 descopes it from
  0.1.0.
- **The merged engine** (mode "both sides writable", 0.1.0's engine) keeps every side of a split writable
  (decision 1). No POSIX reference does that: by the CAP theorem, a system writable on both sides of a split cannot
  give cross-node linearizability, cluster-wide uniqueness or cluster-wide exclusion during the split. Its honest
  reference is POSIX on each node (ext4/XFS behaviour), plus multi-master replication with deterministic merge and
  conflict records, as Coda's disconnected operation or a sync tool gives, at filesystem scale.

So for the merged engine, "as capable as POSIX" splits into three questions, taken in turn below:

1. Limits (sizes and counts): realistic to match ext4/XFS in full. Section 2.
2. Operations: realistic to serve every operation Linux has. Section 3.
3. Cross-node semantics: some are realistic now, some only by asking the majority (so that operation stops on a
   minority side), and a few are impossible while both sides stay writable. Section 4.

## 2. Limits

Reference values are Linux's (ext4 or XFS, whichever is larger). "Gap" means Ath is below the reference, with its
cause and the layer that fixes it.

| Limit | Reference | Ath now | Verdict |
| --- | --- | --- | --- |
| Name length | 255 bytes | 255 | Matches. |
| Symlink target | 4,095 (PATH_MAX - 1) | 4,095 | Matches. |
| File size | 2^63 - 1 | 2^63 - 1 | Matches. |
| Extents per file | unlimited (XFS) | unlimited in the merged engine (M.21); 4,096 in the agreed engine's `data::ExtentMap` | Agreed engine gap, Ath, at that engine. |
| One truncate or punch | any size | 65,536 changes per delta (`format.cpp` encode_delta), and under it Dagda's ~120 MiB per head record on the wire | Gap, Ath. Realistic fix: a truncate or punch is one range erase in the delta, so its size no longer grows with the file's extent count. |
| Directory entries | unlimited (XFS), very large (ext4 with large_dir) | unlimited (tree keys) | Matches. |
| Files in a volume | 2^64 inodes (XFS) | 65,535 prefixes x 2^48 per prefix, prefixes never reused | Gap at prefixes, Ath. Realistic fix: 24-bit prefix over a 40-bit counter, and a node that fills its counter claims another prefix. |
| Link count | 65,000 (ext4) | 65,000 | Matches (merged engine has no hard links: section 3). |
| Xattr value | 65,536 (XATTR_SIZE_MAX) | 65,536 | Matches. |
| Xattrs per file | ext4 one block, about 4 KiB in all; XFS unlimited count, 64 KiB values | 128 and 256 KiB in all, fixed | Above ext4, below XFS. Realistic fix: keyed as entries of their own, as large files' extents are, so no count limit. |
| One read through libath | up to 2 GiB per `read(2)` | 1 MiB (M.23) | Gap, Ath. libath loops internally; atomicity stays per 1 MiB plan, as `read(2)` gives no atomicity past a page either. |
| One write | FUSE caps at 1 MiB per request | 1 MiB | External (the kernel). |
| A single write larger than the spool | accepted (a short write at worst) | `EFBIG` (M.5) | Gap, Ath: a short write instead, or wait in parts. |
| Configurability | per-filesystem at mkfs | documented per filesystem, coded as constants | Gap, Ath: the limits go in the volume record (never deployed, so its version 1 can still change). |

Lower layers, for the record:

- Dagda (its answer): no per-commit count. RegisterMap values 64 KiB, 4,096 refs, 8 KiB keys; tree nodes split at
  128 entries; an object at most the extent size in a shared space. The merged engine uses its own payload, so the
  binding bound is the ~120 MiB record. None of these reaches the user once truncate is a range erase.
- Dannan agreement (design fact 7): a value best under 1 MiB, 4,096 names per movable slot, 8,192 slots per space.
  Only the agreed engine uses agreement for metadata. 8,192 slots bounds how far one filesystem's shards spread,
  which may bound a very large filesystem; to confirm with Dannan when the agreed engine is built, and if so it is
  Dannan's to lift.

## 3. Operations

What the FUSE adapter serves today: lookup, forget, getattr, setattr, readlink, mknod, mkdir, symlink, link,
unlink, rmdir, rename, open, read, write, flush, release, fsync, opendir, readdir, readdirplus, releasedir,
fsyncdir, statfs, the four xattr calls, create, fallocate.

| Operation | Reference | Merged engine | Verdict |
| --- | --- | --- | --- |
| `link` (hard links) | yes, everywhere | `EPERM` (M.14, Tom 2026-12-06 "no hard links at first") | Realistic. The tree already keys files by inode and names separately (FileRecord, NameLink), so a second name is a second NameLink; the link count is derived from the names; a merge treats each name as M.7 does. Users: Maildir delivery, `rsync -H`, backup tools, NFS-safe lockfiles (liblockfile). |
| `getlk`, `setlk`, `flock` | cluster-wide (NFS, CephFS) | not served: the kernel keeps locks per node (M.16) | Realistic, but only by asking the majority: section 4. |
| `lseek` `SEEK_DATA`/`SEEK_HOLE` | yes | not served (3c-2 in the plan) | Realistic, Ath, already planned. |
| `copy_file_range`, reflink | yes (XFS, Btrfs) | not served (3c-2) | Realistic, Ath: pieces shared by reference. |
| `fallocate` mode 0 reservation | yes | size only; no space reserved | Needs Dagda's space reservations (queued after its 0.9.0). Lower-layer gap. |
| POSIX ACLs | yes | ACL names kept as xattrs, not enforced (found 2026-12-25) | Decision 102: the mount asks the kernel for POSIX ACLs, and the engines inherit them and keep them equal to the mode. |
| `access`, `ioctl`, `poll`, `bmap` | yes | `ENOSYS` (C.10) | `access` is the kernel's with `default_permissions`; the rest are rarely used by filesystems of this kind. Acceptable. |
| macOS (macFUSE) | | gaps being listed | External: macFUSE's. |

## 4. Cross-node semantics on the merged engine

Each POSIX guarantee, sorted by what is possible while both sides of a split stay writable.

### 4.1 Realistic now, with no majority

| Guarantee | Now | Realistic |
| --- | --- | --- |
| Read-your-writes on one node | yes (M.2) | yes |
| Rename atomic on each node | yes | yes |
| `fsync` durable | stronger than local: on this disk and published, pieces at Dagda quorum (M.4) | yes |
| Two nodes writing disjoint ranges of one file | one side's content stands and the other becomes a conflict (M.7, M.24) | A range merge: when the two sides' changes touch disjoint extents, both stand; only overlapping ranges conflict. Real engineering in the merge, no new layer. |
| Two nodes appending to one file (`O_APPEND`, logs) | one side's appends become a conflict | An append merge: both sides' appends kept, in M.7's order. Depends on the range merge above. |
| atime | always equal to mtime (M.19) | relatime as a mount option, merged by maximum so it never conflicts; costs a commit per qualifying read. `noatime` is a legitimate Linux choice, so today's behaviour can stay the default. |
| Quota | each side enforces; total may overrun after a merge (M.17) | Bounded overrun by allowances, as the agreed engine designs it (4.3). Exact quota during a split is impossible. |
| Seeing another node's changes | eventually; "nothing bounds when" (M.2) | A sync point: libath and a mount option can wait, with a deadline, until this node has merged every reachable peer's head. Gives NFS-like close-to-open on request while the cluster is whole. |

### 4.2 Realistic only by asking the majority

These need agreement, so the operation waits or fails on a minority side while the rest of the volume stays
writable. Each is an opt-in to strictness for one operation, not a change of engine.

| Guarantee | Notes |
| --- | --- |
| Locks across the cluster (P.1 to P.5) | One lock register per file on Dannan's agreement, which exists. To mean anything on a merged volume a lock must be a fence: release waits until the holder's changes are published and records up to where; acquire waits until this node has merged that far. Otherwise the next holder reads the old content, and apt would be no safer than with per-node locks. Also needed: leases so a dead node's locks go, `F_SETLKW` with FUSE's interrupt, record-lock range splitting, `flock` and OFD locks. On a minority side a lock request waits to its deadline, then `EAGAIN` or `EINTR`. The largest single item here. |
| `O_EXCL`, `RENAME_NOREPLACE` across the cluster (M.15) | Possible the same way, per operation, as a mount option: the create claims the name on agreement first. Without it, two sides may both succeed and the merge keeps one (M.7). Lockfile programs that rely on `O_EXCL` need it. |

### 4.3 Impossible while both sides stay writable

| Guarantee | Why |
| --- | --- |
| Linearizability across nodes (A.1, A.2) | CAP: a side that commits without the other cannot be ordered with it. The agreed engine gives it. |
| A name unique across the cluster during a split | Same reason; the merge keeps the later and records the other (M.7). |
| Exact quota during a split | Same reason; bounded overrun is the best possible. |
| Cross-node mmap coherence | No reference distributed filesystem gives it either. |

These are not internals becoming limits: they are what "both sides writable" means, and they are the price of
decision 1. Where a program needs them, the answer is the agreed engine, or the per-operation majority of 4.2.

## 5. What 0.1.0 needs for its own purpose

0.1.0's purpose (decision 32) is one shared volume on the three volume nodes, holding the apt repository and the
stack's other shared state. Measured against that use:

- apt and reprepro take `fcntl` lock files: the fencing locks of 4.2 are needed, or a rule that one node writes the
  repository.
- Uploads written on one node and served from another need the sync point of 4.1, or tolerance of a short delay.
- Nothing in the expected use needs hard links, range merges or appends from two nodes at once. The principle says
  "nothing needs it yet" is no reason, so those stay in scope; the question is only order.

## 6. Questions for Tom

1. The reference: the merged engine measured as POSIX per node plus the cross-node semantics of section 4, and the
   agreed engine as CephFS. (Recommended.) Or strict POSIX for both, which the merged engine can never meet.
2. Locks in 0.1.0: fencing locks over agreement (recommended), exclusion-only locks (smaller, but they do not
   protect a merged volume's content), or per-node locks with a one-writer rule for the repository.
3. Hard links in 0.1.0, reversing "no hard links at first": recommended, since the tree already separates names
   from files.
4. The range merge and the append merge (4.1): in 0.1.0, or in the next minor as a descope with this reason
   (0.1.0's use writes each file from one node).
5. Cluster-wide `O_EXCL` as a per-mount option (4.2): in 0.1.0, or descoped.
6. The limit fixes of section 2 (range erase, 24-bit prefixes, xattrs as entries, libath read loop, limits in the
   volume record, short write past the spool): all in 0.1.0, each with a failing test first. Recommended; they are
   small.
