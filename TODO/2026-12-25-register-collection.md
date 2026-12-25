# Collecting the locks' registers

Draft 1, 2026-12-25. From reading Dannan 0.15.0, Dagda 31dd64440 and `ath/lock`; no code, no test, nothing run. Wanted
before 0.1.0 serves locks across nodes (M.15, M.16; decisions 73, 76).

## What is left behind today

- **A table.** `RegisterLocks` never removes one. Each file ever locked, and each name ever made with the cluster-wide
  `O_EXCL`, keeps a register for good: its fence, with no owner.
- **An owner whose mount died.** Its locks are dropped only by the next request that meets them. With none, the table and the
  lease's register stay.
- **A lease's tombstone.** `AgreedLockRegisters` forgets an ended lease once. `Registers::forget` purges only when every
  replica answers; otherwise the tombstone stays and nothing asks again.

## When a table may go

**When it has no owner, and every node's own head covers its fence.** The next holder then has nothing to wait for, so an
empty table says the same. This needs no question about the file: it is as right for a live file as for a removed one, and
a name's table goes by the same rule. "The file is gone from this node's head" would be wrong by itself, since another node
may still have it, by name or open, with the last holder's bytes not yet come.

Dagda keeps such a clock: `Exchange::held_by_all()`, the least that this node's committed head and every holder's reported
heads cover; none while any member is unheard or away. So nothing is collected in a split, nor until a lost node
is retired. It is reached by `dagda::Node::spaces()->exchange(id)`, and is kept only after `keep_holders_table()`.

**To be settled with Dagda:** it counts a holder as covering what *any* of its heads covers. `HeadFence::reach` asks whether the
node's *own* head (`Space::local`, which its reads are of) covers the fence. A node holding two heads not yet folded
could be counted while its reads lack the bytes. Either the clock must be of each holder's own head, or it must be shown that
the two cannot differ so. Until then this rule is not safe to build on.

## How it goes

1. `change` the table to absent, only if it still has no owner and its fence is still under the clock. A lock taken
   meanwhile declines it.
2. `forget` the name, to purge the tombstone.

**The gap in Dannan.** Step 2 is not safe with the public call: `Registers::forget` commits a tombstone over whatever the name holds,
so a lock granted between 1 and 2 would be deleted, and granted again to another. `Agreement::forget_on` has the rule that is
needed (`only_absent`: declined where the name holds a value) but it is private, for transactions' records. Asked of Dannan:
the same through `Registers`. Without it Ath does step 1 alone, which leaves a tombstone for each name.
Dannan confirms the reading (2026-12-25): no other way in today, and no reason to keep it private. It recommends 0.16.0 and is
asking its maintainer; until it ships, clear and do not forget.
Leases are not touched by this: an id is drawn once and never begun again after its end.

## What sets it off

Events, not a timer. A node that gives up the last lock on a place remembers the place and its fence, up to a bound, and collects
when the clock has moved past it. What that misses (a crash, the bound, a purge that not every replica answered, a dead mount's
owners) is found by one walk of the node's own acceptor store at start and after a member is retired: `records` gives the slots, and
`DurableStore::page` a slot's names that hold a value, in bounded pages. It does not give names that hold only a tombstone;
`load` with `every` does, a whole slot at once.
A dead mount's owner is dropped as a waiter drops it: its lease timed on this node's clock, then ended.
Two nodes collecting one name do no harm, since each step is conditional; so no node has the task for itself.

## Forced tests, to be seen red first

- A table with no owner goes once all cover its fence; not while one node's head is short of it, nor while one is unheard.
- A table with an owner stays. A lock taken between the look and the change stays.
- A lock taken between the change and the forget stays (waits for Dannan's call).
- After a table went, the next holder on the node that was last to catch up reads the last holder's bytes.
- A dead mount's owner goes after the period and margin, and not one that renews.
- A forget that not every replica answered is asked again at the next walk, and purges.
