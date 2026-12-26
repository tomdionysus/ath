# Conforming to the cluster design (draft 4g)

The source is Dannan's `cluster-design-draft4g-2026-12-26.md` (sha256 f3dba9e4...), in Dannan's `build/` directory, with
the record of Tom's rulings, rounds 1 to 31, in Dannan's `TODO/2026-12-25-cluster-model.md`, which wins over it. This paper
says what each part means for Ath. It is a plan: nothing here is built unless it says so.

Tom, 2026-12-26, relayed by LDC: "the focus is on building out and integrating with the new Dannan/Dagda structure. All
Tir projects must conform to it ASAP." Questions go to LDC. Nothing on a change over several keys (4.7) is built before
its model passes; Ath uses none.

## What it overrules here

- Decisions 29 and 81, `volume.founders` and `volume.founded`: a volume is made by one explicit act, on one node, not
  founded from settings.
- Decision 45 and M.41 where they know a volume by its name: a volume is its random identity, and the name an attribute.
- C.7's unbounded wait as the default: a mount waits a bounded time, then answers EIO; the option may be nought.
- `TODO/2026-12-25-cluster-merge.md` held a merge of two clusters founded apart: there is none (R24, R26), and that paper now
  covers heads that meet after a founding again. It is not committed, by order.

What stands: M.11 (directories of one name after a split are joined, an Ath choice), M.15 (Tom: only `O_EXCL` and
`RENAME_NOREPLACE` are decided on a deciding mount; the xattr flags are the node's guard on every mount), M.31 (Tom:
"One node, as now"), decision 57 (no admin), decision 7 (a domain a volume; 4.1 gives it its form).

## The pieces, in order

Each is a forced test seen red, then green; the suite once; `check`.

1. **Volume identity.** `VolumeId`, 16 random bytes, drawn once by the act that makes the volume. Written as 32 hex digits.
   - The volume is a Dagda domain with that identity, and its metadata space is named by it, not by the volume's name.
   - `merged::founding` takes the one node that makes the volume, which gets prefix 1. Every other node claims its prefix
     (decisions 48 and 64), from Dannan's node-owned number blocks when they come.
   - The act is `ath volume create <name>`, with the extent size, the limits and the root's owner and mode as its
     arguments. It works on a cut-off node. The settings of those names go; `volume.name` stays, as what a node looks up.
   - Two volumes may bear one name (two sides of a split each made one). Looking the name up then answers both, and a
     mount by that name is refused, naming both identities; `volume.id` chooses one.
   - A node's store has one extent size and may hold several volumes, so the size becomes the node's setting,
     `storage.extent_size`; a volume is made with its maker's, and a node set otherwise refuses it (M.26 stands).
   - The act ends when the volume's first head is durable here. Cut short between the domain and the head, it leaves a
     volume with no head, which the act finishes when run again with the identity, or `ath volume end` ends.
   - The catalogue is a port with a fake: make, look up by name, read by identity, end.
2. **Keyed by identity.** The client's hello and a capability's proof carry the volume's identity in place of its name.
   The proof does not cover the founding: a volume keeps its identity through a founding again, and its capabilities with
   it. A node's caches and its clients' sessions are keyed by both, and are dropped when the founding changes.
3. **Object classes.** Fixed at the volume's making. Expected: one class for file pieces. To confirm: whether metadata in
   Dagda's heads needs one.
4. **Write levels.** A one-node level is offered beside `replicated`. A write short of its spread is kept, reported short,
   and `fsync` answers EIO; the data is never dropped for that alone.
5. **Answers.**

   | Answer | Ath does |
   |---|---|
   | `arriving`, `change_pending`, `directory_recovering`, `lease_wait` | waits to the caller's deadline |
   | `no_majority` | refuses the decided call at once; merged calls go on |
   | `copies_unreachable` | waits the mount's bound, then EIO; asked again next time |
   | `named_and_gone` | EIO at once, one event naming the file; the file is never deleted |
   | `domain_ended` | the volume is gone: calls answer EIO, unwritten data goes to late data |
   | `late` | handed to Ath's merge, marked; never dropped |

