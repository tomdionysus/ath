# Ath principles and laws

These principles and laws govern every part of Ath: libath, `athd`, the `ath` command line and the FUSE mount. They
define the conceptual boundary of the product and the priority contract every component must preserve. They are
constraints on design and implementation, not performance aspirations.

The four scheduling laws and five self-healing disciplines keep the numbers and order every project in the Tir stack
cites them by, so "law 2" or "discipline 5" means the same thing in Ath as in Dannan or Dagda. Each change that
touches scheduling, admission, priority, retry or recovery says which law it serves and which discipline it follows.

## The principle behind the laws

Ath is built for the people and programs that keep their files in it. The work of whoever is reading or writing a file
comes before Ath's own housekeeping (flushing, compaction, repair, collection and rebalancing), which is nonetheless
never left undone, and one client is never kept waiting on another. A file whose write was acknowledged is never lost
to a node going down, and what Ath says about a file (its size, its contents, whether it is safe) is true.

It is built to an elite standard of engineering practice. It recovers by itself from a node lost, a client cut off
or a split healed, without an operator's hand. It proves what it claims: every operation against its table of
required behaviour, the agreed engine against a linearizability checker, the merged engine against a convergence
check. It is bounded in every resource and every wait.

## Conceptual principles

### Ath is a distributed POSIX filesystem

Ath stores files and directories across the nodes of a cluster and serves them to clients through libath and
through FUSE mounts. A filesystem is distributed by construction: a single store node is a cluster of one, never a
separate code path. It is not an object store, a database or a backup system; a feature outside a filesystem is
added only by the owner's decision.

### Each filesystem has one metadata engine

A filesystem is created with one of two engines and keeps it. The agreed engine is POSIX: an acknowledged operation
is linearizable, and a minority side of a split either refuses or serves reads it marks as stale. The merged engine
keeps every side of a split writable, reconciles diverged histories by a deterministic merge and keeps concurrent
changes as conflict records; it gives its own table of guarantees in place of POSIX's. Both share one data layer.

### Clients are never trusted

A client holds a capability that limits it to a filesystem, a subtree, read-only or read-write, and a quota. Every
limit is enforced on a store node; nothing a client claims is believed without a signature Ath can check.

### Control, data and cache are distinct

