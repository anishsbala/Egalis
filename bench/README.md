# ER-07 Linux loopback benchmark

Use a clean checkout on a trusted, isolated Linux worker with free TCP ports
18500 through 18739, Python 3.10+, CMake 3.24+, GCC C++20, static project
libraries and GNU ld. Read [the demo limits](../docs/raft-transport.md)
before running. Never expose these ports. Keep the temporary directory
on the local filesystem whose synchronous writes you intend to measure.

```bash
set -eo pipefail
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF -DBUILD_SHARED_LIBS=OFF
cmake --build build --parallel 2 --target er07_benchmark
python3 -B bench/test_er07.py
git rev-parse HEAD
g++ --version
uname -srm
cat /etc/os-release
lscpu
nproc
ulimit -a
stat -f -c %T "$(python3 -c 'import tempfile; print(tempfile.gettempdir())')"
for f in /sys/fs/cgroup/{cpu,memory}.max; do if test -f "$f"; then echo "$f $(cat "$f")"; fi; done
timeout -k 5s 330s python3 bench/er07.py build/er07_benchmark \
  2>build/er07-hosts.log | sed -n 's/^ER07 //p' >build/er07.jsonl
```

Use a **fresh build directory** for this recipe. CI builds with tests enabled.
The optional arguments are `--voters 3` (also accepts 5), `--payload 32`
(1 to 128 bytes per value) and `--base 18500`. Reserve 240 ports at base.
Only run one matrix per invocation. The harness reaps processes and removes
temporary storage on completion or ordinary errors. The outer timeout bounds
the entire process group. Hard termination can leave temporary directories.

## Method

Each of three repetitions runs uniform and hot keys with one and four
closed-loop workers. Each pair compares numeric group 1 with split groups
1 and 2, reversing order on repetition two. Each trial gets new ports, a
private temporary directory, three independent voter processes by default,
and one multithreaded client process. Every operation uses the real client
lookup and retry path with a three-second deadline. A 25-second client
process deadline includes warmup. Setup failures invalidate the run.

First issue 12 sequential PUTs to warm both key ranges and allow elections.
Then release the workers together for 100 measured requests. Worker i
starts at measured offset i and advances by worker count. This preserves
per-worker inputs while concurrent execution order and election outcomes
can vary. All IDs use client 1 with globally distinct sequence numbers
within a trial. The seed 707 stream contains 50 GETs, 30 PUTs of repeated
v and 20 CAS operations from repeated v to repeated w. A CAS mismatch
counts as a completed request. Uniform uses ten keys equally across the two
ranges. Hot puts 90 requests on a0 and two on each of five right keys.
The transport offers no delay injection. Durability follows the actual
[WAL](../docs/adr/0003-raft-wal.md) including file and directory fsync.
The split version changes routing, framing and polling as well as group
count. The workload stays well below the 512-position limit on healthy runs.

## Reading the output

Strip the `ER07 ` prefix for JSON Lines. Expect one environment record and
24 trial records. Retain the associated runner metadata. The revision is
the checkout at invocation, so rebuild after any source change.

* `offered` counts logical calls, `completed` counts matching results and
  `errors` includes unknown outcomes. Attempts inside one call are included
  in its latency. `by_group` lists completions in group order. `ops_s` is
  completed calls per second from gate release through worker join, including
  time spent on errors. Percentiles use nearest rank over successful calls.
* Each `samples` row contains sequence, group, operation (G/P/C), success
  (0/1), client microseconds, replication microseconds, commit microseconds
  and leader member. All durations use local steady clocks. Replication
  spans return of the local durable proposal transition to entry of the
  AppendReply transition establishing quorum. This includes queueing,
  dispatch and follower persistence. Commit spans entry of that proposal
  through return of the quorum transition including durable commit and
  construction of apply effects. Application and client response follow.
  Multiple requests can share a quorum transition. Missing measurements
  appear as null. Missing samples, ambiguous timing, failed calls and
  missing storage evidence fail the command.
* `core_us` aggregates wall time inside Core::step on all hosts. `fsync_us`
  and `fsync_count` instrument actual fsync calls via GNU linker wrapping.
  Both profiles include creation, election, warmup and shutdown intervals.
  Core time overlaps fsync and excludes startup sync outside Core. Concurrent
  host intervals overlap too. Avoid adding the totals or interpreting them
  as CPU usage. `wal_bytes` sums final file lengths at shutdown across all
  voter directories. Followers can still be catching up. This measures
  retained state, excluding filesystem allocation overhead and write volume.

Report all repetitions with ranges. A hundred observations give limited
tail precision. Instrumentation adds overhead. Leader location affects
lookup cost and the two groups share one event loop and disk per host.
VM scheduling, sync behavior and storage contention vary. These measurements
characterize only the specified local workload and durability configuration.
Use the separate replay, process and history tests for correctness evidence.
