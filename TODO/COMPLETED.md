# Ath - Completed

The record, newest first, with the gate counts.

## A client names its volume by identity (decision 109, 2026-12-26)

On `feature/client-identity`, the conforming paper's 2a, 2b and 2e's door. The hello, the capability and its proof carry the
volume's identity, not its name; the door asks a function which volume to serve as each client comes, so one made or ended on
a running node is served or refused at once, and it keeps none once its client is handed on. The root's list is still to come.

Red on the forms before the change: 4 failed, `OneOfAnotherIdVolumeOrKeyGivesNothing`, `AHelloAndItsAnswerAreReadBackAndNothingElseIs`,
`AVolumeIsServedFromItsMakingToItsEndAndOneThatEndedIsRefused`, `TheDoorKeepsNoVolumeOnceItsClientIsHandedOn`. Then on saturn
with Dannan 0.15.0 and Dagda 31dd64440: 246 of 246 named, 1127 of 1127 once, `check` clean. `release` cannot run on this branch
before Dagda's release.

## A volume is its identity, made and ended by explicit acts (decisions 109, 111 to 114, 2026-12-26)

On `feature/cluster-conform`, the conforming paper's piece 1. A volume's space is named by a random identity and made by one
node (`volume/catalogue.h`, `volume/choose`, `node/making`, `node::found`); the acts are `node/create` and `node/end`, over
ports with fakes, with the maker's durable mark in `adapters/making_marks`. An unknown volume is `unavailable`, since its
entry may not have arrived. Not yet reachable by a command: the root and the operator route are still to come.

Red on stubs: the nine of `volume/choose`, and 16 of the acts and the marks. Then on saturn with Dannan 0.15.0 and Dagda
31dd64440: 122 of 122 named, 1125 of 1125 once, `check` clean. `release` cannot run on this branch before Dagda's release.

- `MergedJoinerTest.ANodeUpBeforeTheMakerFoundsNothingAndHoldsNoFoundingUp` was first red by the code's fault: the maker never
  founded unless it had the lowest node id (decision 114).

## `lseek` finds data and holes (D.10, decision 108, 2026-12-26)

On `feature/dagda-0.9`. `SEEK_DATA` and `SEEK_HOLE` are answered by the engine from the file's extents, by a new operation,
`meta::Metadata::seek`, through the filesystem, the mount, and a client's store node (`Seek`).

Red on stubs, 2026-12-25: 14 failed. Then on jupiter with Dannan 0.15.0 and Dagda 31dd64440: 104 of 104 named, 1096 of 1096
once (1083 and these), `check` clean. `release` cannot run on this branch before Dagda's tag.

- `MergedEditSeekTest.ALongSearchSaysHowFarItLooked` was first red by its own fault: it punched in the change that laid the
  gaps, and holes side by side in one change are one entry.
- Not seen red, as their code came first: `ClientMessage.ASeekArrivesWhole`, and the seek cases added to the capability,
  handle and errno tests.

## A directory something is mounted on is busy (K.10, R.10, 2026-12-25)

On `feature/dagda-0.9`. Linux answers `EBUSY` for a mount point removed, renamed or renamed over, so the mount has no code for
it. `FuseSessionTest.ADirectorySomethingIsMountedOnIsBusy` shows all three over the real `/dev/fuse`; with no code of ours to
leave out, it was not seen red. On neptune with Dannan 0.15.0 and Dagda 31dd64440: 1083 of 1083, once, `check` clean. Not
tried: macFUSE, and another machine removing the directory, which `docs/operations.md` says it may.

## A read moves the atime where a mount asks (T.6, M.19, decision 107, 2026-12-25)

On `feature/dagda-0.9`. With `fs::Limits::relatime`, off by default, a read, a listing and a readlink are noted to the
metadata once answered, and the engine moves the atime when `meta::read_moves_atime` says so: not later than the mtime or
the ctime, or 24 hours old. It looks before it commits, so a read that moves nothing commits nothing. One note at a time for
an inode and at most `Limits::notes` in all; none for an `O_NOATIME` open or a read of no bytes; no caller waits for one or
hears of its failure. A client asks its store node by `NoteRead`, refused to a read-only capability.

Sixteen tests. Red without the rule and the notes: 14 of the 37 named failed. Then on neptune with Dannan 0.15.0 and Dagda
31dd64440: 1082 of 1082, once (1066 and these), `check` clean. `release` cannot run on this branch before Dagda's tag.

- `ClientRemoteMetadataTest.AReadIsNotedOnTheStoreNode` was red by its own fault: it named a file it had not looked up, so
  the store node answered `stale`. It looks the file up now. The client's code was written before its tests.
- `FilesystemTest.NoReadIsNotedUnlessAsked` passes without the code. That a note is sent again at a move has no test.
- The merge's later-atime rule on equal attribute stamps, until now without a forced test, has one:
  `MergedMergeRangeTest.TheLaterOfTwoReadsStands`.
- Left to the root (step 3): the settings that give a mount `relatime` and `notes`.

## 2026-12-25: a full collector asks for a walk (decision 106)

`lock::Collector` left a place past its bound to a walk, and nothing began one, so such a table could stay for as long as
the node ran. It now asks for one. Four tests; red first, three failed over the interface alone, one of them with 12 of 20
tables left for good (the fourth, that nothing is asked after a stop, passes there too). Then 31 of 31 named, and the
suite once, 1066 of 1066, on neptune (private prefix: Dannan 0.15.0, Dagda 31dd64440). `check` passes. `release` waits for
Dagda's tag, as in 5a.

## 2026-12-25: buffered bytes are written back by age (M.4, decision 105)

What was written to a file kept open and never synced stayed in memory with no time limit: no other node saw it, and a
crash lost it. `fs::Filesystem` now flushes a file once its oldest buffered byte is `dirty_age` old, by an injected
`Schedule`, and tries a failure again after a growing wait. Twelve tests; red first, 11 failed over the interface alone
(the twelfth, that nothing runs after stop, passes with no timer too). Then 168 of 168 named, and the suite once, 1062
of 1062, on neptune (private prefix: Dannan 0.15.0, Dagda 31dd64440). `check` passes. `release` waits for Dagda's tag, as
in 5a. The settings are not read from a configuration yet: that is the root's.

## 2026-12-25: the merged engine stores an atime (T.5, M.19, decision 103)

An atime a caller set was dropped: the record had none. `FileRecord::atime` is there once a caller sets either time, and
the mtime is shown until then. A merge takes it with the attributes that stand. Red first: four tests, each at the rule it
names, one of them `SetattrDecidesByT2ToT5`, whose assert that atime follows a set mtime was the old rule. Then 287 of 287
named, and the suite once, 1050 of 1050, on neptune (private prefix: Dannan 0.15.0, Dagda 31dd64440). `check` passes.
`release` waits for Dagda's tag, as in 5a. Without a test yet: that the later atime stands where both sides hold the same
attributes, which only a read can bring about (it comes with relatime), and the refusal of a record whose atime byte is
neither 0 nor 1.

## 2026-12-25: POSIX ACLs are applied (decision 102)

An ACL was stored and never applied. Now the kernel checks access by it (`FUSE_CAP_POSIX_ACL`), and `ath/meta/acl`, used by
`meta::Namespace` and `merged::Edit`, holds the rest: the strict form, inheritance from a default ACL, the umask taken only
where there is none, and the mode and the ACL kept equal in one change. The caller's umask travels with a new inode, in the
client protocol too. Red first: 20 tests failed over a stub. The first run over the code failed two, both faults of the
tests: one read the last stamp after a helper had moved it on, and the FUSE test mounted without `allow_other`, so the
kernel kept every other user out. Mended, 148 of 148 named, with a real mount and unprivileged users; the suite once, 1047
of 1047, on neptune (private prefix: Dannan 0.15.0, Dagda 31dd64440). `check` passes. `release` waits for Dagda's tag, as
in 5a. The fuzz target `posix_acl` has run on its seeds only.

## 2026-12-25: the names of the lock registers a node keeps (part b3b, decision 101)

`adapters::StoredLockNames`, the real `lock::KeptNames`, over the slots and names of Dagda's `DurableStore`; no value is
read. Five tests over the real store on Dannan's simulated disk: four red over a stub (the fifth, an empty store, passes
over it too), then the 22 named green; the suite once, 1030 of 1030, on neptune (private prefix: Dannan 0.15.0, Dagda
31dd64440). `check` passes. `release` waits for Dagda's tag, as in 5a. Without a test of its own: a store that cannot be
read (`failed`), which Dagda does not answer when no values are asked for. So the collection of the lock and name
registers is built; left are the root's wiring and the conditional forget.

## 2026-12-25: a node walks the lock registers it keeps (part b3a, decision 101)

`lock::Walk` over the new port `lock::KeptNames`: a page at a time, it ends the leases of mounts that stopped renewing
them, drops their locks, and hands the places left with no owner to `Collector::collect`, whose answer the next page waits
for. `lease_named` reads a lease back from its register's name, and the lock register fuzz target reads it too
(compiled into the tests; no fuzzing run). 16 new tests: all red over stubs, then the 130 of those files green; the suite once, 1025 of 1025, on
neptune (private prefix: Dannan 0.15.0, Dagda 31dd64440). `check` passes. `release` waits for Dagda's tag, as in 5a.

## 2026-12-25: a lock table nobody holds a lock in goes (part b2, decision 101)

`lock::Collector`, one for each store node, is told by `RegisterLocks` of each place it holds nothing at any more. Once a
place has been quiet it reads the table, raises the floor once by the fences of all it found with no owner, and removes each
only if it still has none and the floor covers its fence. With no majority it keeps the places, up to its bound, and doubles
its wait. Thirteen new tests, all red over stubs; then 113 of 113 green in those files, and the suite once, 1009 of 1009, on
neptune (private prefix as below). `check` passes. `release` waits for Dagda's tag. Without a test of its own: that an
`invalid` table is not tried again, and that a stop between two steps of a batch begins no further one. The root does not
make a `Collector` yet, and the register itself stays, empty, until Dannan has the conditional forget.

## 2026-12-25: the floor is raised, and an empty table has no register (part b1, decision 101)

