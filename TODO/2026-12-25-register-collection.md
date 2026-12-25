# Collecting the locks' registers

Draft 2, 2026-12-25. From reading Dannan 0.15.0, Dagda 31dd64440 and `ath/lock`; no code, no test, nothing run. Wanted
before 0.1.0 serves locks across nodes (M.15, M.16; decisions 73, 76).

## What is left behind today

- **A table.** `RegisterLocks` never removes one. Each file ever locked, and each name ever made with the cluster-wide
  `O_EXCL`, keeps a register for good: its fence, with no owner.
- **An owner whose mount died.** Its locks are dropped only by the next request that meets them. With none, the table and the
  lease's register stay.
- **A lease's tombstone.** `AgreedLockRegisters` forgets an ended lease once. `Registers::forget` purges only when every
  replica answers; otherwise the tombstone stays and nothing asks again.

## A fault found on the way: a node's reads can go back

By reading, not run. `HeadFence::reach` looks at the own head once, when it grants. Each read after it calls `Space::local()`
again. While a node holds several heads, `own_head` takes the one with the most of this node's own commits, and on a tie the
lower hash. So a node on head H1, which covers the fence, can take a concurrent H2 that does not, with as many of its own
commits and a lower hash, and read H2 until the fold. A holder then reads old bytes under its lock, and its next commit
extends H2, so an append lands by the old size. Without a lock, a file seen can vanish and come back.
Dagda confirms it (2026-12-25), and a second way in: a commit made on H1 is accepted beside a peer's descendant of H1 that was
already served, carries one more own commit, and wins. The mend needs both: on a tie stay with the head served or one that
covers it, and take an own commit only while its parent is still a head. It is recommended for 0.9.0; LDC rules. The promise
will be for as long as the process runs, except a head set aside, a recovery or a restored copy. Open for Ath: what a mount
does with the locks it holds when one of those happens.

## When a table may go

Draft 1 waited until every node's head covered the fence (`held_by_all()`). Dagda says that clock does not promise it: it
counts any of a holder's heads, and an own head can go back. Dropped.

**The floor** (Dagda's suggestion). One register keeps a clock, the floor: the join of the fences of every table removed. It
grows with authors, not with locks, and asks nothing of a member that is away.

1. Raise the floor by the table's fence. Many tables go under one raise.
2. `change` the table to absent, only if it still has no owner and its fence is the one raised.
3. `forget` the name, to purge the tombstone, once Dannan's conditional form ships.

A table says whether its fence *has the floor*. One never written, or removed, has not. Whoever is to rely on the fence of a
table without it (a take, a move):

1. writes itself in as owner first, as today;
2. only then reads the floor. Read before the write, it could miss a lock taken, given up and collected in between;
3. waits until its own head covers the fence and the floor together.

A give that raises the fence marks the table as having the floor, if the holder's head had covered the floor (a move ended
by its caller may hold a lock before that) and the holder is still in the table: a give asked again after a lost answer may
find the table gone and begun anew, with a floor its clock does not cover. An fsync's record never marks: its clock may
have been taken before the table went, and the mark only saves a read. So no write is added, only the floor's read, on a table's first write
lock; a file only ever read-locked reads it each time. A first owner that dies leaves no mark, and the next one reads the
floor for itself. The mark is a field of the stored form. This leans on a node's head not going back, as the fence does.
The price: a lock on a collected name may wait for a write it did not need.
Open: one floor for the volume or one for each slot. One is simpler; batching keeps raises few, but each first lock reads it.

**The gap in Dannan.** Step 3 is not safe with the public call: `Registers::forget` commits a tombstone over whatever the name holds,
so a lock granted between 2 and 3 would be deleted, and granted again to another. `Agreement::forget_on` has the rule that is
needed (`only_absent`: declined where the name holds a value) but it is private, for transactions' records. Asked of Dannan:
the same through `Registers`. Without it Ath stops after step 2, which leaves a tombstone for each name.
Dannan confirms the reading (2026-12-25): no other way in today, and no reason to keep it private. It recommends 0.16.0 and is
asking its maintainer; until it ships, clear and do not forget.
Leases are not touched by this: an id is drawn once and never begun again after its end.

## What sets it off

Events, not a timer. A node that gives up the last lock on a place remembers the place, up to a bound, and collects
a batch of them when the bound is near or the volume falls quiet. What that misses (a crash, the bound, a purge that not every replica answered, a dead mount's
owners) is found by one walk of the node's own acceptor store at start and after a member is retired: `records` gives the slots, and
`DurableStore::page` a slot's names that hold a value, in bounded pages. It does not give names that hold only a tombstone;
`load` with `every` does, a whole slot at once.
A dead mount's owner is dropped as a waiter drops it: its lease timed on this node's clock, then ended.
The walk does this a page at a time, and times a lease once however many tables name it; a lease register kept with no locks
is timed and ended the same way. Each page's places are handed to the collector, whose answer the next page waits for.
Two nodes collecting one name do no harm, since each step is conditional; so no node has the task for itself.

## Forced tests, to be seen red first

- A node keeps reading the bytes its fence covered when a concurrent head comes after the grant (waits for Dagda's mend).
- A table with no owner goes, a member being away, and only after the floor holds its fence.
- A lock taken, given up and collected between another's look and its write is still waited for.
- The first owner dies before its head reached the floor: the next one still waits for the floor.
- A table given up after a write no longer has the floor read; one only read-locked does.
- The floor cannot be read: a request that does not wait is refused, and its range given back.
- A table with an owner stays. A lock taken between the look and the change stays.
- A lock taken between the change and the forget stays (waits for Dannan's call).
- After a table went, the next holder on the node that was last to catch up reads the last holder's bytes.
- A dead mount's owner goes after the period and margin, and not one that renews.
- A forget that not every replica answered is asked again at the next walk, and purges.