6. **Locks.** `lease_wait` is told apart from "held by another". Held locks are read again at `set_reformed`. A former
   member's locks end with EIO. The registers live in the volume's own domain, in a decided space.
   **A set re-formed with a loss must not free a held lock.** Today a mount's lease is a count in an ordinary decided register,
   not one of Dannan's register leases, so the design's lease wait (4.6) does not cover it. After a loss a lease or a lock's
   record may be missing, or back at an older count. `RegisterLocks::look_at` reads a missing lease as ended at once, and an
   older count it had seen before as one long unrenewed: a second node could be given a lock its holder still counts as held.
   Waiting out a period is not enough: the lease and the table may be in different sets, so a holder whose table record is
   lost still renews, and still counts the lock as held when the wait ends. The mend, proposed and not built:
   - A mount's lease becomes a Dannan register lease (`Registers::lease`, `renew`, `give_up`). Another mount ends it by being
     granted it, which Dannan refuses while it runs or while `lease_wait` does, over a restart too. `Seen` and Ath's timing go.
   - Leases and tables are in one space, so that the space's longest term, which the wait counts, covers both.
   - Granting: a decided answer will carry `lease_wait_left` (entry 125). A lock laid under an answer that shows time left is
     taken out again and not granted; a strict read first spares most of these. It is asked again when the wait ends.
   - Holding: on each `record` event the mount asks `Cluster::place` for the sets it holds locks in. Where the formation differs
     from the one remembered, it reads its tables there strictly, again until the set answers, and writes back what is missing.
     A formation changes without a loss too; then everything is found there. Remembered in memory alone: a restarted mount
     holds no locks. Which set a table is in: `Registers::slot_of`, being added.
   - The time a holder has: it learns of the formation within F or loses the list's lease, and the wait is at least F and the
     longest term, so it has one term from when it learnt. A lock not seen or put back by then is lost (EIO). Until then
     another's lock found in its place is not a loss: it may be one laid and about to be taken out, so the holder asks again.
   - This is Dannan's answer (2026-12-26, through LDC) and Ath's reading of it, by reasoning, not tested. Each rule above gets a
     forced test on the fakes, red first.
   The floor (M.16) may be lost too, so the next holder may miss waiting for a write: to be said in M.16.
