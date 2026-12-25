# A machine that mounts a volume and stores nothing

Draft 5 (2026-12-25): "Step 4: the client's side" is accepted with the coordinator's two mends (decision 89); the rest
is accepted too (decisions 84 to 88). The coordinator accepted draft 1: a client, not a member, and
the line as cut. It covers the merged engine. Everything here is from reading the design, `docs/operations.md` and the
code; nothing was run.

**Proposal.** A mount-only machine is a client, as design 4.1 has it: `athd` with a mount and no store, connected to
any one store node, under a capability. It is not a member of the Dannan cluster. "Mount-only node" is therefore a
misnomer, and the rest of this paper says client.

## What it holds

| Holds | Does not hold |
|---|---|
| Its certificate and key, and its capability | The cluster key, or a Dannan node id in the roster |
| The addresses of some store nodes, any of them | A vote, or a place in any majority |
| In memory: open files, bytes not yet flushed, the names of its locks, a clock of what it has seen | Pieces, tree nodes, the volume's head |
| | Inode prefixes: the store node numbers what the client makes (M.18) |

Nothing on its disk belongs to the volume. If the client crashes, it loses what it had not flushed, as any POSIX
machine does. I advise against a durable spool on the client: `fsync` would then vouch for a disk the cluster cannot
read.

## Why it is not a special member

| | A client (proposed) | A member that stores nothing |
|---|---|---|
| Goes away for a week | Its session ends; nothing else changes | Still counted: two such laptops with three store nodes make the majority three of five, so all three store nodes must be up for locks and claims |
| Metadata | None | All of it, under `Policy::every_node()` |
| Trust | Limited by its capability, enforced on a store node | Holds the cluster key, so nothing limits it |
| To the cluster | A connection | A member with an exception in every count and placement |

The second column needs a permanent role, "member that does not count", which the standing order rules out. In the
first:

- No store node is special. Every one runs the same client service, and a client may use any and move between them.
- The role is not permanent. A client becomes a store node by being given storage and joining as any joiner does
  (decision 81). A store node becomes a client by leaving the cluster, which waits on retire and drain (audit gap D).
- A client adds neither redundancy nor capacity, and takes neither away.

A store node's own mount stays in process, as now.

## Where the line is cut

The client keeps the kernel's side: `mount::Mount`, and `fs::Filesystem` with its buffers, cutting and flushes. The
store node keeps everything that must be trusted.

| Port of `fs::Filesystem` | On the client | On the store node |
|---|---|---|
| `meta::Metadata` | Sends the call | Checks the capability, then runs the engine |
| `data::PieceStore`, `StagePins` | Sends or asks for bytes | Checks the piece is one this session may have, names it by its own hash, stages it and stores it |
| `lock::Locks` | Sends the ask | Runs one `Locks` for the session |

The lock registers themselves are never exposed: a client that could write a lock table could remove anyone's lock.
So `Locks`, a concrete class today, needs an interface at that point. It gains a second implementation, so the
interface is earned.

A read names a file and a range, not only a piece's hash. Otherwise a client could read any piece whose hash it knew.

The store node checks uid, gid, subtree, read-only and expiry. Within those limits, the client's kernel checks mode
bits (C.4). A client whose capability allows any uid is trusted to say who is asking, as with NFS `sys`: such a
capability is equal to root within its subtree. The docs say so, and issuing one needs a setting of its own.

## How an inode is named (accepted, decision 87)

Step 2's messages name an inode by its number and generation alone. A client can guess those, and so reach a file outside
its subtree. Design 4.3 already asks for more: a handle, given only for an inode the client reached from its root, which a
store node can authenticate.

- **The handle** is the inode, its generation and an authenticator over both, the volume and the capability. The key is
  the cluster's, so any store node can check a handle another one gave, and a move needs no table. A set of reached
  inodes kept by the session would be simpler, but the next store node would not have it.
- **Where given:** in the answers to `Begin` (the subtree's root), `Lookup`, `Readdir`, `Make` and `Link`. Every request
  that names an inode carries its handle; one that does not check is refused as `ESTALE`, before the engine is asked.
- **A directory** is also confirmed on each use to lie inside the subtree, by its chain of parents (4.3), so one moved out
  stops working. `..` of the subtree's root is the root itself.
- **A file** is not: it may have several names, and has no one parent. A client that reached it keeps it until its
  capability ends, even if it is then moved out of the subtree. That is the price, and the docs must say it.
- **Pieces:** `Write` and `Append` may name only a piece this session staged. Otherwise a client could read any piece
  whose id it knew, by writing it into a file of its own. After a move, the client puts the piece again.

It changes the messages' form, which nothing uses yet. Dannan 0.15.0 has what it needs: `crypto::Mac`, and
`Identity::derive_key(label)`, the same key on every node, derived from the cluster key. A store node that holds no
cluster key (joined by certificate alone) has no such key: `derive_key` throws there. Such a node serves no
clients, and says so at its start. A new cluster key ends every handle: the client is told `ESTALE` and looks up again.

## What it promises while connected

- **write** returns once the bytes are in the client's memory, within its bound (M.5's wait when full).
- **Its own changes** are seen at once (M.2), and other nodes' as the store node it uses sees them.
- **Locks and cluster-wide `O_EXCL`** are as on a store node (M.15, M.16).
- **fsync** answers once the store node has the change (M.4), as on a store node (Tom, decision 86). A client's program
  outlives its store node, so a store node lost for good can lose a change the client was told was saved.

## What it promises when cut off

**From one store node.** The client connects to another and gives it its session and its clock. The new node first
waits until its own head covers the clock (`Fence::reach`), so the client never sees its own changes disappear.

| At the move | What happens |
|---|---|
| Bytes not flushed | Still in the client; flushed through the new node |
| A write at an offset whose answer was lost | Sent again with the clock of its first sending, and laid only where nothing newer stands (below) |
| An append, or a change of names, whose answer was lost | `EIO`, not retried, as a mount does today for a change that timed out. Back on the same node, the request's number finds the first answer |
| Changes only the lost node had | The new node cannot reach the clock. The request waits by C.7 or gives `EIO` at its deadline. If the operator declares the lost node gone, the client remounts |
| Locks | Kept, if the new node takes them over while the old lease stands; otherwise lost by M.16 |
| A file unlinked while open | Lost: the copy is in the old node's memory (K.9), so its descriptors answer `ESTALE` |

