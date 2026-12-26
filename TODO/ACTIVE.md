# Ath - Active Plan

The design is `TODO/2026-12-06-design.md`; the record is `TODO/COMPLETED.md`.

## Resume here

STOOD DOWN (Tom, 2026-12-26, relayed by LDC): nothing runs, no cores held, no wait in the queue. Start nothing until LDC says work
starts again. All work is committed and on GitHub; three branches are NOT YET COMPILED and none of their tests has run. Then, in order:
  1. Claim two cores and run, each in the background, mending as each ends and carrying mends up the stack: `founding.zsh`
     (`feature/client-founding`, 6da55e3), `served.zsh` (`feature/bounded-wait`, 35681e3), `answers.zsh` (`feature/answers`, d0f671f), all
     `zsh build/conform/<name> <ip> 2`. First copy `build/wt-served/build/remote.sh` to `build/wt-answers/build/`.
  2. Piece 6 on ports: the lease and write-back of decision 115; then piece 3.
  Waiting, through LDC: Dagda on a writer's end (decision 119), on a former member's open space, on the spread by id, and on a read
  with no copy in reach; the 4g line's release of Dannan and Dagda; the forge mended, then one push of each branch.

History rewritten (Tom, 2026-12-14): every commit's author and committer is Tom Cully <mail@tomcully.com>, the
repository's git identity is set to it, and develop was force-pushed with lease to origin and the forge (now
4fb3729). Every tree is unchanged, but each commit hash written in TODO/ before then is now stale. The old history is
in `build/pre-email-rewrite.bundle`; run `git log --format=%B` there to match a commit by its message.

**The goal (decisions 27, 31, 32): a working athd on the merged engine, one FUSE volume mounted by three nodes.
The agreed (POSIX) engine is deferred until it works.** Pins: Dannan 0.14.2, Dagda 0.8.5 (never 0.8.4). Done: 3a, 3b, 3c-1,
4a-1 to 4a-5, 3d-1, 3d-2, GitHub CI (decision 36), extents as tree keys (`TODO/COMPLETED.md`).

In progress: 4b (item 4 below), on `feature/athd-node` (local, not pushed until the three-node gate). Steps 7a and
8 (a) to (e) done (decisions 50 to 52), the merge paths forced and M.3 mended (decisions 54, 55), the unit after time
sync (56), pins at Dannan 0.14.2 and Dagda 0.8.5 (57a): `release` 322 of 322 (`TODO/COMPLETED.md`).

The capability work for 0.1.0 (decisions 60 to 63, `TODO/2026-12-13-posix-audit.md`) is done up to the locks below
(`TODO/COMPLETED.md`). `feature/dagda-0.9` (local, not pushed) carries what needs Dagda 0.9.0, built and tested in the
private prefix on neptune; `release` cannot run there, nor the branch be merged, until Dagda tags 0.9.0.

Tests (Tom, 2026-12-24): no code mutants, and no brute-force development or testing of any kind. A rule is proved by a
forced test, seen red before its code and green after; the gate is `check` and `release`, the suite once.

Done on `feature/dagda-0.9` and accepted by LDC (`TODO/COMPLETED.md`): POSIX ACLs (decision 102), the stored atime (103),
write-back by age (105), a walk begun when the collector is full (106), relatime (107), rmdir of a mount point (no code:
Linux refuses it itself), `lseek`'s data and holes (108).

Baseline on `feature/dagda-0.9`: 1096 of 1096 on jupiter, `check` clean.