7. **Late data and brought volumes.** What a returning node holds of a volume that ended, or that the catalogue does not
   know, is kept and listed until answered: `ath volume keep` (4f's "decide this entry", the same identity) or
   `ath volume end`. The volume stays readable and writable on that node until then. The listing says it may have been ended.
8. **The merge's reading of "seen".** Every place that judges by clock coverage alone is read against Dagda's late
   judgement (`merge.cpp`, the lines in the plan). A revoked capability whose change is in doubt stays revoked.

## Needed

The headers are declared, not served; a fake is written against them, and a correction goes to LDC (2026-12-26):

- Dannan's contract 2, `feature/contract-2`, `dannan/cluster/`: `reason.h` (named reasons and marks), `registers.h`
  (decided change, strict read, lease, subscription), `founding.h`, `list.h`, `cluster.h` (`own_numbers`, for prefixes).
- Dagda's contract 10, `feature/cluster-contract`, `dagda/context_v10.h`: `Catalogue`, `ObjectClass`, `WriteLevel` and
  `SpreadEvidence`, `LateDataPort`, `LateAnswer`, `ObjectRead`. Durable decided spaces are Dagda's step 10.

All of Dannan's headers are read; `store.h` is the port a hosted store answers, Dagda's to implement, and nothing in it is Ath's. Told to LDC (2026-12-26), on `own_numbers`, which Ath will take its 24-bit inode prefixes
from, one name to a volume: neither the header nor 4f says (1) that a block is never given twice, over a restart, a new
incarnation, a restore from a copy, a retirement and a founding again, though a block given again is two files under one
number; (2) how large the numbers run, where Ath's must stay under 2^24; (3) what a cut-off node is answered. On Ath's side: a
node takes its prefix when it first holds the volume's head with a majority in reach, not at its first make, so that it is not
found read-only once cut off (rule 2); and a block that holds 0, or a prefix the head already gives, is passed over, since the
maker takes prefix 1 with nobody to ask.

Collecting a lock register uses `forget_if_absent` (landed on Dannan's develop, 8b5d8d77; released in 0.16.0), and the conditional remove of
`registers.h` at Dannan's step 7.

Answered (LDC, 2026-12-26, relaying Dagda and Tom):

- Tom: the 4f line replaces Dannan 0.16.0 and Dagda 0.9.0 as releases; hosts ship once, on contract 2. A member cut off when a
  fixed domain is first declared refuses merged writes there, by name, until the decided identity reaches it. A found-over
  revert sets aside the writes made since the act, recoverable, and is allowed until Dagda's layout-v20 move.
- G8, a node's own head going back: mended on Dagda's `feature/own-reads` 860d23544, merged after its base's first build. M.16
  is met when its suite is green there. Dagda then names the calls for a head set aside, a recovery and a restored copy.
- A merged space has no maker and no founding in Dagda. Any node holding the domain's entry, to be or decided, opens it by
  identity and may write first; two first writes on cut-off nodes are one space, merged as concurrent, so a merge must
  take two heads with no common ancestor. A decided space in a domain to be is refused `domain_not_decided`, on a cut-off
  minority `no_majority`; no entry, `no_entry` (`context_v10.h` b0d1aeaf7, `DomainSpaces::open`).
- `directory_slots` counts the sets of the domain's directory and caps nothing: 1 suits a volume.
- Draft 4g (read at sha256 6cbc000e, 3.12 and section 5): a node's own numbers come from one decided counter by name, dense
  from 1, bounded by the caller (`numbers_spent`), never given again unless decided state was lost, and then the host is told.
  Cut off, a node is refused a new block (`no_majority`) and keeps those it has. Ath: one counter a volume, named by its
  identity, bound below 2^24, a block taken before it is needed.
  Ath's own work, not designed yet: after a founding again the counter may give a block a former member had used, and the
  merge refuses one prefix from two nodes; to be settled with the brought volumes (piece 7).
- Draft 4g: the operator's tool reaches a running node over its listener on loopback, proved by the node's key. A host may
  register its own acts on it (Tom, 2026-12-26, relayed by LDC): `ath volume create`, `keep` and `end` are built as such
  acts, behind a port with a fake for tests. The real adapter waits for the route itself (Dannan's step 2).
- Ath's answer on 4g (2026-12-26): no objection, one condition: every end after a change was sent, a caller's cancel
  included, answers `timed_out` with "not known". LDC has passed it to Dannan, `reason.h` to match. 6cbc000e is the text
  that counts.
- `forget_if_absent` (g4) is on Dannan's develop, 8b5d8d77.
- Dagda's header is now 2bd42dd22 (read whole). `DomainSpaces::open`, the classes and the read's answers ask no change of
  what is drafted. New for Ath: `Catalogue::end` and `decide_entry` may answer `not_known_decided`, which `ath volume end` and
  `keep` say as "not known", safe to run again (pieces 1c and 7); `LateDataPort::keys` and `keep_as_written` keep a brought
  key at its own stamp (piece 7); a write may name its own count, `ClassedWrite::spread` (piece 4).

- Draft 4g at sha256 bfea9e73, entries 89 to 114 (2026-12-26): no objection. A condition on a key read is on its value or on
  "nothing held", never written and removed being one kind: Ath's absent lease already reads as ended. `cancelled` means that
  nothing was sent. Ath declares no fixed domain, and keeps no administrators (decision 57).
- Entries 115 to 119, at sha256 cbe832b1 (2026-12-26): no objection. Reading 118 showed the fault now under piece 6.
- Entries 120 to 125, at sha256 19a0ca64 (2026-12-26): no objection. 125 is Ath's own request, used under piece 6. HOLD from
  Dannan: no change over several keys or several sets is built until 4.7 passes its model; Ath uses none.
- Entries 126 and 127, at sha256 bd7fcb47 (2026-12-26): no objection. For piece 7: a set opened with no store after a founding
  again says so by a mark and `set_reformed`; if it held a volume's counter of inode prefixes, that counter starts again.
- Entries 128 to 131, at sha256 f3dba9e4 (2026-12-26): no objection. By 130 that mark is part of the set's loss mark and is
  readable at any later start, so piece 7 can look for it at start and need not have heard the event.
- From the round on entries 89 to 114: `create` with `--id` and `end` answer `unavailable`, not `not_found`, for a volume this node does not
  know, since its entry may not have arrived. Done, with 1c.

## Piece 4a, written, not compiled: a mount's wait has a bound (C.7)

- `mount::Options::cluster_wait` takes the place of `wait_for_cluster`: how long a request waits in all for a cluster that does not
  decide it, then EIO. 30 s by default; nought answers EIO at once; there is no value for ever.
- `Mount` takes a `dannan::contract::Schedule`. The bound is booked once a request, when it first waits. A call with the engine when it
  passes is left to end, so a request may take the bound and one call's deadline. At the repin the booking is cancelled with the request.
- A blocking request for a lock has no bound, nought or not: Tom's ruling is "blocking locks as POSIX", and M.16 has it wait until it is
  granted or interrupted.
- On `feature/client-founding` with the two steps before it; `build/conform/founding.zsh` sees all three red, then green.
- Still open: the mount setting, when `athd` has one.

## Live hosts

None. `athd` has never been installed and no Ath volume exists, so nothing is migrated. No `athd` is installed before it
runs on contract 2 (LDC, 2026-12-26).

## Piece 1b, worked out (done)

- `ath/node/making.{h,cpp}`, new: what `ath volume create` is told, `Making{name, meta::Limits limits, Edit::Root root}`, read
  with Dannan's `config::Reader` from flags alone (no variables, no file): `--name-max`, `--symlink-max`,
  `--xattr-value-max`, `--link-max`, `--root-uid`, `--root-gid`, `--root-mode`; the name is the positional argument. The
  bounds and `octal_mode` move there from `settings.cpp`, with their tests, from `node_settings_test.cpp`: the cases on
  limits, on the root and on the name's form move or are repeated for `Making`, none is dropped.
- `node/settings`: `VolumeSettings` loses `limits`, `founders`, `founded_ns`, `root`; gains `std::optional<VolumeId> id` from
  `volume.id`. `volume.name` or `volume.id` is required, at least one. `storage.extent_size` replaces `volume.extent_size`.
  The mount defaults to `/srv/ath/<name>`, or `/srv/ath/<identity>` where only the identity is given. A setting that is gone
  is refused by the reader as unknown on the command line, and warned about in a file, as Dannan's reader does.
- `node/space`: `space_name(const VolumeId&)` is `ath/volume/<32 hex digits>`. `space_spec(parts, id, founding, joining)`, where
  `founding` is an `std::optional<Founding{NodeId maker; Edit::Root root; merged::Volume record; int64_t time_ns}>`, given on the
  maker alone, for as long as the volume has no head.
- `merged::founding(tree, nodes, maker, root, volume, time_ns)`: prefix 1 is the maker's. The refusals for no founder, one named
  twice and too many go, since the type leaves no such call; the test of them becomes one of a bad volume record.
- Tests that need several nodes with prefixes from the start (`merged_engine`, `merged_convergence`, `merged_nodes`) are not
  about founding: a helper in `ath/test/fakes/merged_fakes.h` builds the head as it stands once those nodes have claimed
  (founded by the first, the others' prefixes added), and their expectations stay as they are. `merged_usage_counts` and
  `client_capabilities` pass one node already and compile unchanged.
- `merged_nodes_test.cpp`: `MergedJoinerTest` becomes the real path, one maker and three nodes that join and claim, through
  `node::space_spec` as athd opens it. There the new node's prefix is the next one free, not `node_count + 1`. The joiner of the
  lowest node id, up first, still founds nothing and holds no founding up. The maker founds by its own call,
  `node::found` (decision 114): Dagda's maintenance would found only on the lowest node id.

## Piece 1c, worked out (done, but for the root and the route)

The act is a class of its own, `ath/node/create.{h,cpp}`, given a `volume::Catalogue&` and a port that opens a volume's space
here with its founding and answers once the head is durable on this node. The root adapts that port over Dagda.

- Without an identity: the name is looked for among the volumes this node knows. One that has not ended and bears it refuses
  the act as `duplicate`, naming its identity: a command run twice by mistake would else make a second volume, and every mount
  by that name would be refused. This asks no other node, so a node cut off still makes volumes, and two sides of a split
  may still each make one of a name (R20). Then: make the entry, found the space, answer the entry.
- With `--id`: finishes a making cut short. The entry must be known here, not ended, and bear the name given. One this node
  is not still making is refused, and the reason says it may be made already.
- **Only the node that made the entry may finish it.** Another node may hold the entry and not the head, and cannot tell
  a head never written from one out of its reach; founding there would give prefix 1 twice, which is two files under one inode
  number. Dagda's entry does not name its maker (read in `context_v10.h`), and a name would not be enough: a maker that has lost
  its store would found again. So the maker keeps a durable mark of its own, in the store's own directory, so that it is lost
  with the store: written once the entry is made and before the head, removed once the head is durable. Without the mark the
  act is refused, and `ath volume end` ends such a volume. A crash between the entry and the mark leaves one that can only be
  ended. A node that stands as `restored` refuses to finish: its mark may be older than its head.
- A failure or a deadline after the entry is made answers with the identity as its evidence. The deadline is each step's. An
  entry whose own making timed out has no mark, so it can only be ended.
- Forced tests, against a fake catalogue and a fake of the port, each step held and let go by the test: made in that order; cut
  off, still made; the same name refused, and allowed once the first has ended; the founding failing leaves the identity in
  the answer; finished with the identity; refused on another node, for another name, for an ended volume; the deadline passing
  in each of the two steps.
- How the command reaches athd: over TCP on loopback, never a Unix-domain socket (Tom, 2026-12-07, in Dannan's ACTIVE.md).
  Dannan's own operator acts need the same route and proof, so Ath registers its acts on
  Dannan's (decision 113). Ath writes the acts behind a port, with a fake; the adapter follows once Dannan has built the route.
- Settled by `context_v10.h`: `directory_slots` caps nothing (a set holds any number of entries), so a volume keeps the default, 1.

## Piece 2, worked out (2a, 2b and 2e's door done; 2c, the rest of 2e, and 2d but for the engine's part written, not yet run)

Nothing has been released, so the hello, the welcome and the proof change in place and stay version 1.

- **2a. The hello.** `Hello::volume` becomes a `volume::VolumeId`. A hello is then one length, `hello_size`, and a reader takes no
  other. `encode` throws for an identity of all zeros, and `decode_hello` answers none for it: it names no volume.
  `volume_name_max` goes from `hello.h`; the name's bound stays in `node/making`. `StreamConnection::Access` and `ClientDoor`'s
  map take the identity. `client_frames`' cases on a name's length become the hello's one length and the zero identity.
- **2b. The proof.** `Capabilities` takes the identity, and the code is over its 16 bytes where the name was. Forced tests: a
  capability issued in one volume, copied into another of the same name, gives nothing (the case the change is for); one
  volume's still stands when the volume is served under another name. The key is the cluster's for the volume and is asked
  for by identity too.
- **2c. The founding, told to the client.** Inode numbers, generations and a session's opens are one founding's, and a client
  that connects again cannot see that the founding changed. So the welcome carries it: `Welcomed{Welcome answer; std::string
  founding}`, the id as Dannan's `cluster::Founding::id` gives it (lower-case hex, bounded by the reader; empty unless
  welcomed). A client told another founding than its last drops what it cached, and what it had open answers EIO; it does
  not try the old numbers again. Written data not yet stored is reported as not kept, by EIO at `fsync` and `close`.
  Worked out, 2026-12-26 (`build/wt-founding`):
  - `Connection::connect` answers the founding. `RemoteSession` keeps that of the session it last began. On another it does not
    probe, even on its home server; it begins with an empty clock, since the new founding may never hold what the old had shown.
    Once begun: `_holds`, `_leases` and `_undecided` are cleared, the clock is Begin's answer's, and every request naming an inode,
    under way or queued, answers `io` (in doubt if it was sent). `io` is M.36's answer for bytes not to be asked for again, so
    the file's descriptors are told by `fsync` and `close` with no new path. Requests naming none are sorted as at a move.
  - What gives up something (Release, Unlock, ForgetHolder) is answered as made instead, there being nothing of it left. Until
    the session has begun in the other founding nothing is dropped or seen of it, so a client that fails there and finds its
    old store node again goes on as it was.
  - `serve()` of the door takes the founding, not `find`: whoever serves a client knows which founding its state is of, and one
    let in just before a new founding would be told the old one. An id no welcome carries is refused there.
  - The session then calls one function, given to `watch()`, on its strand and before it serves, with Begin's answer. Not to
    `start()`: `RemoteVolume` is made from start's answer, and a founding in between would be told to nobody; `watch()` tells the
    last one at once. The root wires it to `RemoteVolume`, then `RemoteLocks`, then `fs::Filesystem`, then the mount.
  - Foundings are counted. `RemoteVolume::ask` gives the count its proofs were kept under (`RemoteSession::Proven`), and the session answers `io` to a
    request of an earlier count, so that one asked while it changed is not sent. A request on the root then may answer `io` once.
  - `RemoteVolume` drops every proof and takes the new root and its proof. A number may be learnt again, under the same
    generation, while the kernel and old handles still hold it. So: a pin carries its count, and an unpin of an earlier one does
    nothing; and the holds there were are a debt by inode: that many Releases are answered as made and not sent. Which release
    pays does not matter: a hold can only last longer for it, never shorter. A Hold or Release under way at the change pays its own.
  - A Begin answered without a root and its proof is no Begin: the session tries the next store node. A Release in doubt at the
    change is over as made, so that it pays its own debt.
  - `RemoteLocks` forgets what its holders had; a line of an earlier founding is pinned again before its next request, and an
    unlock still queued in it is answered as made.
  - `fs::Filesystem::founded` (ff47af3, not compiled): every open handle fails until it is released, what is buffered is dropped and
    each descriptor told. The state of an inode is replaced whole and not reused, since its number may now be another file's. A
    read or a seek begun in one founding fails in the next rather than go on in it. A wait for a lock ends as lost, not as
    interrupted, since nobody interrupted it. Accepted: a lock granted in a narrow race may stand until its holder is forgotten,
    at the file's close.
  - The mount (07862e0, not compiled). The kernel caches nothing to be dropped: the FUSE session gives entry and attribute
    timeouts of 0 and opens with direct_io. What must go is what `Mount` itself knows. `Mount::founded` marks every inode the
    kernel knows, but the root, as an earlier founding's: a request naming one answers ESTALE, on which the kernel looks the
    name up again, until a new entry names it. It lets go each hold it had, which pays `RemoteVolume`'s debt, and takes a new
    one when a new entry comes; a hold or a let-go under way at the change is settled again after it. A hold is let go under the
    generation it was taken with. An answer of an earlier founding that arrives after the change is passed on (changed while
    writing it: the call was under way when the founding changed, so its answer is as good as one given just before). An entry in
    it is marked as that earlier founding's, so its next use answers ESTALE, and it never overwrites an entry of the new one. A
    create is two calls, make then open: where the founding changes between them it answers EIO, and the open is not made. A
    request that waits for the cluster is checked again at each try; one that names only the root goes on in the new founding.
- **2d. The node's side of it.** On a new founding the node drops its caches of the volume and closes its clients' connections,
  which connect again and are told.
  - Changed, 2026-12-26: not the door but `OpenSessions::founded(id)`, which the root calls, ends the sessions of the last founding.
    It already ends sessions, and the door lets go of a client once it is served. A session is opened with the founding its client was
    welcomed in, so that one opened just after the change is ended too. Written with its test in `build/wt-founding`, not compiled.
  - Left: what a node itself keeps of a volume, by a search of the headers: `merged::Engine` (holds, kept states, attempts),
    `merged::Usage`, `lock::RegisterLocks`, `lock::Walk`, `adapters::AgreedLockRegisters`. Settle for each whether it is told or made anew
    by the root. Begun with the engine, by reading:
    - Its holds and kept copies go as the sessions end (`end_session`) and as the mount lets go.
    - A change already posted to the work executor may commit after the founding changed. Corrected the same day, on reading 4.9 of 4g:
      on a node going on that is no fault, its spaces, their heads and the inode numbers being carried on. It is one on a former
      member that joins, whose old spaces are set aside: the change must fail, or land in what was brought, never in the new
      space. `context_v10.h` (2bd42dd22) does not say; asked of Dagda through LDC. Until answered, the engine's part of 2d waits.
    - `merged::SubtreeUsage` needs nothing: its count is of the tree it is brought to, by the difference or by a walk, whichever founding.
    - `lock::Walk` is told nothing: each of its steps is conditional on the register it read. The root calls `begin()` once the new
      founding is served, as at a start, since what it had walked says nothing of the new one.
    - `adapters::AgreedLockRegisters` is told nothing: it keeps its watchers and nothing of the volume.
    - `lock::RegisterLocks` is told, by `founded()`. What a holder has is kept by place, and a lock on bytes already held is granted without
      waiting for the fence; on a joined member the place may now be another file's. And a `record` under way, asked again until it
      is made, would raise the new table's fence by a clock of the old head, which the new one may never cover: no lock on that file
      would be granted again. So every holder loses what it had, as when its lease is ended by another, every lock asked for and every
      `record` under way fails, what was seen of other leases is forgotten, and the old lease is ended. The same on a node going on:
      `Filesystem::founded` has failed its handles there already. A client's session is told before its locks are stopped, so that
      stopping them writes nothing.
      Written with its tests, not compiled. Changed in the writing: the holders are forgotten outright rather than marked lost, since a
      later call by the same holder is of the new founding; so `stands()` answers well for an old one, and `Filesystem` is told first.
      What was asked to be given up is answered as done. Not closed here: a change already with the agreement when the founding
      changes may still land on a node going on, whose fence it then raises by its own head's clock, which that node's head covers.
    - Found on the way, not designed: a fence carried into the new founding may name a clock only the members given up had. Nobody's
      head covers it, so every lock on that file waits and fails for ever, against rule 1. It belongs with the lock mend (piece 6).
    - Leaning: told, not made anew, because `Filesystem` and `Mount` of a store node's own mount hold references to it.
- **2e. The door's volumes.** They are fixed when the door is made, and a volume is now made and ended on a running node. The door
  is given a function from an identity to the volume served, or to why not: not served here is `unavailable`, as now; known here
  to have ended is `refused`, since asking another node or later changes nothing. One `to_be` or `no_entry` is served.
  - The root's list, written with its tests (9b5ceff), not compiled: `adapters::ServedVolumes(const Catalogue&)`, thread-safe, `serve(id, volume)`,
    `withdraw(id)`, `find(id)`, which is the door's `Find`. The catalogue's word that a volume has ended wins over the list, so that a
    client is refused from the moment the end is agreed and not from when the root has withdrawn it.
  - The `Founder`: `adapters::SpaceFounder`, given an executor that may wait, this node, the extent size, a wall clock, and a function that
    opens the space with a `node::Founding` and returns once a head is held (the root's, over `node::found`). It is a function so that
    contract 2's `DomainSpaces::open` changes the root alone. One whose deadline passed before its turn founds nothing; one that
    throws is answered with why.
- Order: 2a and 2b first, on `VolumeId` alone. 2e with the root's list of volumes. 2c and 2d behind a fake of the founding,
  the real one when contract 2 is served.
- Open, on Ath's side: whether a founding again always spoils a client's opens. The heads that are carried on keep their
  numbers, so it may be enough to look each open file up again by number and generation. EIO is the safe answer; the
  better one waits for the merge paper's fence to be built.

## Piece 4b, written with its tests, not compiled: write levels

The fault, found by reading (2026-12-26). A flush puts each piece at Dagda's `replicated` level before it commits the change
(`fs/filesystem.cpp`, `step_round`; `adapters/object_piece_store.cpp`, `written`). On a node cut off the put falls short, the
adapter calls that `unavailable`, and nothing is committed: the bytes stay in the mount's memory until it is full, and then writes
fail. That breaks rules 2 and 3. Contract 10's `spread` level alone does not mend it: such a write answers a shortfall only at its
deadline, so the first piece takes the whole round's time and the commit never comes.

So the write and the wait are two steps:

1. A piece is put at the one-node level and answers once one node has it on disk. The round stages and commits it at once, cut off
   or not. Dagda owes the other copies.
2. Only `fsync` (and `fdatasync`, `O_SYNC`, `msync`) then waits for the spread, for the pieces this mount committed to the file and
   has not yet known to be spread. Short at its deadline it answers EIO; bytes and change stay. Close, release, write-back by
   age, a flush for room and `stop` do not wait for it (D.7, M.4).

- The port: `data::PieceStore::put` answers at one node. New: `spread(pieces, work, deadline, executor, done)`, at most 1024 pieces
  of one file, each with its place, size and object: success when each is held by a majority of its copies; `timed_out` or
  `unavailable` when short, the pieces kept; `not_found` for one the store knows nothing of; `conflict`, from a store node that serves a
  client, when the file no longer has one where it is said to be.
- The mount's level, `fs::Limits::level`: `spread` (default) or `one_node`, where `fsync` ends with the commit and loses data with
  the node. The level is the caller's own promise to itself, so a store node has nothing to enforce.
- `Filesystem::_owed`, by inode and generation and apart from `Inode`, so that it outlives the last close: the objects committed and not known to be spread. A spread that succeeds takes its objects out; one that fails
  leaves them, so every later `fsync` asks again and never says "saved" of a piece still short. This is stricter than Linux, which
  tells an error once. Bounded by `Limits::owed` (16384 pieces and files); past it, or on `not_found` or `conflict`, the file's
  own extents are asked for page by page instead, since an object written over since may rightly be gone. How far that walk came is
  kept, so a big file gets further with each `fsync`. A file with no entry is walked from 0, so forgetting is always safe and an
  `fsync` after a remount is honest; a file opened empty begins with nothing to walk. An object the walk itself finds and the store
  does not know is `unavailable`. A write that replaced all that stood in its range takes out the owed pieces it covers; an
  append, and a write asked again, take out none.
- Under a write lock `fsync` waits for the spread first, then records how far the head goes (M.16): both or EIO.
- The client protocol: `Put` answers at one node; a new request `Spread{file, pieces}`, bounded, which a store node answers only
  for pieces the file has (as `Get`).
- `founded()` drops all of it, and a wait under way then ends as every other call of the old founding does.
- `docs/operations.md`: M.4, M.31 and D.7's reading; M.1's promise then holds for data as well as names.
- Forced tests, red first: cut off, a write-back commits; cut off, `fsync` gives EIO and the bytes are read back; a second `fsync` still
  gives EIO; once the copies are there it succeeds; close does not wait; `one_node` succeeds cut off; past the bound the extents are asked.
- Until Dagda has the call, the real adapter's `spread` answers `unavailable` for any piece: it never claims copies it has not been
  told of. The branch is not merged while that stands.

Asked of Dagda through LDC (the adapter waits, the rest does not): a wait for an object's spread by its id, since a ticket is the
writing node's own and is lost with a restart or when a client moves to another store node.

## Piece 5, the answers: points 1 and 2 written, not compiled; the adapters wait

Read from `reason.h` and `context_v10.h` (2026-12-26). Ath's ports keep the faults they have; an adapter turns a reason into one,
so nothing above the adapters names Dannan's or Dagda's reasons.

What can be built now, on the ports and fakes (branch `feature/answers`, off `feature/bounded-wait`):

1. **A piece that is gone.** `PieceStore::get` answers `not_found` for a piece no node holds, and that is final. Dagda gives
   `named_and_gone` only for a reference its own store holds; a path only Ath knows is not one. So both that and a plain, final "not found"
   are `not_found` here. Under a hand-over neither is final, and the adapter answers `unavailable`.
2. A read that meets `not_found` plans the part again once, since its extents may have been replaced and the old piece collected. If the
   file still names the same object there, the piece is gone: the read gives EIO at once, and one error event names the file (inode and
   generation), the place and the object. Told once for each file and object, in a bounded memory; forgetting repeats an event, no more.
   The file and its other pieces stay readable and writable, and a write over the place mends it.
3. **Copies out of reach** (`unavailable`, `timed_out`): EIO, and the next read asks again. Nothing is remembered. Whether Dagda's
   read waits for a copy to come within reach up to its deadline, or answers at once, is not said in the header: asked through LDC. If
   at once, Ath needs the event to wait on, never a retry on a timer.

What waits for the Dannan repin, in the adapters (`reason.h` is not in the private prefix):

- `arriving`, `change_pending`, `directory_recovering`, `lease_wait`: waited for to the caller's deadline, on the contract's event; at
  the deadline `timed_out`. To read then: which event tells of each, `lease_wait` alone carrying its time.
- `no_majority`: `unavailable` at once, for the decided call only.
- `timed_out` alone means "sent, and may yet land"; `refused`, `unavailable`, `cancelled` and `invalid` mean nothing was sent. The
  lock and prefix adapters answer `unavailable` in places for a change that may have landed: each is read against this then.
- `domain_ended`: a new state of a served volume, every call EIO; what was unwritten goes to late data (piece 7).
- `no_such_class`, `options_differ`, `version_refused`, `format_not_read`: a fault of the set-up, refused at start by name.

## Piece 6, the fence that nobody can cover: worked out, not built

The fault: a lock's table and the floor hold a clock, by writer. `HeadFence::reach` waits until this node's head covers all of it. After a
founding again a writer of a member given up may have had changes no node going on has. The entry is then never covered, and every
lock on that file fails for ever. The floor is shared, so one such entry in it stops every lock on the volume.

Weighed:
- Dropping every fence of an earlier founding: no. A node going on that lacks a change another one has would grant a lock over it.
- Dropping the entries of nodes that are not members: no. After an ordinary retirement a majority still holds that node's last
  changes, and a node that comes back behind would grant a lock before it had them.
- **Taken: an entry is waited for up to the last number the cluster has of that writer, once the writer is finished.** Nothing above it
  can arrive in the space again: a former member writes on under new writer ids, and what it brings from before is late data. So the
  wait asks for all that can come and no more. The stored form does not change, and `RegisterLocks` does not either: it is `HeadFence`
  alone, which is given what tells a writer's end, and looks again when a writer is finished as it does when the head moves.

Needed of Dagda (through LDC): for a decided or merged space, whether a writer is finished and the highest number the cluster has of it,
told to a host, with the event when that is settled; and that at a founding again the writers of members not named are finished so.
If a node going on is out of reach at the act, the number is not known until it has adopted; until then the lock waits to its deadline.
Tests, red first, in `merged_nodes_test.cpp`'s `HeadFenceTest`: a finished writer's entry above its last number is reached at that number;
not before the head has that number; an unfinished one still waits; the writer finished while a reach waits lets it go.
M.16 to say: what only given-up members had is not waited for.