`Registers::raise_floor` joins a clock into the floor, which is never lowered, and answers the floor as it then stands; one
that covers the clock already is not written. A change to an empty `Table()` leaves no register, so a table is removed by a
conditional `change`. Nothing calls either yet: that is the collector, b2. Two new tests, both red over stubs. The first
green run failed one of them, which was wrong: a node that wrote the floor before may write at once by the agreement's fast
path, so cut off from a majority it answers `failed`, not `unavailable`; the test now forces both. Then 106 of 106 green, and
the suite once, 996 of 996, on neptune (private prefix as below). `check` passes. `release` waits for Dagda's tag.

## 2026-12-25: a lock waits for the floor (collection of the lock registers, part a, decision 101)

A lock table says whether its fence has the floor, the join of the fences of every table removed. A take or a move onto one
that has not reads the floor once the holder is in the table, and waits until this node's head covers both (M.16).
`Registers::read_floor`, `Table::has_floor`, the floor's name and form in `register_form`, with its fuzz target. The table's
form stays at version 1, being unreleased. Nothing removes a table or raises the floor yet: that is part b.
Eleven new tests and four changed ones: fourteen red over stubs, the fifteenth (an unlock asked again after the table went) red
before its guard; then 104 of 104 green in those files, and the suite once, 994 of 994, on neptune (private prefix: Dannan
0.15.0, Dagda 31dd64440). `check` passes. `release` waits for Dagda's tag, as in 5a. Without a test of its own: that an
fsync's record does not mark the table.

## 2026-12-25: a client's quota is held to (the end of mount-only step 5d, decision 100)

`client::Session` refuses a make, a write, an append and the setting of an attribute with `EDQUOT` when they would pass the
quota of the client's capability, by what they add; an append whose answer was lost is let through again; `statfs` gives what
is counted and the quota, in the new `meta::StatFs::quota`, which the mount shows as its capacity (M.42). Sixteen new tests
and one changed. Over a session that took no capability to have a quota, and the message and the mount as they were, fifteen
were red; the other two passed there: a client with no quota is left alone, which was so before, and a write said to be longer
than its piece has no extents read for it, a guard that was therefore never seen red. Then 75 of 75 green in those files, and
the suite once, 983 of 983, on neptune (private prefix: Dannan 0.15.0, Dagda 31dd64440). `check` passes. `release` waits
for Dagda's tag, as in 5a.

## 2026-12-25: a store node's counts for its quotas (mount-only step 5d-2b, decision 100)

`merged::UsageCounts`, behind the port `meta::Usage`, keeps the count of each directory a client with a quota has open: one
run at a time for each, after each move of the head, with what was let through held until a run that read the head after
its answer has ended. It refuses growth past a quota, tries a failed run again after a wait that doubles, and stops its
walks at a close or a stop. A volume not founded here yet is a failed run, not an empty volume. Nothing uses it yet.
Nineteen tests, all red over a stub, then green with 5d-2a's eighteen; the suite once, 967 of 967, on neptune (private
prefix: Dannan 0.15.0, Dagda 31dd64440). `check` passes. `release` waits for Dagda's tag, as in 5a. Without a test of its
own: that the state is kept past a stop's answer, a race between threads.

## 2026-12-25: what lies under a directory (mount-only step 5d-2a, decision 100)

`merged::SubtreeUsage` counts a directory's files and bytes from the tree of a head: walked once, then brought to any later
tree by the difference of the two, with nothing stored. `stored_bytes` moved from `edit.cpp` to `format.h` for it. Nothing
uses it yet. Eighteen tests, each figure checked against the one worked out by hand and against a new walk: all red over a
stub, then green; the suite once, 948 of 948, on neptune (private prefix: Dannan 0.15.0, Dagda 31dd64440). `check`
passes. `release` waits for Dagda's tag, as in 5a. Without a test of its own: the walk taken where a difference does not fit the count,
which no tree the engine makes brings about.

## 2026-12-25: the quota in a client's capability (mount-only step 5d-1, decision 100)

`meta::Quota`, bytes and files with 0 for no bound, is a term of `client::Capability` and of the volume's entry for it
(M.41): stored, proved, and carried by `adapters::EngineCapabilities`. The stored form stays at version 1, being
unreleased. Nothing refuses for it yet. One new test and four changed ones: five red before the code, then the 140 of
those files green; the suite once, 930 of 930, on neptune (private prefix: Dannan 0.15.0, Dagda 31dd64440). `check`
passes. `release` waits for Dagda's tag, as in 5a.

## 2026-12-25: the store node's side of the connection (the end of mount-only step 5c, decision 99)

`adapters::ClientDoor` takes each stream of the listener, reads its hello, has the capability admitted and hands the client
on; the welcome is sent when the root serves it, and one deadline is on all that comes before. A client whose capability is
refused is told so; one this node cannot judge or does not serve is told unavailable. Nothing calls it yet. Twelve tests
over real TLS in memory. A first stub let the streams go and one test crashed, which stopped the run at seven; that test
got an `ASSERT` and the stub kept its streams: twelve red, none by a crash, then twelve green. The suite once, 929 of 929,
on neptune (private prefix: Dannan 0.15.0, Dagda 31dd64440). `check` passes. `release` waits for Dagda's tag, as in 5a.
Without a test of its own: that a request already read behind one that is no request is not served.

## 2026-12-25: the client's side of the connection (mount-only step 5c, third part, decision 99)

`adapters::StreamConnection` is `client::Connection` over Dannan's connector: the hello and its answer inside `connect`'s
deadline, then requests and answers by number. `adapters/client_tls` is the TLS of both ends: TLS 1.3, the suite's groups
and signatures, each store node known by its certificate's thumbprint, and no policy made without one. Nothing calls them
yet. Eighteen tests over real TLS in memory. Over stubs 17 failed, five of those by a crash of the test itself where no
connection was made; two of the five (`AnAnswerIsForEveryRequestOfItsNumberAndNoOther`, `WhatIsNoAnswerEndsTheConnection`)
were seen red only by that crash. `AClientWithNoCertificateIsHandedUpWithNone` passed over the stub: a guard. Then 18
green; the suite once, 917 of 917, on neptune (private prefix: Dannan 0.15.0, Dagda 31dd64440). After it only two of the
tests' comparisons changed, and the twelve of that file ran again. `check` passes. `release` waits for Dagda's tag, as in 5a.

## 2026-12-25: messages over a stream (mount-only step 5c, second part, decision 99)

`adapters::MessageStream` carries `client/frames` over a `listen::Stream`, at either end, and reads nothing more while what
it holds for the peer is at its window: messages whose `Hold` lives, what was added to them, and what is not yet written.
Nothing uses it yet. Eight tests with both ends in memory, no TLS: all red over a stub, then green; the suite once, 899 of
899, on neptune (private prefix: Dannan 0.15.0, Dagda 31dd64440). After it only the tests' teardown changed (it waited 5 s
a test for a thread that was not there), and the eight ran again. `check` passes. `release` waits for Dagda's tag, as in 5a.

## 2026-12-25: the client's connection as bytes (mount-only step 5c, first part, decision 99)

`client/frames` (two lanes, short messages ahead of a long one's parts) and `client/hello` (the hello and its answer), plain
code that nothing calls yet, each with a fuzz target, run on its seeds only. `Connection::send`'s contract says that a short
request may overtake a long one. Seven tests: all red over stubs, then green; the suite once, 891 of 891, on neptune
(private prefix: Dannan 0.15.0, Dagda 31dd64440). `check` passes. `release` waits for Dagda's tag, as in 5a.

## 2026-12-25: capabilities long ended are removed (the end of mount-only step 5b, decision 98)

Issuing a capability removes up to 16 that ended a day ago or more (`Edit::issue_capability`, M.41). One test, red before
the code (all 20 left), then green with the edit's tests, 41 of 41; the suite once, 884 of 884, on neptune (private prefix:
Dannan 0.15.0, Dagda 31dd64440). `check` passes. `release` waits for Dagda's tag, as in 5a.

## 2026-12-25: the sessions of a capability that has gone are ended (mount-only step 5b, third part)

`client::OpenSessions` reads the capabilities of the open sessions again when the head moves and as each opens, and ends
those of one that is refused; by the clock it ends those whose capability has ended, though the store cannot answer. The
root is to wire it (open, close, head moved, stop). Eight tests, one of them over a real `Session` with a lock waited for for
ever: all red over a stub that ended every session whenever the head moved and looked at nothing, then green. The suite
once, 883 of 883, on neptune (private prefix: Dannan 0.15.0, Dagda 31dd64440). `check` passes over the whole of 5b;
`release` waits for Dagda's tag, as in 5a.

## 2026-12-25: a client's capability checked (mount-only step 5b, second part, decision 97)

`client::Capabilities` issues, revokes and admits over the port `CapabilityStore`, which `adapters::EngineCapabilities` keeps
in the merged engine. Nothing calls it from a connection yet. Ten tests: eight seen red over a stub that trusted everything;
the store's fault passed over the stub, which had nothing to get wrong there; the one over the real engine crashed on a
mistake in the test, since mended, so it was never seen red for its own rule. Then 10 of 10, and the suite once, 875 of 875,
on neptune (private prefix: Dannan 0.15.0, Dagda 31dd64440). `check` is run when 5b is whole.

## 2026-12-25: a capability issued, read and revoked by the engine (mount-only step 5b, first part)

`issue_capability`, `revoke_capability` and `capability` on `Edit` and `Engine` (M.41). Nothing checks a capability for a
client yet. Four tests, red over stubs, then green; the suite once, 865 of 865, on neptune (private prefix: Dannan 0.15.0,
Dagda 31dd64440). `check` is run when 5b is whole; `release` waits for Dagda's tag, as in 5a.

## 2026-12-25: a client's capability as an entry (mount-only step 5a, decision 96)

The record, its codec and its merge (`CapabilityEntry` in `merged/format.h`, `merge_capability`, M.41), and a fuzz sample.
Nothing issues or checks one yet. Seven tests: all red over stubs; the three of the merge red again with the codec written
and the merge not, so each failed on its own rule. Then the merged engine's tests, 285 of 285, and the suite once, 861 of
861, on neptune (private prefix: Dannan 0.15.0, Dagda 31dd64440). `check` passes. `release` is not run: this branch builds
only against the private prefix until Dagda's tag.