IN PROGRESS: conforming to the cluster design, draft 4g (Tom, 2026-12-26, relayed by LDC; decision 109). The pieces, their
order and what Ath needs from Dannan and Dagda are in `TODO/2026-12-26-cluster-conform.md`. Questions go to LDC.
  Piece 1, volume identity and the acts `create` and `end`: done on `feature/cluster-conform` (worktree `build/wt-conform`), pushed;
  1125 of 1125 (`TODO/COMPLETED.md`). Left of it: `keep`, with piece 7; the adapter to Dannan's operator route, once Dannan has built it (decision 113).
  Piece 2 is worked out in the conforming paper's end, 2a to 2e. 2a, 2b and 2e's door: done on `feature/client-identity` (worktree
  `build/wt-hello`), pushed; 1127 of 1127 (`TODO/COMPLETED.md`). The rest of 2e, the list of
  volumes served and the `Founder`: written (9b5ceff), in the same run as 2c and 2d below.
  2c and 2d: worktree `build/wt-founding`, branch `feature/client-founding`, off that branch, pushed, NOT YET COMPILED. 2c is
  written with its tests (to 094c363): the welcome, `RemoteSession`, `RemoteVolume`, `RemoteLocks`, `Filesystem`, `Mount`, and all of them
  wired as a root would in `client_filesystem_test.cpp`. Next, in order: one run on a node, `zsh build/conform/founding.zsh <ip> 2` (red with the
  forms in `build/conform/3/broken/`, green, the suite once, `check`; a claim is waited for); its count in `TODO/COMPLETED.md`;
  tell LDC. Of 2d, `OpenSessions::founded` (5ff1222) and `lock::RegisterLocks::founded` are written with their tests and are in the
  same run; the other classes a node keeps are settled in the paper and need nothing. Left of 2d: the engine's part, which waits for
  Dagda's answer, asked through LDC, on what an open space does when a former member joins and its store is rebound (on a node going
  on the spaces, heads and inode numbers are kept, so nothing is in question there). Piece 4a, a mount's wait bounded (C.7), is
  written on the same branch, not compiled, and proved by the same run. In hand: piece 4b, the write levels
  (decision 117; the paper's end), in worktree `build/wt-served`, branch `feature/bounded-wait`, pushed and NOT COMPILED. Written:
  M.4, M.31 and D.7, `PieceStore::spread` in all its stores, `Filesystem`'s part, the `Spread` message with `Session` and
  `RemotePieces`, `ObjectPieceStore::put` at one node, and the forced tests of each. Next: its own run,
  after the founding one, `zsh build/conform/served.zsh <ip> 2` (red with the forms in `build/conform/4/broken/`). `ObjectPieceStore::spread`
  answers `unavailable` until Dagda's answer, asked through LDC (a wait for an object's spread by its id), so with the default
  level every `fsync` on the real store fails until then: the branch is not merged before it.
  After it: piece 5, the answers (decision 118; the paper's end). Points 1 and 2 are written with their tests on `feature/answers`
  (`build/wt-answers`, d0f671f, off `feature/bounded-wait`), pushed, not compiled; its run is `build/conform/answers.zsh <ip> <jobs>`,
  after `served.zsh`. The adapters' part waits for the Dannan repin. Asked through LDC: whether Dagda's read waits for a copy to come
  within reach. Piece 6: the fence nobody can cover is worked out (decision 119; the
  paper's end), and waits for Dagda to tell a writer's end. Next on ports: the lease and write-back of decision 115, then piece 3.
  Forge refuses pushes (its store is full): GitHub is the copy until LDC says it is mended, then one push of each branch.
  Draft 4g pass 11, entries 132 to 134: answered, no objection.
  Decided in it, reasons in the paper: old handles and old inodes fail (EIO, ESTALE) and are never tried in the new founding.
  Locks when a set loses state: a fault found by reading, 2026-12-26; the mend is planned in the conforming paper's piece 6 and
  decision 115, nothing built. It uses `lease_wait_left` and `slot_of`, which Dannan is adding; LDC has put Ath's two readings to
  Dannan, to be corrected if wrong. HOLD from Dannan: no change over several keys or several sets; Ath uses none.
  Hosts ship once, on contract 2: Dannan's and Dagda's 4g line replaces 0.16.0 and 0.9.0 as releases (Tom, 2026-12-26,
  relayed by LDC). Where this plan waits for either tag, read: for the 4g line's release. Dagda's and Tom's other answers of
  that day are in the conforming paper, "Answered".

Behind it: the rest of 3c-2, ordered by LDC (2026-12-25), each piece red first, in this order:
  a. `lseek`: done (`TODO/COMPLETED.md`).
  b. `copy_file_range` on extents (D.11; the design's lines on shared pieces). Nothing written yet. Shape to work from:
     one new `meta::Metadata` operation, one commit, which reads the source's extents and lays the same pieces in the
     destination's range (a hole becomes a hole). A piece lives while any extent names it, so sharing needs no count.
     To settle in it: both files' buffered bytes committed first; a bound on the extents of one commit, answered as a
     short copy; and a request sent again, which must not go over later writes, as `write`'s `first_sent` guards.
  c. The read observer, the hint and `idle_for`: the background part on the port there is now, its shares wired at the
     Dannan 0.16.0 repin (decision 104). `idle_for` may only speed work up. Read-ahead is not background work.
After a, before b: two forced tests in `adapters_client_tls_test.cpp` (LDC's P0 check, 2026-12-25): a peer that does
X25519MLKEM768 but holds a classical certificate, as the server (refused) and as the client (handed up with none, so the
door turns it away). For the root: give both ends the Suite's own `tls` algorithms, and refuse at start a store node's or
client's certificate that is not ML-DSA. Ath makes no outgoing HTTPS call, so Dannan's `ClientTrust` is not needed.
Waiting: Dagda (the heads mend, then the 0.9.0 tag; LDC tells), Dannan (the 0.16.0 tag), and the calls listed in the
conforming paper, whose headers are declared. No `athd` is installed before contract 2 (LDC, 2026-12-26).

Next, in order:
  1. Fencing locks (M.16, decision 61), then cluster-wide `O_EXCL` and `RENAME_NOREPLACE` as a mount option (M.15).
     Each red first, `docs/operations.md` first, LLMS.yaml brought current with it.
     Fencing locks: the rule (M.16), the form (decision 73) and steps a to f are done: `ath/lock/`,
     `fs::Filesystem` over it (decision 74), the mount and its FUSE session, and the real adapters.
     f. The adapters are done: `ath/adapters/agreed_lock_registers`, `ath/adapters/head_fence` and the stored forms in
        `ath/lock/register_form`, `release` 538 of 538 (`TODO/COMPLETED.md`). What is left is the root's (step 3): it
        serves the registers' space and hands its `on_committed` notices to `AgreedLockRegisters`; it gives `HeadFence`
        an executor of its own of two threads, joined before the fence goes.
        The registers' space needs acceptors that keep their votes across a restart, as 7b's does: on Dannan's
        MemoryStore two nodes restarted could forget a lock or its fence. So the root serves locks across nodes only
        with Dagda's DurableStore (Dagda 0.9.0); until then a mount's locks stay local to it.
        The pinned Dannan and Dagda sources are on mars in `/home/tom/ath/ref`.
     FAULT, found 2026-12-25 by reading, confirmed by Dagda from its code, no forced case run yet: a node with
     several heads can go back to an older one after a lock was granted, so M.16 does not hold there, nor do plain
     reads only go forward. Two paths: `own_head`'s tie by hash, and a commit accepted beside a head that came from its
     parent. Dagda confirmed it and mends both
     paths in 0.9.0, before the tag (the coordinator's ruling, 2026-12-25); the coordinator tells when it lands. Its promise will be for
     as long as the process runs, except a head set aside, a recovery or a restored copy. To do here once the
     contract is written: what becomes of the locks held on a node when one of those three happens. Ath makes no
     stopgap, and serves no lock across nodes before the mend.
     Collection of the registers, before 0.1.0: BUILT (parts a and b, 1030 of 1030; decision 101,
     `TODO/2026-12-25-register-collection.md`, `TODO/COMPLETED.md`). Left to the root: make one `lock::Collector`, give
     its `released` to each `RegisterLocks` and its `collect` to one `lock::Walk` over `adapters::StoredLockNames` on
     the registers' DurableStore; begin the walk at start and after a member is retired. Stop the locks, then the walk,
     then the collector, and the store's completion executor before the store goes.
     Dannan's conditional forget is on its develop, 8b5d8d77 (2026-12-26), and ships in 0.16.0 on contract 2:
     `agree::Registers::forget_if_absent(Name, deadline, executor, done)` (and `RegisterOp::forget_if_absent`). It
     deletes the name only when it holds no value; otherwise `committed` is false, `declined` true and `values[0]` what
     stands. The collector's use: the clear, then this; a decline means a table is in use again, and stays.
     Until the 0.16.0 tag, clear a table and do not forget it. The private prefix (01acfe945) does not have it: the
     collector's change is built on a feature branch once the prefix is moved, and merged after the tag.
     LLMS.yaml says locks are local today: change it when they are not.
     Cluster-wide `O_EXCL` and `RENAME_NOREPLACE` (M.15, decision 76): done, `release` 568 of 568 (`TODO/COMPLETED.md`),
     as `mount::Options::cluster_exclusive`, off by default. Left is the root's: it reads the option from the
     settings, and refuses it until the locks' registers are served (Dagda's DurableStore). Name registers are
     collected with the files'.
  Five-point audit (Tom's order, relayed by the coordinator, 2026-12-24: any number of nodes, nodes come and go, each
     adds redundancy and capacity, no node and no permanent role special). Done and accepted by the coordinator, who
     takes A, D and E to Tom in one round and sequences every fix. Released to Ath: the founders setting (1a, done),
     E's first two steps (1b) and F (done). In order:
     C. A joiner is read-only until the root serves the claims' space and hands the engine 7b's `AgreedPrefixClaim`:
        the adapter is done, the wiring is step 3's. In 0.1.0.
     F. The fence's fixed majority: done, on `feature/dagda-0.9` (below).
     B. No locks on four nodes or more before the 0.9.0 pin (decision 75).
     D. No retire or drain. Dagda has no drain call and no safe-to-remove signal, and a node's claims do not move
        (Dagda's reading of its code, 0.8.5 and develop alike). After Admission's roster removal and claims transfer,
        which no release plans yet. A dead node's copies are rebuilt at once where another live node can take them.
     A. Two nodes, one down: a `replicated` write seeks two copies and is refused (Dagda's reading; not run). Tom's
        choice of promise: refuse, or accept on one disk and owe the second copy.
     E. `Policy::every_node()` keeps all metadata on every node. Tom's clarification (relayed): full replication is
        valid for small data; what grows must spread. Ath proposed a choice per volume. Waits on Dagda's holders, on
        placement with transfer (Dannan 0.17.0).
     Dannan 0.16.0 repin (LDC's notice, 2026-12-25; nothing to do before its tag): `contract::Schedule` returns a
        `contract::Cancel`, a `std::function<void()>`, and `Agreement::Schedule`, `NodeConfig::schedule`,
        `WorkerPoolConfig::schedule` and `dannan::Time::after`, the hosted clock port, follow; so does any override or
        fake of `Time` here. A provider's cancel is never empty, is safe from any
        thread, after the task ran and twice, and once cancelled the task never runs and what it holds is dropped.
        Holders of a `Schedule` here, by a search of 2026-12-25 (told to LDC): `adapters/` `head_fence`, `client_door`,
        `stream_connection`, `stored_lock_names`; `client/` `open_sessions`, `remote_locks`, `remote_session`; `lock/`
        `register_locks`, `collector`, `walk`; `merged/` `engine`, `usage_counts`; `fs/` `filesystem`. Tests: `fakes/lock_fakes.h`,
        `lock_locks`, `merged_convergence`, `merged_engine`, `merged_nodes`, `merged_usage_counts`, `node_space`,
        `client_capabilities`, `client_open_sessions`, `client_session`. No override of `Time` was found. At the repin,
        read each holder for a booking that can outlive it, and cancel it at stop: not yet looked at.
     Law 2's shares (decision 104): Ath's own background work (`lock::Collector`, `lock::Walk`, `merged::UsageCounts`)
        and its loader work (write-back) have no reserved share, no share that rises with the backlog and no option for
        either. The mechanism is Dannan 0.16.0's, item (g5): never-zero floors per class in its scheduler and worker
        pool, an idle node gives all, a live setter, figures per class. Ath uses it and writes none of its own (LDC,
        2026-12-25). Checked by reading, 2026-12-25: none of the four waits for a quiet node.
        - `Collector`: no such wait. `Collecting::quiet` is about one place, not the node: a timer already set is not put
          off by other places, and at three quarters of the bound the oldest are looked at without waiting.
        - `Walk`: no such wait; its waits are `lasts`, to time a lease, and the doubling one after a fault. Its gap, that a
          full collector began none, is mended (decision 106).
        - `UsageCounts`: no such wait: a count starts when the head moves, on the executor given.
        - Write-back: no such wait. Its gap, that nothing began it by age, is mended (decision 105).
        At the 0.16.0 repin: the shares as documented options that refuse zero. `idle_for` in 3c-2 may only speed
        work up, never be what lets it run.
     Mount-only machine: `TODO/2026-12-24-mount-only-node.md`, draft 5, accepted (decisions 84 to 89), for after 0.1.0.
        Steps 1 to 4 are done (`TODO/COMPLETED.md`; decisions 90 to 95).
           Left, for later: the merged engine's `seen()` answers none, so on a store node's own mount a write that timed
           out is sent again as new, and may lie over what another node wrote meanwhile. Not simply the clock of the head
           it last read (found by reading, 2026-12-25): a change to a file kept past its last name has no dot, so a lost
           write there would meet itself, get `EIO` and be dropped, where today its repeat succeeds. First such changes
           need a dot of this node's own that a clock can count, and a client's clock without it must still get `EIO`.
        Step 5, capabilities and quota, is built (decisions 96 to 100, `TODO/COMPLETED.md`). What its pieces leave to
           the root:
           (5b) The root is to wire `client/open_sessions.h`:
             open an entry for each session it admits, close it when the client goes, say when the head has moved, and
             stop it before the sessions. It books its waits by `Schedule`: for the Dannan 0.16.0 repin.
           (5c) The connection (the paper's "The connection"): `client/frames`,
             `client/hello`, `adapters/message_stream`, `adapters/client_tls`, `adapters/stream_connection`,
             `adapters/client_door`. The root is to give `ClientDoor` the listener's streams and its volumes, and to call
             `Client::serve` or `turn_away` for each client let in; one it forgets is told unavailable at the deadline.
             The two that wait book by `Schedule`: for the Dannan 0.16.0 repin.
           (5d) Quota (`merged::UsageCounts`, behind the port `meta::Usage`).
             The root is to give the counts an executor apart from the engine's, tell them that the head has
             moved, and stop them after the sessions and before the space.
        Step 6: the root and the settings, after athd's root and the 0.9.0 tag.
        Left to the composition root: the proofs' key from `derive_key` under a label that names the volume; a node with
        no cluster key serves no clients and says so at start; matching a `SessionToken` to its session, where
        a `Begin` starts anew and ends an older session of that token without giving up its locks; ending the
        session of a client that has gone; stopping the session's locks after its end.
        Later: a repeat over an unseen append moves the append after the write, as a merge does (M.7b), instead of `EIO`:
        fewer errors on a retry, and both writers keep their bytes.
  F is done (2026-12-24; `COMPLETED.md`): `HeadFence` counts by `confirm_majority()` (decision 78). Left: test 4 of
     `TODO/2026-12-24-fence-majority-tests.md`, which needs the registers' root and goes with step 3.
     The private prefix is `/home/tom/ath/next/prefix` on all four nodes: Dannan 0.15.0 and Dagda 31dd64440, whose sources
     are on neptune in `next/dagda-31dd`. When an upstream moves in it, touch its installed headers: they keep the commit's
     date, older than Ath's objects, and ninja then rebuilds too little (a first run crashed on that).
     Aonbharr builds against this prefix too, read only: tell that session before changing or removing it.
     A register space founded from 0.9.0 keeps both by default; one founded earlier stays later-write-wins until its
     owner reforms it (Dagda).
  1a. Done (2026-12-24): a joiner is not told the founders (decision 81; `COMPLETED.md`).
  1b. E's paper is accepted (`TODO/2026-12-24-metadata-placement.md`, draft 2 with the coordinator's mends and Dagda's
     first view). Two parts are released to Ath, after 1a, one commit each:
     - Done: the placement entry is reserved (decision 82; `COMPLETED.md`).
     - Metadata per file is measured (2026-12-24; `COMPLETED.md`): about 510 bytes for an empty file, 710 with one
       piece, and 190 to 200 for each piece, in proportion to the files.
     - Done: the warning (M.29, decision 83; `COMPLETED.md`), `ath/node/metadata_room` and the `storage.metadata.*` settings.
       Left to the root (step 3): make `MetadataRoom` over `dagda::Node::control()`'s `used()` and `limit()` and
       Dannan's `FileSystem::space`, and look, on a blocking executor, when the volume's head has moved.
     Tom's two questions (`whole` the default; EIO as the price of `spread` in a split) are in the coordinator's round.
     The spread half's code waits for Dagda, after placement with transfer; no version set.
     Not Ath's to start: A goes to Tom in the coordinator's next round; D waits for Admission and the claims transfer.
  2. Done but for the tag: the build-ahead for the 0.9.0 pin (2026-12-24), on `feature/dagda-0.9`, local, off
     `feature/athd-node`; this plan is current there. Ath builds and passes against Dannan 0.15.0 and Dagda's develop
     (31dd64440), 7b's adapter included (`TODO/COMPLETED.md`). At the tag: the pin becomes 0.9.0 in `CMakeLists.txt`
     (now 0.8.6, the number that develop still carries) and in `.github/workflows/ci.yml`, the gate runs against the
     tag, and the branch merges.
     To build against a later develop before then: the sources are laid out on all four nodes in `/home/tom/ath/next`.
     Claim cores (`claim-board wait --any`; never prefer a node), rsync Ath's tree to `next/ath` (without `build`,
     `.git`, `.basemind`), then `ssh root@<node> nice -n 19 sh /home/tom/ath/next/next-build.sh` (the original is
     `build/next-build.sh`). It builds each upstream into `next/prefix` once, until its `next/<name>.installed` is
     removed, then Ath's `release`, and writes `build.log` and `build.exit`. Jupiter has both upstreams built.
     `check` needs a git tree: `sh build/remote.sh <ip> 2 check <log>`, new files staged first.
     F goes first with C, before locks are served (the coordinator, 2026-12-24).

Behind that work (relayed by the coordinator, 2026-12-23, as Tom's standing rule): while an upstream release is
awaited, Ath builds and tests against the upstream's develop, in a private prefix on a feature branch. For Ath that
is both pins' move to Dagda 0.9.0 with 7b's adapter (item 2 above, done but for the tag).
It merges to Ath's develop only after the upstream tag; nothing is packaged, released or deployed on an untagged
pin; an integration fault goes to the upstream session and the coordinator at once.

Who waits on what, in order:
0. Dagda's DurableStore v2 is merged to Dagda develop (991539310, header `dagda/agree/durable_store.h`), not
   yet released: it reaches Ath with Dagda 0.9.0 on Dannan 0.15.0, then 0.10.0 on Dannan 0.16.0 (coordinator,
   2026-12-23). Decision 67 holds until 0.10.0.
1. Dagda's G1 and staged hold: step 3 (the root, `tools/athd.cpp`, with the draw's wiring), the three-node gate
   (decision 44), then the squash of `feature/athd-node` to develop.
2. Dagda 0.9.0 on Dannan 0.15.0: DurableStore first, as a release of its own (Tom's choices, the coordinator,
   2026-12-22). 0.9.0 is one-way: wrap/2 has no wrap/1 path and Dannan 0.15.0 moves custody to v2, so a 0.8.x node
   cannot read what 0.9.0 wraps; moving to it stops the whole cluster and cannot be undone. The v20 layout and
   post-quantum stages 2 to 4 become Dagda 0.10.0, a second one-way move after it. Dagda sends its keeps-a-second
   bench (one space and eight); the coordinator says when 0.9.0 lands. Both pins move
   together, never Dannan alone while Dagda 0.8.x is linked. The first release takes them (decision 58); the piece
   hash moves to Dannan's `crypto::Hash` then.
   The 0.9.0 tag is held (Tom's ruling, relayed by the coordinator, 2026-12-23) until Dagda keeps both sides of a
   register write when a split heals: about one stage longer, no date. Ath has no register space, so only the tag
   moves; the coordinator says when it lands.
3. The same Dagda 0.9.0 (DurableStore): serving the claims' space and the locks' in the root.
4. Dannan's signed-char mend (decision 53): the deploy, and any amd64 package.
5. Tom's word: the deb, and the install on the three volume nodes.

The map (read from the 0.14.1 / 0.8.2 headers, unchanged in 0.14.2 / 0.8.5; Ilmarinen's `tools/ilmarinend.cpp` is the template):
`dagda::Node(ctx, NodeOptions)` is built in `ProgramSpec::prepare` (before the node starts; it blocks, never on
an io thread), `opts.store.extent_size` the one size, `opts.spaces` the merged SpaceSpec (name, Codec, Merge,
replica_magics, the Tree as TreeShape, founding over `merged::founding`; founders, root owner and mode and the
founding time from settings, identical on every node). `SpaceHeads(*spaces()->find(id))` feeds
`merged::Engine(tree, heads, blocking pool executor, ctx.time().after, wall)`; `ObjectPieceStore(ctx.objects())`,
`Sha256Hash`; Filesystem, Mount (WhenReachable from `ctx.nodes().watch_partition`, Capacity from the DATA
backends' limits), FuseSession. Stop: session, mount, filesystem, pool, `dagda::Node::stop`. Cutter and
StagePins are Dagda's real adapters from the first (decision 46). The pinned headers are
readable on a build node at `/home/tom/ath/deps/usr/include`.

Steps 1, 2, 4, 5 and 6 are done (record in `TODO/COMPLETED.md`): the volume record, settings and the SpaceSpec
builder, the systemd unit, the convergence test, and the three-node harness (`ath/test/merged_nodes_test.cpp`,
real `dagda::Node`s on Dagda's SimStore over Dannan's SimNodes; `check` and `release` 295 of 295, one disabled).
Step 3, the root in `tools/athd.cpp`, is held until Dagda's G1 and staged hold (decision 46); it checks
`Engine::volume` against the configured extent size before mounting, exit 2 on a mismatch. The merge of
`feature/athd-node` to develop waits on the three-node gate (decision 44).

(7) **A joiner's prefix (decision 29, done as decision 48).** (7a, done: `check` and `release` 300 of 300,
one disabled, the restore test of step 8) `ath/merged/joining.{h,cpp}`:
the `PrefixClaim` port and `Joining`; the engine given a `Joining&`; `node::space_spec` given the reconfigure;
`PrefixClaimFake` over a shared register in `ath/test/fakes/merged_fakes.h`, and HeadsFake running a reconfigure;
engine tests (a joiner numbers under the prefix after the highest, claims once, a failed claim makes nothing), and
`DISABLED_ANewNodeTakesAGoneFoundersPlace` enabled on the fake. (7b, the adapter done, 2026-12-24)
`ath/adapters/agreed_prefix_claim.{h,cpp}` and `ath/merged/claim_form.{h,cpp}`, in the form of decision 80. Left for
the root (step 3): serve the claims' space on Dagda's DurableStore, since Dannan's MemoryStore forgets its votes on a
restart and could then grant one prefix twice; and give the adapter an executor whose thread never claims. Dannan's agreement
offers what the claim needs (`serve` a space with an AcceptorStore, `change` a register by name with a deadline and
an executor), so nothing is asked of Dannan. Macha's rpc_cluster file-data cases (`macha/docs/ath-map.md` on
main) wait for G1.

(8) **A node restored from a backup** (design 4.8). Dagda's half (reused dots; heads dropped by its ancestor rule,
which also loses the peers' acknowledged writes) is Dagda's, fixed first in 0.8.6, with the `author-chain-broken`
marker the remedy until then (proved on 0.8.5's code by Dagda's runs); build nothing round it. Ath's half: the
restored head's inode counters reuse numbers. Dagda 0.8.6 gives the host a durable sign that its node was restored,
readable at the open before its first commit. Decided (decisions 50, 51). (a) to (d) are done (form, drawn numbers,
renumbering at the merge, the restore test enabled; `TODO/COMPLETED.md`, 309 of 309) and (e), ESTALE for a handle
on the number a file left.
Dagda accepted Ath's three requests (the late mark as an
event posted to the host's executor, like `Space::watch`; the four answers as a versioned enum; a commit dropped by
its clocks alone counts towards no majority) and sends the sign's exact form before it merges: code against no
name until then. 
Then, in order:

4. **4b, athd as a node**: `run_node_program` owns the Dannan node, `dagda::Node` on the same Context, three
   founding nodes, the root builds every clock (ready for the Dannan 0.15.0 repin); config with one cluster extent size,
   1 MiB (decision 39), refusing to start when it differs from the volume's founding size; a systemd mount unit.
   Gate: Dannan's simulation harness with `check_convergence` across splits and heals, Macha's multi-node
   convergence cases (43), and a write on one build node's mount read from the other two; the three-node part
   waits on Dagda's G1 and staged hold (decision 44).
5. **The deb** built on a build node (amd64 leg per the standing order); Tom publishes; install on the three volume
   nodes from apt (`apt-get -s` first, pin what must not move, never restart two at once), mount
   `/srv/ath/<volume>`, tell tomcully.com (it moves the apt repository there read-only, and its uploads to
   `/srv/ath/<volume>/uploads`, mode 0750, under one fixed uid and gid below 1000 on all three nodes; it stays on
   Macha's mount until Ath says the volume is up). Waits on Dagda's G1 and staged hold (decision 33) and Tom's word,
   and, since it holds real data, on Dagda 0.8.6's fix in the repinned Dagda (a node restored from a backup reuses its dots). The 4b gate
   restores no backup, so it does not wait on them.
6. Macha's suite against libath and the measured comparison with Macha; 3c-2 (read observer, hint, idle_for,
   lseek and copy_file_range on extents); macFUSE's gaps.

All of the above is 0.1.0, the version in work (decision 59), on Dannan 0.15.0 and Dagda 0.9.0. Descoped from
0.1.0 by decision 31 (settled through the coordinator, 2026-12-13), waiting until the merged-engine daemon works,
so 0.1.0 ships the daemon and the shared volume (decision 32) without the agreed engine: 5 the agreed engine's single-register operations
(Dannan's linearizability checker); 6 the client protocol, capabilities, tickets and quota; 7 sessions,
delegations and locks; 8 collection, once Dagda's provider clock lands; 9 atomic commit and the durable store
(pjdfstest, xfstests); 10 Macha's cutover and the CephFS comparison.

Capability work for 0.1.0 (decisions 60 to 63, from `TODO/2026-12-13-posix-audit.md`), none blocked on a
sibling; in order, each red first: the limit fixes; hard links; the range merge, then the append merge; fencing
locks; cluster-wide `O_EXCL`. The agreed engine's ExtentMap cap and spool `EFBIG` go with that engine (descoped).

Notes:

- At the Dannan 0.15.0 repin: every default clock is gone (constructors and options take one; athd's root builds
  `SteadyTimeSource` and `SystemWallClock`); `Nodes::partition()` counts votes, so a cleanly stopped peer reads
  whole, not minority, and tests expecting a minority change. Ath has no listener yet, so its TLS policy changes
  no code. A node that lost its state is recovered with 0.15.0's `Agreement::recover()`, never 0.14.x's (which
  can miss a register or count a forgotten promise); it waits 11 s before it reads, so its deadline is longer
  (Dannan, 2026-12-10). Ath calls none today.
- `build/remote.sh <ip> <jobs> <step> <log>` runs a gate detached on a node; `build/remote-result.sh` reads it
  afterwards. `check` finds `clang-format-19` itself. basemind stays at 0.26.0.
- Membership is Dannan's and Dagda's: a node cannot join a running cluster before Dannan's placement with transfer
  (0.17.0 at the earliest), so a cluster has founding nodes.
- No question to Tom is open (the commit bound was answered: decision 42). The branches order (the coordinator, 2026-12-10) runs at every merge: compare
  origin and forge refs, push what the forge lacks, delete fully merged branches on both after recording them;
  a squash-merged branch is deleted after a check (Tom's ruling; feature/3c-1 deleted, 444bf9b).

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
  At that update, at the latest before the next tag, move to LLMS.yaml 0.7.0 (the coordinator, 2026-12-10): links
  between projects (`project.manifest`, `manifest` on dependencies, `provided_by`), `identifier` on standards,
  `project.checked_against`, and its checker. The seven points close `../lir-develop-cluster/build/llms-yaml-order.md`;
  the format is LLMS.yaml's `docs/specification.md`, section 5.6. Gaps go to the LLMS.yaml session. At the first
  release, add the optional `project.version` (the latest release, a quoted string, after `status`); leave it out
  while Ath has none (the coordinator, 2026-12-11). At that change too (the coordinator, 2026-12-11): fuzz targets
  under verification take kind `fuzzing` if the schema has it (ask the LLMS.yaml session); give Dannan's and
  Dagda's versions under dependencies, not only a pointer to CMakeLists.txt; keep true the lines that athd makes no
  running mount yet and that the cluster's connections are still classical. Check that `tools/ci.sh check` fails on
  an empty file list and prints its count.
- Dagda 0.8.4 is never used (the coordinator, 2026-12-11): it reached apt for amd64 by accident and carries the
  collector's fault. Ath's first deploy starts on 0.8.5 or later, and every amd64 job names its Dagda version, since
  an unversioned install there now takes 0.8.4.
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
| Durable acceptor store (`dagda::agree::DurableStore`, one per agreement space: group commit, a per-name index in memory, segments compacted by live records, delta chains folded at 64 links or 1 MiB, whole values up to 16 MiB) | Dagda | its 0.9.0, on Dannan 0.15.0, ahead of the v20 cut, now 0.10.0 (the coordinator, 2026-12-22); Ath moves its pin after step 3's gate |
| Sanitized -dev packages (`lib{dannan,dagda}-{asan,tsan}-dev` under `/opt/{dannan,dagda}/{asan,tsan}`); meanwhile a node may source-build the pinned tags into those prefixes, as the coordinator ruled, and the CI sanitizer jobs stay off | Dannan, Dagda | Dannan's in its 0.16.0; Dagda's with its first release on Dannan 0.16.0, same names and prefixes (Dagda sends the names when on apt). Dannan's OpenSSL floor is now 3.5 (breaking, from crypto-ports): the nodes must have it before Ath moves to that Dannan |
| A staged hold: an object held from write to the commit that names it, durable, per session, bounded, expiring with a dead writer (decision 24); a plain claim does not fit today | Dagda | its Next item 2, after the register-space collector study (0.8.1); the shape goes to Ath, Aonbharr, Ilmarinen, then the maintainer; likely keyed by a Dagda lease the session holds. Ath's StagePins signature is in Dagda's plan; Ath builds against `fs::StagePins` with a fake |
| Provider head and claim clock for a domain per filesystem | Dagda | its plan's item 8, after 0.9.0, the v20 cut and node retirement (not in 0.8.0); Dagda sends the port shape first |
| Space reservations for `fallocate` (decision 17) | Dagda | queued after its 0.9.0 work; shape to Tom, then Ath. Ath's terms: bound to the file, survives restarts, all or nothing across the full set |
| Extent cutting in G1 (large objects) | Dagda | its plan's item 7 (Aonbharr's asks, after 0.11.0), the design to the maintainer first; Ath cuts through a port with a fake meanwhile |
| Heads converge up to about 120 s late after a split heals | Dagda | 0.8.3 is tagged, but its package build failed the test of this very fix (convergence after a long split), cause not yet known, so the fixed version may be 0.8.4 (the coordinator, 2026-12-10). Ath stays on 0.8.2 and moves when the debs are staged, before 4b's gate. Dagda's answers on extent size, G1 and the staged hold come after this fix |
| One domain per node (`domain_v1`), so a domain per filesystem (decision 7) waits; until then Ath registers no provider and Dagda frees nothing Ath writes (a leak, never a loss) | Dagda | its catalogue and item 8 |
| A cluster of one never answers a read not_found (a lone node asks no peer, so an absent object ends try_later, which `ObjectPieceStore` maps to unavailable); a defect, Dagda confirms: not_found when the agreed roster holds only this node, never when peers are down, unreachable or undiscovered, a restart included. Until then unavailable means try again, never gone | Dagda | the first patch after 0.8.3 (with DurableStore's release, or alone); Ath's test proves not_found on two nodes and adds the one-node case at that repin |
| Metadata write rate. Dannan serves one agreement request at a time per space: the next request is taken only once the store says the last keep is durable. So a space does about one keep per sync of the state device, and its operations share no disk sync. Separate spaces have separate queues, but DurableStore keeps one log per space, so they share no sync either. This comes from the code; it is not measured. It bounds the agreed (POSIX) engine, and the space per filesystem (decision 7) keeps filesystems from holding each other up | Dagda, Dannan | Dagda measures keeps a second over one space and over eight once DurableStore passes its tests, and sends the figures. Dannan may propose running different slots at once in 0.16.0, which is the maintainer's decision; one slot would still do one keep at a time |
| macFUSE's low-level API gaps per operation, and whether macOS refuses to remove or rename a mount point (K.10, R.10) | Ath | step 3d |
| Range erase in tree update and the delta (decision 41), which makes a huge truncate one change rather than one per entry; the 128 MiB delta send fault withdrawn by Dagda (a large delta goes as the full record) | Dagda | asked 2026-12-10; head-tree limits answered the same day (no key or depth cap, key 8,192 bytes, keep values to a few KiB, scan O(log n + k)); the head clock's author fix ships after DurableStore |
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
8. (Overruled by 116 in its default.) A mount cut off from its cluster waits and retries until it returns or the request is interrupted; failing at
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
    Macha's cutover, which moves its namespace into such a space through libath, needs Dagda 0.8.6 or later on every
    node (the coordinator, 2026-12-11, from Dagda by reading). Reason: Macha's media is claimed under the node's id,
    and a space opened beside that owner puts those claims at risk on 0.8.1 to 0.8.4 and keeps deleted media for
    ever on 0.8.5; 0.8.6 cures it. Ath's own new stores are not affected (each space draws its own author): they
    start on 0.8.5 or later, as before.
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
    should be Github CI. But it should work properly." (`../lir-develop-cluster/build/github-ci-order.md`).
37. The extent map's tree, the design's large form (section 4.9), is built as soon as 3d-2 is merged, before 4b:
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
    the inode. data::ExtentMap stays as the window an edit works on: the extents of one range. An extent is keyed
    by its end offset, not its start, so the first entry at or after `offset + 1` is the first extent reaching past
    `offset` and a range is one forward scan of Dagda's tree, which has no reverse seek.

41. A large erase is atomic, through a range erase in Dagda's tree and delta (Tom, 2026-12-10, "Dagda range erase").
    Dagda 0.8.2 erases key by key and a delta lists each key, so a truncate of a large file cannot be one bounded
    commit. Dagda takes range erase to its maintainer (not promised); Ath builds on a fake that has it, and ships
    large-file truncate only with Dagda's release. Meanwhile: unlink leaves the dead file's 'e' keys for later
    collection (no record, so no reader sees them); a conflict set-aside builds the loser's extents into a child
    object (tree nodes, not delta changes); a commit is bounded at 65,536 changes and 32 MiB (Dagda's advice: a
    message is at most 128 MiB, and a larger delta may fail only at the send, which Dagda is checking).
    An erase against a concurrent write is decided by Ath's merge, whole-file by content stamp (M.7), not per key;
    Dagda's fold shows the erase as a change. The fold and the collector still grow with the erased span, outside
    the commit. An unlinked file's leftover 'e' keys hold their pieces until erased, so their collection is prompt.
    Its commit bound and the hold on large-file truncate are superseded by 42.
42. Ath sets no per-commit bound: any write, truncate or punch is one atomic commit of whatever size, never refused
    for it (Tom, 2026-12-10, "A filesystem with 32MB as a limit?", then "No Ath bound"). The bound limited one
    operation's metadata (about 100 bytes an entry), but it refused real operations, such as truncating a file over
    about 64 GiB, and Dagda withdrew the delta-loss warning it partly rested on (a delta not smaller than the full
    record is sent as the record, and a peer fetches the nodes). Until Dagda's range erase, a huge truncate is
    slower and heavier on Dagda (per-page rework, the fold), never refused.
43. A keyed file's content conflict keeps the loser's extents as entries of their own, `'y' ino kind dot end`,
    the 'e' entry's form under the conflict's prefix, not as a child object (Tom, 2026-12-10; supersedes that
    part of 41). It reuses the extent entry, the ranged read, the merge and the references unchanged, and a
    conflict is read or resolved by one forward scan; each extent is one delta change, which 42 allows.
44. No three-node gate with file data until Dagda ships G1 and the staged hold: 4b builds athd's root and its
    tests on fakes, and its three-node gate waits for them, with no date (Tom, 2026-12-10, "Wait for G1
    entirely", over a metadata-only athd or a build-node-only data setting). Decision 33 stands as it was.
45. The volume's founding extent size is a volume record in the filesystem's head tree: a new versioned key,
    written once at founding, read at start before mounting; a mismatch with the configured size refuses with
    exit 2, and a founding without it is refused (Tom, 2026-12-10, "A volume record in the tree", over the
    head's application field, reserved for decision 12, or a node-local file, which checks no node against the
    volume).
46. athd's root (4b step 3) is written only once Dagda ships G1 and the staged hold, so its Cutter and StagePins
    are real adapters from the first: no refusing stand-ins and no start that checks and exits (Tom, 2026-12-10,
    "Hold step 3 until G1"). Until then 4b does the systemd mount unit and the convergence gate's pieces.
47. Macha's multi-node cases are carried now on an in-process three-node harness (`dagda::Node` over Dannan
    loopback, Ath's merged space), metadata only so decision 33 holds; it is a test fixture, not athd's root, so
    decision 46 stands; Dagda's reconciler behaviours are left to Dagda's suite, not duplicated (Tom, 2026-12-11,
    "Build it now", over waiting for G1 or leaving the cases to item 6).
48. A joiner's prefix (decision 29's second half) is a Dagda policy commit, not a new head format: a port
    (`PrefixClaim`, blocking, over Dannan's agreement) gives the node its prefix, the same one each time it asks;
    `merged::Joining` holds it and, as the space's `SpaceSpec::reconfigure`, gives Dagda the head with the prefix
    added, which the codec already carries in the policy bytes and the merge already unions. The engine claims
    before a make only when its head gives it no prefix, and while it holds none (the claim refused or not
    reachable) a make is still `read_only`. Reason: Dagda's policy commit exists for exactly this (R2), the HeadDelta
    stays unchanged, and only make numbers an inode (Ath, 2026-12-11, within decision 29; no new question).
49. The 4b gate does not wait for Dagda 0.8.6; the first deploy holding real data does, and on Ath's fix for a
    restored node's inode counters (coordinator, 2026-12-11). The gate restores no backup, and a restored node on
    0.8.5 can lose acknowledged writes on every node (design 4.8). Dagda promises a head's clock never drops an
    author's entry; Ath decides coverage through Dagda's `clock_covers`, not by comparing numbers, once its
    clock form changes after DurableStore.
50. Inode numbers keep the node's 16-bit prefix (decisions 29 and 48), and the 48-bit counter under it is drawn
    at random, not counted (Tom, 2026-12-11, asked about a node restored from a backup reusing its counters). A
    restored node then rarely reuses a number even before it knows it was restored, without waiting on Dagda's
    sign; collisions are still detected at make and at merge and one file renumbered. Chosen over pure random 64-bit
    (no prefix claim, but likelier collisions across nodes) and over a new prefix on the sign alone.
51. Decision 50's form (Tom, 2026-12-11): each file record gains its birth stamp (the make's time, node and dot),
    the head's counters go, and the stored form changes in place at version 1, as no volume holds real data. Two
    heads holding one inode number for two files (different births) are merged by renumbering the later-born one,
    moving its record, name and listing entries, extents and conflicts, and its children's parent; a handle on it
    gets ESTALE. Chosen over keeping it aside as a conflict and over refusing the merge. The new number is derived
    from the file's inode and birth, not drawn, so every node merging the same heads gives the same answer.
52. Decision 51's ESTALE is checked in the engine, in the commit (Tom, 2026-12-11): every inode the metadata port
    names carries an expected generation, derived from the record's birth (0 for a caller holding none, which
    accepts any); the engine refuses stale when it differs. `Attr` reports the generation, the mount and the
    filesystem's open files supply it, and the FUSE entry carries it. Chosen over the mount comparing answers,
    which lets a change in the window before the kernel looks up again land on the earlier-born file, and over
    deferring it.
53. The gate has one run built with `-fsigned-char` on a build node (coordinator, 2026-12-11), and no amd64 package
    is built on Dannan 0.9.0 to 0.14.2: those versions lose names holding bytes of 0x80 or more when a node where
    `char` is signed moves a slot, and Ath's names (file names, piece ids) hold them. Ath's own byte handling was
    read and does not make that mistake (bytes are `uint8_t`, char compares are against ASCII ranges); the run
    proves it stays so.
54. No test gains confidence by repetition (Tom, 2026-12-11: "do some actual engineering"): a race or a merge path
    is shown by a test that forces it, red without its handling and green with it. The convergence test's five
    random schedules became one scenario per merge path; a path a scenario cannot force is a missing seam, and is
    the work.
55. A conflict's `installed` is the stamp standing over its alternative as the merge leaves it (Tom, 2026-12-13),
    so the same heads give the same conflicts in any merge order (M.3): every merge sets it, on the conflicts it
    made and those it carries, to the file's content stamp (content), the name holder's name stamp (name); a
    cycle's stays the latest move. Found by the forced three-head scenario: before, (a + b) + c and a + (b + c)
    left a's alternative lost to b in one and to c in the other. Chosen over dropping the field (a format change)
    and over relaxing M.3. The merge walks the primary's conflicts once for it, bounded by the conflicts held.
56. athd's unit starts after the clock is synchronised: `Wants=` and `After=time-sync.target` (Dagda, through the
    coordinator, 2026-12-13). Wants, not Requires: a node with no sync still starts, and the store's clock checks
    guard it. Enabling the time daemon's wait service (`chrony-wait.service`, `systemd-time-wait-sync.service`) is
    documented, not done by the package.
57. Ath has no admin module (Tom, through the coordinator, 2026-12-13, following his ruling for Dagda): each host
    shows its own store in its own plugin. If Ath ever serves an admin API, it is built with Dannan's kit to the
    stack's common shape, set out in the cluster coordinator's admin-plugins note of 2026-12-13.
    Tom's ruling on that shape (2026-12-25, through the coordinator): an admin is a plugin, its standalone page only a
    thin shell around the same plugin; it does not care what host name it is served under; and it uses the common
    component library, so that no system's admin looks different.
57a. Pins moved to Dannan 0.14.2 and Dagda 0.8.5 (2026-12-13): 0.14.2 mends the HTTP server's lost in-flight
    places; 0.8.5 is Dagda's current release (never 0.8.4). The build node's tree is rebuilt whenever a pin changes.
58. Post-quantum only where both ends are Ath's, from the first release that can carry it (Tom, through the
    coordinator, 2026-12-13, adding to P0): node to node, client to store node, capabilities, tickets and handles
    use X25519MLKEM768 and ML-DSA-65 through Dannan's ports, with ML-DSA certificates. A fallback is a named
    `crypto::Relaxation`, WARN on each use, refusable in settings, with a step that retires it; Ath plans none.
    The node links and certificates are Dannan's listener: they turn post-quantum only with Dannan 0.15.0
    (tagged 2026-12-13), and Ath's first release pins Dannan 0.15.0 and the Dagda built on it (Tom, through the
    coordinator, 2026-12-13: release on what exists; 0.16.0 only for a 0.16-only feature the release needs, and
    Ath needs none): never deployed on 0.14.x, no classical period. The piece hash moves onto Dannan's
    `crypto::Hash` with that pin. The client protocol, capabilities and tickets are not built yet and are
    written on the Suite's ports from their first line. The piece id stays plain SHA-256 (invariant 8): a content
    address shared with Macha's data, not a key, signature or MAC.
59. Versions wait for the coordinator's word (Tom, through the coordinator, 2026-12-13: less version churn): no
    tag, version bump, release, package build or staging, or announcement without asking the coordinator first
    and a fresh yes once the work is done, planned or approved versions included. Feature branches, develop,
    gates and test runs go on as usual. A version proposed says what it carries and why it cannot be folded into
    a later one. A release is made only for new functionality or because something needs it (Tom, 2026-12-13);
    fixes alone wait for the next release that qualifies, and being staged or tagged is no reason to ship. The one
    exception: bug fixes to a version already in use may make a patch release, batched, one patch for many bugs and
    never one per bug (Tom, amended the same day).
    Only one minor is planned ahead: every planned feature is in the version in work (0.1.0, the first release) by
    default, and nothing is unnumbered backlog. Leaving something out is a deliberate descope, proposed to the
    coordinator with its reason, who takes it to Tom (Tom, through the coordinator, 2026-12-13).

60. The reference (Tom, 2026-12-13, on `TODO/2026-12-13-posix-audit.md`): the merged engine is measured as POSIX on
    each node, with ext4/XFS limits, plus the audit's cross-node semantics; the agreed engine as CephFS. What both
    sides writable makes impossible (cross-node linearizability, uniqueness and exact quota during a split) is the
    price of decision 1, not a cap.
61. 0.1.0 carries cluster-wide fencing locks on the merged volume (Tom, 2026-12-13): `fcntl`, OFD and `flock` over
    Dannan's agreement; release waits until the holder's changes are published and records up to where, acquire
    waits until this node has merged that far; leases free a dead node's locks; a minority waits to its deadline.
    Replaces M.16.
62. 0.1.0 carries hard links on the merged engine (Tom, 2026-12-13), reversing "no hard links at first": a second
    NameLink, the link count derived from names, each name merged as M.7. Replaces M.14.
63. 0.1.0 carries the range merge, the append merge and cluster-wide `O_EXCL`/`RENAME_NOREPLACE` as a mount
    option (Tom, 2026-12-13), and the audit's limit fixes: truncate and punch as one range erase, 24-bit inode
    prefixes, xattrs as their own entries, libath reads looping to EOF, the limits in the volume record, a short
    write past the spool. Each starts with a failing test, and `docs/operations.md` changes first.

64. M.18's form (2026-12-22, decision 63's 24-bit prefixes and the audit's "a node that fills its counter claims
    another prefix"): a prefix is 24 bits (`Prefix`, uint32_t, 1 to 2^24 - 1) above a 40-bit counter, so a volume
    numbers 2^64 less a few reserved. The head's prefixes become `std::map<Prefix, NodeId>` (prefix to holder; a
    node may hold several, none taken back), stored as count then (u32 prefix, 16-byte node) ascending by prefix,
    refusing 0, past 2^24 - 1, or out of order; the form stays version 1 (never deployed). A node numbers under
    the highest prefix it holds. When all `draws_max` draws under it are held, the make refuses no_space and the
    Edit says `full()`; the engine then asks `Joining::extend(head)` and retries the make once. `PrefixClaim`
    becomes `std::optional<Prefix> claim(uint32_t index, Prefix above)`: this node's index-th claimed prefix
    (index = prefixes it holds in the head), the same answer for the same index, nullopt when every prefix is
    spent (the make keeps no_space), throwing when no majority answers (the make answers read_only). Joining
    keeps every claimed prefix the head lacks and its reconfigure adds them all; extend claims nothing while one
    is pending. A merge joins the prefix maps, refusing one prefix with two holders. Reason: the capability
    principle (no cap of ours below the reference); 2^40 per prefix keeps a node's draws cheap, and claiming on
    a full prefix needs no new mechanism beyond the joiner's (decision 48). 7b's register is then keyed by
    (NodeId, index).
65. Xattrs as entries (M.27, 2026-12-22, decision 63's "keyed as entries of their own"): each attribute is a tree
    entry 'a' ino name holding its value, and a conflict's alternative keeps its attributes as 'b' entries under
    the conflict's key, as 'e' and 'y' hold extents; FileRecord holds none. No count or total bound (XFS's); a
    value keeps the volume's limit; a listing past 65,536 bytes of names (each with its NUL) gives E2BIG, the
    kernel's XATTR_LIST_MAX. The merge treats 'e' and 'a' alike as a file's content entries (M.24). A make draws
    again past a number holding any content entry an unlinked file left (M.25), which also mends a latent fault:
    a file drawn onto such a number read the dead file's extents once keyed. Reason: the capability principle;
    separate letters keep the extent keys and their tests as they are.
66. Hard links' form (M.14, 2026-12-22, within decision 62): the record keeps a file's first name; each further
    name is an entry 'h' number holding a `LinkEntry{ino, file_born, parent, name, name_stamp, born}`, its number
    drawn as a file's is (M.18), from the same space, so a make draws past numbers names hold and a name's number
    is its listing key and readdir cookie ('l' parent number; readdir reads the name from the record or the
    entry). `NameLink` gains the name's number (0 for the record's name); `FileRecord` gains `links`, the count of
    further names, kept by edits and recounted by a merge; nlink is (named ? 1 : 0) + links. Unlinking the
    record's name while other names stand leaves it unnamed (parent 0, not the root); a file left with no name is
    removed. Merge: a name entry one side alone holds stays when its birth or name stamp is unseen by the other;
    held by both, its place is `pick`'s; an unnamed record yields to a concurrent rename, as removal yields to an
    unseen change (M.8); a name standing for a file gone brings it back (M.10's rule); names join recount,
    restore_parents and resolve_clashes, where a name of a file holding others gives way alone, kept as a name
    conflict, and two names of one file at one place are one. A renumbered file's name entries (matched by
    file_born) follow it; two names under one number with different births, or a number a file and a name both
    hold (a restored node), move the later born name, or the name, to a derived number. Reason: no per-file index
    is needed (a name names its file, and the merge works on differences); directories keep one name, so cycles,
    `..` and the directory counts stay as they are; one number space keeps listing cookies unique per directory
    without reserving bits; unnamed rather than promoting a further name keeps a concurrent rename of that name
    from leaving the file an extra name.


67. Dagda objects named from an agreement register (Dagda's interim rule, accepted by the coordinator,
    2026-12-23, until Dagda 0.10.0; Dagda's `docs/guide/objects.md`): Dagda's collector cannot see a reference
    held in a Dannan agreement register, so any Dagda object Ath names from one is also named from a Dagda
    register or head space, or stays claimed while named, and the claim is released only after the agreement
    change that stops naming it has committed. Today Ath's only agreement register is the prefix claim
    (`PrefixClaim`), which names no Dagda object, so nothing changes now. The agreed engine, when it resumes, and
    anything else that puts a piece or head reference in the agreement, follows this rule, with a forced test
    that the object survives a collection while only the agreement names it.
68. The range merge's form (M.7a, 2026-12-23, within decision 63; amends 40's "content stays one unit"): each range
    of a regular file carries the stamp of the change that laid it, and the merge asks `pick` range by range.
    - An extent holds its stamp. A punched range is an entry of the same form with no piece, so a hole someone made
      differs from one never written, which carries the file's birth. Neighbours join only under one stamp.
    - The record holds a tail stamp, the last shrink's, over everything from the size on; a write past the size
      leaves the gap under it. It holds a size stamp, moved by whatever changes the size,
      and beside it the size that change set. The file's size is the larger of that and the end of its last piece.
      They are kept apart because a size already raised by one merge would outlive, in the next, the data that
      raised it, and three heads would not converge. "The larger of two sizes" was wrong too: of two rewrites the
      shorter, standing, would end in the longer's length of zeros.
    - The record holds an attribute stamp (mode, owner, set times, xattrs) apart from its data's. A write that
      clears set-id bits moves it too.
    - `content_stamp` becomes the latest of the data's changes, and the record lists beside it every other stamp a
      merge joined that no later edit has covered; an edit collapses the list to its own. "Seen" (M.8, M.12) asks
      for all of them: a remover that saw only the later of two merged writes must not lose the earlier.
    - Overlap: the later stands on the overlapping ranges, the alternative is the other side's file whole, as now.
    - Held and keyed merge alike, through one ordered walk of both sides' ranges; the result is keyed past 64
      entries. The stored form stays version 1 (never deployed).
    Reason: the common base `merge()` is handed would break M.3, two nodes being able to merge the same heads from
    different bases; stamps are in the heads.
69. The range merge's conflicts and joined stamps (2026-12-23, within decisions 63 and 68):
    - A conflict carries `yielded`, the latest of its alternative's changes that lost, and its key is that change's
      dot, for every kind (for a name or a cycle, the alternative's name stamp). Reason: the alternative is a whole
      file that may hold later changes that stand, so its content stamp does not name what lost; two alternatives
      sharing one later change would meet under one key and one would vanish; and a yielded change has the same key
      in whatever order the heads merge.
    - Each side that lost an overlapped range has its whole file kept, so one merge may leave two content conflicts
      on a file. Reason: a's later write may win one range and b's another; keeping one side alone would lose an
      acknowledged write without trace. Two concurrent shrinks count likewise; a concurrent size alone does not.
    - Concurrent attribute changes make a content conflict too (M.24): `yielded` is the losing attribute stamp, or
      the later of it and the data's when one side lost both. `installed` is the file's latest data or attribute
      stamp.
    - Merge order can give different alternatives under one key: `supersedes` orders them totally, by the latest
      change, content stamp, joined stamps, attribute stamp, name stamp, then `installed`.
    - Joined stamps: of each side's content stamp and list, a stamp is kept if both hold it or the other side's
      clock has not seen it; with none left, `pick`'s winner. The latest is the content stamp, the rest the list,
      ascending. One an author bounds it in practice.
70. How the range merge reads and writes a file (2026-12-23, within decisions 68 and 69):
    - Two keyed sides are merged from the entries they differ on, with every entry ending past the smaller of the
      two sizes last set, alike or not. Reason: an alike entry before that covers the same bytes on both and cannot
      bear on the size; one past it can.
    - The result is keyed when either side is or it passes 64 ranges. Reason: a keyed file's count is not known
      without reading it whole; two heads that merged in different orders may differ in this form alone, and their
      own merge gives keyed.
    - mtime: the side that made both the standing data and the standing attributes gives it; where the data is one
      side's and the attributes the other's, or the data is both's, the later. ctime is always the later, as no caller
      sets it. Reason: a record does not say whether a caller set its mtime, and a time set back must not lose to the
      other side's unchanged one.
    - A conflict has been seen (M.12) when its `installed`, its `yielded` and every stamp of its alternative have.
71. The append merge's form (M.7b, 2026-12-23, within decision 63):
    - An append is a range that also holds its group, the stamp of the first piece its flush committed. Ranges with a
      group are the appended part; they follow the rest and are ordered by (group, stamp). An append leaves the size
      last set and its stamp alone, so that size is where the appended part starts, or the end of the data past it.
    - The merge takes the appends out of both sides, merges the rest as decision 68 does, then lays the union after
      it in order. An append only one side holds stands unless the other's clock has seen it, which means the other
      removed or fixed it. Reason: a set with a total order gives one file in whatever order heads merge (M.3).
    - The appended part starts at the larger of the size last set and the end of the last other range, a hole
      included. Reason: a merge can leave a punched hole past a shrunken size, whose stamp a later merge still needs,
      and an append laid at the size would cover it. The gap reads as zeros; the start is a function of the set.
    - An append is never changed in place. A change at an offset first fixes the appends up to the last it touches:
      they lose their group, take the change's stamp, and the size is set to their end. Reason: the caller's offsets
      meant that layout. Keeping the old stamps would lose data silently: of two sides that fixed different layouts, a
      seen append moved by one could be covered by the other's write with no conflict. The cost is that two sides
      each fixing one appended part unseen conflict, both kept.
    - The group keeps one `write` together: a flush cuts it into pieces, each a commit, and another node's append could
      sort between two. The filesystem hands the group back for the flush's next piece, across a retry too.
    - The filesystem buffers appends apart from writes at an offset, and the engine places them at commit. Reason: it
      fixed the offset at `write()`, so a merge before the flush had it cover the other node's appends silently.
    - A keyed merge reads the entries that differ, those after the first that does, and the last piece for the size,
      in place of every entry past the size last set (decision 70). Reason: that size stays put under appends, so
      each merge of a long log would read the whole log.
    Added 2026-12-23, the keyed windows: a keyed change's window runs from the size last set through the first append
    past the change, and only when the file's last piece is an append; the appends past it stay as they are. `fix`
    needs the appended part from its start, and a window of appends that stand apart is refused. A keyed append reads
    the last entry alone unless its (group, stamp) sorts before that one's, since otherwise each append to a long log
    would cost the log's length.
    Added 2026-12-23, the retried append: a commit that timed out may yet land, and an append committed again would
    be laid twice, where a write at an offset lands on itself. So the filesystem cuts an append into pieces once,
    names each (its session and a sequence) and keeps piece and name until it is committed. The engine keeps, in
    memory, the attempt that runs or is in doubt for each file and session: a repeat joins one still running and is
    answered by one that ended; an answer delivered, a new sequence or the session's end forgets it. Memory is enough
    because the buffer dies with the process too. Tying the record to the session's holds was rejected: a flush that
    fails at release lets the hold go while the bytes stay buffered.
    Added 2026-12-23, telling delivery: the engine wraps the caller's answer before starting its `Completion`, and the
    wrapper, on the caller's executor, sees the answer really carried. Any answer but `timed_out` forgets the
    attempt, if the map still holds that one; `timed_out` keeps it. An attempt that ended in a fault changed nothing
    and is forgotten, so a repeat runs again. One whose waiters were all answered before its work starts is erased
    and not run. Reason: asking the `Completion` whether it was answered races with its answer.
    Added 2026-12-23, rising stamps: a new append's group is raised to sort after the last append the file holds, and
    a later piece's stamp to sort after its group's last piece. Reason: M.7b puts an append at the end the file has
    when it is committed, and the node's wall clock may be behind a stamp already seen, or step back within one
    flush. It also covers an unlinked file still held, whose changes carry a time alone: two appends in one
    clock reading would otherwise be the same append, and the second refused.
    Added 2026-12-23, looks at a file with appends: where a buffered append stands is known only when none is with the
    engine and none is in doubt. So a read's plan and getattr wait for the one being committed, plan again if one was
    sent since they asked, and flush first when the last answer was lost. A write at an offset flushes the file's
    appends first. Reason: otherwise a session could see its appended bytes twice or not at all, and a positioned
    write made after an append could be laid beneath it. The cost is a flush for each such mix of writes. A
    read lays only the bytes appended when it asked: one appended later may follow a range the read does not have.
    Getattr counts the ranges buffered when it asked too, as one may be committed before the answer comes.
72. What the keyed merge reads of appends (2026-12-23, within decisions 70 and 71). Decision 70 reads every entry past
    the size last set, which is a whole append log, as an append leaves that size alone.
    - A run of appends alike on both sides from the first is left out, told to `merge_ranges` by where it starts and
      ends. Appends are contiguous, so the first append and the first that differs give both without reading the run.
    - Everything from the first append that differs is read, since those after it may move.
    - When the merged appends would start elsewhere than the run does, the merge is done again with every entry.
    - The rest of decision 70 stands. A size kept in the record without its appends was considered and is not needed:
      a write that grows a file sets the size.
    - Reason: a log appended on two nodes is the common case, and each merge should cost the new appends.

73. The form of the fencing locks (M.16, 2026-12-24, within decision 61). Nothing is missing in Dannan 0.14.2 or
    Dagda 0.8.5.
    - One register per file, named by inode number and generation, holding every owner's ranges and the fence, a head
      clock joined over releases. A change sets one owner's whole list of ranges, so it may be asked again after an
      unknown outcome without harm, and needs no `AppliedWindow`: an owner's changes go one at a time, and a later
      committed one orders any earlier one left in doubt.
    - The fence is the clock in the register, not Dagda's `caught_up` answer: that counts the nodes this one thinks
      active, and two nodes may think differently. Release uses `Space::confirm_majority`; acquire waits on
      `Space::watch` until `clock_covers`. The register is taken first and the wait comes after, as the fence is
      only fixed once no one else can move it; a wait that fails gives the lock back.
    - `fsync` under a write lock records the fence too. Reason: a database's commit must be seen by the node that
      takes over when its holder dies, and a dead holder records nothing.
    - A read lock given up records nothing: nothing was written under it.
    - One lease register per mount, only while it holds a lock: a counter, no time. The waiter times it on its own
      monotonic clock from when it first read that count, and ends it by a change that holds only if the count has
      not moved. Reason: no two clocks need agree. An absent lease is an ended one, and an ended one is never
      renewed: later locks are taken under a new lease.
    - 30 s period, renewed at a third of it, a tenth more as the waiter's margin, configurable. Reason: well inside
      NFSv4's 90 s and CephFS's 60 s, at one small change per mount in 10 s.
    - A lapsed holder waits rather than failing at once. Reason: with nobody else wanting the lock, a short cut in
      the network costs it nothing; `EIO` comes only when the lock is truly lost (decision 18).
    - A waiter wakes on the register's commit notice, with a timed strict read behind it, since notices are best
      effort; the same read is what times the holder's lease.
    - An open-file-description lock goes at its handle's release: the kernel sends no unlock for it at close.
    - `lock::Locks` never flushes a file: `fs::Filesystem` flushes, then asks for the unlock. Reason: neither then
      calls back into the other.
    - A request that meets a conflict reads the holder's lease, a non-blocking one too, and drops an ended lease's
      locks in the change that takes its own. Reason: an ended holder must not cost an `EAGAIN`.
    - One holder's attempts go one at a time, but one waiting on a conflict leaves the queue. Reason: another thread
      of the process may have to unlock meanwhile.
    - An unlock is retried past its caller's deadline until it is made. Reason: the lease is still renewed, so a lock
      left behind would stand for ever.
    - A take in doubt, or whose head never covers the fence, writes back the weaker of what the holder had and what
      it asked. Reason: nothing is made stronger without a conflict check.
74. How the filesystem ties locks to a file's bytes (2026-12-24, within decisions 61 and 73).
    - Nothing written in a range under a write lock is committed once that lock has gone. When the lock is lost, or
      the file is closed or released and its flush fails, the bytes still buffered in the range are dropped, and those
      outside it are kept. Appended bytes are dropped only when the lock reaches the end of the file. Reason:
      committed later, they would land over what the next holder wrote. This narrows "a flush that fails keeps every
      byte it could not commit" for locked ranges only.
    - The drop is never silent: every descriptor open on the file gets one failed flush, and one that held the lock
      fails until it is closed (P.5).
    - A flush first asks whether every write lock on the file stands. While that is in doubt nothing is committed and
      the call answers unavailable, so the mount waits (C.7).
    - The loss is kept by descriptor in `fs::Filesystem`, which asks before it forgets a holder. Reason:
      `Locks::forget` clears the loss, and the process's other descriptors must still learn of it. `Locks` is
      unchanged.
    - `close(handle, holder)` is apart from `flush` (`fsync`): it gives up the process's record locks even when the
      flush fails, but keeps them when the cluster did not decide, to be asked again.
    - An unlock, or a write lock turned into a read lock, whose flush fails answers so and the lock stays.
    - The mount's root stops the locks after `Filesystem::stop`. Reason: the last flush is made under them.
    - In the mount: waits for locks count against a bound of their own (4096, then `ENOLCK`), and a close, a release
      and an unlock are never refused by the bound on requests. Reason: a wait may last for ever, and would keep out
      the unlock it waits for; the kernel does not ask a release again, so its locks would stay for the cluster.
    - A close interrupted while the cluster is out of reach answers `EINTR` and leaves its process's record locks to
      the release of the descriptor. Reason: made later, it could give up a lock the process had taken since. Its
      price: a killed process's record lock lasts until a child that inherited the descriptor closes it.
75. The fence counts its majority over the whole roster, not over the active nodes (2026-12-24, within decision 73).
    `Space::confirm_majority` needs half of the active nodes and one, so a node cut off alone confirms its own head as
    one of one. M.16 says a majority of the nodes: a lock given up on such a head, and the node then lost, would leave a
    clock in the register that no head ever covers. `HeadFence` is given the majority wanted and refuses fewer holders
    as `unavailable`, which `lock::Locks` tries again.
    - Dagda 0.9.0 counts over the agreed roster itself and waits for that many holders (Dagda's answer, 2026-12-24), so
      the check is then only a second one, and no overload is made. Until then a volume of five nodes with two down may
      stop at two holders where three are wanted, and the lock is not given up. The first volume has three nodes, where
      the two counts agree. Serve no locks on four nodes or more before the 0.9.0 pin.
    - That count is on Dagda's develop (51f4bee7b, CI green, Dagda's word, 2026-12-24), untagged: every register commit
      also says how many nodes hold it and out of how many. It comes with the 0.9.0 pin; check `HeadFence`'s own count
      against it then.
76. Cluster-wide `O_EXCL` and `RENAME_NOREPLACE`, the form (2026-12-24, within decision 63).
    - Tom's answers: only those two take the cluster-wide lock when the mount option is on ("Only O_EXCL and
      NOREPLACE"); a node without a majority waits to the mount's deadline, then answers `EIO`, with nothing created.
    - The form put to Tom: a short lock on the name (directory and name). Take it, wait until this node's head covers
      the last holder's fence, make the change, wait until a majority holds the head, then raise the fence and drop
      the lock. The fence is raised first, only while the lock still stands, and the lock given up after the answer.
      It costs several round trips for each create.
    - So `mkdir`, `mknod`, `symlink`, `link`, a plain `O_CREAT` and a plain rename do not take it, nor does a mount
      without the option: any of them can still make the same name on another node, and the merge follows M.7.
    - Proposed here, not asked of Tom: success is answered only when raising the fence finds the lock still held. A
      holder whose lease lapsed, or whose publish reached no majority by the deadline, answers `EIO`, and its file may
      exist, as with any change that timed out. So two nodes are never both told they made the name. "Nothing created"
      holds whenever the lock was not taken.
    - Name registers need the same durable acceptors as the locks' (Dagda 0.9.0), and the same collection.
77. 0.1.0 serves no lock and no exclusive create across nodes until the fence's majority follows the agreed members
    (2026-12-24, Ath's proposal, agreed by the coordinator; not asked of Tom). Reason: `HeadFence` is given its majority
    once, and in a cluster that has grown since, a side of a split could reach that number without being a majority:
    `fsync` or an unlock would be acknowledged on a minority, and the lock stuck if those nodes were lost (no lock is
    granted twice). A joiner's `PrefixClaim` (7b) stays in 0.1.0.
78. The fence's majority is mended by Dagda's count, not one of Ath's (2026-12-24, done): `HeadFence`
    loses its `majority` parameter, and `Space::confirm_majority` counts the agreed members, in every space, from Dagda's
    keep-both (on its develop at 31dd64440, to ship in 0.9.0; read in its code there, where no setting changes the count). Reason: a second count here could only disagree
    with it.
    - `SpaceSpec::majority` stays off. Reason: it makes every commit wait for a majority, and the merged engine takes
      writes on both sides of a split. `confirm_majority` does not depend on it.
    - A node joined during a split can still give both sides a majority of members; Dannan states this limit. Ath rests
      on the lock register's own majority there, and a guard test holds it
      (`TODO/2026-12-24-fence-majority-tests.md`).
79. The store's key is derived from the version 2 cluster key, under Dagda's `storage_key_label_v2` (2026-12-24, Ath's
    choice; Dagda agrees). Dagda 0.9.0 takes the key from the root (`NodeOptions::key` and `derive_v1` are
    gone) and names the version 1 key, HKDF-SHA256, so that old data opens. Reason: Ath has no old data, and its
    cryptography is SHA-384 throughout. `node::storage_key` is the one place that says so; `store_options` carries no key.
    - Dagda's answer: nothing in 0.9.0 depends on which key it is given, and every node of a cluster must be given the
      same one. The v20 cut (0.10.0, not written yet) will take a store already under this key, as a named test there.
    - Until that cut Dagda seals its ledgers and node-local heads under Dannan's HKDF-SHA256 bridge key, whatever the
      root passes: Dagda's to move, not Ath's to choose.
    - Dagda 0.9.0's develop logs a WARN at start that the store is under the SHA-256 master's key. On Ath it is wrong;
      Dagda rewords it after keep-both.
80. 7b's form (2026-12-24, within decisions 48 and 64): two kinds of register in a space of the claims' own, not one
    register listing every claim. One holds the highest prefix ever given; each (NodeId, index) has one, written once. A
    claim reads its own; if it is empty it raises the highest to one above it and above the head's, then writes its own,
    declining if another call for the same claim wrote first, whose prefix is then the answer. Reason: every value is
    five bytes however many nodes come, and a claim cut short skips a number and never gives one twice. The space is
    apart from the locks', so that collecting their registers never meets a claim, and claims can be served before locks.
    The adapter blocks, as the port says: its round trips run on an executor of the root's whose thread never claims.
81. A joiner is not told the founders (2026-12-24, the coordinator's word). A node given neither `volume.founders` nor
    `volume.founded` joins: its space has no founding, so Dagda founds nothing there and it waits for the volume its
    peers hold. One of the two without the other is refused, and so are the settings only a founding reads (the root's
    owner and mode, the filesystem's limits) without founders. Reason: who founded a volume is history, and a node that
    comes later should need the volume's name alone; a joiner that founds nothing can also never make a volume of its own
    from a mistyped setting. A setting that would do nothing stops the start, as everywhere. A node may still be given
    the founders without being one: the settings file can stay alike everywhere.
82. A volume's metadata placement is an entry in its tree, and a merge takes what holds more (2026-12-24, the
    coordinator's ruling on E's paper). `whole` alone is accepted until Dagda can place tree nodes. Changes made on both
    sides of a split merge to `filling` over `spread`, `whole` against either gives `filling`, and the larger k stands;
    `whole` is declared again only once every member reports a full copy. Reason: the later change could be `spread` or a
    stale `whole`, and either would let copies be dropped or trusted that are not there. Reserved now because the format
    can still change at no cost before the first volume is deployed.
83. Each store node warns of its own room for metadata, below room for a million files (2026-12-24, within E's step 2).
    Under `whole` the smallest node fills first, so it warns first and no node needs the others' figures. The room is the
    store's own count; only its reading as files uses the measurement (710 bytes a file), doubled for what that leaves
    out: the store's cost for each tree node, and superseded nodes not yet collected. The doubling is an allowance,
    not measured, and the million is a choice, about 1.4 GB, so both are named as such and the million can be set.
    With it the metadata store's limit, until now Dagda's 4 GiB with no way to raise it, becomes a setting.
84. A machine that mounts and stores nothing is a client of any store node, never a member (the coordinator, 2026-12-24).
    A member that stores nothing would count in every majority, hold all the metadata and hold the cluster key: a
    permanent special role. The client keeps the kernel's side and its buffers; the store node keeps everything that
    must be trusted, and renews a client's lease only when the client asks. A write sent again after a lost answer
    carries the clock of its first sending and is laid only where nothing newer stands, so no node has to remember it.
85. A client's requests go in slots, one at a time in each (2026-12-24, Ath's own, within step 3). A store node keeps the
    last answer of each slot, for changes only, until the slot's next request. Rejected: a fixed window of numbers, and
    a client's "oldest unanswered number", since one lock waited for without end would keep every later answer. Reads
    are run again, since their answers can be 64 MiB. An operation not listed as a read is kept as a change.
86. A client's `fsync` answers once its store node has the change (Tom, 2026-12-24, through the coordinator: "One node,
    as now"). It is M.4, the same as on a store node. A store node lost for good can lose a change that a client was
    told was saved, and `docs/operations.md` says so plainly. A majority was recommended and not taken.
87. A client names an inode by an authenticated handle (the coordinator, 2026-12-24; the client paper, "How an inode is
    named"). The key comes from the cluster's, so any store node can check another's handle, and a move needs no
    table. A directory's chain of parents is checked on each use. A file once reached stays reachable until the
    capability ends, and the docs say so. `Write` and `Append` name only a piece the session staged. A store node with no
    cluster key serves no clients and says so at its start. Built before the session.
88. A range fixed in place (M.7b) also keeps the stamp of the change that laid its bytes (the coordinator, 2026-12-24),
    in the stored form, before 0.1.0. Without it, a write sent again that meets a newer range not of its own piece
    could only give `EIO`. Red first, with the lost write over append 1 as a forced test. A repeat that meets an
    append its writer had not seen, fixed since or not, is `EIO` and changes nothing (the coordinator, 2026-12-24): laid in
    place it would cover bytes the appender was told were saved. So is one that meets a change to a file kept past its
    last name (K.9), which has no dot.
89. At a client's move its new store node puts each lock under the one lease it runs for the session, by one change to
    the file's register, and never runs the old lease (the coordinator, 2026-12-25). Only while the old lease stands,
    checked again after the change: another process may have seen the range free, though nobody took it, and P.5 has the
    client drop what it wrote. `TakeLock`'s answer carries the lease and a proof over the volume, capability, session,
    lease and holder; `TakeOver` moves one lock. `PieceStore::get` gains the file and the place, so the extents have one
    record. A first take in doubt at the move has no proof, so it is never taken over: its range is blocked until the
    client's own old lease ends, by the configured timing.
90. After a lost connection a client sends `Renew` first (2026-12-25, Ath's own, within step 4). Answered, the store node
    still has the session, so requests are sent again under their own numbers and done once. `refused`, it does not, so
    it is a move, even at the same address: a restarted node has forgotten what it was asked, and an append sent again
    under its old number would be made twice. No message is added. `RemoteSession` keeps the holds, the leases and
    the ranges held under them, which a move must restore, from the answers that pass through it; rejected: asking the
    ports above it, which would make a circle for the root to wire. Three corrections before the code was built, each
    for a fault found by reading: `Connection` tells of a loss at once, though nothing is under way; `Begin` has a slot
    of its own; and each lock not taken over yet keeps the end of its own lease. The reasons are in the paper.
91. An append that lost its answer with its store node is not sent to the next one, though `Filesystem` asks it again
    (2026-12-25, Ath's own, within step 4, from M.36). The engine lays an append once per session, and another store node
    has another session, so it could be laid twice. `RemoteSession` keeps the last undecided append of each file with the
    session it was sent in, and answers a repeat in a later session `io`. `Filesystem` drops an append refused with `io`
    and tells every descriptor of the file once: kept, it would be refused at every flush for ever.
    A write refused with `io` is dropped too: sent again as new, it would lie over the append M.36 protects. Rejected: moving
    the client's own session number across store nodes, which a store node could not trust.
92. A hold granted after its caller was told it was not is released by `RemoteMetadata`, and a release of it that could not be
    sent is owed: asked again when a store node next answers anything (2026-12-25, Ath's own, within step 4). No timer,
    so nothing outlives its owner and nothing is asked while no store node is there. The price: an idle client may keep a
    removed file's bytes until its next request.
93. `RemotePieces::stage` succeeds without looking whether the piece's bytes are still kept (2026-12-25, Ath's own, within
    step 4). The store node staged it as it answered the put, and refuses a change naming one it has not. Failing it for
    bytes gone past the bound would stop a flush for ever when a piece is longer than the bound. The bound is given by the
    root. A flush that failed after its put does not unstage, so its bytes stay counted until the bound drops them.
94. `RemoteLocks` gives a late grant back with `ForgetHolder` when the holder had nothing at the place, and never tells an error
    as `failed` (2026-12-25, Ath's own, within step 4). An unlock of a holder lost at a move leaves it marked lost, and a
    holder that was told of no lock is never forgotten by `Filesystem`, so it could not lock again; and `failed` from
    `stands` means a lost lock. An unlock, a forget and a give-back are asked until made, the wait doubling to 10 s.
95. A write that timed out is sent again by `Filesystem` with what had been seen when it was first sent, apart from what was
    written over it since (2026-12-25, Ath's own, within step 4, from M.36). `meta::Metadata` gets `seen()`, which does not
    wait; `Filesystem` takes it before it sends a piece. A flush sends one piece at a time and stops at the first failure,
    so one range of a file at most is in doubt: it stays beneath the newer bytes with its clock, and the next flush sends it
    first, alone. A clock a little old only leaves more of others' bytes in place. Only `timed_out` makes a doubt.
    Rejected: `RemoteMetadata` keeping the clock by range, as it cannot tell old bytes from new ones over them; and the
    clock in the answer, as an `Outcome` that timed out has no value.
96. **A client's capability is an entry of the volume's tree, authenticated and revocable** (2026-12-25, Ath's own; the
    client paper's "Capabilities"). Under a random id: the certificate's thumbprint, the root, read-only, users, groups,
    the end, a `Mac` over these and the volume, the issuing change's stamp, and revoked. Reasons: in the tree every node
    has it with the head; a `Mac` because a node without the cluster's key writes to the tree and must not grant rights,
    and only holders of the key check it, so a public-key signature serves no reader. A merge never gives back what
    either side took. The client's certificate is self-signed and bound by thumbprint, with no client CA. A revocation
    does not reach a node cut off by a split, so every capability must end. Quota waits for its own design and is
    refused until then, never ignored.
97. **User 0 is any user, and `clients.any_user` is of issuing alone (Ath, 2026-12-25).** A store node does not check
    mode bits (M.34), so a capability that names user 0 is root under its directory just as one that allows any user is:
    issuing either needs the setting. Every node that serves clients honours what was issued, whatever its own setting,
    so that a client may move between nodes; ending one is what revoking is for.
98. **Issuing a capability removes those long ended (Ath, 2026-12-25).** Only issuing makes the set grow, so each issue
    takes out up to 16 that ended a day ago or more, in the same change. It needs no timer and no node with a role of its
    own, and a merge keeps a removal (M.41). The day is for clocks that differ, and so that the log of a client refused
    says "ended" while someone may still ask why. 16 keeps the change small, and is more than an issue adds.
99. **The client's connection cuts long messages up, and short ones go ahead (Ath, 2026-12-25).** Sent whole and in order, one
    64 MiB piece on a slow link holds back `Renew`'s answer past the 8 s a client takes for a loss, and it would drop a good
    connection for ever. Two lanes, one long message at a time, need no stream numbers and one buffer. The store node stops
    reading while it holds 128 MiB for a client, rather than closing it as `Stream::send` would. The hello names the volume.
100. **A quota is counted in each store node's memory, and stored nowhere (Ath, 2026-12-25).** Recursive counts in the
    directories would make every write on every volume rewrite a record for each directory above it; a count stored at the
    quota's root would have to be kept exact by the merge. In memory it is walked once and then followed by the trees'
    difference, and costs nothing where there is no quota. The price: while a store node first counts, and between store
    nodes whose heads have not met, writes may pass the quota, and then get `EDQUOT` until under it, as M.17 has it.
101. A removed lock table's fence is kept in a floor clock, and a table says whether its fence has the floor
    (2026-12-25; Dagda's suggestion). `held_by_all()` was dropped: it counts any of a holder's heads, and waits for a
    member that is away. The floor is read after the holder has written itself in, never before, since a lock taken,
    given up and collected in between would be missed. A give sets the mark only if its holder's head reached the
    floor and the holder is still in the table; an fsync's record never sets it, since its clock may be older than the
    table. The mark goes into the table's form version 1, not a
    version 2: no release and no installed node has ever written a table.
102. **POSIX ACLs are applied by the kernel for access, and kept by Ath's rules for everything else (Ath, 2026-12-25).**
    The mount asks for `FUSE_CAP_POSIX_ACL` and `FUSE_CAP_DONT_MASK`, so the kernel checks access by the ACL, and the
    caller's umask travels in `NewNode` (in the client protocol too, unreleased, still version 1). `ath/meta/acl` holds
    the rest as plain code both engines share, by the kernel's own rules: the strict form, inheritance from a default
    ACL, the mode kept equal to the ACL at `chmod` and at a set. Reason: X.6 and K.3 are the reference's, and a server
    that stored ACLs unapplied gave a false sense of protection. An ACL of the three base entries only is the mode and
    is not stored. An ACL stored but unreadable denies in the rules that follow it, is left as it is by `chmod`, and
    gives nothing to a new inode.
103. **The merged engine stores an atime once one is set, and shows the mtime until then (Ath, 2026-12-25).** T.5 is the
    reference's: a caller sets atime and mtime independently. Decision 16 stands: a read commits nothing by default, and
    a file nobody set a time on shows atime equal to mtime. A merge takes atime with the attributes (M.24), and the later
    where the attributes are the same change, so it never makes a conflict. The form stays version 1: no release and no
    installed node has written a volume.
104. **Law 2 is reworded: background work must happen, with a reserved share (Tom, "Carry it as written", relayed by
    LDC, 2026-12-25; the text is Dagda's eed9af232).** `docs/principles-and-laws.md` has it with Ath's own work named,
    and invariant 7 follows it. The code does not meet it yet: see "Law 2's shares" in the ordered work.

105. **A file is written back once its oldest buffered byte is 30 s old (2026-12-25).** M.4 promises a bound and nothing
     kept it. `dirty_age` is Linux's `dirty_expire_centisecs`, the reference's value (decision 60). A failure is tried
     again after a wait doubling from `dirty_age` to `dirty_retry_longest` (5 min), and one write-back has
     `write_back_call` (60 s); zero is refused for each. One timer for the whole `Filesystem`, since a `Schedule` cannot
     yet be cancelled and one an inode would leave a booking for every file closed. An fsync that joins a write-back
     keeps its own deadline, and a write-back joins no round.
106. **A full collector asks for a walk (2026-12-25).** `lock::Collector` takes `left_out`, which the root wires to
     `Walk::begin`. It is called once at the end of a run of batches, for every place left out since the last call, so
     many places make one walk. It is called with no majority too: the walk has its own growing wait, and a table that
     never settles must not hold it up. At the root the walk is stopped before the collector, as before; a walk that has
     stopped ignores the call.
107. (2026-12-25) Relatime is asked for by `fs::Filesystem` after the read is answered, and decided by the engine. Reason: a
     read must neither wait for a commit nor fail with it, and only the engine has the attributes T.6 compares. The engine
     looks at its head before it commits, so a read that moves nothing costs no commit. Notes under way are bounded, one for an
     inode; a read past the bound is not noted, since a queue of them would grow with every directory a walk lists. A
     read-only capability's notes are refused, as a read-only export's are.
108. **`lseek` asks the engine where data or a hole begins (2026-12-25).** A new operation, `meta::Metadata::seek`,
     answered by one scan of a bounded number of extent entries; at the bound it answers how far it got, and
     `fs::Filesystem` asks again from there within its deadline. Reason: `extents` covers at most 1 MiB, so finding data in
     a large sparse file through it would take round trips without bound. The file's buffered bytes are committed
     first, as `punch` does, so that the answer counts them. The price: a search of several steps is not one snapshot.
     `ENXIO` is a new `meta::Error`, added last.
109. **Ath conforms to the cluster design, draft 4f, before its other work (Tom, 2026-12-26, relayed by LDC).** It
     overrules decisions 29 and 81 on founders, and 45 where a volume is known by its name: a volume is made by one
     explicit act under a random identity, and its name is an attribute (R20, R24, R26). Reason: two volumes of one name
     must never merge by accident, and a volume must be makeable on a node cut off from the rest. The paper is
     `TODO/2026-12-26-cluster-conform.md`.
110. **A capability's proof covers the volume's identity and not the founding (Ath, 2026-12-26).** Reason: a volume keeps
     its identity through a founding again, so its clients need no new capability. Caches and sessions key on both.
111. **A making of a volume is finished only on the node that began it, by a mark kept with its store (Ath, 2026-12-26).**
     Reason: another node cannot tell a head never written from one out of its reach, and founding twice gives two nodes
     the inode prefix 1. A name borne by a volume the node knows is refused at making, so a command run twice makes one.
112. **A node that holds a volume's entry and no head founds nothing, though Dagda would let it write first (Ath, 2026-12-26).**
     Dagda's merged spaces have no maker: any node with the entry may write first, and two first writes merge. Ath keeps decision
     111's rule above that. Reasons: two foundings give prefix 1 twice, which the merge refuses; and an empty root shown for a
     volume whose files are out of reach would be false. The cost: a node cut off after the entry reached it and before any
     head did cannot use that volume until it reaches a node with the head. It could make no file there in any case, holding no
     prefix (M.18). It stands under draft 4g: `own_numbers` refuses a cut-off node a new block. Accepted by
     LDC the same day; the cost is written in M.26 on `feature/cluster-conform`.
113. **`ath volume create`, `keep` and `end` are host acts on Dannan's operator route (Tom, 2026-12-26, relayed by LDC).**
     Reason: one way in for an operator, over loopback and proved by the node's key, and none of Ath's own beside it.
114. **The maker founds a volume by an explicit call, `node::found`, and leaves nothing to Dagda's maintenance (Ath, 2026-12-26).**
     Reason: maintenance founds a space only on the lowest node id present, which suited founders that all built one commit.
     With one maker of any id it would never happen. The call waits a bounded time for the peers present and needs none of
     them, so a node cut off still makes a volume.
115. **A mount's lock lease becomes a Dannan register lease, and a holder writes its locks back after a loss (Ath, 2026-12-26).**
     The lease is now a count in an ordinary register, which the cluster's lease wait does not cover, and a period's wait of
     Ath's own is not enough: a holder whose table record alone was lost goes on renewing. Leases and tables share one space.
     While its set's lease wait runs no new lock is granted, and a holder has one term to put its locks back or lose them (EIO).
116. **A mount waits 30 seconds for a cluster out of reach, then answers EIO; a blocking lock request has no bound (Ath,
     2026-12-26).** Reason: Tom ruled a bounded wait, an option that may be nought and is never without end, and blocking locks as
     POSIX. The length is Ath's: it is the deadline one engine call already has.
117. **A piece is committed once one node has it on disk, and only `fsync` waits for the spread (Ath, 2026-12-26).** Reason: put at
     `replicated` first, a node cut off commits nothing and its mount fills, against rules 2 and 3. `fsync` short of the spread
     answers EIO, keeps the data, and says so each time until the copies are there. The mount may choose the one-node level.
118. **A piece the store finally does not hold, and the file still names, is EIO at once with one event, and the file stays (Ath,
     2026-12-26).** Reason: Dagda's `named_and_gone` covers only references its store holds, and a file's extents are not one, so Ath judges
     it from the final "not found", after planning the read again once. A piece out of reach is EIO too, but is asked for again and never
     said to be gone.
119. **A lock waits for a finished writer's changes only up to the last number the cluster has of it (Ath, 2026-12-26).** Reason: after a
     founding again a fence may name changes only given-up members had, and waiting for them locks the file, or by the floor the volume,
     for ever, against rule 1. Dropping a non-member's entry outright would grant a lock before a majority's changes had come.
