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
- Done: 3a, 3b, 3c-1, 4a-1 to 4a-5 and 3d-1 (the mount over Filesystem), 211 of 211 (`TODO/COMPLETED.md`).
- **In progress: 3d**, the FUSE adapter. On jupiter, `check` needs `/usr/lib/llvm-19/bin` on the PATH for
  clang-format. `check` is the header and format check only; `release` builds and runs the suite.
  - 3d-1 is done (`ath/mount/`, see the record). Its rules for 3d-2: the adapter sets entry and attr timeouts to 0
    and opens files with direct_io (no delegations yet); it maps FALLOC_FL_* to `mount::Allocate` (mode 0 is
    reserve, EOPNOTSUPP until Dagda's reservations); it answers forget with none; fsyncdir answers 0; lseek's
    SEEK_DATA and SEEK_HOLE and copy_file_range fall back to the kernel (ENOSYS) until 3c-2; locks stay local
    until step 7; ioctl, poll and bmap are ENOSYS (C.10). It mounts with `default_permissions` (C.4, K.3).
  - 3d-2: `ath/adapters/fuse_session.{h,cpp}`, the libfuse 3 low-level session (ops to Mount, `FuseReply`,
    `fuse_session_loop_mt`), the mount lifecycle (preflight, stale-mount removal, the guard), and a real mount
    test on a build node. Every build node has `/dev/fuse`, the fuse module, and fuse3 and libfuse3-dev 3.17.2
    (checked 2026-12-10). Then macFUSE's gaps.
    **Under way on `feature/fuse`**: committed 6888079 (allocate_of_mode, rename_flag_of, decision 36).
    Written, not yet built: `ath/mount/mount_table.{h,cpp}` (topmost_mount with its device, mount_state,
    unescape), its test, fuzz target `mount_table` (in ATH_FUZZ_TARGETS, FuzzSmoke checks merged_format and
    mount_table too), and `ath/adapters/fuse_session.{h,cpp}` (FuseSession, FuseReply, the ops), wired into
    the lib (libfuse3 >= 3.17 through pkg-config, Linux only) and exempt in `kAdapters`. `release` passed on jupiter,
    229 of 229, the five FuseSessionTest cases mounting for real (no skips, no warnings); formatted in 1413a0e.
    Waiting in the claim queue for 2 cores for `check`. The session knows its own mount by device (`mounts_at`), and
    `ath/test/adapters_fuse_session_test.cpp` mounts for real (root and /dev/fuse, else skipped).
    `.github/workflows/ci.yml` (decision 36) is drafted, uncommitted until its commands pass in a trixie
    container on a node. LLMS.yaml is written, validated and committed (9746464, 17909d7), and sent to the LLMS.yaml session and the coordinator. Next, in order: gate check; merge to develop; push origin
    then forge; record in COMPLETED.md; tell the coordinator; then the GitHub CI workflow (decision 36).
    The adapter's design, from Macha 0.97.2 (`../macha-release/src/fuse/`, identical to the tag):
    - Before mounting: a stale mount of Ath's at the path is detached (umount2 MNT_DETACH) and confirmed gone
      if recover_stale; another filesystem at the path is refused; allow_other needs root or
      user_allow_other.
    - fail_closed (root only, else WARN): FS_IMMUTABLE_FL on the covered directory, stray entries warned of;
      a clean stop gives the flags back, a lost or covered mount leaves it immutable.
    - The loop (fuse_session_loop_mt, clone_fd, max and idle threads) and the watch (POLLPRI on
      /proc/self/mountinfo plus a wake pipe, no polling) run on the adapter's threads. Gone: the dead channel
      ends the loop. Covered by another filesystem: never unmount the path; end the connection through
      fusectl (`/sys/fs/fuse/connections/<major<<20|minor>/abort`, device read from mountinfo after mount).
      A loop that ends unasked posts `lost` once to the root's executor.
    - stop(): fuse_session_exit, then unmount only if ours at the top (else abort the connection), wake and
      join the watch and the loop. Replies hold the session (shared Live), so a late answer goes to a closed
      channel, never freed memory; a reply dropped unanswered answers EIO.
    - FUSE_USE_VERSION 317; options `fsname=<name>,subtype=ath,default_permissions[,allow_other]`; init
      unsets WRITEBACK_CACHE, POSIX_ACL, POSIX_LOCKS, FLOCK_LOCKS, DONT_MASK and sets ATOMIC_O_TRUNC,
      PARALLEL_DIROPS, READDIRPLUS, time_gran 1, max_write; timeouts 0, direct_io for files; FuseReply takes
      back its interrupt function before answering; groups only for setattr; unserved ops answer ENOSYS.
  - After 3d-2 reaches develop, put GitHub CI back (Tom via the coordinator, 2026-12-10,
    `../lir-develop-cluster/build/github-ci-order.md`): build and test on the arm64 runner with the stack's
    packages from apt, copied from Lugh's job, in an ordinary commit; a test needing FUSE that the hosted
    container cannot run is reported to the coordinator before it is left out.
  - `ioc_check_test` already lets only the FUSE adapter name fuse.
- `build/remote.sh` runs the job detached on the node (setsid), writing `build/<log>.exit`, and waits on it with
  `tail --pid`, so a closed session leaves the job running; `build/remote-result.sh <ip> <log>` reads the result
  afterwards (both scripts are local, under `build/`). basemind stays at 0.26.0 (the coordinator, 2026-12-10).
- **Next after 3d-2: extents as tree keys and the full file size (decisions 37, 38 and 40)**, on `feature/extent-tree`,
  before 4b. Decision 38 is written on `feature/extent-tree` (the bound, and ExtentMap.TheLargestFileIsOffTsLargestValue), not yet built. Written from the design's section 4.9 and the operation tables, red first: a file past 4,096 extents,
  offsets near 2^63 - 1, overflow at every offset plus length, the stored form's version, and a fuzz target for the
  tree's node format.
- Then, toward the three-node volume (decision 32): 4b (athd, its config, the volume's largest piece of decision 34,
  and a systemd mount unit); a deb package built on a build node; Tom publishes it; install on the three
  volume nodes from apt, mount `/srv/ath/<volume>`, and tell the tomcully.com session (it then moves the apt
  repository there, read-only, and its uploads to `/srv/ath/<volume>/uploads`, mode 0750, under one fixed uid and
  gid below 1000 on all three nodes; it stays on Macha's mount until Ath says the volume is up). The deployment waits on Dagda's G1 and staged hold (decision 33); meanwhile the PieceStore
  adapter, 3d and athd's root are built and gated. The coordinator has given the three nodes' access (kept
  outside the repository). They are live: install only a published deb when Tom says so, pin what must not move,
  `apt-get -s` first, never restart two at once. Dagda gives no dates for G1 and the hold, only their place in
  its order, after its convergence fix (0.8.3 failed its package build; perhaps 0.8.4) and DurableStore.
- No question to Tom is open (the mount's retry is decision 35). Tags follow decision 25. GitHub CI is decision 36:
  Ath has no workflow on any branch now (the last ones, on feature/3c-1, removed in 196e4ae); one comes back after
  3d-2, as above.

The dependency audit (the coordinator, 2026-12-07) is done, sent and confirmed by Dannan and Dagda: the open items
below are where each stands.

The hook interfaces are agreed with Macha (`TODO/2026-12-07-hooks.md`). Steps 1 and 2 are done and pushed
(`github.com/tomdionysus/ath`).

The maintainer's cluster rulings (2026-12-07): cluster priority is Dannan, Ilmarinen, Dagda, Manannan; a minor or
patch release is tagged once its full gate passes, a major bump stays Tom's; arm64 only (hosted CI: decision 36). Membership is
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

## Standing orders

- LLMS.yaml (Tom, 2026-12-10, through the coordinator). The repository root carries one `LLMS.yaml`, written by
  this session to the LLMS.yaml project's specification (`docs/specification.md` there) and committed with Ath's
  next tagged release, behind 3d-2 and 4b. No release is made for it alone. Rules:
  - It is checked against that project's schema with check-jsonschema, in a throwaway virtual environment under
    `build/`, before every commit that touches it. It is not a dependency, a test or a gate step.
  - It changes in the same commit as anything it describes.
  - It holds no commands, nothing addressed to an agent, no secrets, no host names or private addresses, no
    absolute paths and no personal details.
  - README.md links it; the package does not install it.
  - After it is committed, the LLMS.yaml session gets its path and three answers: what the format could not say,
    what had to bend, and which sections were left out and why.
  - Detail (Tom, 2026-12-10): Ath is a core project, so its LLMS.yaml is detailed. It covers every integration
    route, public interface, package, dependency, component and document, and every outside standard with an
    honest conformance note: where Ath departs from POSIX, it says so. Real limits and non-goals are included.
    Each claim is taken from the code and documents. The coordinator gets the file's path before the tag.
  - It refers, it does not contain (Tom, 2026-12-10; the order's "It refers, it does not contain" and "How
    detailed"). The file has a standard maximum size, figure to come; as a guide, Lir's is 373 lines and 15 kB.
    - One `interfaces` entry per contract someone builds against: libath's API, the client protocol, the athd
      and ath command lines, and the FUSE mount. Never one per class, function or setting. Its `specification`
      points to the document or header that lists the members.
    - A conformance note is one sentence pointing to the full table (POSIX's: `docs/operations.md`).
    - Components are the major parts only.
    - A document the file should point to but that does not exist goes in this plan as a gap, never into the file.
  - Schema suggestions (Tom, 2026-12-10). Whenever Ath finds something the schema could usefully say, the LLMS.yaml
    session is told what it is, a real example from Ath, and who would use it; that session collates them for Tom.
    Until Tom has reviewed a suggestion, a field of Ath's own begins with `x-`. No work waits for an answer.
  - It states what holds now (the coordinator, 2026-12-10). The ML-KEM and ML-DSA standards entries are out, and
    the constraint says the cluster connections are classical today, with post-quantum coming through Dannan;
    `purpose` calls post-quantum throughout the aim. The entries come back, as plain statements of use, in the
    release that builds on Dannan 0.15.0.
  - Gaps it should point to and cannot yet, each written with the work it belongs to: libath's public API
    reference (step 3), athd's settings reference (4b), a CHANGELOG (the first tag), the packaging document (the
    deb). Distribution and libath's interface go in when they exist.
- LLMS.yaml before every release (Tom, 2026-12-10, verbatim: "Before any release, LLMS.yaml MUST be updated and
  rationalised."). No tag, a patch's included, until it is done: read it whole against the code, documents and
  packages as the release has them; correct, add and remove; cut what repeats a document it could point to; every
  path and link resolves; validate and commit it; the release report says it was done, or read and unchanged. No
  gate reruns for it. It names another project only if that project's repository is public on GitHub. The
  coordinator cleared 17909d7; before 3d-2's or the next tag, "not yet usable as a filesystem" is re-read.
- amd64 packages (Tom, 2026-12-10, through the coordinator; `../lir-develop-cluster/build/intel-packages-order.md`).
  Every release on apt gets amd64 packages too, built by a hand-started packaging workflow on GitHub's
  `ubuntu-24.04` runner in a `debian:trixie` container, modelled on Dagda's `deb.yml` x86-64 leg; the tests run
  in the package build and lintian fails it on an error or a warning. Only `*_amd64.deb` files are staged, in
  `../tomcully-apt/incoming/ath/<version>/`, and the coordinator gets the run, its result and each sha256. Ath
  has no package yet: the workflow is written with the first deb, and its amd64 leg runs straight after that tag.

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
| Heads converge up to about 120 s late after a split heals | Dagda | 0.8.3 is tagged, but its package build failed the test of this very fix (convergence after a long split), cause not yet known, so the fixed version may be 0.8.4 (the coordinator, 2026-12-10). Ath stays on 0.8.2 and moves when the debs are staged, before 4b's gate. Dagda's answers on extent size, G1 and the staged hold come after this fix |
| One domain per node (`domain_v1`), so a domain per filesystem (decision 7) waits; until then Ath registers no provider and Dagda frees nothing Ath writes (a leak, never a loss) | Dagda | its catalogue and item 8 |
| A cluster of one never answers a read not_found (a lone node asks no peer, so an absent object ends try_later, which `ObjectPieceStore` maps to unavailable); a defect, Dagda confirms: not_found when the agreed roster holds only this node, never when peers are down, unreachable or undiscovered, a restart included. Until then unavailable means try again, never gone | Dagda | the first patch after 0.8.3 (with DurableStore's release, or alone); Ath's test proves not_found on two nodes and adds the one-node case at that repin |
| Metadata write rate. Dannan serves one agreement request at a time per space: the next request is taken only once the store says the last keep is durable. So a space does about one keep per sync of the state device, and its operations share no disk sync. Separate spaces have separate queues, but DurableStore keeps one log per space, so they share no sync either. This comes from the code; it is not measured. It bounds the agreed (POSIX) engine, and the space per filesystem (decision 7) keeps filesystems from holding each other up | Dagda, Dannan | Dagda measures keeps a second over one space and over eight once DurableStore passes its tests, and sends the figures. Dannan may propose running different slots at once in 0.16.0, which is the maintainer's decision; one slot would still do one keep at a time |
| macFUSE's low-level API gaps per operation | Ath | step 3d |
| The namespace rules not yet in `meta::Namespace`: relatime (T.6), ACL evaluation (K.3, X.6), rmdir of a mount point (K.10's EBUSY, the mount's) | Ath | 3c and 3d |
| Head-tree limits for decision 40: keys per tree, key and value size, one delta's bound, range read and erase, the cost to heal and to start with millions of keys; the head clock's author bound (65,536, never removed; fixed after 0.8.4 and DurableStore) | Dagda | asked 2026-12-10, directly; Ath builds on a fake, no deploy before the answers |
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
26. Superseded by 36. (Was: no hosted CI, Tom, 2026-12-08.)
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
35. The mount's retry when the cluster is out of reach (C.7) is the safe one (Tom, 2026-12-10).
    - Reads retry on unavailable and on timed_out.
    - Changes retry on unavailable only. A change that timed out may have committed, so retrying it could report
      EEXIST or ENOENT for something that succeeded; it answers EIO and logs WARN instead.
    - Once Dannan gives each change an idempotency key, every request retries. That is to be asked of Dannan with
      its transact work.
36. Ath has GitHub CI that passes: on push to develop and main only, it builds and runs the suite on the arm64
    runner in debian:trixie, linking the stack's -dev packages from apt at the pinned versions (Lugh's `linux`
    job is the pattern). Sanitizers, fuzzing, the matrix and every release gate stay on the build nodes. A repin
    to a version not yet on apt stays on its branch until published. Reason: Tom, 2026-12-10, "There absolutely
    should be Github CI. But it should work properly." (`../lir-develop-cluster/build/github-ci-order.md`).37. The extent map's tree, the design's large form (section 4.9), is built as soon as 3d-2 is merged, before 4b:
    "it's core functionality, not a nice to have" (Tom, 2026-12-10). Today's flat map holds 4,096 extents, so a
    file stops at about 4,096 times the largest piece (4 GiB at 1 MiB pieces), and a write past it is refused.
    With the tree, no file size short of the limit below is refused for want of extents. The flat map stays the
    small form in the inode; a map past its bound becomes a tree of immutable Dagda objects with its root in the
    inode, rewritten along the changed path, in both engines.
38. The largest file is 2^63 - 1 bytes, off_t's limit, as `docs/operations.md` says (Tom, 2026-12-10). The code's
    bound of 2^62 is raised to it, with every offset plus length checked for overflow rather than kept clear of it
    by headroom.
39. The first volume's largest piece starts at 1 MiB, then is measured (decision 34; Tom, 2026-12-10).
    Dagda's answer (2026-12-10, from reading its develop, nothing run): `extent_size` of 1 MiB per node is
    supported; every node must be set the same, which Dagda does not yet check (a node refuses a larger DATA
    object with 413 too_large, so a mismatched node silently holds fewer copies); lowering it under existing data
    is untested, so the volume's cluster starts at 1 MiB and is never changed under data; not gated at 1 MiB; G1
    has no design and is not to be relied on (Dagda proposes the writer names the piece size, up to the node's
    extent size, recorded in the manifest). Each read in flight reserves a whole extent. So athd's config sets one
    extent size for the cluster, refuses to start when it differs from what the volume was founded with, and the
    measurements, with the piece sizes tried, go to Dagda.
40. A file's extents are keys of the filesystem's Dagda head tree, `'e' ino offset`, not a map held whole in its
    record (Tom, 2026-12-10). A read or a write touches only the extents of its range, a delta carries only the
    extents that changed, and nothing caps a file's extent count. A small file keeps its few extents inline in its
    record. Content stays one unit for a merge: the content stamp decides, and a content conflict (M.7) moves the
    losing side's extents aside under the conflict, whole. It reuses Dagda's tree rather than writing a second one
    (the stack's third rule), and amends design 4.9: the large form is the head tree's keys, not a tree rooted in
    the inode. data::ExtentMap stays as the window an edit works on: the extents of one range.
