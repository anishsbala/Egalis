# ADR 0007 — Snapshot installation and reclamation

## Safety contract

A snapshot represents exactly one applied group prefix. Include its absolute
index and term, KV map, all session slots including retired generations,
acknowledged floors, retained operations and original results, and the active
configuration. Capture from committed replay in Core using the same
application as normal delivery. The single owner serializes publication
against append. Retain the 512 ceiling until ER-09D.

Session snapshots use a new, checksummed, bounded encoding. Distinguish
membership and cluster identity from local ownership so a follower can
verify the sending group and persist its own current term and vote. Reject
missing slots, out-of-window or duplicate sequences, impossible outcomes,
noncanonical ordering, oversized fields and foreign keys. A retained result
may refer to a value that has since changed. Eviction cannot remove live KV.
Reject mixed legacy/session snapshots. Static voters remain fixed here.

## Publication

Use a new immutable base containing the snapshot, retained suffix, current
term, vote and absolute commit. Bind it to the destination storage identity.
Use a disjoint segment namespace per base. Bind the selected base and its
checksum to the WAL cursor in a versioned manifest. Start a new delta chain
at each base without reusing an old file. Validate the complete image and
fresh suffix before publication. Stage and sync the base, make its name
durable, then publish and directory-sync the manifest as in ADR 0006.
Only then remove the superseded base and its segments. Sync reclamation.
A failed publish or cleanup stops the owner. Validate and sync the selected
manifest before any cleanup on reopen. Restrict cleanup to known private
paths. Repeated recovery must tolerate interruption during reclamation.
Reserve capacity for both generations and staging. Refuse additional work
if this cannot be provided. Never discard the last recoverable prefix.

## Transfer

Allow one staged image per follower group with a hard byte limit and
bounded chunks. Bind sender, recipient, group, cluster, term, image boundary,
configuration, total length and integrity. Check offsets without overflow.
A duplicate may only confirm matching bytes. A gap cannot advance progress.
Resume from a verified contiguous offset or restart at zero after losing
volatile staging. Old attempts cannot mutate the selected image. Verify the
entire payload and recheck current term and commit at completion. A stale
boundary cannot overwrite committed state. Preserve the current suffix only
on matching index and term. Otherwise discard only uncommitted conflicts.
Do not credit a Raft match from chunk receipts. Release final success only
after durable publication. Restore before applying later committed entries.

## Model scope

Run `python -B model/check.py --toolchain 209da27`. Checkpoints uses a
four-position prefix, one receiver and one staged image. Local capture and
remote install share the same final boundary check. Advance during staging
models a racing commit. The search exhausted 398 distinct states at depth
15. Aligned detects mixed retry state. Recoverable detects missing durable
images and reclamation before directory sync. Monotone catches stale install
after a concurrent advance and loss of committed progress on recovery.
The high-water mark survives crashes. Cancel frees stale staging for a retry. NoRestart fails as expected after reclamation
and restart at the final boundary.

Tags stand for exact immutable prefixes including their terms. The model
assumes correct Raft log matching, durable committed suffix replay, atomic
manifest selection under the ADR 0006 assumptions and successful integrity
validation. It does not prove byte decoding, transfer progress, individual
unlink ordering or implementation correctness. Test those separately.
Progress needs bounded traffic, available storage, retries and a stable
majority. No guarantee covers indefinite partitions or exhausted storage.

## Application image validation

The inner image uses EGALSNP version 1. Its canonical order is group,
position, term, ordered voter list, sorted live KV and 32 numbered slots
with increasing retained sequences. A CRC32 covers the preceding bytes.
Layout and cluster incarnation are bound by the enclosing storage or
transfer format. The inner decoder checks routing when given split mode.
The maximum encoded image is 17 MiB including framing.

Restore into a temporary application. Reject impossible lower bounds on
generation changes, acknowledgments and executions. Account for prior
values consumed by successful CAS and the final live value. Charge deficits
to forgotten writes. For conditional exchanges, follow edges from observed
values to desired values. Each otherwise unreachable source component
needs at least one forgotten write. GET and failed CAS observations do
not consume values. Check earlier local keys and surviving fences before
the final swap. These are necessary consistency checks under trusted Raft
log matching. They cannot reconstruct an evicted history or prove the
linearizability of arbitrary fabricated bytes.