## 2026-12-25: `fsync` over a client, and a lost write's clock (mount-only step 4e, decisions 86 and 95)

`test/client_filesystem_test.cpp` runs a `Filesystem` over the four client classes. A client's `fsync` answers once its
store node's engine has committed, and not before: two tests, which passed on the code as it was. A write that timed out
stays beneath what is written over it, and the next flush sends it first, alone, with what had been seen when it was first
sent (`meta::Metadata::seen()`, kept for a client by `RemoteVolume`): four tests, seen red, then green. It is not sent again
once the lock it was written under has gone: one test in `fs_filesystem_test.cpp`, written with the code and not seen red.
Then the named tests, 85 of 85, and the suite once, 854 of 854, on neptune (private prefix: Dannan 0.15.0, Dagda 31dd64440).
`check` passes. Left: the merged engine's `seen()` answers none, so a store node's own mount still sends such a write again as new.

## 2026-12-25: `RemoteLocks` (mount-only step 4e, decision 94)

`lock::Locks` as a client has it (`ath/client/remote_locks.h`). One holder's takes, unlocks and forgets at one place go to
the store node one at a time; a caller still queued is answered at its deadline, and its take is never sent. A lock granted
after its caller was told otherwise is given back before the holder's next request: the holder is forgotten if it had nothing
there, and otherwise bytes it did not have are unlocked and bytes it had in the other mode become read locks. An unlock, a
forget and a give-back are asked until made, the wait between doubling to 10 s, and the place's proof is kept meanwhile. No
error is told as `failed`. Eighteen tests: fifteen seen red over a stub that only forwarded, and three that only need
forwarding passed over it. Then 18 of 18, and the suite once, 847 of 847, on neptune (private prefix: Dannan 0.15.0, Dagda
31dd64440).

## 2026-12-25: `RemotePieces` (mount-only step 4e, decision 93)

`data::PieceStore` and `fs::StagePins` as a client has them (`ath/client/remote_pieces.h`). A put is believed only when the
store node names the piece as its bytes hash, and a read only at the length asked for. The bytes are kept until unstaged as
often as put, within a bound in bytes, the longest kept going first, so that `RemoteMetadata` can have a piece put to the
next store node after a move; `unstage` then names it as that node does. Eleven tests: eight seen red over a stub, and
three that only need forwarding passed over it. Then 11 of 11, and the suite once, 829 of 829, on neptune (private
prefix: Dannan 0.15.0, Dagda 31dd64440).

## 2026-12-25: `RemoteMetadata` (mount-only step 4e, decision 92)

`meta::Metadata` as a client has it (`ath/client/remote_metadata.h`): each operation asked of the store node through
`RemoteVolume`. A write or an append whose piece the store node lacks has it put again, through a function the root gives,
and is asked once more, a write with the clock it was first sent under. A hold granted after its caller was told otherwise
is released, and the release asked again when a store node next answers if it was not sent. A release in doubt is answered
as done. Ending the session sends nothing. Twelve tests: seven seen red over a stub that only forwarded; the other five
(four of the forwarding, and `AReleaseNeverSentIsToldAsNotDone`, a guard) passed over it. Then 12 of 12, and the suite
once, 818 of 818, on neptune (private prefix: Dannan 0.15.0, Dagda 31dd64440).

## 2026-12-25: `RemoteVolume` (mount-only step 4e)

What a client's ports share (`ath/client/remote_volume.h`, decisions 87 and 89): it sends each operation with the proofs of
the inodes it names, keeps those that come with the answers, for as long as the inode is held or pinned and otherwise up to
a bound, the longest unused going first, and turns the client's root into the kernel's inode 1 and back. An inode with no proof
is answered `stale`, with nothing sent. The two-store-node fixture moved from `client_remote_session_test.cpp` to
`test/fakes/client_nodes.h`; no test of it changed. Fourteen tests, all seen red over a stub that sent no proofs, then
green; the suite once, 806 of 806, on neptune (private prefix: Dannan 0.15.0, Dagda 31dd64440).

## 2026-12-25: answers in doubt (mount-only step 4e)

`client::RemoteSession` says when it answered `timed_out` or `cancelled` for a request it had sent (`Answer::in_doubt`),
and tells once, through the second function given to `ask`, what the request came to: the store node's late answer, or
none once none can come. `RemoteLocks` needs it to give back a lock granted late, and `RemoteMetadata` a hold. Eight forced
tests: seven seen red before the code; `OnlyWhatAStoreNodeWasSentIsInDoubt` is a guard and passed before it. The fixture 42
of 42, then the suite once, 792 of 792, on neptune (private prefix: Dannan 0.15.0, Dagda 31dd64440). `check` at the
commit (f62c6d8): exit 0.

## 2026-12-25: an append left undecided is not sent to another store node (mount-only step 4e, decision 91)

`client::RemoteSession` keeps the last append of each file whose caller was not told what became of it, with the session
it was sent in, and answers a repeat in a later session `io`. A late answer, and a refusal of a repeat, leave it
undecided. Four forced tests: three seen red before the code; `AnAppendAskedAgainOfTheSameNodeOrNeverMadeIsSent` guards
against refusing too much and passed before it. The fixture 34 of 34, then the suite once, 784 of 784, on neptune (private
prefix: Dannan 0.15.0, Dagda 31dd64440).

## 2026-12-25: bytes refused with `io` are dropped (mount-only step 4e, decision 91)

`Filesystem` no longer asks again for a write or an append its engine refused with `io`: an append goes with the pieces
after it in its group, the other buffered bytes stay, and every descriptor open on the file is told once. Three forced
tests, seen red before the code. The suite 780 of 780 on neptune (private prefix: Dannan 0.15.0, Dagda 31dd64440).

## An unlock and a release timed out before a move (mount-only machine, step 4d's mend, 2026-12-25)

Two defects of `client::RemoteSession`, found by reading. `move_calls` dropped every request whose caller had been told
`timed_out`. A holder whose last unlock was among them was then told it had lost a lock it gave up itself, and could not
lock again; and a hold whose release was among them went along and stayed until the session ended. What such an unlock or
forget was giving up is now kept as given up, unless a lock was granted after it, and it is not sent again; a release is.

Red first: `AHolderWhoseUnlockTimedOutBeforeTheMoveHasNothingToLose` and
`AReleaseThatTimedOutBeforeTheMoveLeavesNoHold` failed. `ALockTakenSinceAnUnlockTimedOutIsStillToldAsLost` guards the
mend and passed before it. A timed-out `ForgetHolder` takes the same path and has no test of its own. Then 30 of 30, and
the suite once: 777 of 777 (774 before), on Dannan 0.15.0 and Dagda 31dd64440. `check` passed.

## The client's session (mount-only machine, step 4d, 2026-12-25)

`client::RemoteSession` keeps a client's session over whichever store node it is on (decision 90; the paper, "How
`RemoteSession` works"), through a port, `client::Connection`, that has only a fake so far. It numbers the requests and
gives them slots, renews the session, and after a loss connects again. A node that still has the session is sent what was
under way under its old numbers, so each change is made once. On another node, or a restarted one, it begins anew, gives
back the holds and the locks first, and answers a change whose outcome is lost `timed_out`; a write goes again with the
clock it was first sent with. A slot is always left for an unlock, and the queues are bounded.

Three faults in the design were found by reading and mended before the code was built: a loss while nothing is under way
was not told; a `Begin` tried on another node made the last one's `Hold` forgotten and counted twice; and a second move
lengthened a lock's old lease. Each is forced: `AChangeNeverSentIsOnlySent`,
`AHoldWhoseAnswerWasLostCountsOnceThoughAnotherNodeWasTriedInBetween` and
`ALockNotTakenOverYetIsLostWhenItsOwnLeaseEndsThoughTheSessionMovedOn`. Not forced: `restore_later` leaves a request
under way alone, for a session begun anew on the same connection during its wait. That guard was added on reading the
code, after the red run.

Red first: 27 tests failed on the stub and none passed, then 27 of 27. The suite once: 774 of 774 (747 before), on
Dannan 0.15.0 and Dagda 31dd64440. `check` passed. Left for step 4e: a lock granted after its caller was told
`timed_out` or `cancelled` is recorded, and not yet given back.

## A read names its file and its place (mount-only machine, step 4c, 2026-12-25)

`PieceStore::get` takes a `data::FilePlace`: the file's number and generation, and the offset in it. A client's store
node will serve a piece only to a file that has it there; Dagda's adapter does not look. The node checks the file as it
is now, so a read planned from extents since replaced is told `conflict`, and `fs::Filesystem` plans that part again
while the read's deadline stands. Past it the read has timed out, or answers what its earlier parts read. A store node's
own store never answers `conflict`, so its mount reads as before.

Red first: 5 tests failed for the reasons expected and 77 passed, then 82 of 82. The suite once: 747 of 747 (743
before), on Dannan 0.15.0 and Dagda 31dd64440. `check` passed.

## A client's locks move to its new store node (mount-only machine, step 4b, 2026-12-25)

`RegisterLocks::take_over` puts what a holder has under the old node's lease under this node's own, by one change of the
file's register (decision 89). The old lease is looked at before the change and its count read again after it; had it
ended, the change is undone and the lock told as lost, though nobody took the range. A change in doubt is settled, a
read that fails is tried again and never guessed, and one given up part way is followed to its end. What another holder
has been granted since is never taken from it. The session answers `TakeLock` with the lease and its proof, refuses a
takeover without this session's and this holder's proof as `ESTALE` before anything runs, and refuses a later `Begin`
that names another session. `docs/operations.md`, M.37, says how long a first take in doubt may block its own range.

Found and mended, in a commit of its own: a lock whose lease ended while it waited for the fence was granted under a
lease another request had begun since, though the register had nothing of it there.

Red first: 24 tests failed and 78 passed, on stubs and the old code. One of the 25 new passed there already, the first
take in doubt, whose rule the locks had. Then 102 of 102. The suite once gave 741 of 742:
`FuseSessionLockTest.AFlockGoesWithItsLastDescriptor` was never answered.