**A write sent again** must not cover a newer write. The client sends with it the clock it had when it first sent it.
Every extent carries the stamp of the change that wrote it (M.7a), so the store node lays the bytes only over the parts
of the range whose standing change that clock covers, and leaves the rest. A hole left by a newer punch or shrink counts
as newer too, and its stamp is there to compare: a punched range is held with its stamp, and the tail stamp stands for
all past a shrink (`ath/merged/ranges.h`).

**One stamp says too much (found by reading, 2026-12-24).** A change at an offset inside a file's appends, or a new
size, fixes the appends before it in place under its own stamp (`Ranges::fix`, M.7b), though it did not write their
bytes. Say a client's write over the first of two appends is lost before it lands, and another node then writes over
the second. The first now carries the newer stamp too, so the repeat would leave it, answer success, and the client's
bytes would be nowhere.

- **Mend (accepted, decision 88):** a fixed range also keeps the stamp of the change that laid its bytes. A repeat compares that
  one; a merge goes on using the other, so M.7b does not change. It adds a field to the stored form of a range, which
  costs least now, before any release.
- **An append the client had not seen** stands where the write was aimed. To leave it and answer success would lose the
  client's bytes in silence; to lay the write over it in place would lose bytes the appender was told were saved. So the
  store node answers `EIO` and changes nothing. A merge would keep both, the append after the write (M.7b); doing the
  same here is possible later.
- **Without it:** a repeat that meets any newer range not of its own piece answers `EIO`. Nothing is lost in silence,
  but a write that was only overwritten fails too.

- If the first sending never landed, the result is this write, then the newer ones.
- If it landed, its own extents are newer than the clock, so nothing is laid twice.
- If it landed only on the lost node, and that node returns, the two sides merge by M.7a. The original has the earlier
  commit time, so it does not win over what was written after it. This needs its own forced test.

No store node has to remember a request number across the move, which a dead node could not hand over anyway.

**Sent again to the same node**, a change is done once. Each request goes in one of the session's slots, one at a time in
each, and the next request in a slot tells the node that the last one's answer came. The node keeps one answer a slot,
for changes only; a read is run again. A lock waited for all day holds up its own slot and nothing else.

The lease moves because a register names the lease, not the node. A store node must renew a client's lease only when
the client asks, never by its own timer; otherwise a dead client's locks would live as long as the node.

The last row is a named gap: CephFS, the reference, keeps such a file. No client is released without either the mend or
an explicit line in the docs. Mending it means keeping such files in the
namespace until their sessions end, which is a change to the engine and a paper of its own.

**From every store node.** Reads and changes wait and retry until the cluster returns, or give `EIO` at the deadline
if the mount is set so (C.7). An interrupt ends the wait. Writes are taken until the buffer is full, then wait. The
client serves nothing from memory as if it were current. Past the lease period its locks are lost: bytes written
under them are dropped, and those descriptors give `EIO` until closed (P.5, M.16). The cluster frees those locks a
margin later, on its own clocks.

**With the smaller side of a split.** The client has what a store node there has: reads and changes go on, locks and
cluster-wide `O_EXCL` do not, and `fsync` answers from the store node it uses.

## Step 4: the client's side (accepted, decision 89)

From reading the code; nothing was run.

**Locks at a move.** A lease renewed by the new node would be one lease with two nodes: the old one, if it still runs,
could end it, or write under it a lock the client never heard of. So **the new node moves each lock to the lease it runs for the session**, one lease for all the session's locks,
kept by the client's `Renew`, so the cost of renewal does not grow with the locks.

- A file's register names the lease each lock is under. For each lock the client names, the new node makes one change to
  that register: what stands there under the old lease and that holder is put under the new lease. The change is atomic,
  so another node's request comes wholly before it or wholly after.
- A lock is taken over only while the old lease still stands. The new node judges that as it judges any other mount's:
  its count read, and timed on this node's clock with the margin (`look_at`). A lease can also be ended by another node
  while the change is made, so the new node reads it once more after the change. An end is never undone, so a lease that
  stands then stood at the change. If it has ended, the new node gives the lock back and says it is lost.
- That nobody took the range is not enough. Another process may have tested it, or written there without asking for the
  lock, and seen it free. Whoever is told a range is free has first ended the lease in its register, so that register is
  what decides.
- The client counts its own period from before it last asked (M.16). Past it, it drops what it wrote under its locks and
  does not ask for them again.
- The answer says which ranges were found, and comes only once the new node's head covers the table's fence, as a grant's
  does. So a client whose holder had a lock, and asked for more without an answer, learns what it got and asks again.
- A holder whose first request was in doubt has no proof to show (below). If the old node did grant it, the client's own
  old lease is in its way until that ends, the configured period and margin at most: a blocking request waits, and one
  that does not wait gives `EAGAIN`.
- Nothing renews the old lease after the move. Whatever the old node still has under way is written under it, and goes
  when it ends, at most a period and a margin later.
- M.37 stays as it is.

**Proof of the old lease.** A client that could name any lease could take another's locks. So the answer to `TakeLock`
carries the lease and a proof of it, made as an inode's is (decision 87) under a label of its own, over the volume, the
capability, the session, the lease and the holder, so a proof from one session is no use in another. The new request,
`TakeOver`, carries them, with the place, the holder and its process, and the proof of the place's inode. One lock a
request, so it needs no list and no new bound.

**The client's parts**, in `ath/client/`:

| Part | Does |
|---|---|
| `Connection` (port) | Sends one message to one store node; answers with the reply, or that the node is lost. The fake now; Dannan's connector in step 5 |
| `RemoteSession` | The session: slots and numbers, the clock seen, `Begin`, `Renew` on a timer, the move, and what is sent again (M.36) |
| `RemoteMetadata`, `RemotePieces`, `RemoteLocks` | `meta::Metadata`; `data::PieceStore` with `fs::StagePins`; `lock::Locks`. Each turns a call into a request over the `RemoteSession` |

- **Slots.** Some are kept for requests that are not waits for a lock, so an unlock or a renewal always has one. With
  all in use, a request waits in a bounded queue, and past that gives `EAGAIN` (C.8).
