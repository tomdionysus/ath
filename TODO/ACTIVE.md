# Ath - Active Plan

The design is `TODO/2026-12-06-design.md`; the record is `TODO/COMPLETED.md`.

## Resume here

**The goal (Tom, 2026-12-08, decisions 27 and 31): a working athd on the merged engine, a FUSE mount shared by three
nodes. The agreed (POSIX) engine is deferred until it works.** The audit of Dannan, Dagda and Macha is done
(`TODO/2026-12-08-audit.md`): nothing unbuilt blocks it at the pins, and the namespace lives in Dagda's Heads
(decision 28). The work, in order: 4a, 3d, 4b below.

- Pins: Dannan 0.14.1, Dagda 0.8.2 (on apt; last gated `check` and `release` 187 of 187, at 4a-5).
- The move to Dannan 0.15.0 with Dagda 0.9.0, then each of Dagda's post-quantum releases, happens when the
  coordinator says each is staged, gated, fixing only what each breaks. Ath has no listener yet, so Dannan 0.15.0's
  TLS policy changes no code (see Open items). Dannan 0.15.0 also drops every default clock
  (`steady_time_source()`, `system_wall_clock()`): constructors and options take a clock, options throw on nullptr,
  `Membership(self, dead_after, time, wall, known, ...)`, `Readiness` takes the wall clock first. At the repin, check
  the roots and the tests against it; athd's root builds `SteadyTimeSource` and `SystemWallClock`. The build nodes have
  OpenSSL 3.5.10 (checked 2026-12-08).
  Dannan 0.15.0's `Nodes::partition()` counts votes: a member that drained, stopped cleanly, was stood down or
  passed `silent_vote_timeout` gives up its vote, so a clean stop of one peer reads whole, not minority (`majority`
  keeps its meaning; new fields reading, voting, departed, draining). Tests expecting a minority after a peer stops
  change at the repin (Dannan's `docs/guide/membership.md`, "Votes" and "Partitions").
- Done: 3a, 3b, 3c-1 and 4a-1 to 4a-5 (the stored form, Edit and EditMutation, the merge, the engine, the
  PieceStore over Dagda's objects), 187 of 187 (`TODO/COMPLETED.md`).
- **In progress: 3d**, the FUSE adapter, in two parts. On jupiter, `check` needs `/usr/lib/llvm-19/bin` on the PATH
  for clang-format. Nothing is written yet; the shape (2026-12-10, within decisions 8, 14 and 15, not new ones):
  - 3d-1, `ath/mount/` (`ath::mount`), plain code over `fs::Filesystem`, tested with a fake reply:
    - `Mount` takes each kernel request as values plus a `std::shared_ptr<Reply>`. `Reply` is the port: error(errno),
      entry, attr, open, create, write, data, readlink, statfs, xattr_size, directory(entries, plus) answering how
      many fit, none, and on_interrupt. The real one wraps `fuse_req_t` (3d-2); the fake records.
    - Inode numbers pass through unmapped (the FUSE root is 1, as `meta::root_ino` is), generation 0.
    - Mode-bit and ACL checks: mount with `default_permissions`, so the kernel checks them (C.4); the kernel
      applies the umask (K.3, no default ACLs yet).
    - Lookup counts (N.1, N.3, L.3): entry replies raise them, excluding `.` and `..`; forget and forget_multi
      lower them. A per-inode reconcile on Mount's strand holds the inode at 0 to 1 and releases it at 0, one
      call in flight per inode. Filesystem gains hold and let_go, passing to `Metadata::hold` and `release`.
    - The errno map: `meta::Error` to errno (ENODATA is ENOATTR on macOS). Fault unavailable or timed_out: a hard
      mount waits on an injected `when_reachable` function (event-driven, no fixed retry interval) and retries;
      a mount set to fail at the deadline answers EIO (C.7, decision 8). An interrupt answers EINTR only while
      waiting to retry; an engine call already made is left to finish (C.5).
    - Requests in flight are bounded per mount; past the bound EAGAIN (C.8).
    - getxattr and listxattr answer size 0 with the length and a short buffer with ERANGE (X.4).
    - opendir checks for a directory; fsyncdir answers 0, since a namespace change commits when answered.
    - fallocate: PUNCH_HOLE with KEEP_SIZE is punch; ZERO_RANGE is punch, then extends the size without
      KEEP_SIZE; mode 0 is EOPNOTSUPP until Dagda's reservations (decision 17, a recorded gap).
    - Left to the kernel's fallback until 3c-2 exposes extents: lseek's SEEK_DATA and SEEK_HOLE, and
      copy_file_range (ENOSYS). Locks are local (no lock ops) until step 7. ioctl, poll and bmap are ENOSYS (C.10).
    - statfs adds an injected capacity function to the engine's usage (F.1).
    - **Written, not yet compiled or gated** (branch `feature/mount`): `ath/mount/{reply.h,errno.*,mount.*}`,
      Filesystem::hold and let_go, `ath/test/fakes/mount_fakes.h` (ReplyFake, ReachFake), and
      `ath/test/mount_mount_test.cpp` (24 tests). Next: claim cores, run `tools/ci.sh check` then `release`
      (target 211 of 211), fix, merge to develop, and push to origin then forge. Then 3d-2.
    - Open question for Tom (ask with AskUserQuestion): the retry policy below, recommendation as written.
    - The design (2026-12-10). Files: `ath/mount/{reply.h,errno.h,errno.cpp,
      mount.h,mount.cpp}`, `ath/test/fakes/mount_fakes.h` (ReplyFake), `ath/test/mount_mount_test.cpp`.
      - Each request is a `Pending`: reply, caller, answered and waiting flags, and a retry closure that holds
        only a weak pointer. Its destructor lowers the in-flight count, which is atomic and checked at admission.
      - Engine calls run on Mount's strand.
      - A wait for the cluster: waiting requests sit in one list, and one `when_reachable` subscription
        retries them all.
      - An interrupt takes a waiting request off the list and answers EINTR.
      - Inodes with an unsettled hold are re-reconciled on reachable.
      - Retry policy, put to Tom: reads retry on unavailable and timed_out. Changes retry on unavailable only;
        a change that timed out may have committed, so it answers EIO and logs WARN until Dannan gives an
        idempotency key. A cancelled call (the filesystem stopped) answers EIO.
      - Kernel caching: the design says caches are valid only under a delegation, and there are none yet. So the
        3d-2 adapter sets entry and attr timeouts to 0 and opens files with direct_io. The timeouts live in
        FuseReply, not in Mount.
      - Mount takes open flags as an int (O_ACCMODE, O_APPEND, O_TRUNC). fallocate comes in as an enum that the
        adapter maps from FALLOC_FL_*. forget takes no reply; the adapter answers none.
      - Filesystem gains hold(ino) and let_go(ino), forwarding to `Metadata::hold` and `release` with its session.
  - 3d-2: `ath/adapters/fuse_session.{h,cpp}`, the libfuse 3 low-level session (ops to Mount, `FuseReply`,
    `fuse_session_loop_mt`), the mount lifecycle (preflight, stale-mount removal, the guard), and a real mount
    test on a build node (needs `/dev/fuse` and libfuse3-dev there; check before 3d-2). Then macFUSE's gaps.
  - `ioc_check_test` already lets only the FUSE adapter name fuse.
- `build/remote.sh` runs the job detached on the node (setsid), writing `build/<log>.exit`, and waits on it with
  `tail --pid`, so a closed session leaves the job running; `build/remote-result.sh <ip> <log>` reads the result
  afterwards (both scripts are local, under `build/`). basemind 0.34.0 renames its tools and needs the session
  reopened; the coordinator installs it and says when.
- Then, toward the three-node volume (decision 32): 4b (athd, its config, the volume's largest piece of decision 34,
  and a systemd mount unit); a deb package built on a build node; Tom publishes it; install on the three
  volume nodes from apt, mount `/srv/ath/<volume>`, and tell the tomcully.com session (it then moves the apt
  repository there, read-only, and its uploads to `/srv/ath/<volume>/uploads`, mode 0750, under one fixed uid and
  gid below 1000 on all three nodes; it stays on Macha's mount until Ath says the volume is up). The deployment waits on Dagda's G1 and staged hold (decision 33); meanwhile the PieceStore
  adapter, 3d and athd's root are built and gated. The coordinator has given the three nodes' access (kept
  outside the repository). They are live: install only a published deb when Tom says so, pin what must not move,
  `apt-get -s` first, never restart two at once. Dagda gives no dates for G1 and the hold, only their place in
  its order, after 0.8.3 and DurableStore.
- No question to Tom is open (4a's inode numbers and tree keys are decisions 29 and 30). Tags follow decision 25;
  there is no hosted CI (decision 26).

The dependency audit (the coordinator, 2026-12-07) is done, sent and confirmed by Dannan and Dagda: the open items
below are where each stands.

The hook interfaces are agreed with Macha (`TODO/2026-12-07-hooks.md`). Steps 1 and 2 are done and pushed
(`github.com/tomdionysus/ath`).

The maintainer's cluster rulings (2026-12-07): cluster priority is Dannan, Ilmarinen, Dagda, Manannan; a minor or
patch release is tagged once its full gate passes, a major bump stays Tom's; arm64 only, no hosted CI. Membership is
Dannan's and Dagda's (2026-12-08): Ath keeps none of its own and follows Dannan's placement; a node cannot join a
running cluster before Dannan's placement with transfer (0.17.0 at the earliest), so a cluster has founding nodes.

Next, in order (each step ends in a gate):

3. **libath's interface, the data layer and the FUSE adapter** (libfuse 3 low-level API), over a metadata port with
   a fake, a `crypto::Hash` fake and a piece-cutter fake. 3a, 3b, 3c-1 done; 3c-2 (the
   read observer, hint, idle_for, extents) follows 4b. Gate: a mount on one node passes the operation table on the
   fake.
4. **The merged engine and a three-node mount.**
   - 4a, the engine: the namespace as Ath's own Dagda Heads space (`SpaceSpec`: Ath's tree codec, the merge with
     decisions 20 and 21, `Mutation::introduced` naming the pieces a commit claims), behind the metadata port, from
     Macha's tree, merge and namespace service as `macha/docs/ath-map.md` lands them in (a). Gate: Macha's tree,
     entries, service and merge cases (72) and the operation table's Part 3, on Dagda in-process.
   - 3d, the FUSE adapter (low-level API, macFUSE's gaps per operation, the errno map with ENFILE and EBADF), over
     the fake, then the engine; adoption of a moved head by tree diff, invalidating the kernel's entries.
   - 4b, athd as a node: `run_node_program` owns the Dannan node; `dagda::Node` on the same Context; three founding
     nodes; the root builds every clock (ready for 0.15.0's Suite argument). Gate: Dannan's simulation harness with
     `check_convergence` across splits and heals, Macha's multi-node convergence cases (43), and on three build
     nodes a write on one mount read from the other two. Then the deb, published by Tom, installed on the three
     volume nodes (decision 32).
   - Then Macha's suite against libath and the measured comparison with Macha.
Deferred by decision 31 until the merged-engine daemon works: steps 5, 7 and 9 (the agreed engine).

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
| Several nodes in one process, PQ TLS on the listener, plain SHA-256 behind `crypto::Hash` (0.15.0); atomic commit (`transact`, moved to 0.16.0) | Dannan | its 0.15.0 and 0.16.0 (step 3, the TLS policy, is on feature/crypto-ports, untagged); Ath pins 0.14.1 until then. Ath has no listener yet, so the repin changes no code; step 6's listener sets `listen::TlsTuning::groups` and `signature_algorithms` from `suite.tls`, accepts nothing classical without a named `crypto::Relaxation` in `tuning.classical` (each use WARNs per connection), and registers `tls.relaxations.<name>.refuse` with `supervise::add_relaxation_setting` |
| Durable acceptor store (`dagda::agree::DurableStore`, one per agreement space: group commit, a per-name index in memory, segments compacted by live records, delta chains folded at 64 links or 1 MiB, whole values up to 16 MiB) | Dagda | its 0.11.0, the first minor after the v20 cut (confirmed); Ath moves its pin after step 3's gate |
| Sanitized -dev packages (`lib{dannan,dagda}-{asan,tsan}-dev` under `/opt/{dannan,dagda}/{asan,tsan}`); meanwhile a node may source-build the pinned tags into those prefixes, as the coordinator ruled, and the CI sanitizer jobs stay off | Dannan, Dagda | Dannan's in its 0.16.0; Dagda's with its first release on Dannan 0.16.0, same names and prefixes (Dagda sends the names when on apt). Dannan's OpenSSL floor is now 3.5 (breaking, from crypto-ports): the nodes must have it before Ath moves to that Dannan |
| A staged hold: an object held from write to the commit that names it, durable, per session, bounded, expiring with a dead writer (decision 24); a plain claim does not fit today | Dagda | its Next item 2, after the register-space collector study (0.8.1); the shape goes to Ath, Aonbharr, Ilmarinen, then the maintainer; likely keyed by a Dagda lease the session holds. Ath's StagePins signature is in Dagda's plan; Ath builds against `fs::StagePins` with a fake |
| Provider head and claim clock for a domain per filesystem | Dagda | its plan's item 8, after 0.9.0, the v20 cut and node retirement (not in 0.8.0); Dagda sends the port shape first |
| Space reservations for `fallocate` (decision 17) | Dagda | queued after its 0.9.0 work; shape to Tom, then Ath. Ath's terms: bound to the file, survives restarts, all or nothing across the full set |
| Extent cutting in G1 (large objects) | Dagda | its plan's item 7 (Aonbharr's asks, after 0.11.0), the design to the maintainer first; Ath cuts through a port with a fake meanwhile |
| Heads converge up to about 120 s late after a split heals | Dagda | its 0.8.3 (`feature/heal-convergence`), alone; Ath moves to it when staged, before 4b's gate |
| One domain per node (`domain_v1`), so a domain per filesystem (decision 7) waits; until then Ath registers no provider and Dagda frees nothing Ath writes (a leak, never a loss) | Dagda | its catalogue and item 8 |
| A cluster of one never answers a read not_found (a lone node asks no peer, so an absent object ends try_later, which `ObjectPieceStore` maps to unavailable); a defect, Dagda confirms: not_found when the agreed roster holds only this node, never when peers are down, unreachable or undiscovered, a restart included. Until then unavailable means try again, never gone | Dagda | the first patch after 0.8.3 (with DurableStore's release, or alone); Ath's test proves not_found on two nodes and adds the one-node case at that repin |
| macFUSE's low-level API gaps per operation | Ath | step 3d |
| The namespace rules not yet in `meta::Namespace`: relatime (T.6), ACL evaluation (K.3, X.6), rmdir of a mount point (K.10's EBUSY, the mount's) | Ath | 3c and 3d |
| Shard split size and spread; inline bound, maximum piece size, compaction threshold; session period and margin; the errno at a deadline and on a minority side | Ath | measurement |

## Decisions

All Tom's: 1 to 15 on 2026-12-06, 16 to 24 on 2026-12-07, 25 to 31 on 2026-12-08.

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
28. The merged engine's namespace is a Dagda Heads space of Ath's own (its codec and merge), not a rebuild of Macha's
    replica (sealed head and history files, its routes and repair). Reason: the stack's rules (persisted state lives
    in Dagda; no code twice), and Dagda's Heads is already the port of Macha's replica, with push on every head move.
    The design's 4.11 says as much; recorded from the audit (2026-12-08).
29. The merged engine's inode number is a 16-bit node prefix above that node's own 48-bit counter. The head records
    each node's prefix and counter; founding nodes take prefixes 1 to N in NodeId order at founding, and a node
    joining later takes the next prefix once, through Dannan's agreement, before it creates anything. A merge joins
    the counters by max. Reason: C.2 and M.18 need numbers unique on every side of a split with no coordination,
    and neither Dannan nor Dagda gives a node a small number; a hash of the identity can collide, and a collision
    cannot be renumbered (Tom, 2026-12-08).
30. The merged engine's tree is keyed by identity, not by path: one record per file keyed by its inode number,
    holding its attributes, its parent and name with the name's dot, and its content dot, beside a name index keyed
    by (parent, name). The merge settles each file's content and name, then name clashes (M.7, M.11), removed
    parents (M.10) and cycles (M.11a). Reason: a rename changes one record and two index keys whatever lies beneath
    it, where a path key rewrites every descendant; the port is Ino-keyed; M.9 holds by construction. Macha's cases
    are ported to this shape with their outcomes unchanged (Tom, 2026-12-08). Within it (4a-1, not a new
    decision): a listing index keyed by (parent, ino) beside the name index, so a readdir cookie is the inode plus 2
    and a listing resumes past it whatever is unlinked meanwhile (L.1 to L.3); and a conflict is its own entry under
    the alternative's inode, kind and dot, holding the alternative whole so its pieces stay referenced (M.13).
31. The first deliverable is a working athd on the merged engine: 4a, 3d and 4b, ending in a FUSE mount shared by
    three nodes. The agreed (POSIX) engine and what only it needs (steps 5, 7 and 9) are deferred until that daemon
    works; nothing on the path waits for them (Tom, 2026-12-08).
32. The volume is installed on the three volume nodes of the online cluster, not on the build nodes, and every node of the
    cluster mounts it at `/srv/ath/<volume>`, root-owned 0755/0644, mounted by athd with allow_other (Tom,
    2026-12-08). The apt repository and the stack's other shared state move onto it from Macha's mount, where they
    sit only for now (Tom, 2026-12-10); no node's sources.list points at the mount, so installing Ath never needs
    Ath. Nothing is built on those nodes: Ath is built and gated on the build nodes into a deb package, Tom publishes
    it to the apt repository, and the nodes install it from there (Tom, 2026-12-08). The tomcully.com session is
    told when the volume is mounted on all three, with the name of athd's mount unit.
33. The deployed athd puts no file data into Dagda before two things land: Dagda's extent cutting for large objects
    (G1), and its staged hold (Next item 2). Ath writes no cutting rule and no hold of its own; until then it builds
    against `fs::Cutter` and `fs::StagePins` with fakes (decisions 2 and 24 upheld; Tom, 2026-12-10). The deployment
    waits on both, asked of Dagda through the coordinator. Owners are numeric uid and gid with no name mapping, so a
    service user writing to the volume has one fixed id on every node (told to the tomcully.com session).
34. A volume can use a smaller extent size than Dagda's default of 16 MiB: a 16 MiB transfer is not workable over an
    unreliable network (Tom, 2026-12-10). The largest piece is a volume setting in athd's config, carried to the
    cutter and to Dagda's store, and no write or transfer of the volume moves a unit larger than it. Dagda's
    `DistributedStoreOptions::extent_size` is one figure per node today. Asked of Dagda through the coordinator: is
    a smaller size per node supported and gated, must every node of a cluster agree on it, and does G1 cut to the
    configured size? Ath adds no cutting rule of its own (decision 33). The default for the first volume is a
    measured choice, at most Macha's 4 MiB pieces.
