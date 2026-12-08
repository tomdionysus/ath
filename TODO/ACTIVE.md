# Ath - Active Plan

The design is `TODO/2026-12-06-design.md`; the record is `TODO/COMPLETED.md`.

## Resume here

**Resumed by Tom (2026-12-08, decision 27): the goal is a shared FUSE filesystem on three nodes, by the merged
engine first.** In progress: an audit of Dannan, Dagda and Macha for what that goal now needs; the plan is reordered
from its findings. The move to Dannan 0.15.0 and Dagda 0.9.0 still happens when both are staged.

- Pins: Dannan 0.14.1, Dagda 0.8.2 (on apt; gated `check` and `release` 71 of 71).
- On resume, the update work comes first (the maintainer's order, 2026-12-07): Dannan 0.15.0 together with Dagda
  0.9.0 once the coordinator says both are staged; then each of Dagda's post-quantum releases, each gated. Fix only
  what each breaks. Ath has no listener yet, so Dannan 0.15.0's TLS policy changes no code (see Open items).
- Then step 3c, paused: 3c-1 (stage-pin and cutter ports with fakes, the write buffer, `fs::Filesystem`, and
  `fs_write_buffer_test` and `fs_filesystem_test`) is drafted on `feature/3c-1` (42f49da), ungated: `check` passes;
  the release build and its tests have not run. Rebase it on `develop`, gate it, merge. Then 3c-2 (the read
  observer, hint, idle_for, extents; the tree-diff, liveness and app-root hooks wait for step 4) and 3d (the FUSE
  adapter, with macFUSE's gaps per operation). 3a and 3b are done (`TODO/COMPLETED.md`).
- No question to Tom is open. Tags follow decision 25; there is no hosted CI (decision 26).

The dependency audit (the coordinator, 2026-12-07) is done, sent and confirmed by Dannan and Dagda: the open items
below are where each stands.

The hook interfaces are agreed with Macha (`TODO/2026-12-07-hooks.md`). Steps 1 and 2 are done and pushed
(`github.com/tomdionysus/ath`).

The maintainer's cluster rulings (2026-12-07): cluster priority is Dannan, Ilmarinen, Dagda, Manannan; a minor or
patch release is tagged once its full gate passes, a major bump stays Tom's; arm64 only, no hosted CI.

Next, in order (each step ends in a gate):

3. **libath's interface, the data layer and the FUSE adapter** (libfuse 3 low-level API), over a metadata port with
   a fake, a `crypto::Hash` fake and a piece-cutter fake. The hook interfaces go to Macha before they are built.
   Gate: a mount on one node passes the operation table on the fake.
4. **The merged engine**, from the map. Gate: Macha's suite against libath, and the measured comparison with Macha.
5. **The agreed engine's single-register operations** on Dannan 0.14.0, the rest behind a port whose fake commits
   several registers atomically; reads strict. Gate: the table on a simulated cluster with Dannan's
   linearizability checker.
6. **The client protocol, capabilities, tickets and quota.**
7. **Sessions, delegations and locks.** Gate: the same checkers with delegations on, across splits, restarts and
   clock skew.
8. **Collection**, once Dagda's provider clock lands.
9. **Atomic commit and the durable store**, when they land. Gate: pjdfstest and the generic part of xfstests.
10. **Macha's cutover** (Macha's work) and **the measured comparison with CephFS**.

## Open items

| Item | Owner | Waits on |
| --- | --- | --- |
| Atomic commit, several nodes in one process, PQ TLS on the listener, plain SHA-256 behind `crypto::Hash` | Dannan | its 0.15.0 (step 3, the TLS policy, is on feature/crypto-ports, untagged); Ath pins 0.14.1 until then. Ath has no listener yet, so the repin changes no code; step 6's listener sets `listen::TlsTuning::groups` and `signature_algorithms` from `suite.tls`, accepts nothing classical without a named `crypto::Relaxation` in `tuning.classical` (each use WARNs per connection), and registers `tls.relaxations.<name>.refuse` with `supervise::add_relaxation_setting` |
| Durable acceptor store (`dagda::agree::DurableStore`, one per agreement space: group commit, a per-name index in memory, segments compacted by live records, delta chains folded at 64 links or 1 MiB, whole values up to 16 MiB) | Dagda | its 0.11.0, the first minor after the v20 cut (confirmed); Ath moves its pin after step 3's gate |
| Sanitized -dev packages (`lib{dannan,dagda}-{asan,tsan}-dev` under `/opt/{dannan,dagda}/{asan,tsan}`); meanwhile a node may source-build the pinned tags into those prefixes, as the coordinator ruled, and the CI sanitizer jobs stay off | Dannan, Dagda | Dannan's in its 0.16.0; Dagda's with its first release on Dannan 0.16.0, same names and prefixes (Dagda sends the names when on apt). Dannan's OpenSSL floor is now 3.5 (breaking, from crypto-ports): the nodes must have it before Ath moves to that Dannan |
| A staged hold: an object held from write to the commit that names it, durable, per session, bounded, expiring with a dead writer (decision 24); a plain claim does not fit today | Dagda | its Next item 2, after the register-space collector study (0.8.1); the shape goes to Ath, Aonbharr, Ilmarinen, then the maintainer; likely keyed by a Dagda lease the session holds. Ath's StagePins signature is in Dagda's plan; Ath builds against `fs::StagePins` with a fake |
| Provider head and claim clock for a domain per filesystem | Dagda | its plan's item 8, after 0.9.0, the v20 cut and node retirement (not in 0.8.0); Dagda sends the port shape first |
| Space reservations for `fallocate` (decision 17) | Dagda | queued after its 0.9.0 work; shape to Tom, then Ath. Ath's terms: bound to the file, survives restarts, all or nothing across the full set |
| Extent cutting in G1 (large objects) | Dagda | its plan's item 7 (Aonbharr's asks, after 0.11.0), the design to the maintainer first; Ath cuts through a port with a fake meanwhile |
| macFUSE's low-level API gaps per operation | Ath | step 3 |
| The namespace rules not yet in `meta::Namespace`: relatime (T.6), ACL evaluation (K.3, X.6), rmdir of a mount point (K.10's EBUSY, the mount's) | Ath | 3c and 3d |
| Shard split size and spread; inline bound, maximum piece size, compaction threshold; session period and margin; the errno at a deadline and on a minority side | Ath | measurement |

