# Ath - Active Plan

## Resume here

- Step 1, the skeleton, is done (`check`, `release` 7 of 7), committed on `develop` and pushed to the public
  repository `github.com/tomdionysus/ath` (Tom, 2026-12-06). Commit and push again only when Tom asks.
- Then step 2: the operation tables (POSIX's per operation, and the merged engine's), and with the Macha session the
  map of Macha's filesystem. Macha has answered how its FUSE works (design 4.12 and 5); Tom gave the word to start
  the map (2026-12-06). Macha starts it after its current P0 steps (later today or tomorrow) and sends the path to
  a first cut; the map names each stored format and where it lives.
- Then step 3, which waits on nothing outside Ath: libath's interface, the data layer and the FUSE adapter (libfuse 3
  low-level API) over a metadata port with a fake.
- Open for Tom (design 11.2 and 11.3), under discussion: the merged engine as Macha's model, moved, and built
  before the agreed engine. Tom asked whether Macha's engine is itself on Dannan and Dagda (it is); the answer is
  with him.
- Waits on Dannan: 0.15.0, for atomic commit across names and slots, several nodes in one process, and post-quantum
  certificates and key exchange on its listener. Ath pins 0.14.0 until then.
- Waits on Dagda: the durable acceptor store (after its 0.8.0); the provider's head and claim clock for a domain per
  filesystem (ruled; queued by Dagda after 0.8.0 and wrap/2, which will send the port shape before building so Ath's
  fake matches). Tell Dagda when the repository is up.

## What Ath is

A distributed, general purpose POSIX filesystem on the Tir stack (Dannan the network layer and agreement, Dagda the
store). libath connects a program to an Ath cluster; `athd` is a store node, a FUSE mount of several filesystems on
several clusters, or both; `ath` is the command line. The aim (Tom, 2026-12-06): a one-stop distributed filesystem,
better, faster and easier to configure and use than Ceph, with post-quantum cryptography. The design is
`TODO/2026-12-06-design.md`.

## Decisions

All Tom's, 2026-12-06.

1. What a minority side does in a split is configurable per filesystem: refuse, stale reads, or both sides writable.
   The third is the merged engine, which is not POSIX. Reason: one product serves both a POSIX filesystem and
   Macha's always-writable model.
2. Ath asks for what it lacks and waits; no stopgaps. Meanwhile it builds against ports with fakes. Reason: the
   stack's rule that a gap is filled once, in the lowest project.
3. Reads are served under delegations, not by a majority round trip each time. Reason: speed, without giving up
   linearizability.
4. Full per-client capabilities from the start: a filesystem, a subtree, read-only or read-write, a quota. Reason:
   clients are never trusted.
5. Macha's filesystem code moves into Ath and Macha links libath, with no loss of durability, reliability,
   functionality or performance. Reason: one filesystem in the stack, not two.
6. Real mounts on Linux and on macOS (macFUSE).
7. The design first, then the scaffold; the word to scaffold was given with leave to commit, push and create a
   public repository at `github.com/tomdionysus/ath`.
8. The tagline is "Ath - The Distributed Filesystem".
9. Collection: a Dagda domain per filesystem, with Ath as its reachability provider. Reason: it fits Dagda's one
   provider per domain, needs nothing new of Dagda but the provider's clock, and seals each filesystem apart.
10. A mount cut off from its cluster waits and retries until the cluster returns or the request is interrupted, by
   default; failing at the deadline is a per-mount setting. Reason: applications see no spurious errors, as with a
   hard NFS mount.
11. The map of Macha's filesystem starts now, with the Macha session.
   Macha's cutover is a one-time migration, never a permanent reader of the old format (Macha's rule: no legacy
   formats before public release). It moves the stored namespace (Merkle tree, heads, conflict records), and either
   moves any un-replayed FUSE journal and spool or drains them before the switch. The live library must survive.
12. FUSE is the libfuse 3 low-level API from the start. Reason: Macha's experience; the high-level API forced a second
   inode table, short timeouts and no kernel cache, and Macha plans to leave it.

## Order of work

Each step ends in a gate.

1. **Scaffold**: the skeleton, the IoC check, the laws document. Done.
2. **The tables**: required behaviour per operation from POSIX, and the merged engine's table. **The map** of
   Macha's filesystem, with the Macha session.
3. **libath's interface, the data layer and the FUSE adapter**, over a metadata port with a fake. Gate: a mount on
   one node passes the operation table on the fake.
4. **The merged engine**, from the map. Gate: Macha's suite against libath, and the measured comparison with Macha.
5. **The agreed engine's single-register operations** on Dannan 0.14.0, the rest behind a port whose fake commits
   several registers atomically. Reads strict, no delegations yet. Gate: the table on a simulated cluster, with
   Dannan's linearizability checker.
6. **The client protocol, capabilities, tickets and quota.**
7. **Sessions, delegations and locks.** Gate: the same checkers with delegations on, across splits, restarts and
   clock skew.
8. **Collection**, once its shape is ruled and Dagda has answered.
9. **Atomic commit and the durable store**, when they land. Gate: pjdfstest and the generic part of xfstests on the
   nodes.
10. **Macha's cutover** (Macha's work) and **the measured comparison with CephFS**.

## To settle by measurement or with the sibling sessions

Shard split size and when shards spread over slots; the inline bound, the maximum piece size and the compaction
threshold; the session period and margin; the error a request fails with at its deadline and on a minority side;
what macFUSE's low-level API lacks; hard links and inode numbers in the merged engine.