Ath separates control (membership, health, readiness, configuration, sessions and capabilities), immutable DATA
(file contents as Dagda pieces, named by committed metadata) and optional, non-authoritative CACHE (a client's
cached attributes and pages under a delegation, the kernel's cache). Control and status stay responsive whatever
the data path is doing; a cached answer is valid only while the delegation that allows it lives.

### Work is bounded and event-driven

Demand, resource availability, completion, queue transitions and pressure thresholds wake work through events.
Polling, artificial quiet periods and unbounded hidden work are not substitutes for explicit ownership and bounded
state transitions. Retries, buffering, recovery, queues, write-back and caches are bounded.

### Formats are explicit

Every byte from outside the process (the client protocol, a capability, a directory shard read back, a kernel
request) is untrusted input: parsed within bounds and refused where it is not understood. Every contract and stored
format is versioned from 1; a mismatch is refused.

## The classes of work

- **Control** is health, membership, readiness, configuration, sessions and their renewal, delegation recalls,
  status, cancellation and shutdown. It must stay answerable whatever else is happening.
- **Foreground** is someone waiting for an answer now: a FUSE request from the kernel, a libath call, and the store
  node's side of either (a metadata commit, a piece read or written for a client).
- **A loader** is durable work that must finish but need not finish first: publishing written data, replication to
  the full replication set, flushing write-back, repair after a node loss.
- **Background** work is everything owed that nobody is waiting for: compaction of directory shards and extent maps,
  collection of unreferenced pieces and of registers no one holds, the walk of the lock registers a node keeps,
  counting usage against quotas, rebalancing, scrubbing. It must happen: none of it is switched off or starved because
  the node is busy (law 2). A piece nothing names, a lock register whose owner is gone, a count behind the head, a
  shard not compacted and a copy not scrubbed are all owed progress (law 4).

Read-ahead is not owed work: nothing is lost if it is not done. It is outside the background class, and has no share.

Work has exactly one class, read from Dannan's work classes; no part of Ath keeps its own notion of which work is
which. A request's class is the class of answering it; the work it starts has its own.

## Scheduling laws

1. **Thou Shalt Not Make Control Wait.** Membership, health, session renewal, delegation recalls, configuration,
   cancellation and shutdown never queue behind or run inline with file data or bulk transfer. Control has
   independently reserved admission and execution capacity which lower classes never occupy.
2. **Thou Shalt Not Make The Client Wait. And no client may be allowed to make another client wait.** A request
   from a client has priority over everything but control, to a point. Maintenance and background work must happen: a
   share of the node's CPU, bandwidth, memory and time is always reserved for it, an idle node gives it all of them,
   and its share rises as its backlog grows, up to a bound, whatever the clients are doing. The loader has a reserved
   share of its own. Within what is left the client comes first, and loader and background work may cost a client no
   more than their shares. The shares are options with documented defaults, not part of the law; none of them may be
   zero. The second clause is not a footnote: one client may not consume a shared resource (a store node's queue, a
   directory, a delegation, the network) to the point where another cannot start.
3. **Thou Shalt Not Make The Loader Wait, Unless It Would Make A Client Wait.** In the absence of client contention,
   replication and repair use every disk, core and link available. They may be paced for hard capacity, memory,
   fairness or a genuine downstream limit, never by an artificial quiet period. They yield to clients rather than
   negotiating with them, down to their reserved share and no further.
4. **Thou Shalt Not Shoot Thyself In The Foot.** No operation may leave a node, a filesystem or the cluster in a
   state it cannot recover from on its own: needing physical access, manual state surgery, losing an acknowledged
   write or committed metadata, being unable to stop or restart cleanly, a mount hung for good, or degrading without
   bound (a write-back that will not drain, a collection that frees nothing, a budget that cannot admit one request).
   It is a veto over laws 1 to 3.

   Its test: *if this goes wrong on the node furthest away, does it come back without me?*

The strict order is:

```text
control > foreground >> loader > background
```

Capacity is work-conserving where safe, but a lower class may have only a bounded amount of non-pre-emptible work
outstanding when a higher class arrives: a replication write to a disk is bounded in length so a client's read
behind it waits no longer than that bound. The loader's share and the background share must each prove continued
progress under sustained foreground work, for every kind of work in the class: replication, repair, compaction,
collection, the walk of the lock registers, usage counts, rebalancing and scrubbing alike. A gate that waits for the
node to be quiet breaks this.

## Self-healing disciplines

1. **Re-derive, don't assert.** A check that fails against recorded evidence probes the ground truth and re-stamps
   the evidence; it never retries the stale assertion. A holder of a piece that is missing is asked again, not
   trusted from the last map.
2. **One work-item policy.** Every retried unit of work has backoff, a failure budget, a visible parked state and an
   operator action. No fixed-interval retry, no wait without a deadline.
3. **Recover by resolving.** Recovery resolves an inconsistency that has a deterministic resolution, logs one line,
   records the outcome and counts it; only a genuinely fatal condition refuses to start. A mount that lost the
   cluster reconnects and resumes its sessions rather than exiting.
4. **Compact history out of the hot path.** The size of live state is a function of what is live: dead sessions,
   superseded extent maps, unreferenced pieces and old conflict records leave the hot structures.
5. **A bound smaller than one unit of its own work is not a bound.** A write-back budget holds at least one write's
   largest piece; a directory shard at least one entry of the largest allowed name; a budget that cannot admit one
   item is a visible error at startup.

## Invariants

1. An acknowledged operation of the agreed engine is linearizable. No cache, delegation or mode may break this
   except "stale reads", which says so.
2. `fsync` returns only when data is on a majority of its replication set and metadata is committed by durable
   acceptors. On the merged engine it returns as M.4 of `operations.md` says, at the mount's level.
3. No node is special. Any hint (a preferred proposer, a slot map) may be wrong without harm.
4. A client is never trusted. Every limit is enforced on a store node.
5. Nothing a holder has outlives its session, and no one waits on a dead holder longer than its session's time.
6. A piece named by committed metadata is never collected.
7. No request waits without a deadline, and loader and background work cost a request no more than their shares.
8. Ath names no cryptographic algorithm but one: a piece is named by the plain SHA-256 of its bytes, computed
   through Dannan's crypto port, so Macha's data and its ids carry over unchanged.

## Non-bypassable end-to-end invariant

Priority accompanies work through every resource it can wait for or occupy:

```text
request -> admission -> executor -> lock -> buffer/byte credit -> session and delegation
        -> metadata agreement -> Dagda read or write -> replication -> acknowledgement
```

A lower-priority operation may not hold a shared lock, executor slot, buffer, delegation or network allowance while
waiting for slow work if doing so can block control or a client. Priority inversion is a correctness failure, not a
poor benchmark.

## Review gates

- Can control, cancellation, session renewal or shutdown queue behind file data or transfer? (Law 1.)
- Can loader or background work cost a client's request more than its share, or one client make another wait? (Law 2.)
- Can any loader or background work be switched off, given a zero share or starved because the node is busy?
  Does an idle node give background work everything, and does its share rise with its backlog? (Laws 2 and 4.)
- Is replication or repair held back by anything other than clients, down to its share, or a hard limit? (Law 3.)
- If this goes wrong where nobody can reach it, does it come back on its own? Can an acknowledged write be lost? Can
  a mount hang for good? (Law 4.)
- Is any retry, queue, buffer, cache or reservation unbounded, or bounded below one unit of its own work?
  (Disciplines 2 and 5.)
- Does a kernel request do replica I/O inside it?
- Is a cached answer served after the delegation that allowed it has ended?
- Is anything a client says believed without a store node checking it?

If any answer is uncertain, add characterization or regression coverage before changing the mechanism.