## Decisions

All Tom's: 1 to 15 on 2026-12-06, 16 to 24 on 2026-12-07, 25 to 27 on 2026-12-08.

1. A minority side's behaviour in a split is set per filesystem: refuse, stale reads, or both sides writable (the
   merged engine, not POSIX). Reason: one product serves POSIX and Macha's always-writable model.
2. Ath asks for what it lacks and waits, building against ports with fakes; no stopgaps. Reason: a gap is filled
   once, in the lowest project.
3. Reads are served under delegations, not a majority round trip each. Reason: speed, keeping linearizability.
4. Full per-client capabilities from the start (filesystem, subtree, read-only or read-write, quota). Reason:
   clients are never trusted.
5. Macha's filesystem code moves into Ath and Macha links libath, with no loss of durability, reliability,
   functionality or performance. Reason: one filesystem in the stack.
6. Real mounts on Linux and on macOS (macFUSE).
7. Collection: a Dagda domain per filesystem, with Ath as its reachability provider. Reason: fits Dagda's one
   provider per domain and seals each filesystem apart.
8. A mount cut off from its cluster waits and retries until it returns or the request is interrupted; failing at
   the deadline is a per-mount setting. Reason: no spurious errors, as with a hard NFS mount.
9. Macha's cutover is a one-time migration, never a permanent reader of the old format: compact to one full record
   and one head, migrate tree nodes, head, heads file and tombstone batches; drop and rebuild checkpoints, seeds and
   set-aside files; drain the FUSE journal and spool. Reason: Macha's rule of no legacy formats before release.