That was an older fault in the locks, found and mended in a commit of its own. A waiter that was refused reads the
holder's lease before it waits, and a lock given up in between sent its notice to nobody. The waiter then slept until
its next look, 2 s in a daemon and for ever where a test's time stands still. A request now waits only if no notice of
the file has come since it asked, and otherwise asks again. Forced by
`LocksTest.ALockGivenUpWhileTheWaiterLooksAtItsLeaseIsGrantedAtOnce`: red with the other 38 of `LocksTest` passing, then
108 of 108 named. The suite once on the mended code: 743 of 743 (717 before 4b), on Dannan 0.15.0 and Dagda 31dd64440.

## The messages that move a lock (mount-only machine, step 4a, 2026-12-25)

`TakeOver` and its answer, and the lease and its proof (`ProvenLease`) that `TakeLock` is to answer with. The proof is
the volume's code over a label of its own, the capability, the session, the holder and the lease, so another session's,
another holder's, an inode's and none at all are refused. An answer's ranges are at least one, in order and apart. The
messages are seeds of the fuzz target. Nothing serves them yet: the session refuses `TakeOver` until step 4b.

Red first: 12 tests failed on stubs, then 44 of 44. The suite once: 717 of 717 (709 before), on Dannan 0.15.0 and
Dagda 31dd64440. The fuzz target ran on its seeds only.

## The client's rules (mount-only machine, step 1, 2026-12-25)

`docs/operations.md`, "A client", M.30 to M.40: what a client is promised, and the prices, each stated plainly (an
`fsync` on one store node, a reached file, an any-user capability, a repeated write's `EIO`, an open file with no name
lost at a move). Documents only. The `fsync` tests go with step 4, where the client's half of it is built.

## The store node's service for a client's session (mount-only machine, step 3's last part, 2026-12-24)

`client::Session` answers one client's requests over the ports of the engine, the pieces, the pins and the locks, its
state on one strand. In order, for each request: its slot and number (`Requests`), the capability (`refusal`), the proof
of each inode named (`Handles`, else `ESTALE`), and each directory's chain of parents up to the capability's root; only
then is a port asked. The rules found on the way:

- `..` of the client's root is that root, attributes and all, so no answer proves an inode above it.
- `Write` and `Append` lay only a piece this session put. The pins may take a stage and an unstage under way together in
  either order, so a piece is usable only after a stage no unstage overlapped, and forgotten only after an unstage no
  stage overlapped.
- A request is kept at for 5 minutes at most, whatever the client asks, since the session's end waits for all under way.
  Only a lock waited for for ever has no bound, and the end interrupts it.
- A lock lost with its lease is told at the client's next `Renew`; `LockStands` waits while the lease is in doubt.

Found and mended: `meta::Namespace::readdir` followed the freed parent of a removed directory still held (a null
dereference). Its `..` is now itself, as in the merged engine (`AboveAHeldRemovedDirectoryIsItself`).

Red first on neptune: 29 tests of the session on a stub that refused everything, and the namespace's on the old code. The
stub never answered `Begin`, so most of the 29 failed there and not at their own rule. On the real code 62 of the 63 named
tests passed; the other expected `LockStands` to answer at once, which was the test's mistake, and it now renews first.
With Dannan 0.15.0 and Dagda 31dd64440: 709 of 709, once; `check` clean.

## A repeated write leaves newer bytes (mount-only machine, step 3's fifth part, decision 88, 2026-12-24)

`meta::Metadata::write` takes `first_sent`, the head clock its writer had seen when it first sent a write whose answer
was lost, and the bytes go only over what that clock covers (`Ranges::write_again`). A range fixed in place keeps, as
`laid`, the stamp its bytes were laid under, in the stored form too: an extent record is 240 bytes, was 192, and the
format's version stays 1, as nothing is released. The rules found on the way:

