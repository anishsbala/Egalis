# ADR 0003 — Linux copy-on-write Raft WAL

## Decision

Use one versioned, checksummed record per group and replica. Every durable
transition rewrites the complete image. This trades linear write cost and
space for two images for a single publication point covering term, vote,
commit, log suffix and snapshot. There is no second manifest, snapshot
pointer, checkpoint interval or independent apply counter.

The caller provisions a durable, trusted local parent directory. Pass a
fresh child path to Wal with Open::create exactly once. It requires exclusive
mkdir, acquires a nonblocking exclusive flock on the directory, validates
the Core configuration, publishes an empty record and syncs the parent.
A failed create can leave an unusable directory. Use Open::recover for every
subsequent start. It never creates a directory or record. Missing state,
including a crash before first publication, blocks startup. An operator must
establish independently that no state was ever used before reprovisioning.
Never recreate a missing member from an empty image after service begins.

All owners must use this protocol and the same stable path. No directory
replacement, concurrent writers, inherited descriptors across live forks,
external edits or rollback. The lock outlives the Core and stays on the same
inode across file replacements. The configured group, member and sorted
fixed voter IDs must match exactly. Identity does not detect copying an old
record from the same incarnation. Use a fresh group identity for a new
cluster. The application must serialize calls on one thread.

## Publication and recovery

1. Encode the full candidate in memory. Only state.wal is authoritative.
   Remove stale next.wal under lock, create it exclusively in the same
   directory and loop over short writes and EINTR. Reject zero progress.
2. Flush next.wal with fsync and check close. This includes all snapshot
   bytes and deduplication results before the old log can disappear.
3. Atomically rename next.wal over state.wal. Sync the containing directory.
   Only then let Core return effects. A higher-term vote, commit-only
   heartbeat, suffix replacement, install or compaction follows the same
   order. Core may stage pruning in memory before publication. The original
   disk prefix remains authoritative until rename.
4. Any failure throws. Core halts on a persist exception, including after an
   ambiguous rename. Discard the owner, any pending effects and application.
   Quarantine the
   volume after a real writeback or fsync error, including directory EIO
   after publication. Require verified repair and verification of the
   durable history before reuse. A successful reopen or later fsync cannot
   establish that lost writes were repaired. The owner must enforce this
   policy externally. After a process exit on healthy storage, recovery
   reads only state.wal, validates it and constructs a fresh Core.
   Resync the directory and its parent before exposing that Core, including
   after interrupted bootstrap. An unpublished stage never overrides a
   damaged live record. No torn tail is discarded.

For process death before rename expect the prior image, after rename expect
the complete new image. For machine loss before directory sync we require
a filesystem with crash-atomic same-directory replacement leaving old or
new and a device honoring flushes. A completed directory sync must persist
the published name. These are assumptions, with no guarantee for unreliable
devices, network filesystems or media loss. Process exits exercise the OS
page cache and filesystem API, not power cuts. CRC-32 detects accidental
damage with collision risk and supplies no authentication.

## V1 record and limits

Every scalar including tags and lengths occupies eight bytes, unsigned,
big endian. Strings are byte length followed by raw bytes. Counts precede
sequences. The record contains these fields in order.

* EGALWAL and byte 1, group, member, voter count and ascending voters.
* Current term, vote (zero for none), absolute commit.
* Snapshot index and term, counted key/value pairs, counted cache tuples
  of client, sequence, command and result.
* Counted suffix entries of term, client, sequence and command.
* Body byte length excluding both footer words, then zero-extended IEEE
  CRC-32 over the body and length.

GET, PUT and CAS use tags 1, 2 and 3 on both commands and results. Commands
encode key then respectively no fields, value, or optional expected and
desired. Results encode optional value, no fields, or exchanged and optional
observed. Boolean and presence words must be zero or one. Duplicate snapshot
keys and request IDs fail decoding. Reject unknown versions, truncated,
trailing, malformed and over-limit data. The decoder caps the file at
32 MiB before allocation and the suffix at 65,536 entries. Snapshot transfer
is one unit with the [ER-04A limits](../raft-recovery.md) of 65,536 records
and 8 MiB aggregate string data, checked after bounded decoding. Peak memory
also includes containers and copies. Encoded bytes do not bound replay
memory to this budget. Many distinct GET requests can each cache a copy of
a large result. Plan memory and admission limits separately. Capacity
exhaustion can stop progress.

Core checks term, index, vote and suffix consistency on construction and
owns monotonicity across transitions. Follow [the owner protocol](../raft-recovery.md)
on Start. Restore the snapshot then consume only the committed suffix, suppress
replay responses, and finish application before live client delivery. Retrying
the same request returns the cached outcome. A changed operation with that ID
is rejected. No exactly-once network guarantee follows.

Linux CTest cases RaftWal use temporary directories, child exits at each
publication boundary and after application, and linker-wrapped fsync errors.
RaftCodec exercises byte corruption, framing and bounds on all platforms.
