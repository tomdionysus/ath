# The fence's majority: test design (audit gap F)

Design only: no code until the coordinator sequences it. Read from Ath's code on `feature/athd-node`, Dagda's develop at
bbad838c9 (untagged) and Dannan 0.15.0. Nothing here has been run.

## The rule

M.16: giving up a write lock, `fsync` under one, and a cluster-wide exclusive create (M.15) answer success only when a
majority of the nodes hold this node's head. The nodes are the cluster's agreed members at the time of the publish: a
member that is down or cut off counts, a node that has joined counts, a node retired does not.

## The fault

`HeadFence` is given its majority once, by its constructor. Dagda 0.8.5's `Space::confirm_majority` asks for more than
half of the active nodes. So a publish needs the greater of the two, and both can be too small: founded by three
(majority 2), grown to five, split 2 and 3. Once the pair sees the others gone, it has two active nodes and needs two.
Two of five pass.

What it does, by reading `ath/lock/locks.cpp`:

- It does not grant a lock twice, nor tell two nodes they made one name. Each of those answers also needs the fence
  recorded in the lock's register, by a majority of the register's own set, and the next holder waits until its head
  covers that record.
- It breaks M.16's promise: `fsync`, an unlock or an exclusive create can answer success with the data on a minority.
- If those holders are then lost for good, the register names a clock no head will ever cover. Nobody can take that lock
  again, and what was acknowledged is gone.
- The other way about: a cluster that has shrunk by `retire()` is still held to the old, larger number, and may refuse a
  true majority.

## The mend it is designed for

`HeadFence` loses its `majority` parameter, and nothing else changes. From Dagda 0.9.0 `Space::confirm_majority` counts the
agreed members at each call, in every space, and throws `CommitNotReplicated` short of a majority, which the fence
already answers as `unavailable`. Read at Dagda's 833c0e0c2 (keep-both, not yet on its develop).

`SpaceSpec::majority` stays off on the volume's space. It makes every commit wait for a majority, and the merged engine
must take writes on both sides of a split; `confirm_majority` does not depend on it. Dagda's develop at bbad838c9 counts
the members only with `SpaceSpec::majority_of_members`, which keep-both removes, so Ath does not use that flag and the
mend waits for keep-both.

## The tests

In `ath/test/merged_nodes_test.cpp`, on `MergedNodesTest(5)`: nodes 0 to 2 found the volume, 3 and 4 join it whole. The
fence is built before they join, as a running node's is. Simulated network and time; each is one forced case, run once.

Red before the mend, each for the reason given:

1. `AGrownClusterPublishesOnlyOnAMajorityOfItsMembers`. Five nodes, one head. Split {0, 1} from {2, 3, 4}. Wait until node 0's
   active roster is 0 and 1 only: before that, 0.8.5's own count refuses and the test would pass for the wrong reason.
   Commit on 0, publish on 0: `unavailable`. Today: success, with two holders.
   Then, in the same split, commit and publish on 2: success, and at least three nodes hold it. After the heal, publish
   on 0 succeeds.
2. `AShrunkClusterPublishesOnAMajorityOfThoseLeft`. Five nodes, the fence built at five. Stop 3 and 4, `retire()` both on
   each node that stays (it is local to the node it is called on), then cut node 2 off. Commit and publish on 0: success,
   two of three. Today: refused, two of the three wanted.

Guards, expected green before and after, so not proof of the mend:

3. `AMemberThatIsDownStillCounts`. Five nodes, 3 and 4 stopped and not retired: a publish on 0 succeeds with three
   holders. Then stop 2 as well: refused.
4. `NodesJoinedDuringASplitNeverGiveOneNameTwice`. Three founders, split {0, 1} from {2}, then 3 and 4 join on 2's side. The
   members are each side's own view, so 2 of 3 and 3 of 5 may both pass the fence: Dannan states this limit
   (`membership::Partition`), and the mend does not remove it. What must hold is the answer: an exclusive create of one
   name on 0 and on 2 is told success at most once, as only one side has the register's majority. It needs
   `lock::Locks` over the real registers and the real fence on the same nodes, which no fixture joins today.

The five `HeadFenceTest` cases there now stay, with their asserts; only the constructor call changes.

## Order

Test 1 and 2 can be written against today's constructor and seen red on Dagda 0.8.5. The mend needs the 0.9.0 pin. Test 4
wants the registers' set to follow the members as well (Dannan's `Admission`), which the root wires in step 3.

Open for that step: `Admission`'s wanted set for a lock's register. Its guide places three of the agreed members by
rendezvous.