- An append the writer had not seen, fixed since or not, is `EIO`, and nothing changes. The first form laid the repeat
  over it in place, which lost bytes the appender was told were saved; the coordinator found that before any push. Forced
  on three nodes: another node's append lands where the lost write was aimed, the repeat arrives, and every node reads
  the append back whole (`AWriteSentAgainLeavesAnotherNodesAppendWhole`). Its test and two more were red on that fault
  (every node read the repeat's bytes), then green, the suite once: 679 of 679 on neptune.
- A file kept past its last name (K.9) has changes with a time and no dot, which no clock counts. A repeat that meets one
  is `EIO` too, even if the writer had seen it.
- With nothing left to lay it succeeds, and changes nothing, no time either.

Red first in two runs on neptune: 14 tests of the ranges and the stored form on stubs, then the keyed edit's and the
engine's on an `Edit::write` that ignored the clock. `ChildRecordsAreBoundedByTheirOffsetAndName` had its record's size
brought to 240. With Dannan 0.15.0 and Dagda 31dd64440: 678 of 678, once, before the append's mend above; `check` clean after it. The mount passes no clock; the
client's service will. The `merged_format` fuzz target has a seed with a fixed append; it was not run.

## The proof of each inode a client names (mount-only machine, step 3's fourth part, decision 87, 2026-12-24)

`client::Handles` gives an answer the proof of each inode whose attributes it carries, and says whether a request has the
proof of each inode it names: Dannan's 48-byte `crypto::Mac` over the capability's id, the inode and its generation. The
messages carry the proofs after the operation or result, without a count, since `inodes_of` tells how many. An inode of no
generation is never proven. `Capability` has an `id`. Twelve tests, all red on a stub. On jupiter with Dannan 0.15.0 and
Dagda 31dd64440: 662 of 662, once; `check` clean. The `client_message` fuzz target ran only on its seeds. Not here, and
the session's: `ESTALE` for a request not proven, a directory's chain of parents, `..` of the client's root, `Begin`
answered with that root's attributes, and refusing clients on a node with no cluster key. No session uses it yet.

## What a client's capability allows (mount-only machine, step 3's third part, decision 84, 2026-12-24)

`client::Capability` is a subtree's root, read-only or not, the users and groups the client may act as, and an expiry.
`client::refusal` gives `EROFS` for a change under a read-only one and `EACCES` for another user or group, or once it has
expired, when only `End` is allowed. Under a read-only one an `flock` of either kind is allowed, as on a descriptor open
for reading; a record lock for writing and the lock on a name are not. Every operation is named, so a new one does not
compile until it is decided. Six tests: five red on a stub, one (a whole capability allows all) already true. On saturn
with Dannan 0.15.0 and Dagda 31dd64440: 650 of 650, once; `check` clean. No session uses it yet.

## A client's request numbers, in slots (mount-only machine, step 3's second part, decision 85, 2026-12-24)

`client::Requests` says whether a request is to be run, is under way, was answered, is past, or finds its slot busy, and
keeps each slot's last answer to a change. `Request::slot` is in the messages, below `slots_max`. Nine tests: eight red
first (seven on a stub, and the slot's bound before its check), and one (a read sent again is run again) that the stub
already met. On saturn with Dannan 0.15.0 and Dagda 31dd64440: 644 of 644, once; `check` clean. No session uses it yet.

## A client's lock lease, renewed only when it asks (mount-only machine, step 3's first part, decision 84, 2026-12-24)

`lock::Locks` is an interface; `lock::RegisterLocks` is the class on the registers, told by its `Renewal` whether this
node's timer renews its lease or only the client's asking (`keep()`, or asking for a lock), from when it was asked. Eleven
tests: nine red on a stub, one red before its own rule, and one (an idle lease is ended) already true and kept. On neptune
with Dannan 0.15.0 and Dagda 31dd64440: 635 of 635, once; `check` clean. No session uses `when_asked` yet.

## The client protocol's messages (mount-only machine, step 2, decision 84, 2026-12-24)

`ath/client/message.h`: version 1 of what a machine that mounts and stores nothing asks of a store node, and is answered, as
values with one stored form, and the fuzz target `client_message`. No message names a session but `Begin`, a lock register
or another mount's lease; a piece is read as part of a file; a write sent again carries the clock of its first sending.
Seventeen tests, red on stubs, then on saturn with Dannan 0.15.0 and Dagda 31dd64440: 624 of 624, once; `check` clean. The
fuzz target ran on its seeds in the suite; it has not been run as a fuzzer. Nothing serves or sends the messages yet.

## The warning that metadata runs out of room (E, step 2's second half, M.29, decision 83, 2026-12-24)

`node::MetadataRoom` warns when a node's own room for metadata would fit fewer than `storage.metadata.warn_files` files, and
`storage.metadata.path`, `.limit` and `.reserve_free` set the metadata store's directory and room, which had been fixed at
Dagda's 4 GiB. Nine tests, red on stubs, then on neptune with Dannan 0.15.0 and Dagda 31dd64440: 607 of 607, once (597, the
measurement and these nine), `check` clean. Not wired: `athd` serves nothing yet, so nothing logs it until step 3's root.

## Metadata per file, measured (E, step 2's first half, 2026-12-24)

`MergedEditTest.MetadataGrowsInProportionToTheFiles`: files of a 24-byte name, a hundred to a directory, no attributes; the
bytes are the tree's nodes, the directories' share included, on one node holding the whole tree. It passed on neptune, run
once alone, since the suite's last run (597); `check` clean. It records figures and has no code to be red for.

| Pieces a file | Bytes a file |
|---|---|
| 0 | 511 |
| 1 | 708 |
| 64 | 12870 |

- 500 files and 2000 cost the same each, within a tenth: the cost follows the files and their pieces.
- Not in it: what Dagda's store adds to a tree node, and nodes superseded and not yet collected.

## The fence counts the cluster's members (F, decision 78, 2026-12-24)

On `feature/dagda-0.9`. `HeadFence` was given its majority once, so in a cluster that had grown a minority could pass it. It
now has no number of its own: `Space::confirm_majority` counts the agreed members at each publish. Three tests, red on the
old fence and Dagda bbad838c9: two of five published, with the rest cut off and with the rest down, and two of the three
members left after two retired were refused. Then on neptune, Dannan 0.15.0 and Dagda 31dd64440: `release` 597 of 597 (3
more than the last gate), `check` clean.

- The first green run crashed and does not count: Ath's objects were stale against Dagda's new headers.
- The mend rests on Dagda's count as of 31dd64440: against an earlier Dagda this fence counts only the active nodes.

## The placement entry is reserved (decision 82, M.28, 2026-12-24)

E's paper, step 1. On `feature/dagda-0.9`. A volume's tree holds where its metadata lives; founding writes `whole`, and the
reader refuses `filling` and `spread` by name. A merge takes the side that saw the other's change, by the clock and never
a time, and otherwise what holds more; both orders are forced. On neptune, Dannan 0.15.0 and Dagda bbad838c9: the ten new
tests red on stubs, then `release` 594 of 594, once (10 more than the last gate), and `check` clean. Never fuzzed: the
seeds are written, and the fuzz step runs at the minor release.

## A node joins without being told the founders (decision 81, 2026-12-24)

Audit gap C. On `feature/dagda-0.9`. A node given neither `founders` nor the founding time founds nothing and adopts the
volume it finds; the two settings go together, and a setting only a founding reads is refused without them. Tests first,
on neptune against Dannan 0.15.0 and Dagda bbad838c9: three of the six named tests red for the missing code, the other
three green before it as guards; then `release` 584 of 584, once (5 more than the last gate), and `check` clean.

- The joiner started first, with the lowest node id, founds nothing and does not hold the founders up.

## The build-ahead for Dagda 0.9.0, and a node's prefix claims (7b, decisions 79 and 80, 2026-12-24)

On `feature/dagda-0.9`, local, unmerged until the tag: 6ead52d and 8394492. Ath builds against Dannan 0.15.0 and Dagda's
develop (bbad838c9) with three mends: the null sinks, the root's `StandardSuite`, and the store's key, derived from the
cluster key. `AgreedPrefixClaim` is the real `PrefixClaim`, on Dannan's agreement, proved over its simulated cluster;
its stored form has a fuzz target. No root serves it yet. Green on jupiter: `check` clean, `release` 579 of 579 (11 more
than the last gate). The first build, with stubs, failed on the ten tests of the new rules and no other.

- Known and left: when two calls for one claim race for the very last prefix, one may be told that none is left; asked
  again, it is answered.

## Dependency refresh: the checkout action (2026-12-24)

Tom's dependency order of 2026-12-23. `actions/checkout` v5 to v7, Ath's only own pin: develop 2456369, pushed to origin
and the forge, and the same change on `feature/athd-node`. No CVE was fixed: GitHub's advisory database lists none for
the action, before or after. `release` on neptune against develop's pins (Dannan 0.14.1, Dagda 0.8.2): 252 of 252. CI
on develop green with v7.

## Exclusive creates across the cluster (M.15, decision 76, 2026-12-24)

Steps c to e. `Locks::lock_by` waits for a lock to a deadline. `fs::Filesystem::make` and `rename` take `Decided`: by the
cluster, they lock the name, make the change, confirm the lock, answer, and give the lock up. The mount's option
`cluster_exclusive`, off by default, asks for it on `O_EXCL` and `RENAME_NOREPLACE` only. No running mount uses it yet:
the root wires it (step 3). Green on neptune, Dannan 0.14.2 and Dagda 0.8.5: `check` clean, `release` 568 of 568 (21
more than the last gate): four on the locks, twelve on the filesystem, four on the mount, one on the fence.

- The first run hung in `HeadFenceTest`, a fault of the test. It read a node's clock with `Space::local()`, which on a
  node with no commit yet asks the peers, on the one thread that steps the simulated world. It now reads the heads the
  node holds. `AMajorityPublishesWhatTheThirdNodeNeverHeard` forces the case: it hung before the mend and passes after.
- The code was written before its tests ran. A mutant run was begun and stopped on Tom's word: mutants are banned.

## Locks on names, and confirm (M.15, decision 76, 2026-12-24)

Step b. A lock register is for a `lock::Place`: a file, or a name in a directory, with a stored name of its own.
`Locks::confirm` publishes this node's head and raises the fence only while the cluster's table still has what the
holder was granted, keeps the lock, and answers `failed` for a lost one. Nothing takes a name's lock yet: step c does.
Green on mars, Dannan 0.14.2 and Dagda 0.8.5: `check` clean, `release` 547 of 547 (9 more than the last gate).

- The code was written before its tests ran, so each rule was broken once by a mutant: 9 of 9 caught.

## The locks' real registers and fence (M.16, decision 75, 2026-12-24)

Step f. `AgreedLockRegisters` keeps the lock tables and the leases in a space of Dannan's agreement, and `HeadFence`
publishes and awaits this node's own head on Dagda's space; the names and the lease's stored form are
`ath/lock/register_form`, with the fuzz target `lock_register`. No mount uses them yet: the root wires them (step 3).
Green on neptune, Dannan 0.14.2 and Dagda 0.8.5: `check` clean, `release` 538 of 538 (12 more than the last gate): eight
on Dannan's simulated agreement, four on three real Dagda nodes.

- A lease change that answers absent, made or declined, forgets the lease, so an end whose first answer was in doubt is
  forgotten too when it is asked again. A lease's beginning never answers absent, so none in use is forgotten.
- The code was written before its tests ran, so each rule was broken once by a mutant: 17 of 17 caught.

## Locks through the mount (M.16, P.1 to P.5, 2026-12-24)

Step e. The kernel's record locks, open file description locks and `flock` go through `Mount` to the cluster's locks; a
close gives up its process's record locks and a release the rest; `ftruncate` and `fallocate` through a descriptor
whose lock was lost answer `EIO`. The registers behind them are still fakes: step f wires the real ones. Green on mars,
Dannan 0.14.2 and Dagda 0.8.5: `check` clean, `release` 526 of 526 (20 more than the last gate), five of the new tests
on a real FUSE mount beside a second mount's locks in the same process.

- Two faults that were in the mount before are mended: an interrupt that came during an engine call was forgotten when
  the request then waited for the cluster, and a release past the bound on requests was refused, which left the handle
  open.
- Two runs were red on one new test, both times for a fault in the test: it released a handle while an unlock through it
  was unanswered, which the kernel never does, and then expected the release's answer while the metadata's were held.
- The code was written before its tests, so each rule was broken once by a mutant: 19 of 19 caught, one on a second try,
  as it had not built.

## The filesystem over a mount's locks (M.16, 2026-12-24)

Decision 74, step d. `fs::Filesystem` takes, waits for and gives up locks through `lock::Locks`; an unlock or a
downgrade commits the file first, `fsync` raises the fence, `close` is apart from `flush`, and what was written under a
lock that has gone is dropped and reported, never committed. The mount does not call it yet: locks are still local to a
node. Green on saturn, Dannan 0.14.2 and Dagda 0.8.5: `check` clean, `release` 506 of 506 (17 more than the last gate).

- The first run was red on one test, for a fault in the code: the last release of a file let its inode go, with the
  record of its locks, before they were given up, so other mounts would have stayed locked out.
- The code was written before its tests, so each rule was broken once by a mutant. Of 22, 21 were caught, two of them
  on a second try, as they had not built. The other took out a check before a piece is stored that the one before its
  commit makes needless; the needless check was removed.

## A mount's locks and its lease (M.16, 2026-12-24)

Decisions 61 and 73, steps a to c. `ath/lock/`: a file's lock table and its bytes, the register and fence ports with
their fakes, and `Locks`, which takes, waits for, interrupts and gives up locks and keeps the mount's lease. Nothing
uses them yet: locks are still local to a node. Green on mars, Dannan 0.14.2 and Dagda 0.8.5: `check` clean,
`release` 489 of 489 (51 more than the last gate). The table's fuzz target is smoked by the suite; it was not run as
a fuzzer.

- The first run was red on two tests, for one fault: a waiter's timer was set before its step moved on, so it never
  fired, and a dead holder's lock was never taken over without a notice.
- Eighteen mutants, once each: fourteen caught (one by a hang), three passed unseen and one did not build. Each of
  these got a forced test: `ALockIsNotGrantedOnceTheLeaseIsInDoubt`,
  `AChangeInDoubtThatMeetsAConflictIsPutBehindAnother` and `ATryGivenBackLeavesNothingStrongerThanItWasMade`, each
  then red on its mutant. The fourth, an interrupted waiter left in the waiting set, is harmless, as the request is
  also marked over; taking that mark out is caught.

## The append merge on the merged engine (M.7b, 2026-12-24)

Decisions 71 and 72. Twenty-one mutants, each one handling taken out, run once each. Eighteen were caught at once.
Three passed unseen and got a forced test, each then shown red on its mutant: a refusal kept for the retry
(`AnAppendThatFailedAfterItsDeadlineIsLaidWhenAskedAgain`), two sessions sharing one attempt
(`AnAppendKeptForItsSessionIsNotAnothersAnswer`), and an append held alike after one that differs left out of the merge
(`AnAppendHeldAlikeAfterOneThatDiffersIsKept`). Green on mars, Dannan 0.14.2 and Dagda 0.8.5: `check` clean, `release`
438 of 438 (45 more than the last gate). The fuzz target was checked with `-fsyntax-only`; it was not run.

- An `O_APPEND` write is laid at the end the file has when it commits. Two sides' appends all stand, in M.7's order,
  with no conflict; the pieces of one write stay together by their group.
- An append is named by its session and a number. One whose answer was lost is asked again under its name and lands once.
- The filesystem queues a file's appends: a look waits for one being committed, and settles one in doubt first.
- A keyed log's merge leaves out the appends both sides hold alike from the first, so it costs what was appended. When
  that run would move, the merge is done again with every entry.
- Mended with it (K.9): a file removed while open lost its keyed extents and its extended attributes; its kept copy
  now holds them.

## The range merge on the merged engine (M.7a, M.24, 2026-12-23)

Decisions 63 and 68 to 70. Red first: on the old code 7 of the first 8 range tests failed on their merge asserts and
367 passed (`TwoRewritesAreNeverMixed` is a guard, green on both). Then each of eight handlings was taken out in turn,
each caught by at least one test: the punch that sets the size, each losing side kept, the times rule, an entry past
the size last set, joined stamps, the attribute conflict, the stored count, the gap a write leaves. The fourth passed
unseen at first, and `AnEntryBothSidesHoldPastTheSizeLastSetStillGivesTheSize` was written for it. Green on saturn,
Dannan 0.14.2 and Dagda 0.8.5: `check` clean, `release` 393 of 393 (27 more than the last gate).

- `Ranges`, `Bounds` and `merge_ranges` (`ath/merged/ranges.h`) hold a file's ranges, each with the stamp of the change
  that made it, and merge two sides' ranges. A punched range is a record that names no DATA.
- A file's attributes carry a stamp of their own and merge beside its data. mtime and ctime are the later of the two
  sides' unless a caller set them.
- Where one range lost, the losing side's file is kept whole as a conflict; where each side lost one, both are kept.
- A keyed file's merge reads and writes only the entries that differ; an entry both heads hold alike still counts
  towards the size.

## Hard links on the merged engine (M.14, 2026-12-22)

Decisions 62 and 66. Red first: on HEAD's edit, the 5 new edit tests failed and the rest passed (350). Each of
the 11 new merge and convergence tests was shown red by a mutant of merge.cpp with one handling taken out, ten in
all: unseen names stay, a brought-back file stays unnamed, an unnamed record yields, one file's names at one
place are one, a further name gives way alone, a first name gives way alone, names take part in clashes, names
renumber, a moved file's names follow, the links recount. Green on jupiter, Dannan 0.14.2 and Dagda 0.8.5:
`check` clean, `release` 366 of 366 (18 new; LinkIsNotPermitted rewritten as LinkRefusesWhatK7Refuses).

- A file's record keeps its first name; each further name is a `LinkEntry` under `'h'` and a number drawn from the
  files' space, which is its listing key and readdir cookie. A name entry says which (`NameLink.link`, 0 for the
  first). `FileRecord.links` counts the further names; nlink is the named first plus links. A record left unnamed
  (its first name unlinked while others stand) is valid only while it has further names.