- **Proofs** are kept by the client for each inode it holds, and go with its `Release`.
- **A move** begins the session on the next node, takes over the locks, then sends again what M.36 allows. No other
  request is sent until the locks are settled, so none passes a lock already lost.
- **Pieces not yet committed** are kept by `RemotePieces` until the commit or `unstage`, within the write buffer's
  bound. The next node answers `not_found` to a write naming one, and it is put again.

**How `RemoteSession` works** (step 4d, 2026-12-25; from reading `Requests`, `Session` and `RegisterLocks`, nothing run).
The class is `RemoteSession`, as `client::Link` is the message that makes a hard link:

- **`Connection`** connects to one of the servers, by its index, with the session's token, and sends on that connection
  only. The token goes with the connection since `Renew` carries none and the node must find the session by it.
  Connecting drops the former connection. Once lost, every request on it answers `unavailable`, and so does every
  later one until `RemoteSession` connects again. It never connects again by itself: a request must not reach a node
  that `RemoteSession` has not looked at. The loss is told at once, though nothing is under way: a change sent on a
  connection already gone would have an outcome nobody knows, and be `EIO` at a move for nothing.
- **Same session or not.** After a loss it connects to the same server and sends `Renew`. An answer other than `refused`
  means the node still has the session, so what was under way is sent again under its own numbers and slots, and each
  change is done once. `refused` means it does not: the node restarted. That is a move, even at the same address. Only
  a session not begun, or ended, answers `Renew` with `refused`; the locks never do. But a number that meets a slot
  still running is `refused` too, so the session's own requests have four slots of their own, one request at a time in
  each: `Begin`; `Hold` and `TakeOver`; `Renew`; `End`. One that was not answered is sent again under its own number.
  `Begin` has a slot to itself because it may be tried on another server while the last node still has the session and
  a `Hold` under way: forgotten there, that `Hold` would be counted twice. Another server gets `Begin` at once.
- **`Begin` always begins a new session.** A node that still has an earlier one of the same token ends that first,
  without giving up its locks (which `RegisterLocks::stop` would do): its lease runs out, and until then the locks can be
  taken over. This is a rule for the root's step.
- **Which node next.** The same one first and at once, then the others in turn, waiting longer after each round, with
  jitter from an injected draw, up to a bound. The wait starts small again, and a lost connection is made again
  at once, only when a `Renew` sent by the timer was answered since the last loss, so a server that accepts and then
  drops cannot make a spin. A control request unanswered for `silent`
  counts as a loss.
- **At a move**, before anything else is sent: `Begin` with the clock seen; `Hold` for each inode held, as many times as it
  is held, since the engine counts holds; `TakeOver` for each holder and place. The record is filled from the answers
  that pass through: holds from `Hold` and `Release`, leases and the ranges held under them from `TakeLock`, `TakeOver`,
  `Unlock` and `ForgetHolder`. So it needs nothing from the ports above it, and the root has no circle to wire. The
  ranges are needed because a holder that unlocked everything has nothing to take over, and is not told of a loss. A
  move cut off by another loss goes on where it was: each record says in which session it was last restored. A hold
  refused as `ESTALE` is M.38's file.
- **A takeover's answers.** Taken: the new lease and the ranges found. `stale`, `refused` or `failed`: lost, kept as lost and
  told to its holder (`failed`) until it is forgotten, as `RegisterLocks` does. But when an unlock of all it held was
  under way, it is taken as made, and nothing is told as lost. `timed_out`: asked
  again, until the lease's period is over. The client counts that period from when it asked the last `Renew` that was
  answered on that lease's own node; past it the lock is lost, and is not asked for. Each lock not taken over yet keeps
  the end of its own lease, so a further move does not lengthen it.
- **What was under way at a move.** Sent again with new numbers, in their order and before what waits: a read, `Put`,
  `Unstage`, `Unlock`, `ForgetHolder`, `TakeLock` (M.37), `TestLock`, `RecordFlush`, `ConfirmChange`, `LockStands`; and
  `Hold` and `Release`, which are right to send again because the record counts only what was answered. A `Write` is sent
  again with `first_sent`, the clock seen when it was first sent. An append, and a change of names or attributes, or a
  punch, answers `timed_out`: its outcome is not known, and the mount makes that `EIO` (M.36). An `InterruptLock` is
  dropped. The sorting is a visit of every kind of request, so a new kind does not compile until it is sorted.
  Whatever was never sent is only sent.
- **A `Write` answered `not_found`** is answered with its `first_sent`, so that whoever puts the piece again and repeats the
  write does not lose that clock.
- **Deadlines.** The caller is answered `timed_out` at its own deadline. Its slot stays in use until the node answers or
  the session is lost, or the slot's next request would be refused as `busy`. When the same session goes on after a
  loss, such a request is not sent again as it was, or an old change could be made after a newer one: its number and
  slot are used for an `InterruptLock` of nothing. If it had arrived, the node answers it as it was.
- **Slots and queues.** A few slots are kept for what is not a wait for a lock, and those waits have a queue of their own.
  Past a queue's bound the answer is `EAGAIN`, an unlock's too.
- **Left to `RemoteLocks` (4e).** A `TakeLock` granted after its caller was told `timed_out` or `cancelled` is given back,
  restoring what the holder had, as `RegisterLocks::give_back` does; so the late answer is passed up. A move whose
  `TakeOver` was made but not answered, followed by a move to a third node, loses that lock: the client cannot prove the
  lease it never heard of. The holder is told.

**The three ports** (step 4e; from reading the ports, `Session` and `message.h`, nothing built or run):

- **The session's number.** `hold`, `release`, `end_session`, `append`, `stage` and `unstage` are given a `SessionId`. No
  message has one: the store node uses its own for the connection's session, so the ports drop it.
- **`stage` sends nothing** and succeeds: the node stages a piece as it answers its `Put` (decision 93). `unstage` sends
  `Unstage`, of the id the node the session is on gave it, and lets the bytes kept go once unstaged as often as put.
- **`put` answers an object id**, and the `Put`'s answer is a whole `PieceRef`, the node's own hash with it. A name that is
  not the hash of the bytes sent is a failure.
