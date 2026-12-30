# Replicated client application and history checks

Use one `raft::Application(group, self)` per core. Submit GET, PUT and CAS
through `Propose`. After each successful `step`, if `effects.restore` is present,
call `app.restore(*effects.restore)` first. Then synchronously call
`app.consume(effects.apply)` before another transition. The only input is
the core's trusted committed batch. The application checks routing and
contiguous indexes across the entire batch before executing. Stop the
replica on application exceptions. Compare `equivalent` at equal applied
indexes to check the group, values and retry table across nodes.

Each reply describes the applied log position and the full request.
`to` identifies the applying replica. Runners must match a waiting request
by group, client, sequence and command before delivering its result.
An empty result signals a different command under an existing identity.
It consumes an index and leaves the original command and result intact.
Clients may use any unsigned 64-bit client and sequence numbers but must
keep the tuple unique per group for each logical request. Exact retries
return the original result even after intervening writes. This includes
GET and failed CAS observations. Replication can create multiple log
positions for one request. The cache has no eviction. Durable owners rebuild
it from snapshots and committed suffixes following the [recovery contract](raft-recovery.md).
Suppress replay replies during startup. The [loopback profile](raft-transport.md)
requires positive client IDs and sequences and has a finite log capacity.
No network delivery guarantee is implied.

## Independent bounded checker

The test-only `egalis_history` library shares data types and has no link
to the implementation. Pass a vector of `history::Attempt` to
`history::check`. Assign distinct event sequence numbers across the
entire record, including ties on a logical clock. Vector order is irrelevant.

| Outcome | End event | Result | Meaning |
| --- | --- | --- | --- |
| completed | required | required | Definitive KV reply |
| pending | absent | absent | Still waiting at cutoff |
| unknown | required | absent | Timeout or lost reply, effects still possible |
| rejected | required | absent | Known pre-admission failure with no effects |

Malformed attempts, inconsistent definitive replies and changed payloads
under the same identity invalidate the input, even across keys. Test
deliberate identity misuse separately at the application boundary.
Rejected attempts impose no ordering. Other retries form one operation
from earliest possible invocation to earliest definitive response. Without
a definitive reply the operation may execute once after invocation or
be omitted. A timeout imposes no upper bound on execution.

All operations touch one key and each group starts empty. After folding
retries the checker partitions by group and key. For each partition it
enumerates orders that respect every completion before a later invocation.
It compares complete results against a separate optional-string model,
including absence versus empty values and the prior value on both CAS
paths. Search memoizes impossible pairs of remaining operations and value.
Unfinished requests can be omitted once all required calls are placed.

The limit is 64 logical operations per partition and 100,000 expanded
search states by default across all partitions. Exceeding either limit
returns `unknown`, which cannot establish success. This bounds recursion
and search work, with separate input validation costs. A valid verdict
covers only the supplied history. It assumes complete records, reliable
event ordering and independent single-key semantics.
