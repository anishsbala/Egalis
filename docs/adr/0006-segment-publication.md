# ADR 0006 — Publish one recoverable Raft transition at a time

## Decision and hypothesis

Each successful persist callback must leave a recoverable record of the
term, vote, committed prefix, membership and uncommitted suffix before
Core releases any message, timer, apply or restore effect. Whole-image
replacement rewrites the retained prefix on every change. Replaying every
apparently complete append after a crash would make it hard to distinguish
an unpublished tail from damaged published bytes. Adopt a small durable
manifest giving an exact recovery boundary. Keep synchronous publication
per transition. Do not share a durability barrier across transitions.

## Record and ownership contract

Use an empty, private Linux directory per cluster incarnation, group and
member. The caller supplies a stable nonzero cluster identifier. Bind that
identifier, group, member, ordered voters and layout in both segment records
and manifest. Reject a different identity, unknown version or feature set.
Never probe for a fallback file format. Preserve the reference WAL and the
ER-09A full-image codec for their existing callers. Creation requires a new
directory. Open relative to directory descriptors, reject symlinks, nonregular
files and shared hard links. Hold an exclusive nonblocking directory lock
throughout recovery and all writes. Sync the parent on bootstrap and reopen.

Use consecutive nonwrapping record numbers starting at one. Write a versioned
length-delimited record with a checksum over framing and body. Include the
previous record checksum and a new term, optional vote, commit index,
retained prefix length and replacement entries. A zero-length replacement
can persist an election or a commit advance. Derive the longest identical
prefix against the last successfully published state. Replay from an empty
sessions image initially, and from a verified snapshot boundary in ER-09C.
Require exact base continuity, monotone term and commit, one vote per term,
nondecreasing valid entry terms and a legal voter set. Never truncate a
committed entry or replace an entry at the same index and term with a
different command. Only committed entries reach the application after Start.
No dynamic configuration is admitted before the membership gate.

## Version 1 binary fixtures

The three lines of [the fixture](../../model/publication.hex) are the empty
manifest, the first election record, and its published manifest. Independent
Python struct packing and zlib CRC32 generated these bytes. Each integer
is an unsigned big-endian 64-bit word. Finish each object with a zero-extended
IEEE CRC32 over all preceding bytes. CRC detects accidental damage only.

* Both objects contain a binding of cluster 42, group 1, member 2, layout
  0 (single, with 1 for split), voter count 3 and voters 1, 2, 3 in order.
* A manifest begins with seven ASCII bytes EGALMAN and version byte 1,
  then the binding, record number, segment number, published byte offset
  and last record checksum. The four cursor fields start at zero.
* A record begins with EGALREC and version byte 1, total byte length
  including checksum, binding, record number, previous checksum, term,
  vote (zero when absent), absolute commit, retained prefix length and
  suffix count followed by session entries in ER-09A order. The fixture
  votes for member 2 in term 1 and appends no entries. Segment 1 ends
  at byte 144. Unknown versions and trailing bytes are errors.

## Publication and recovery

Bootstrap publishes and syncs a generation-zero manifest in the new
directory and syncs its parent before serving. Start the model at this
durable boundary. A missing manifest on reopen is fatal even if bootstrap
may have been interrupted. Never initialize over that directory.

1. Prepare the complete bounded record and next manifest in memory. Reject
   arithmetic overflow and exhausted space. Rotate before crossing the
   segment size limit. Never split a record across segments.
2. Write at the published offset, handling interrupted and short writes.
   Sync record bytes, then sync the directory for a new segment. A rotation
   must leave all previous files reachable.
3. Write and sync a fresh staging manifest. Include segment number, end
   offset, record number and last checksum. Atomically rename it over the
   live manifest in the same directory and sync the directory. Only now
   can the callback succeed. On any publication error stop the owner and
   reconstruct before serving. No successful response on disk-full or
   ambiguous publication.
4. On reopen validate the live manifest, every required segment and every
   published frame through the exact boundary. Require exact record and
   checksum continuity, including across rotation. Reject any missing,
   short, malformed or corrupted published byte, even in the final frame.
   Never search backward for a usable older prefix. Ignore staging manifests.
   After successful validation, sync the selected directory state before
   trimming anything. Then discard only unpublished tail bytes and
   known private rotation debris outside the boundary. Sync repairs before
   resuming. Unexpected files must never become input or cleanup targets.
5. A power loss around rename may expose either complete manifest. Resolve
   the chosen directory state durably before another transition. The older
   choice is allowed only before the callback releases effects. Reopening
   twice must give the same state. No segment reclamation before ER-09C.

## Bounded evidence and obligations

Run `python -B model/check.py --toolchain 209da27`. Publication uses four
transitions, two records per segment, one owner and crashes at each phase.
The clean search exhausted 131 distinct states at depth 33. Backed requires
the manifest to reference durable data and names. Removing either sync
violates it. SyncedManifest separately requires staged bytes to be synced
before rename. Its mutant skips the staging sync. DurableRelease forbids an externally visible effect above the
durable cursor. Early release and reopening a stale generation violate it.
The NoRotatedRecovery witness reaches recovery beyond the rotation before
the final effects escape.

This abstraction assumes immutable published bytes, a faithful transition
codec, correct ownership, working file and directory sync and atomic rename.
It models crash recovery as one action. It cannot certify an actual disk,
the byte-level prefix constraints, the safety of repairs interrupted by
another crash, or the correctness of C++ callbacks. Check those separately
with corrupted fixtures, injected syscall failures, process exits and
repeated recovery. Progress requires free space, successful syncs and a
stable quorum. Until snapshot reclamation is proven, preserve the cap.
