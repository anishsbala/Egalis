# Egalis

Egalis is a C++20 key-value engine for trusted Linux loopback experiments.
Run three or five fixed voters as a single Raft group or host two independent
groups on every voter. GET, PUT and CAS go through the replicated log.
The same serialized core drives deterministic tests and TCP processes.

**Review status** · [Draft PR #6](https://github.com/anishsbala/Egalis/pull/6)
tracks [issue #5](https://github.com/anishsbala/Egalis/issues/5).
The owner retains the merge decision.

## Build and exercise the cluster

Use Linux with Git, CMake 3.24+, GCC or Clang, and GoogleTest 1.15+.
CMake fetches a pinned GoogleTest revision if necessary.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel 2
ctest --test-dir build --output-on-failure --no-tests=error
ctest --test-dir build -L integration -V --no-tests=error
```

The last command repeats just the process tests with verbose logs.
They start isolated clusters, kill and restart processes, check minority
behavior and verify recorded histories. See the [single-group walkthrough](docs/raft-transport.md#start-and-fail-over)
and [static Multi-Raft walkthrough](docs/raft-transport.md#static-multi-raft)
for ports, storage paths and CLI examples.

## Operating limits

- Use disposable data on a trusted machine. Local peers can impersonate
  voters. There is no authentication, cluster UUID or public deployment support.
- Split mode routes the empty key and keys starting below byte 0x6d to
  group 1. All others go to group 2. Each group owns its own log, request
  history and WAL. There are no transactions or dynamic membership changes.
- Allow 128 bytes per key or value and 512 absolute log positions per group,
  including reads and retries. Compaction does not reset that limit. On
  timeout the outcome is unknown. Retry the same command with the same IDs.
- Progress depends on a stable majority, fair scheduling and timely storage.
  The groups share a host thread. A disk stall can delay both, and fatal
  storage errors stop the host. See [disk guarantees](docs/adr/0003-raft-wal.md).

## Evidence and design

| Question | Reference |
|---|---|
| Why migrate from EPaxos*? | [Decision and inventory](docs/adr/0002-raft.md) |
| Which properties were checked? | [Bounded TLC model and negative control](model/README.md) · [handler mapping](docs/raft-core.md) |
| How are retries and crashes handled? | [Client semantics](docs/raft-client.md) · [recovery](docs/raft-recovery.md) |
| How can I replay a failure? | [Simulation and coverage](docs/raft-simulation.md) |
| Did two groups improve throughput? | [Measured results](bench/results.md) · [benchmark guide](bench/README.md) |
| What passed and what remains? | [Execution ledger](docs/er.md) · [machine record](docs/er.json) · [draft receipt](https://github.com/anishsbala/Egalis/pull/6) |

These checks provide bounded evidence. They do not prove arbitrary histories
or general power-loss safety. The [historical base](https://github.com/anishsbala/Egalis/tree/32e0c855d96af7154872d9e27352d2c7d3219005)
contains the original EPaxos* work through PreAccept response replay.
The legacy source and tests remain available. The two protocols never share
a quorum or exchange protocol messages.