- The edit gives link, unlink, rename and exchange by name entry: unlinking the first name of a file with others
  leaves it unnamed; its last name takes the file.
- The merge settles further names one by one as files: one side's unseen name stays, a name both hold takes the
  standing side's place, a name standing for a removed file brings it back unnamed. An unnamed record yields to a
  rename it did not see. Names renumber where a file or another name holds their number, and follow a moved file.
  A name of a file holding others gives way alone, kept as a name conflict; two names of one file at one place
  are one. Every file whose names changed is recounted; one left with none is removed.
- `MergedConvergenceTest`'s whole-head check counts names; fixed a GCC maybe-uninitialized error in rename.

## Extended attributes as entries (M.27, 2026-12-22)

Decision 65. Red first: with the leftover-entry check taken out of `Edit::make`'s draw, 1 failed of 348, the draw
test alone. Green on jupiter, Dannan 0.14.2 and Dagda 0.8.5: `check` clean, `release` 348 of 348 (7 new).

- A merged-engine attribute is its own entry, `'a' ino name`, holding the value; a conflict's alternative keeps its
  attributes under `'b' conflict_key name`. `FileRecord` holds none, so a file has no count or total bound but the
  space (Part 1, XFS's); a value is bounded by `volume.xattr_value_max`. The stored form stays version 1.
- A listing past 65,536 bytes of names, each with its NUL, counting only the names the caller may see, is too
  big (`E2BIG`), on both engines. A name holding NUL is refused as invalid.
- The merge treats extent and attribute entries alike as a file's content (M.24, M.25): a content conflict copies
  the losing side's attributes under the conflict, a moved file takes them, and a dropped conflict erases them.
- A make draws again past a number that still holds content entries an unlinked file left, and so does the merge's
  renumbering (M.18): a latent fault, now proved by its own test.

## 24-bit prefixes and a further prefix when one fills (M.18, 2026-12-22)

Decision 64, and the next limit fix after decision 63. Red first: with `Engine::extend` stubbed to "spent" (the old
handling), 5 failed of 341. Two were the full-prefix reds and one was the stub's own claim count. The other two
were test faults, fixed: an iterator pair taken from two temporaries, and a listing order that came from the seed.
Green on saturn, Dannan 0.14.2 and Dagda 0.8.5: `check` clean, `release` 341 of 341 (6 new).

- An inode number is a 24-bit prefix above a 40-bit counter, so a volume numbers 2^64 files less a few reserved.
  `Head::prefixes` is `std::map<Prefix, NodeId>`. A node may hold several prefixes and numbers under its newest
  (`newest_prefix`).
- The stored form is a count, then the prefix and its node, ascending. It refuses a prefix of 0, one past
  2^24 - 1, and any out of order. The form stays version 1 (never deployed).
- When a make finds every draw held (`Edit::draws_max`, now public), it says `full()`. The engine then claims one
  more prefix through `Joining::extend` and retries once:
  - no prefix left: no_space;
  - no majority for the claim: read_only.
- `PrefixClaim::claim(index, above)` gives the same answer for the same index, and nothing when every prefix is
  spent. Joining keeps each claimed prefix the head lacks, and adds them all in its reconfigure. It claims nothing
  while one is pending.
- A merge joins the prefix maps. It refuses one prefix given to two nodes.

## The limits in the volume record (M.26, 2026-12-13)

Decision 63's next limit fix. Gate on the cluster: `check` passed, `release` 335 of 335 (8 new).

- `meta::Limits` (name, link target, attribute value, link count) is written in the volume's record at founding and
  judges every operation in both engines; statfs reports the volume's name limit. Defaults are Part 1's.
- The ranges: name 14 to 255, link target 255 to 4,095, attribute value 1 to 65,536 (the kernel's most bounds the
  first three), links 8 to 2^32 - 1. `meta::limits_fault` checks them, and `volume_fault` with it; the settings
  `volume.name_max`, `volume.symlink_max`, `volume.xattr_value_max` and `volume.link_max` refuse what is outside.
- The record grew by four u32s and stays version 1 (never deployed). `Volume` has an explicit constructor, so
  `Volume{size}` takes the default limits without a missing-initializer warning.
- The merged Edit reads the record once per edit, lazily; link count sums are 64-bit. The 64-bit sums in the
  merged engine have no test of their own (it would need 2^32 subdirectories).

## The first capability fixes: truncate, the libath read, M.5 (2026-12-13)

Decision 63, each seen red first (5 red, 322 passing, on HEAD's code with the new tests).

- A truncate or punch of any size is one commit (M.22): `EditMutation::delta()` gives no delta past
  `delta_changes_max`, as the merge already did, and Dagda sends the head whole (its H9, confirmed for 0.9.0).
- libath reads to the end (M.23): parts of `io_max`, each from one snapshot, up to `fs::Limits::read_max` (Linux's
  MAX_RW_COUNT); a part that fails after others read answers a short count. The two tests that asserted the 1 MiB cap
  now assert the ruling.
- M.5 no longer claims `EFBIG` for a write larger than the spool; no spool is built yet.

Gate on saturn, Dannan 0.14.2 and Dagda 0.8.5: `check` clean, `release` 327 of 327.

## Dannan pinned at 0.14.2 (2026-12-13)

`CMakeLists.txt` (the minimum found), the CI workflow and the build node's packages pin Dannan 0.14.2, from 0.14.1:
it mends the HTTP server of 0.13.0 to 0.14.1, which kept an exchange's in-flight place when the exchange ended badly
and refused everything after 256. Dagda 0.8.5's packages accept it. Gate on a fresh tree, Dannan 0.14.2 and Dagda
0.8.5: `release` 322 of 322, none disabled.

## Dagda pinned at 0.8.5 (2026-12-13)

`CMakeLists.txt` and the CI workflow pin Dagda 0.8.5 (on Dannan 0.14.1), from 0.8.2. The first run on the new pin
aborted in the three-node harness: valgrind showed libdagda 0.8.5 writing past a 3,616-byte `dagda::Node` that the
test objects allocated, where 0.8.5's header gives 3,864. The objects were 0.8.2's. The build node's unpacked
packages keep their packaged file times, older than the objects, so nothing was recompiled. The build tree is now
removed whenever the pins change. Gate on a fresh tree: `release` 322 of 322, none disabled.

## athd's unit waits for time sync (2026-12-13)

Decision 56. `debian/athd.service` wants and starts after `time-sync.target`, without requiring it; the README says
how to enable the time daemon's wait service. Proved red on the old unit and green on the new. Gate: `check` and
`release` 322 of 322, none disabled, on a build node.

## Merge paths forced one by one, and M.3 mended (2026-12-13)

Decisions 53 to 55. `merged_convergence_test`'s five random schedules became 13 scenarios, each naming the merge
path it forces: settle (one side, unseen change, content on either side, name), restore_parents, undo_cycles,
resolve_clashes (two files, a directory holding entries over a file, two such directories renamed beside),
settle and resolve_clashes together, settle_conflicts (a conflict going with its file, the later alternative
superseding) and merge order ((a + b) + c against a + (b + c)). Each went red once with its path's handling taken
out of `merge.cpp` (14 mutations, `build/mutate.py`, none committed). The merge-order scenario found conflicts'
`installed` depending on the order of merges; the merge now sets it to what stands over the alternative
(decision 55). `tools/ci.sh signed-char` added (decision 53). Renumbering (decision 51) is proved in
`merged_merge_test`; the engine's operations cannot force it here. Gate: `check`, `release` 321 of 321, and
`signed-char` 322 of 322 with the unit's time-sync test (below), none disabled, on a build node.

## 4b step 8 (e): ESTALE for a handle on the number a file left (2026-12-11)

Decision 52. `meta::InodeRef` (a number and an expected generation, 0 for any) names every inode on the metadata
port; `Attr` carries the generation. The merged engine's `Edit` refuses stale a ref whose generation differs from
`generation_of(born)` (a fixed mix of the birth, never 0; `mix` now shared in `format.h`), before any change. The
agreed engine's Namespace answers generation 1. The Filesystem keeps the generation an open found and names it on
the read's extents, the append's getattr and each commit, so a commit to a file that left the number is refused and
its buffer dropped. The mount keeps the generation of the kernel's last entry (`Known::generation`) and names it on
every request, each try made on its strand; the FUSE entry carries it. `MetadataFake` checks refs and has
`rebirth(ino)`. Proved: a ref of another generation stale on every edit operation with nothing changed, the
generation following birth and surviving changes, and through the mount ESTALE on getattr, setattr, flush and read
with the other file untouched, a fresh lookup naming the new file. Gate: `check` and `release` 313 of 313, none
disabled, on a build node.

## 4b step 8 (a) to (d): drawn inode numbers and renumbering at the merge (2026-12-11)

Decisions 50 and 51. The form at version 1 in place: `FileRecord` carries `born`, `Head` and `HeadDelta` carry no
counters. A make draws its 48-bit counter under the node's prefix through an injected `Edit::Draw` (EditMutation and
Engine take it; `test::DrawFake` in tests), draws again past a held or unusable number, at most 32 times, then
answers ENOSPC; `counter_usable` is shared by the make and the merge. The merge treats two records under one number
with different births as two files and moves the later born to a number derived from (number, birth) by a fixed
mixer, past any number either head holds for another file, with its children, extents and conflicts. Proved: the
restore test enabled (the fake restoring under a new dot author, as Dagda 0.8.6's guard), a collision alike in either
order, a moved directory keeping its child and a later merge finding it where it moved, a moved conflict, a moved
keyed file's entries; the readdir test given rising draws. Gate: `check` and `release` 309 of 309, none disabled, on
a build node. Left: (e), ESTALE for a handle on the number a file left; the root's wiring of the draw (step 3).

## 4b step 7a: a joiner's prefix (2026-12-11)

`ath/merged/joining.{h,cpp}`: the `PrefixClaim` port and `Joining`, the engine claiming before a joiner's first
make, `node::space_spec`'s reconfigure writing the prefix as a Dagda policy commit (decision 48), a fake register.
Proved: a joiner numbers under the prefix after the highest, claims once, a failed claim makes nothing and is asked
again, only a head lacking the prefix is changed; a fresh node replacing a gone founder adopts the head and claims.
A restore test added disabled, run once red (the file made before the restore lost). Gate: `check` and `release`
300 of 300, one disabled, on a build node; 4c5865e.

## 4b step 6: the three-node harness (2026-12-11)

`ath/test/merged_nodes_test.cpp`, three real `dagda::Node`s in one binary on Dagda's SimStore over Dannan's SimNodes
(decision 47), chosen over loopback because only the simulated world splits and heals and gives node ids before
start. Proved: one volume founded alike; a change seen everywhere; both sides of a split kept, a name made on both
naming one file; a silent peer holding no commit and catching up; commits with whichever nodes remain, one alone
included; a touch while the holder's node is away; EISDIR and ENOTDIR renames across nodes; a wiped store recovering
the namespace; a 40-change burst caught up within 20 s; one reconciliation under concurrent reads; a peer that
never answers costing one wait; three nodes each cut off reconciling. A fresh node replacing a gone founder adopts
the founders' head unmoved and recovers the namespace, and makes nothing without a prefix (the whole case waits on
step 7). Gate: `check` and `release` 295 of 295 (one disabled) on a build node; d59ff35.

## Extents as tree keys and the full file size (2026-12-10, decisions 37, 38, 40 to 43)

- 38: the largest file is 2^63 - 1 bytes.
- 40-1, the format: `ExtentEntry`, Item's fifth alternative (tag 5); key `'e' ino end`, 17 bytes, an extent keyed
  by its end offset; `FileRecord::keyed` and `stored`, tree form `extents_keyed` 3. valid_key, valid_entry and
  record_fault check it; fuzz seeds added.
- 40-2, the edit: a record holding more than `held_extents_max` (64) extents keys them. Write, punch and a size
  change scan only their range from `extent_key(ino, from)` and rewrite only the entries the range's ends cut.
  No change is refused for its size (decision 42). Unlink leaves the entries for collection (decision 41).
- 40-3, the merge: content is whole-file by stamp (M.7). The side whose content stands brings its 'e' entries
  where the heads differ, erasing what the primary has and it lacks, and claiming the pieces it brings.
- 40-4, conflicts: a keyed loser's extents are `'y' ino kind dot end` entries under the conflict's 42-byte key
  (decision 43). A conflict the merge makes copies them, one taken from the secondary brings them, and one dropped
  erases them; remove_file erases a file's 'y' entries.
- 40-4, the ranged read: the port's `extents(ino, offset, length)` answers `data::ExtentRange`, the size and every
  extent overlapping the range in one snapshot, the length cut to `meta::extents_range_max` (1 MiB). There is no
  4,096 cap and no `again`. A read is cut to that length. The mount sets max_read to 1 MiB on Linux in both its
  mount option and init, since the kernel takes a short read as the end of the file.
- `docs/operations.md` M.21 to M.25 state how a file's extents are held.
- Gate on a build node: `tools/ci.sh check` passed and `release` passed 252 of 252.

## GitHub CI (2026-12-10, decision 36)

- `.github/workflows/ci.yml`: on pushes to develop and main, the release build and `ath_tests` on the arm64 runner
  in debian:trixie, with Dannan 0.14.1 and Dagda 0.8.2 from apt. It gates nothing.
- Its commands first ran in a trixie container on a build node: 229 tests, 224 passed, 5 skipped. The skips are
  the FuseSessionTest cases, which mount for real and need root and /dev/fuse; they run in the node gate.
- The first hosted run, 48642839956 for ea36c29: success in 1m40s. Its Node 20 warning is answered by moving to
  actions/checkout@v5 (b28ead0).

## Branch feature/3c-1 deleted (2026-12-10, the branches order)

- Tom's ruling on squash-merged branches: "Delete after a check", confirmed by Tom for this branch.
- The check: its draft, 42f49da (Draft libath's file layer), is in develop by patch (`git cherry`); its tip,
  196e4ae, only removed `.github/workflows/ci.yml` and `codeql.yml`, and develop holds neither on GitHub or the
  forge. Deleted on both servers and locally.

## Step 3d-2: the FUSE adapter (2026-12-10)

- `ath/adapters/fuse_session.{h,cpp}`: `FuseSession`, libfuse 3's low-level session over `mount::Mount`
  (FUSE_USE_VERSION 317, libfuse 3.17 or later through pkg-config, Linux only). `FuseReply` answers each request
  once, takes back its interrupt function first, and holds the session so a late answer goes to a closed channel; a
  reply dropped unanswered answers EIO. Entry and attribute timeouts are 0, files open with direct_io, init clears
  writeback caching, ACLs and kernel locks; unserved operations answer ENOSYS.
- The lifecycle, from Macha 0.97.2's: a preflight that detaches a stale mount of Ath's and refuses another
  filesystem at the path; fail_closed (the covered directory made immutable while mounted); the loop and a watch of
  /proc/self/mountinfo (POLLPRI and a wake pipe, no polling) on the adapter's threads; a mount covered by another is
  ended through fusectl, never unmounted; a loop that ends unasked posts `lost` once. stop() unmounts only its own
  mount at the top.
- `ath/mount/mount_table.{h,cpp}`: mountinfo read as untrusted text (unescape, topmost mount and its device), with
  fuzz target `mount_table`.
- `tools/ci.sh check` now takes clang-format-19 where a node has no unversioned clang-format.
- Gate: `check` passed and `release` 229 of 229 (211 before), the five FuseSessionTest cases mounting for real on a
  build node, against Dannan 0.14.1 and Dagda 0.8.2.
- Merged to develop in f63b757 and pushed to both remotes. Branch `feature/fuse` (tip d75bc25, local only, merged
  whole) deleted under the branches order.

## Branches cleaned (2026-12-10, the branches order)

- Compared GitHub and the forge: develop matched (429ab37); feature/3c-1 (196e4ae) was missing on the forge and was
  pushed there by name. No tags or pull requests on GitHub.
- Deleted locally: feature/mount at f13e057, an ancestor of develop on both servers, never pushed.
- Kept: feature/3c-1 (196e4ae): 42f49da is in develop as a patch-equal commit, but its tip, which removes the old
  hosted CI workflows, is not an ancestor; it is reported to the coordinator, not deleted. feature/fuse and
  feature/extent-tree hold unmerged work.

## Step 3d-1: the mount over Filesystem (2026-12-10)

- `ath/mount/`: `mount::Mount` takes each kernel request as values and a `Reply` port (`reply.h`), and answers it
  once through one session's `fs::Filesystem`. `errno_of` maps every `meta::Error` to its own errno (ENFILE, EBADF;
  ENOATTR where the platform has it).
- Lookup counts (N.1, N.3, L.3): an entry raises the inode's count, readdirplus every entry it sent but `.` and `..`;
  forget lowers it. The session holds an inode while its count is above 0, one hold or let-go in flight per inode,
  through the new `Filesystem::hold` and `let_go`; a file with no names goes with its last count (K.9).
- A request the engine did not decide waits for the cluster on one `when_reachable` subscription and is tried again
  (C.7), or answers EIO on a mount set not to wait; under decision 35 a change that timed out answers EIO. An interrupt
  while waiting answers EINTR (C.5); past the in-flight bound a request answers EAGAIN (C.8). X.4's size 0 and ERANGE,
  fallocate's punch, zero and zero_keep_size, statfs with an injected capacity (F.1).
- The gate's first run failed on GCC's `-Wshadow` (callback parameters named as the enclosing request). It also found a
  race in the 4a-5 test fixture: an answer posted to the caller's thread could run before the call returned and read as
  inline. Inline is now told by the calling thread's id.
- Gate: `check` passed and `release` 211 of 211 (187 before; `mount_mount_test` 24) on a build node, against Dannan
  0.14.1 and Dagda 0.8.2.

## Step 4a-5: the data adapter to Dagda's objects (2026-12-10)

- `ath/adapters/object_piece_store.{h,cpp}`: `ObjectPieceStore`, `data::PieceStore` over `dagda::Context::Objects`. A
  put writes at the replicated level in the work class's frame and answers Dagda's 32-byte object id; a get reads the
  whole object and answers the range. Refusals known at once (empty bytes, control work, a bad id, a deadline that is
  not positive) are posted, never inline; Dagda's throws and read ends map to faults, unavailable meaning try again,
  never gone.
- The first run's failure was the test's: a cluster of one never answers not_found (it asks no peer), so that case
  runs on two nodes. Dagda confirms it a defect, fixed in the first patch after 0.8.3; the one-node case is added then.
- Gate: `check` passed and `release` 187 of 187 (182 before; `adapters_object_piece_store_test` 5) on a build node,
  against Dannan 0.14.1 and Dagda 0.8.2.

## Step 4a-4: the merged engine (2026-12-08)

- `ath/merged/engine.{h,cpp}`: `merged::Engine`, `meta::Metadata` over the namespace's Heads space behind the `Heads`
  port. Every operation runs on the work executor and answers the caller's by the deadline (timed_out first skips the
  work); reads on this node's own head (M.1), changes one commit of an EditMutation, a refusal committing nothing, a
  space that throws answering unavailable. Holds node-local and bounded (`Limits::holds_max`, too_many_files past
  it); a held file whose last name goes here is kept as a one-record tree in memory, taken inside the commit, and
  getattr, readlink, xattrs, extents, setattr, write and punch run on it at nlink 0 until its last hold goes (K.9).
  `founding()` builds the first head: the root, prefixes 1..N in NodeId order (decision 29).