- **A `Write` or an `Append` answered `not_found`** was refused before the engine was asked: its piece is not staged there.
  `RemoteMetadata` has `RemotePieces` put it again, then repeats the change, a write with the `first_sent` it was answered with.
- **Proofs are shared.** `Extents` and `Get` both name the file, and one is `RemoteMetadata`'s and the other
  `RemotePieces`'s, so what keeps the proofs is given to all three ports.
- **`TestLock`** answers a `Blocking`, a process and a range, and `Locks::test` a `Table::Conflict`.

Settled from the code (`Mount::settle` and `known_ref`, `Filesystem`, `Session::start`, `data/ports.h`):

- **How long a proof is kept.** The mount asks for its hold as soon as it has answered the kernel, and asks again when the
  cluster is reachable if that failed. So a proof is pinned from when a hold is *asked*, for as long as holds are counted,
  and otherwise kept among the most recently given or used, up to a bound (65536, a setting of the keeper's constructor).
  A hold that failed unpins what it pinned. The price: a client that is given more inodes than the bound between one
  answer and its hold is told `stale` for it. The bound is far above what is under way at once, and while the cluster is
  unreachable no new proof comes to push one out.
- **An inode with no proof kept** is answered `stale` by the client, as the store node would.
- **A second `Put` may answer another object id** as far as a client can know: `PieceStore` promises the same id only for
  bytes still held. The repeated `Write` or `Append` names the `PieceRef` the second `Put` answered, whole, since the node
  compares all of it; and an `unstage` of the first id is sent for the one the node has now.
- **`end_session` sends nothing** and answers success. The root made the `RemoteSession`, so the root stops it, after the
  `Filesystem`; that stop sends `End`, which lets go of every hold and lock, and its fault is the one to log.
- **The root.** The kernel calls its root inode 1, with any generation. A store node takes no inode without its generation,
  and a client confined to a subtree has another inode there. So the keeper is given `Begin`'s answer, and all three ports
  turn `root_ino` into that inode on the way out, a lock's place too, and that inode into `root_ino` in every attribute
  that comes back, `.` and `..` included. A client of a subtree is never given the volume's own inode 1.

- **An append repeated after a move.** `Filesystem` asks an append that was not answered again under its sequence, and the
  engine lays it once per *session*. Another store node has another session, so there it would be laid twice, against
  M.36. So `RemoteSession` keeps, for each file, the last append sent and not decided, and the session it was sent in; the
  same sequence asked in a later session is answered `io` and not sent. `Metadata::append` lets it answer that.
- **`io` ends the bytes it is about.** `Filesystem` keeps what a round could not commit and asks again. Refused with `io`,
  the answer would be the same for ever, so it drops that piece, as Linux does after a failed write-back, and every
  descriptor of the file is told once.
- **A hold in doubt** was told to its caller as not had: granted late, it is released. **A release in doubt** is answered
  as done, since the session makes it yet, on this store node or the next; asked twice it would let go of another's hold.
- **The bytes of a piece** are kept as often as it was put and not unstaged, since two files may be given the same bytes at
  once. A round that fails puts its piece again and never unstages the first, so what is kept is bounded in bytes, the
  longest kept going first. The price: a write of one that went, refused after a move, fails its flush, and the next puts it.

The classes: `RemoteVolume` (the proofs, the root's name, and the asking with both, which the three ports share),
`RemoteMetadata`, `RemotePieces` (`data::PieceStore` and `fs::StagePins`) and `RemoteLocks`.

For writing the four classes (read from `message.h`, `Session`, `RemoteSession` and `RegisterLocks`; nothing run):

- **`RemoteVolume`** is given the `RemoteSession`, `Begin`'s answer and the proofs' bound. It turns `root_ino` into the client's
  root in an operation, adds the proofs in the order of `inodes_of`, asks, keeps the proofs of an answer
  (`Response::proofs` is in the order of `inodes_of(result)`), and turns the root back in every `Attr`. The turning uses
  `inodes_in` and `attributes_in`, which point into the message, so no `Put`'s bytes are copied. The proofs are kept before the
  caller's `done` runs, since it may ask with that inode at once.
- **A proof a lock needs may outlive the hold.** An unlock or a give-back is asked until it is made, perhaps after the file's
  `Release`. So `RemoteLocks` pins the inode of a place, with `RemoteVolume`'s `pin` and `unpin`, for as long as it has a
  holder's record there; the proofs stay in one keeper.
- **`Hold` pins** when it is asked, and unpins if it is known not to have been made. One granted after its caller was told it
  was in doubt stays pinned, and `RemoteMetadata` releases it. A release of its own that was not sent is asked again when a store
  node next answers (decision 92).
- **`RemoteMetadata`** is given a function that puts a piece again, which `RemotePieces` serves; it asks a change that was
  answered `not_found` once more, and passes on a second `not_found`.
- **`Release` unpins** when its answer comes or when it is over, never when it is asked: it may be sent again.
- **Answers.** `Tested` has no owner: `Table::Conflict` is given an empty `Owner`, its process and its range. `ProvenLease` is
  success. A lock request may be answered with an `Error` (`stale`, `again`, or the capability's refusal), which
  `lock::Locks` has no place for: what `Filesystem` makes of each fault decides the mapping, to be read there first.
- **`Get`** past its extents' change is `conflict`, passed on. A `Get`, `Put` or `Unstage` answered with an `Error` is a
  failure likewise, as `PieceStore` has faults only.
- **A give-back asks** `Unlock` for each run the holder was not told it has, and `TakeLock` with `Waits::no` for each it had,
  in the weaker mode. That one cannot conflict: the holder has those bytes in that mode or a stronger one.
- **Tests** use `ClientRemoteSessionTest`'s store nodes (two real `Session`s over `ConnectionFake`). That fixture moves to
  `ath/test/fakes/` as it is, so that the ports' tests share it.

**A late grant** (from `RemoteSession::settle`, `answer`, `move_calls` and `RegisterLocks::give_back`):

- **`Answer` gains `in_doubt`:** the session answered by itself (`timed_out`, `cancelled`) a request it had sent. `ask` takes
  a second function, called once when such a request is over: answered late, dropped at a move, or at stop. A wait
  interrupted and then lost at a move is in doubt too: the last store node may have granted it.
- **`RemoteLocks` keeps what its holders were told they have**, by place and holder, and sends one holder's requests at one
  place one at a time, the next only when the one before is over. A caller still waiting is answered at its own deadline.
- **After a take in doubt it gives back before the next request**, unless the late answer was a refusal: in the range asked,
  bytes the holder did not have are unlocked, and bytes it had are asked for again in the weaker of the two modes, which is
  `RegisterLocks`'s rule. Both are harmless when nothing was granted. After a move they go to the new store node, once
  the takeovers are settled, so what a takeover found beyond what was told is given back the same way.
- **An unlock or a forget is asked again until it is made.** `RemoteSession` drops a request still queued at its deadline,
  and `lock::Locks` promises that the lock is given up all the same.

**`RemoteLocks`** (decision 94; written, `ath/client/remote_locks.h`):

- **Constructor** `RemoteLocks(RemoteVolume&, const TimeSource&, Schedule, Executor strand)`. All state is on the strand; tasks
  hold it weakly, as `RemoteSession`'s do. The schedule answers a caller still queued at its deadline and spaces retries.
- **One line per place and holder:** the queue (its first is under way), what the holder was told it has (`held`), its pid. It
  pins the place's inode when made and unpins when nothing is held or asked. With no proof to pin, a take is answered
  `refused` and an unlock or a forget success, as nothing can be held.
- **Queued:** the three takes, `unlock`, `forget`. **Not queued, asked at once:** `test`, `record`, `confirm`, `stands`, as in
  `RegisterLocks`. Tickets of `lock()` are its own, since the session's exists only once the request is asked.
- **Faults.** A fault goes through as it came, but a `try_lock` out of time is `conflict` (M.16). The error `again` is
  `unavailable`, and `conflict` for a `try_lock`; any other error is `refused`. None becomes `failed`: `Filesystem` reads
  that from `stands` as a lost lock, and would fail the descriptor until it is closed.
- **Give back** at once, as the line's first request, when a take in doubt is over with a late grant or with nothing known, or
  a grant comes after the caller was answered. If the holder had nothing at the place it is `ForgetHolder`, not `Unlock`: a
  late grant the session recorded and then lost at a move leaves the holder marked lost, `Unlock` is answered success and
  leaves the mark, and `Filesystem`, told of no lock, would never forget it, so every later take would fail.
  Otherwise `Unlock` for each run not had, and `TakeLock` with `Waits::no`, for reading, for each run had in the other mode
  than was asked: the weaker of the two is always the read. Bytes had in the mode asked need nothing.
- **A take answered `failed` when the holder was told of nothing** is followed by `ForgetHolder` too, in doubt or not: the
  store node or the session has the holder as lost, and `Filesystem` knows of nothing to forget.
- **Asked until made:** unlock, forget and each part of a give-back, with 30 s a time and a wait between that doubles from
  100 ms to 10 s. One in doubt is asked again only once it is over. The weaker `TakeLock` answered `conflict` ran out of time
  (`try_lock` answers so without a majority), so it is asked again; `failed` means the holder's locks are lost, and ends it.
  `cancelled` (stopped) and a refusal end it too: the lock then goes with the lease.
- **Price, to be weighed later:** `stands` is a round trip for each operation on a file with locks.

Its tests, red first: a lock taken, tested by another and given up; a `try_lock` out of time is a conflict; one holder's requests
go in order, one at a time; a queued caller is answered at its deadline and its take is never sent; a wait is interrupted,
queued and under way; a late grant is given back with nothing held before, with part of the range held, and with a write
turned to a read; nothing is given back after a late refusal; one granted, lost at a move and forgotten leaves the
holder able to lock again; an unlock past its deadline is made once a store node is there, before the holder's next take;
the proof outlives the file's release while a lock is held; an error is never told as `failed`; `stands` tells a lost one.

Checked in `RegisterLocks::move_over`: a takeover finds less than was recorded only after the holder's own unlock, as
nobody is granted those bytes while the old lease stands; and one that finds nothing answers `failed`. So `restore_lease`
is right. What a move does with a request whose caller was already told `timed_out`:

- **An unlock or a forget** is not sent again: made late, it could undo a lock taken since, which is why `resend` voids it
  too. What it was giving up is kept on the holder's record, unless a lock was granted after it was sent, and
  `lose_lease` takes that as given up, as it does a queued unlock's; so a holder that gave up its last bytes is not told
  that it lost them. Where the lease was not lost, the takeover says what is held, and `RemoteLocks` asks for the unlock
  again.
- **A `Release`** is kept and sent to the new node: holds count, so one made late undoes nothing newer. A `Hold` is
  dropped, as its caller was told that it has none.

**One port changes.** `data::PieceStore::get` names only an object, and a client must name the file and the place too. The
call gains them; a store node's own mount passes them and its adapter ignores them. The session's service already refuses
a piece the file does not have at that place (`OnlyTheBytesAFileHasAreReadOfAPiece`). The other way, a table on the client
from object to file, would be a second record of the extents that can go stale.

**Tests**, red first, each forced; those of the client's side over the fake connection, with real `Session`s on two nodes:

- a lock taken over is still held, and the end of its old lease does not drop it;
- one taken by another in between is lost, and the client is told;
- a takeover just past the old lease's end is refused and told as lost, though nobody took the range, and so is one whose
  old lease ends while the change is made;
- another session's proof is refused, another holder's, and a lease without one;
- a further take in doubt is found, and a late write of the old node's under the old lease goes with it;
- a first take in doubt at the move, asked again on the new node, waits, or gives `EAGAIN` if it does not wait, and is
  granted once the old lease ends;
- the new messages, malformed and oversized, are refused, and are seeds of the fuzz target;
- an unlock is sent while every other slot waits;
- a write is answered only once its engine has committed, and `fsync` only on that answer.

## Settings

`mount.servers` (addresses, any store nodes) and `mount.capability` (a file) make `athd` a client. With them,
`storage.*`, `volume.founders` and the cluster key are refused, and `storage.data.path` is no longer required.
Without them nothing changes. The client learns other store nodes from the one it reaches, so one live address is
enough to start.

## Capabilities (step 5's design)

**The record.** A capability is an entry of the volume's tree, under a key kind of its own and its 16-byte random id: the
SHA-256 thumbprint of the client's certificate, the root directory with its generation, read-only or not, the users and
groups or any, when it ends, and an authenticator over all of these and the volume. Two fields are outside the
authenticator: the stamp of the change that issued it, which the edit sets, and revoked, the only one that ever changes.
Other terms are another capability. Each list holds 8192 ids at most, so that an entry stays within the size of the
largest attribute's.

- **Why in the tree:** every store node then has it with the head, and a revocation travels as any change does. A client
  that moves has its clock waited for by `Begin`, so it is not refused by a node that has not yet heard of it.
- **Why authenticated as well:** a node that joined by certificate alone writes to the tree and holds no cluster key.
  It must not be able to give a client rights. The authenticator is the suite's `Mac` under a key from `derive_key`, by a
  label of its own that names the volume. Only holders of the key serve clients (M.40), so nobody else need check it, and
  a public-key signature would add 3 KB to a record for no reader.
- **What that does not stop:** such a node could clear a revocation. It is a member, trusted with the metadata.

**The merge.** Revoked on either side is revoked. A record one side lacks was removed there if that side's clock covers
the change that issued it, and stays removed; otherwise that side has not heard of it, and it stands. An absent record
refuses, so every outcome of a merge errs towards refusing. Two records of one id that differ in anything else cannot both be honest: the
merge keeps the one whose bytes sort first, on every node alike, and the authenticator decides whether it serves.

**The client.** Its certificate is its own, self-signed, with a post-quantum key. The listener asks for one and hands it
up unjudged (`ClientCertificates::optional`); the handshake has proved the client holds its key. The store node compares
the thumbprint with the record's, and refuses on a difference, on none, and before it serves anything. No client CA:
a chain would say who issued the certificate, which the record already says better.

**Checking.** At the start of a session: the record is there, its authenticator is right, it is not revoked or expired,
and the thumbprint is the connection's. Each failure is one answer to the client, and is told apart only in the store
node's log. Expiry is then checked on every request, as now. For revocation the owner of the sessions reads the records of
those open again whenever the head moves, and ends those that no longer stand.

**What a revocation promises.** It holds on a store node once that node has the change. A node cut off by a split goes on
serving the client until it is rejoined or the capability expires. That is the merged engine's price and the docs must say
it: the expiry is the only bound that holds in a split, so issuing one without an expiry is refused.

**A capability for any user** is root under its directory (M.34). Issuing one is refused unless the node's
`clients.any_user` is on; it is off by default.

**Quota** is a piece of its own (5d). A quota on a subtree needs that subtree's usage, which nothing counts: the
engine knows only the volume's. Until it is built a capability has no quota field, and issuing one with a quota is
refused, never accepted and ignored.

| Piece | What it is | Forced tests |
| --- | --- | --- |
| 5a | The record, its codec and its merge | Malformed and oversized records refused; revoked against unchanged is revoked, both ways round; removed against revoked is removed; one the other side has not heard of stands; two differing give one result in either order |
| 5b | Issue, check, revoke, and ending open sessions | Each altered field refused; another volume's refused; another certificate's refused; none, expired and revoked refused; any user refused without the setting; no expiry refused; a session ends at the head that brings its revocation, its endless lock wait with it |
| 5c | The connection over Dannan's listener and connector | No certificate refused before a request is read; a server not pinned refused; a non-post-quantum handshake refused; an oversized frame ends the connection; a lost connection answers what was sent and calls `lost` once |
| 5d | Quota | "Quota", below |

## The connection (5c's design, 2026-12-25; from reading Dannan's `listen` and `RemoteSession`, nothing run)

**The handshake.** TLS 1.3 at least, the Suite's groups and signature algorithms and no relaxation, both ends. The store node
asks for a certificate (`optional`) and hands it up unjudged; the client pins its servers' thumbprints and checks no chain.
The root makes the `StreamListener` and the `StreamConnector`; two plain functions beside the adapters give their TLS
policy from `crypto::TlsAlgorithms`, so that the tests prove the policy that is served.

**The hello.** The client's first message: the protocol's version, the volume's name (a node may serve several), the
capability's id and the session's token. The answer is one of welcome, refused, or unavailable (the node could not read the
capability, or does not serve the volume now; another may). Then come requests and answers. Until the welcome the store
node reads no message longer than a hello, nor waits longer than one deadline for the whole of it, so a stranger costs it
little. The client's `connect` succeeds on the welcome; refused is `Fault::refused`, logged on the client, and
`RemoteSession` goes on to the next server as for any fault.

**Frames, in two lanes.** `RemoteSession` takes 8 s without an answer to `Renew` for a loss. Sent whole and in order, a 64 MiB
piece on a link below about 67 Mbit/s would hold that answer back longer; the connection would be dropped, the piece sent
again, and nothing ever done. So a message of up to 64 KiB goes whole in one frame, and a longer one is cut into frames of
64 KiB, one long message at a time. Each write takes the short messages waiting and then one frame of the long one: neither
lane starves the other. A frame is four bytes (its lane, whether it is the message's last, its length) and its bytes. The
reader has one long message in parts at most, and its buffer grows with what has come, never with what is claimed. Any
other frame, or a message past the limit, ends the connection.
Order is kept in each lane, not between them. The session needs no more: a `Write` waits for its `Put`'s answer, and all that
must follow one another otherwise are short. `Connection::send`'s contract is to say so.

**Bounds on the store node.** `Stream::send` closes a stream that queues past its bound, so it is not used: an answer may be
160 MiB. The connection writes by itself, and reads no further request while what it holds for the client is over a
window (128 MiB): the bytes of each request until it is answered, what a `Get` asks for until then, and the answers not
yet written. A request that is never answered (`Requests` answers only the last `send` of a slot) gives up its share when
its `send` is destroyed. A client gone without a word is found by the stream's idle bound, since a client renews.

| File | What it is |
| --- | --- |
| `client/frames.h` | The two lanes as values: bytes in and messages out, messages in and bytes out. A fuzz target |
| `client/hello.h` | The hello and its answer. A fuzz target |
| `adapters/message_stream.h` | Both over a `listen::Stream`, on its strand |
| `adapters/stream_connection.h` | `client::Connection` over Dannan's connector |
| `adapters/client_door.h` | The store node's side: the hello, `Capabilities::admit`, then the client handed to the root's function with its capability, certificate and token |

Built and committed in that order, the first two together. The tests of the last three run over `StreamListener::inject` or a
loopback socket. Besides 5c's row above: a `Renew` is answered while a long answer is being written; a client that reads
nothing stops being read from; a store that cannot answer is unavailable, not refused; a message longer than a hello before
the welcome ends the connection.

## Steps, each with its forced tests, red first

1. `docs/operations.md`: the client's rules above, after the decisions below.
2. The protocol as values: version 1, bounded, with a fuzz target written. Tests: each malformed or oversized message
   is refused; another version is refused.
3. The store node's service over fakes of its ports. Tests: a read-only capability refuses each kind of change; a path
   outside the subtree is refused; a piece not of the named file is refused; a request number sent twice runs once; a
   client that stops asking loses its lease; a write sent again leaves a newer write, punch or shrink, whole or in part,
   as it stands, and is not laid twice when it had landed; it is laid over appends a newer change fixed in place but
   did not write.
4. The client's ports over a fake connection. Tests: a move carries the clock and no read is older than it; a lost
   append gives `EIO` and is not sent twice; a lease renewed through a second node keeps its locks, and one renewed
   too late does not. `fsync` answers once the store node has the change.
5. Capabilities: issued, checked, expired, revoked, in the pieces 5a to 5d above. Post-quantum on both ends through
   Dannan's listener and connector.
6. The root's wiring and the settings. Then one run on the nodes: a client with no store, its store node stopped.

Steps 2 to 4 are released, over fakes, red first. Steps 1 to 4 need nothing from
upstream. Step 6 waits for athd's root (Dagda's G1 and staged hold), and the merge for the Dagda 0.9.0 tag. Decision 4
asks for full capabilities from the start, so no client connects before step 5. Kernel caching and delegations (design
4.6) are left out: without them every lookup is a round trip, which is right but slow, and they come after a
measurement.

## Decisions

All answered; the reasons are in `TODO/ACTIVE.md`.

Taken by the coordinator (2026-12-24): a client rather than a member, and the line as cut; it goes after 0.1.0; steps
2 to 4 start now.

1. A client's `fsync` answers once its store node has the change, as M.4 does (Tom, decision 86). A store node's own
   does not change.
2. Inodes are named by authenticated handles (decision 87).
3. A range fixed in place keeps the stamp of the change that laid its bytes (decision 88).

## Quota (5d's design, 2026-12-25; from reading `merged/`, `client/session` and Dagda's `heads`, nothing run)

**What it is.** A capability may carry a quota, in bytes, in files or both, on the subtree under its root. Every client of
that subtree counts towards it, and so does what a store node's own mount puts there; it binds only the holder of the
capability. Two capabilities on one root may carry different ones.

**What is counted.** Each file with a name in the subtree, once however many names it has there: its stored bytes, as
`st_blocks` and `statfs` give them, and its extended attributes, names and values, since M.27 sets those no other bound.
Directories count as files. The usage is so a function of the head alone, and any two nodes with one head have one figure.

**Where it is counted: in each store node's memory, never in the tree.** `merged::SubtreeUsage` walks a subtree once, when the
first session with a quota on it opens, and then follows each move of the head by the difference of the two trees, as Dagda's
`ReferenceCensus` does. The two others looked at:

| | Cost where there is no quota | Trouble |
| --- | --- | --- |
| Recursive counts in every directory's record | each write rewrites a record for every directory above it | the same on every volume |
| A count stored at the quota's root | none | the merge must keep it exact; a quota given to an old tree, or a directory moved across its edge, is a walk inside a commit |
| In memory, followed by difference | none | a walk after each start of the store node |

**Following.** A changed file is placed by climbing from its directory, the climbs of one difference remembered for it. A
directory that crossed the edge has its subtree walked, in the tree that has it inside. A file with several names keeps a
count of those inside: its record names only its first. That map is memory in proportion to such files, and only in
subtrees with a quota. A difference that cannot be read, or that does not fit the count, is a new walk. All of it runs on
an executor for blocking work, one at a time for each root; moves of the head that come meanwhile are followed as one.

**Refusing.** In `Session`, before the engine is asked, with `EDQUOT` (`Error::quota`):

- A make past the quota in files.
- A `Write`, an `Append` or a `setxattr` that would take the usage past the quota in bytes. The growth is first taken as
  the whole length; only where that does not fit are the extents under a write read, or the attribute's old value, and what
  they free taken off, so writing over what is there works at the quota and past it.
- Never what frees or adds nothing: unlink, punch, truncate, rename, a link.
- Never a `Put`: it does not name the file, and its piece may be for a write over old data, which works at the quota. What
  is staged is bounded by the session's window, not here.

What has been let through and is not yet in the count is held beside it, for all the sessions of that root on the node, and
let go once the count is at a head that has the change, or the change has failed. One that timed out may yet land, so it is
held until the count has next followed.

**While it is first counted, writes go on.** Refusing or holding them would stop every client of a large subtree at each
start of a store node. The overrun is what is written meanwhile, and `EDQUOT` follows until it is under: M.17's rule for a
merge, and no worse than CephFS, whose clients learn of a full quota late. `statfs` waits for the count, to its deadline.
A count that cannot be made is tried again after a wait that doubles, and logged at WARN.

**Between store nodes** each counts its own head, so two may each let through the last of a quota. The overrun is what
both took before their heads met. The allowances of design 4.3 are for the agreed engine, which has one order to take
them in.

**Known gaps, to be said in the docs.** A piece of which one byte is still used counts as one byte, as in `st_blocks`,
though the store keeps it whole. A file unlinked while open, and a conflict's alternative kept aside, are not counted.

**How long the tree it began on can be read** (Dagda at 31dd64440, `ledger/collector` and `heads/exchange`, read only). A
node frees a tree node only once it has itself seen nothing name it for the whole of `garbage_grace`, 30 days unless the
host sets it. The history's own limit, 256 records or 64 MiB, drops records and not tree nodes. So a first walk ends on the
tree it began on, however far the head has moved, and one difference then brings it to the head. The root must not set the
grace shorter than such a walk; one that does gets the walk again, never a wrong count.

**5d-2 is two parts.** (a) `merged::SubtreeUsage` in `merged/usage.{h,cpp}`: plain code, single owner, given the tree, the
root as an `InodeRef` and a logger; `bring_to(root, store, pause)` says whether it did nothing, followed or walked, and
changes the count only at its end. (b) The runner over it: one count for each root, shared by its capabilities, on the
work executor, with what is let through and not yet counted.

How (b) lets go of growth it holds, with no need to know which head has a change: the session settles a hold when its change
is answered. One that failed is let go at once. One that landed, or timed out, is let go at the end of the first run that
read the head after the settling, since this node's head has a change before the engine answers it. Settling asks for a run
itself: the change may already be in the count, and then no move of the head would come to end the hold. Such a run finds
the tree it is at and costs nothing. Until it ends, a change may be counted twice, in the count and in the hold: that
refuses early by a moment at the edge of the quota, never late.

The shape of (b):

- `meta::Usage` (`meta/usage.h`), a port beside `meta::Quota`: a session knows no engine, and `merged/` implements
  `meta/`'s ports and names nothing of `client/`. `merged::UsageCounts` is the real one, over `merged::Heads`, the tree, a
  work executor, a `Schedule` and a logger, all of which outlive it. 5d-3's tests use a fake.
- `open(root)` and `close(root)` count the sessions of a root: the first starts its count, the last drops it and ends its
  walk. Roots are told apart by inode and generation.
- `take(root, quota, growth)` answers at once, under a mutex, as each session has a strand of its own: a hold, or refused
  when what is counted, what is held and the growth pass the quota given. Only what grows is asked of the quota. Nothing is
  refused while the root is first counted.
- `settle(root, hold, failed)`: the rule above. `used(root, deadline, executor, done)` waits for the first count.
- One run at a time for each root, not one for all of them as first planned: the first walk of a large root would have
  kept every other root's settled holds for as long as it took, and refused there what fits. A first walk keeps a thread
  that long, so the root of the program gives the counts an executor apart from the engine's.
- What asks during a run is one more run after it. The holds a run may let go are those settled before it read the head.
- The mutex is never held over a read: the `SubtreeUsage` is the run's alone, and what it finds is copied out.
- A run that throws books another after a wait that doubles, 100 ms to 10 s, with one WARN until one succeeds. Nothing else
  starts one meanwhile, or each write to a volume with a tree that cannot be read would begin a walk. `stop` ends the
  walks through `pause`, answers once no run is under way, and fails those that wait for `used`.

The shape of 5d-3, from reading `client/session.cpp` (built):

- `Services` gains `meta::Usage& usage`. A session whose capability has a quota opens its root when `Begin` first
  succeeds, and closes it once, in the end, when nothing is under way.
- In `Run`, for `Make`, `Write`, `Append` and `Setxattr`, `take` comes first and the hold is settled where the engine's
  answer is relayed: failed when the answer is an `Error` or a fault other than `timed_out` and `cancelled`.
- Refused, a `Write` asks the extents under it (1 MiB an answer, `extents_range_max`, so part by part), and a `Setxattr`
  the old value, as user 0 since only its size is used, and takes again with what they free off the growth. A `Make`
  looks its name up: one that is there goes to the engine with nothing held, which answers `EEXIST` or, for a make whose
  answer was lost, what it made. An `Append` has nothing to take off. Still refused is `Error::quota`.
- An append asked again after `timed_out` must not be refused: the first may have landed and filled the quota, and the
  engine would answer with what it committed. So the session keeps, for each file, the sequence of the append it let
  through whose answer timed out, and lets that sequence through again without asking. It goes with the next append to the
  file, its answer, or the end; at most 1024 are kept, the oldest going first, as the client chooses how many files.
- `statfs` under a quota: `used` to the deadline, in place of the volume's `inodes` and `bytes`, and the quota itself in a
  new field of the answer, `meta::StatFs::quota` (0 for none, as the engine leaves it; carried by `client/message.cpp`,
  whose form is unreleased). `Mount::statfs` takes the quota's bytes, where there are any, for the capacity it is given,
  and where the quota bounds files, its files for the count of those left. A bound below what is used gives none free.
  What a client with no quota shows as the capacity is step 6's: it has no store of its own to ask.

How (a) follows, so that it need not be worked out again:

- The root directory itself is counted, with its attributes, or a client could set those without bound on it. So the whole
  volume's usage is `Edit::statfs`'s and the attributes. A root whose generation differs, or that is gone, holds nothing.
- The unit is the name. A file's first name is its record's `parent`; each further one is its `h` entry's. The difference
  of the `f` and `h` entries gives the names gained and lost; `n` entries are read only when walking.
- A directory in both trees whose record differs, and which is inside in one alone, crossed the edge. Its names are walked
  in the tree that has it inside, down through directories that crossed too; one that did not cross is not entered, since
  any below it that did has a changed record of its own. A name whose `f` or `h` entry is in the difference is passed over.
- Names inside before: for a file with no further names, whether its parent is inside; else the map's figure. Names after
  is that and the change. A file with no further names after must agree with its parent's place, and no count may go below
  0: where one does not fit, walk again.
- Inside in both, the bytes change by the record's stored bytes and the `a` entries in the difference; gained or lost, by
  the whole of both in that tree. Attributes left by an unlinked file are of no name, so are nothing.
- "Inside" climbs `parent`, remembered for each directory, each marked outside before its parent is read so that a cycle ends.
- `stored_bytes` is in `merged/format.h`. Only `DecodeError` means walk again; what `pause` throws
  goes through.

| Piece | What it is | Forced tests |
| --- | --- | --- |
| 5d-1 | The quota in the record, its proof and `client::Capability`; 0 is no bound | A record altered in either field refused; a merge keeps it; both forms round trip; a truncated one refused |
| 5d-2 | `merged::SubtreeUsage` and `merged::UsageCounts` | After each kind of change, and after a merge, the followed count is the walked one: make, write, punch, unlink, a second name inside and outside, the first name removed while others stand, a directory moved in, out and within, attributes; an unreadable difference walks again |
| 5d-3 | `Session` refuses, and `statfs` gives the quota | Each refusal above and each thing never refused; an append that timed out, landed and filled the quota, asked again; an overwrite at the quota; two sessions of one root share what is not yet counted; a timed-out write is held until the count has followed; writes go on while it first counts |
