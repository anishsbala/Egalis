# ER-04A recovery refinement

This extends the ER-02 [core contract](raft-core.md) and ER-03
[client contract](raft-client.md). The tests here use a synchronous in-memory
store. They destroy and reconstruct the core and application. They establish
no filesystem, power-loss or exactly-once delivery guarantee.

## Storage and owner protocol

Use one owner and one image per group and member. Bind the image to that
identity and the fixed roster in the storage layer. Supply an empty image
only for explicit bootstrap. Never infer bootstrap from missing state.
On restart validate framing, lengths, checksums and identity before
constructing Core with the recovered Persistent as the last argument.
Discard old local timers and callbacks. Peer messages may still arrive.

Persistent contains current term, optional vote, committed boundary, snapshot
and contiguous log suffix. The snapshot index is the absolute base. Index
zero denotes the empty prefix with term zero. Index base + 1 maps to suffix
slot zero. Recovery checks vote membership, boundary order, monotone positive
entry terms bounded by current term, and room for a next index. Corruption
or any exception halts the owner. Structural checks cannot prove provenance,
detect rollback or reconstruct arbitrary original histories.

A successful Persist(group, member, image) must publish one entire durable
image before returning true. This includes a commit advance on an empty
heartbeat or a leader quorum reply. Suffix replacement, installed snapshots
and pruning are indivisible at the storage boundary. Preserve the previous
image until its replacement including snapshot bytes is safely published.
The disk implementation must define write, flush, publication and directory
sync ordering. On false or exception the core stops without releasing effects.
Discard that instance, including any staged state visible to diagnostics.
Resolve ambiguous publication through validated recovery before continuing.

Call Start once. Consume Effects.restore with Application::restore first,
then call consume on Effects.apply in order. Start replays only the suffix
through commit. Suppress client replies during replay. Advance the owner
timer and enqueue traffic only after successful application. Emit client
responses only for matching live requests after application. If the owner
dies mid-batch the next owner reconstructs fresh state. A lost response can
be retried with the same group, client, sequence and command. Every GET,
PUT and CAS retains its original command and result, including missing values
and failed comparisons. A different command with that identity is rejected.

## Figure 2 and snapshot mapping

| Obligation | Implementation and exercise |
| --- | --- |
| Persist before dependent effects | step gates the batch on image publication. EmptyAppendCommitRequiresDurability injects failure on a commit-only transition. |
| Election freshness and LogMatching | term_at includes the snapshot boundary. merge acknowledges probes strictly inside the committed snapshot under leader completeness. A probe crossing or ending at the boundary must match its term before merging the surviving suffix. ReplaceOnlyUncommittedSuffixAcrossRestart checks suffix replacement and repeated compaction. |
| ApplicationSafety | Compact reconstructs only through commit from the prior snapshot and suffix. LostResponseRestartTurnoverAndRetries checks an uncertain CAS, intervening PUT, original result and subsequent GET with the independent history checker. |
| InstallSnapshot | replicate uses a single snapshot when next falls at or below the base. The follower persists the new boundary and retains only a suffix anchored at matching index and term. A covered boundary is acknowledged without installing. This relies on legitimate leaders and non-Byzantine messages. |
| Delayed replies | Install and Append share one outstanding probe per peer and AppendReply. Compaction invalidates outstanding ranges without resetting probe counters. CompactionFencesProbesAndInstallsOnlyAfterSuccess exercises old replies, failed compaction and install, catch-up and stale install. |

The simulator expands compacted prefixes from historical committed witnesses,
compares snapshot contents with the corresponding observed application and
records install metadata, values, commands and results. Simulation snapshots
must fit the existing 1 MiB trace detail limit including length prefixes. Existing seeded
ER-03 schedules remain unchanged. CompactAndRestoreAcrossPartition uses
manifest 2 to compact the leader before healing, checks installation and
restoration, and tests strict replay by changing the snapshot payload.
LostAckAcrossFollowerCompactionCanStillFormMajority loses both follower
responses, compacts and restarts that follower, then needs its vote in the
replication majority for another proposal. OverlapRequiresBoundaryTermBeforeMergingSuffix
exercises both matching and incompatible boundary terms.

## Limits

One snapshot contains at most 65,536 distinct request records and at most
as many live keys, with 8 MiB total string bytes across both maps including
repeated fields. RejectInconsistentImagesAndOversizeInstall covers invalid
images and oversize transfer. These are logical limits. The storage and
transport decoders must independently bound encoded bytes, counts and
allocations before constructing objects. Over-limit local compaction leaves
the log intact. There is no cache eviction, suffix quota in the core, chunk
protocol or progress guarantee under capacity exhaustion. Local compaction
replays the prefix synchronously. A new leader still needs a current-term
proposal to decide inherited entries.