- `ath/merged/space_heads.{h,cpp}`: the `Heads` adapter over `dagda::heads::Space` (`local()` and a reader per call,
  `mutate_delta`). `test/fakes/merged_fakes.h`: `HeadsFake`, a mutation attempt run on a head in memory.
- The gate's failures were the test's: a reference into a temporary head, and a listing expected without `.` and `..`
  (L.1). jupiter's clang-format is under `/usr/lib/llvm-19/bin`, off its default PATH.
- Gate: `check` passed and `release` 182 of 182 (171 before; `merged_engine_test` 11) on a build node, against
  Dannan 0.14.1 and Dagda 0.8.2.

## Step 4a-3: the merged engine's merge (2026-12-08)

- `ath/merged/merge.{h,cpp}`: `merged::Merge`, Dagda's `heads::Merge` for the namespace, a function of the two heads
  alone. M.8 by clock coverage (a removal stands only when the remover saw both of the file's stamps); name and content
  each from one side, by coverage, then dominance, then the later stamp; M.7 content conflicts only when neither saw
  the other; M.10 removed parents restored; M.11a cycles undone, the earlier move kept as a cycle conflict; M.11 name
  clashes (a directory holding entries keeps the name; a losing one is renamed `<name>.conflict-<hex ino>`, M.11b);
  directory counts recounted by delta; conflicts one side alone holds dropped when the other saw both halves. Clocks
  joined, prefixes unioned (one prefix on two nodes refuses the merge), counters the max; a HeadDelta against the
  primary when the floor and prefixes are unchanged. Conflicts standing are not counted.
- The gate's one failure was the test's: Dannan's Hash256 keeps its array in `bytes`.
- Gate: `check` passed and `release` 171 of 171 (158 before; `merged_merge_test` 13) on a build node, against
  Dannan 0.14.1 and Dagda 0.8.2.

## Step 4a-2: the merged engine's change and mutation (2026-12-08)

- `ath/meta/rules.{h,cpp}`: the rules on one inode (permission, make's attributes with K.2's set-group-ID
  inheritance, setattr's refusals and effects, a write's clearing of set-user-ID and set-group-ID) as plain
  functions; `meta::Namespace` now decides by them.
- FileRecord gains a directory's `subdirs` and `entries`, so T.1's nlink and a directory's size need no walk.
- `merged::Edit`: every metadata operation over a head's tree, its change set an overlay its own reads see first; a
  refusal changes nothing. A node with no prefix (prefix 0) makes nothing: `read_only` (decision 29). A file has
  one name (M.14); atime is mtime (M.19); removed records are handed to the engine (K.9).
- `merged::EditMutation`: a Dagda Heads mutation running one operation through an Edit: a refusal throws `Refused`,
  the counter moves only when a file was made, the delta is exactly the head change, and written pieces are claimed.
- The gate's three failures were the tests': mkdir takes S_ISGID from its parent only, so the test now sets it by
  chmod; readdir of a non-directory was asked of an inode that was not the file; 1010 bytes are 2 blocks, not 3.
- Gate: `check` passed and `release` 158 of 158 (132 before; `merged_edit_test` 26) on a build node, against
  Dannan 0.14.1 and Dagda 0.8.2.

## Step 4a-1: the merged engine's stored form (2026-12-08)

- `ath/merged/format.h`: Stamp, FileRecord, the Item variant (record, name entry, listing entry, conflict), the
  four key forms of decision 30, the tree value codec (extents inline up to the form's bound, else a child sequence
  of 96-byte records), Head with decision 29's prefixes in the policy field and per-prefix counters, HeadDelta, and
  the Dagda Codec; replica magics of Ath's own.
- A clock is refused unless in its written order, so every form taken reads back to its own bytes (Dagda's reader
  accepts any order; Ath checks it by re-encoding, not by a second parser).
- Fuzz target `merged_format` (head, delta, flat item, tree item; canonical re-encode, shape and skip against
  decode), smoked by the suite.
- Gate: `check` passed and `release` 132 of 132 (105 before; `merged_format_test` 27) on a build node, against
  Dannan 0.14.1 and Dagda 0.8.2.

## Step 3c-1: libath's file layer (2026-12-08)

- `fs::StagePins` and `fs::Cutter` ports with fakes; `fs::WriteBuffer`; `fs::Filesystem` (open handles bounded,
  buffered writes read back before a flush, flush rounds that cut, store, stage, commit and unstage each piece,
  a failed flush keeping its bytes); `meta::Error` gains `too_many_files` and `bad_handle`.
- The gate found a defect: a flush pinned an empty object id, because the stage call passed the id by reference
  while its callback took the piece by move (argument order is unspecified; GCC moved first). Fixed by copying the
  id; `AFlushCommitsEveryBufferedByte` caught it.
- Gate: `check` passed and `release` 105 of 105 (71 before; `fs_write_buffer_test` 9, `fs_filesystem_test` 25) on a
  build node, against Dannan 0.14.1 and Dagda 0.8.2.

## Dagda repinned to 0.8.2 (2026-12-08)

- The maintainer's update order. Dagda 0.8.2 (tag 9b6a42c, on Dannan 0.14.x, contract 8) replaces 0.8.1, which was
  never packaged; it adds the register-space collector Dagda always runs. No Ath code changed.
- `CMakeLists.txt` pins `dagda 0.8.2` exactly; the workflows install `libdagda-dev=0.8.2 libdagda0.8.2`. Until the
  signed upload reaches apt, the build nodes unpack the staged debs into Ath's private prefix.
- Gate: `check` passed and `release` 71 of 71 on a build node, against the staged 0.8.2 debs and Dannan 0.14.1.

## Step 3b: the metadata port and its fake (2026-12-07)

- `ath/meta/ports.h`: the metadata port (design 4.4) at the level of inodes, answered in two layers: the Outcome's
  fault says whether the engine decided, the `Reply` inside carries the POSIX decision (`meta::Error`, stable
  numbers). Holds per session for an open file's lifetime (K.9).
- `ath/meta/namespace.{h,cpp}`: the operation rules as plain code over an in-memory namespace, each member one step
  that changes nothing when it refuses: names (C.1), lookup, listings with cookies that survive change (L.1 to L.3),
  create, mknod, mkdir, symlink, link, unlink, rmdir, rename with its flags (R.2 to R.9), ownership and times (T.2 to
  T.5), extended attribute namespaces (X.1 to X.5), writes and punches over the extent map (D.5, D.6, D.9), statfs.
- `ath/test/fakes/meta_fakes.h`: an engine over one namespace that posts every answer, fails calls without change,
  and holds answers back; a settable wall clock.
- Gate: `check` passed and `release` 71 of 71 on a build node.

## Step 3a: the data layer (2026-12-07)

- `ath/data/ports.h`: the `Hash` port (the shape of Dannan 0.15.0's `crypto::Hash`) and the `PieceStore` port;
  `PieceRef` (the SHA-256 name, the opaque object id, the size).
- `ath/data/extent_map.{h,cpp}`: the extent map (design 4.9, decision 13), with holes, joining, punch, truncate,
  SEEK_DATA and SEEK_HOLE, a bound of 4096 extents, and stored form version 1, which refuses what a write could not
  have made.
- `ath/adapters/sha256_hash`: the real hash, over Dannan's `identity::sha256`. Fakes in `ath/test/fakes/`.
- The first fuzz target, `extent_map` (a taken form is canonical), with `ath/fuzz/` building `ath_fuzz_<target>` and
  the suite smoking every target.
- Gate: `check` passed and `release` 34 of 34 on a build node.

## Linking the stack as packages (2026-12-07)

- CMake finds Dannan (0.14) and Dagda (0.7.1, exact) with `find_package`; FetchContent and the `boost` step are gone.
- `tools/ci.sh` takes `ATH_PREFIX_PATH`, and the sanitizer prefixes for asan, tsan and fuzz.
- The GitHub workflows install `dannan-boost1.92-dev`, `libdannan-dev` 0.14.1 and `libdagda-dev` 0.7.1 from the
  tomcully.com repository; the ASan and TSan jobs wait for sanitized packages.
- Gate: `release` 7 of 7 on a build node, against the packages unpacked to a private prefix.

## Step 2: the operation tables (2026-12-07)

- `docs/operations.md`: the common rules, POSIX's table for the agreed engine and the merged engine's own (M.1 to
  M.20 with lettered additions), each rule with an identifier for tests to cite. Part 3 reviewed by the Macha session
  against Macha's code; decisions 16 to 22. No gate: documents only.

## Step 2, part: Macha's map answered (2026-12-06)

- Macha's map of its filesystem (`docs/ath-map.md`) read; its eleven questions answered; the rulings it raised
  recorded as decisions 9 to 13 and 15. No gate: documents only.

## Step 1: the skeleton (2026-12-06)

- The standard C++20 stack skeleton, from tir-ml's: CMake with Dannan 0.14.0 and Dagda 0.7.1 fetched at their tags,
  the sanitizer switch, the warnings target; libath (`ath/`, the version only), `athd` on Dannan's node-program
  helper, serving nothing; `ath_tests` with the version, the daemon's `--version`, and the IoC check (with a FUSE
  pattern added: only the FUSE adapter names libfuse); `tools/ci.sh`; the CI, CodeQL and Dependabot workflows;
  `CLAUDE.md`, `CONTRIBUTING.md`, `docs/principles-and-laws.md` stated for a filesystem with Ath's invariants.
- Gates: `release` 7 of 7 passed; `check` passed.

## The design (2026-12-06)

- `TODO/2026-12-06-design.md`: what Ath is, the decisions, what it stands on (checked against Dannan 0.14.0, Dagda
  0.7.1 and Macha), the architecture, moving Macha's filesystem, the order of work, proof and invariants. The
  Dannan, Dagda and Macha sessions' answers are folded in.