10. The merged engine is built before the agreed one. Reason: it needs nothing unbuilt in Dannan or Dagda; the
    agreed engine cannot finish before Dannan 0.15.0's atomic commit.
11. The merged engine has stable inode numbers and no hard links at first. Reason: a link count does not merge
    cleanly across a split.
12. Ath's namespace head carries the namespace and one opaque, versioned, bounded application root only; Macha keeps
    its cluster policy and telemetry in its own Dagda state. Reason: the namespace stays generic.
13. Every piece, in either engine, is named by the plain SHA-256 of its bytes (Dannan's `crypto::Hash`), kept in the
    extent map beside the opaque Dagda object id it is read by; Ath never assumes that id's length or form. libath
    gives a file's extent list (offset, length, hole, piece id) on demand; readdir carries none. The extent map
    takes pieces of any length at any offset, so Macha's (at most 4 MiB) carry over unrewritten. Reason: Macha's
    media ids survive, while Dagda's v20 moves its ids to SHA-384. Invariant 8 records the exception.
14. FUSE is the libfuse 3 low-level API from the start. Reason: Macha's experience of the high-level API.
15. FUSE requests are foreground; a cold read waits with a deadline on a fetch run as loader work; a full spool makes
    a write wait with a deadline. Reason: no replica I/O inside a kernel request (design 4.12).
16. In the merged engine atime equals mtime; the agreed engine follows relatime. Reason: a read never commits a
    namespace change, so reads neither fill the history nor raise conflicts across a split.
17. `fallocate` gives POSIX's guarantee: the range's quota and stored space are reserved, so later writes in it never
    fail for space. Ath asks Dagda for space reservations and waits; meanwhile a port with a fake. Reason: no
    departure from POSIX where the stack can give it.
18. When a session ends and its locks go, every operation on the descriptors that held them gives `EIO` until they
    are closed. Reason: no program writes believing it holds a lock someone else now has.
19. The merged engine enforces quota on each side of a split; after a merge the total may be over, and writes then
    give `EDQUOT` until it is under. Reason: nothing acknowledged is lost, and no node runs out while others have room.
20. In the merged engine, two directory moves that would form a cycle are settled by the later move standing and
    the other kept as a conflict. Reason: Macha today leaves both directories duplicated, which it counts a defect.
21. The merged engine orders clashes by commit time (the committing node's bounded clock, node id breaking ties),
    not mtime. Reason: a client can set mtime, and node clocks drift.
22. The merged engine's write returns once in the local spool and is made durable by group commit within a bound;
    only `fsync` and `O_SYNC` promise durability, and `fsync` also covers creates and renames. Reason: POSIX's and
    Macha's semantics, with no per-write wait; Macha's `fsync` gaps are closed.
23. Dannan, Dagda and the stack's Boost are linked as packages from the tomcully.com apt repository (pinned, found
    with `find_package`), or a sibling's install prefix while a pin is ahead of apt; never their sources (no
    FetchContent, vendoring or submodules). The sanitizer steps link sanitized packages, which the owners ship.
    Reason: the maintainer's rule for every project; one build of each library.
24. Dagda runs the only collector. Ath supplies references (as the domain's reachability provider) and never frees
    anything; a piece written before the commit that names it is held by a Dagda claim, not a record of Ath's.
    Reason: Tom's rule, relayed by Dagda: no client of Dagda runs its own collector.
25. Ath tags a minor or patch release itself once its full gate passes; a major bump waits for Tom. Reason: the
    cluster rule, applied to Ath (Tom, 2026-12-08).
26. Ath has no hosted CI: the GitHub workflows, Dependabot and Codecov are removed, and every gate runs on the build
    nodes. Reason: the cluster's arm64-only, no-hosted-CI ruling (Tom, 2026-12-08).
27. Ath resumes ahead of the update pause, aiming for a shared FUSE filesystem on three nodes by the merged engine
    (Macha's model, in the stack dialect, with the low-level FUSE API), after an audit of Dannan, Dagda and Macha for
    what is now necessary. Reason: Macha already runs that model on Dagda, so it needs nothing unbuilt (Tom,
    2026-12-08).
