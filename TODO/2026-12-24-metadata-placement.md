# Where a volume's metadata lives: whole or spread

A design paper for the coordinator, before any code (audit gap E). It covers the merged engine's namespace: names,
inodes, extents, attributes. File data is already spread by Dagda.

**Proposal.** Each volume has one setting, `whole` or `spread`. `whole` is the default: every node holds all of the
metadata, as today. `spread` keeps the volume's head on every node and each tree node on a few. A volume changes from
one to the other while mounted, by a command.

**The spread half cannot be built yet.** It waits for Dagda, and it needs something other than the
`Policy::replicas` Dagda has planned (below).

## Why whole does not scale

The namespace is one immutable tree under one Dagda head. Its tree nodes are CONTROL objects. A commit offers its new
ones to every peer, and a node that replays a commit writes every tree node locally. So for metadata of size M on n
nodes:

| | whole | spread over k |
|---|---|---|
| Each node holds | M | about M x k / n |
| Another node adds | redundancy, no room | redundancy up to k, then room |
| The volume's most metadata is set by | the smallest node | the nodes together |
| A lookup reads | this node's disk | this node's cache, else a holder |
| A node cut off alone | reads and changes everything | reads and changes what it holds or has cached |

With k nodes or fewer the two are the same thing. The difference starts at node k + 1.

I have no measured size of metadata per file. It should be measured before anyone picks a threshold.

## Why `Policy::replicas` does not solve it

Dagda's planned `replicas(N)` places a whole space on N nodes. A volume is one space, so each of its N holders would
still hold all of M, and adding nodes would add nothing to that volume. It suits many small spaces, not one large one.

| Option | Verdict |
|---|---|
| **Place the space** on N holders (`replicas(N)`) | Rejected: one volume still has to fit on each holder. |
| **Split the volume** into many spaces | Rejected: a commit is atomic within one space, so a rename between two would need a transaction the merged engine does not have, and M.1 to M.8 would have to be proved again. |
| **Place the tree nodes**, the head everywhere | Proposed: the tree, commits and merges keep their form. Only where a tree node rests changes. |

The head is one small record, so every node can keep it. Every tree node is named by its hash, so a node that fetches
one checks it against the head it already trusts.

## What a user is promised under spread

- A commit is acknowledged once this node holds every tree node it wrote, as today (M.1). This node keeps them until
  k holders have them.
- Metadata survives the loss of k - 1 nodes, once those copies are made. I propose k = 3 by default, and every node
  when there are fewer.
- **The price is in a split.** A side that cannot reach any holder of a tree node cannot read or change what is under
  it. The call waits to its deadline and fails with EIO. It never answers "no such file". Under `whole`, each side
  keeps everything.
- A merge after a split reads both trees over the network where they differ, so it takes longer than under `whole`.

## The default

`whole`, for three reasons: it is today's behaviour, it is the stronger promise in a split, and it is right for small
volumes, which Tom's clarification allows. `athd` warns when the metadata nears the room left on the smallest node, and
names the command. It does not switch by itself, because that would weaken the promise in a split without anyone
having asked.

## Changing a volume

The setting belongs to the volume, not to a node's configuration, so nodes cannot disagree. It is an entry in the
volume's tree, changed by a commit. If both sides of a split change it, the later change stands, as elsewhere.

**Whole to spread.** Every holder already has its tree nodes, so nothing needs to move first.
1. The commit records `spread` and k.
2. Each node drops a tree node it is not placed to hold, but only once k holders have confirmed theirs.
3. A crash or a change of mind part-way loses nothing: the extra copies are only slow to go.

**Spread to whole.**
1. The command is refused, naming the node, if any node lacks the room.
2. The commit records `filling`. Every node fetches what it lacks. Reads still work as under `spread`.
3. When every member has reported that it holds everything, a commit records `whole`. The promise changes only then.
4. A member that is away holds the volume at `filling`, and the status says which one. Removing that member from the
   cluster lets it finish.

A node that joins a `whole` volume fills in the same way, and is not counted as a full copy until it is done.

## What this needs from Dagda

1. **A space policy that places tree nodes**: the head on every node, each tree node on k holders chosen by its id.
2. **Commits and replay under it**: new tree nodes go to their holders, what is owed is kept until they have it, and
   replay checks a commit without writing every tree node.
3. **Reads that do not keep what they fetch.** Today a fetched CONTROL object stays in the node's control store. Under
   `spread` it must go to a bounded cache. The fetch should ask the holders, not every peer, and take many ids at once,
   or a cold lookup costs a round trip for each level of the tree.
4. **Repair and movement by placement**: a dead holder's tree nodes are copied again, and a join moves only its share,
   with the old holder keeping its copy until the new one has it. This rests on placement with transfer, which Dannan
   has not started.
5. **Collection without a full local copy**: finding what is still live walks the whole tree, which no single node
   then holds. I expect this to be the hardest part, and Dagda should say how it wants to do it.
6. **A policy that can change** on an open space, with a count of holders per tree node and a "this node holds
   everything" answer.

## Registers

Locks and prefix claims are not in this tree. They are registers in spaces of their own, and lock registers grow with
the number of files locked. Placed register spaces are also not built. Until they are, the cost is bounded by
collecting the registers of removed files, which is already planned before 0.1.0. They need no per-volume choice.

## Order of work

1. **Ath, possible now, small:** reserve the entry in the volume's tree format, `whole` the only value accepted and
   `spread` refused by name. The merge today treats any difference in the volume's record as two different volumes, so
   the setting needs an entry and a merge rule of its own. Before the first volume is deployed this costs no format
   change; afterwards it does.
2. **Ath, possible now:** measure metadata per file, and add the warning.
3. **Dagda:** a design for the six needs above, after placement with transfer.
4. **Ath:** the command, the `filling` state and the tests, on Dagda's release.

Tests, each forced once, red first: a node drops nothing until k holders confirm; a read with no holder reachable is
EIO and never ENOENT; a node lost during either change loses no name; `whole` is not reported while one member lacks a
tree node; a volume larger than any one node's metadata room works under `spread`.

## Decisions asked for

For the coordinator:
- May Ath do step 1 now, so that 0.1.0's format has room for the setting?
- Should Dagda plan placed tree nodes in addition to `replicas(N)`, or in its place?

For Tom, in the coordinator's round:
- Is `whole` the default, with a warning and no automatic change? I recommend it.
- Is the price of `spread` in a split acceptable: a side without a holder gets EIO for that part of the tree? I
  recommend it, because the alternative is that every node holds everything.
