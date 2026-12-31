# ADR 0005 — Bounded retry history per Raft group

ER-09A.1 defines the contract. The running reference profile is unchanged.
The 512-position limit and the separate snapshot payload and record limits
stay in force until the replacement passes ER-09D. Raising any of those
limits would still leave an unbounded lifetime history.

## Identity and application

Within a cluster and group, allocate 32 permanent numbered client slots.
Each has one trusted issuer with durable sequence allocation and intent.
The issuer routes by key first and maintains independent streams per group.
Allocate positive uint64 sequences consecutively, allowing completion out of
order. Never wrap sequence or generation. Retire an exhausted stream and
leave a slot permanently closed when its generation space runs out.
An issuer that loses its durable state must stop and reconcile outstanding
intent. No automatic retry under another identity is safe.

Apply all controls and operations in committed log order, including after
leadership changes. A speculative leader check cannot authorize execution.

* Open an inactive slot only for its exact successor generation, starting
  at one. Repeating the active open preserves all state.
* Apply only for the active generation. For a retained sequence return the
  exact original result or conflict on changed command. Keep GET misses and
  failed CAS observations. Admit new sequences only above the acknowledged
  floor and within 16 positions of it, using subtraction after comparison.
  A future sequence outside the window waits without changing state.
* Ack only a contiguous completed prefix whose results the issuer has
  durably recorded. Repeated lower acknowledgments are harmless. Move the
  floor and forget the corresponding results in one transition.
* Expire by explicit replicated retirement. No local timeout advances the
  fence. Keep the generation even when inactive. A stale control cannot
  affect its successor. Return uncertain for forgotten or retired requests,
  including delayed writes. Never infer success from a fence.

Bound each key and each value to 4096 bytes and live data to 1024 keys
per group. At most 512 cached command/result pairs retain four strings
each (8 MiB total payload), plus 8 MiB live KV payload and fixed-count
metadata including 32 fences. These are logical bounds. Enforce field
limits before allocation and account separately for staging and allocator
overhead. Cache a deterministic capacity refusal for an admitted insertion
that cannot fit so the client can acknowledge it. Keep existing-key updates
and session controls available. No bound here implies unlimited progress.

Persist log coverage before releasing effects. Restore the applied image
including KV, generations, activity, floors and retained commands/results,
then replay only committed successors before serving. Never reconstruct KV
from a partial retry cache. Reject invalid images and missing fences.

## Compatibility and operation

| Profile | EGALWAL | EGALTCP | Directory and peers |
| --- | --- | --- | --- |
| Reference single | 1 | 1 | Existing matching identity only |
| Reference split | 2 | 2 | Existing matching identity only |
| Session codecs single | 3 | 3 | Fresh, homogeneous |
| Session codecs split | 4 | 4 | Fresh, homogeneous |

Version numbers above refer to the final tag byte. Segmented storage
requires its own manifest discriminator. Reject a mismatch before use.
No in-place upgrade or downgrade. Once enabled, quiesce the old clients,
resolve every outstanding outcome or keep it explicitly uncertain, stop
old processes and preserve their directories and client journals. Provision
an empty cluster with new identity, isolated endpoints and empty directories.
Verify all member identities and peer versions before opening client streams. Start with empty data. Keep workloads needing old data
on the reference profile. Never replay journals across clusters or fail back
after new writes without reconciliation.

## Model and verification obligations

Run `python -B model/check.py --toolchain 209da27`. Sessions explores one
slot, two generations, sequences 1–3 and a two-position window. The clean
search reached 210 distinct states at depth 14 with an empty queue.
Ghost execution history detects repeat effects independently of eviction.

| Property | Handler obligation and regression | Negative control |
| --- | --- | --- |
| NoReplay | Apply after Ack, Expire/Open or recovery cannot repeat a write | Ignore floor, reuse generation, lose floor |
| Current | Apply rejects delayed old generation after reopen | Accept older generation |
| NoHoles | Ack refuses to skip a missing result | Remove prefix check |
| Bounded | Apply refuses position three until the window moves | Remove upper bound |
| Reachability | Finish generation two after recovery with retained results in that generation | NoRollover must fail |

Recover assumes exact reconstruction. It does not model torn storage.
The witness demonstrates reachability, with no fairness guarantee. Progress
needs a stable quorum, successful persistence, retries, gap completion and
acknowledgments. Concrete result equality, routing, crash cuts and resource
limits still require implementation tests in ER-09A through D.

## ER-09A.2b interim replication limits

The in-memory sessions profile keeps the full prefix and rejects reference
snapshots. It stops accepting entries at 512 even without a network adapter.
At that ceiling a newly elected leader with an uncommitted prior-term suffix
cannot append the current-term record needed to commit it. The ceiling test
reproduces this stalled state. Preserve the suffix and report blocked progress.
ER-09D must reserve protocol space and demonstrate rollover before service
activation. The reference encoders reject this profile, including empty
images and votes. Recovery tests here replay persisted callback images in
memory and make no filesystem durability claim.

## ER-09A.3 format scope

The new codecs are independently callable. No server activation or file
conversion occurs. Both headers bind layout, group, member and ordered
voter list. Frames name the destination member for requests and RPCs, the
source member for responses. Controls use the group in that header, with
no placeholder KV field on the wire. TCP bodies have an 8 MiB ceiling
to fit the current 512-entry prefix even with three 4096-byte fields per
CAS. Check the field length before allocating each string. Images retain
the full log and a length and CRC trailer. A checksum detects accidental
damage and supplies no authentication. The future segmented manifest
must additionally bind cluster identity and storage incarnation.

## ER-09A.4 history cuts

The session oracle consumes client attempts in nonoverlapping chunks of
observed events. Each invocation and response gets a distinct event number.
A pending call or timeout remains eligible indefinitely. A later retry is
a separate attempt using the same intent. A rejection before admission has
no effect. An explicit uncertain response is a completed fence observation.

Search orders whole session actions, including controls, across all keys in
the chunk. Choose any invocation preceding the earliest remaining completed
response. A later invocation would contradict that response. When no
completed calls remain, postpone unresolved actions until the next chunk.
They have no observed completion deadline, so deferral neither constrains
the next ordering nor changes an already checked result. Keep every distinct
combination of KV, fences, results and unresolved calls. Merge only exact
equals. A caller must include all observed events through each cut, with no
unreported earlier response.

The checker returns unknown beyond 32 outstanding and new admitted attempts
combined, 256 distinct states at a cut, or the supplied per-chunk search
budget (default 100000 choices). Unknown and invalid are sticky. The long
serial test exercises the oracle alone. Process durability, progress and
resource trends require separate evidence.
