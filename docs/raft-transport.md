# Linux loopback Raft demo

This single-group runner assumes a trusted local machine, a healthy local
filesystem under [ADR 0003](adr/0003-raft-wal.md), and disposable test
data. Every local process can impersonate a voter or client. Identity
checks catch routing errors and provide no authentication or encryption.
Never forward the ports or run on a shared or untrusted network. Keep
the voter count, group ID, data paths and port assignments fixed for
the lifetime of the cluster.

## Build and test

Use Linux, CMake 3.24+, Git and a C++20 GCC or Clang compiler. CMake
uses GoogleTest 1.15+ if available, otherwise fetches the pinned revision.

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build --parallel 2
ctest --test-dir build --no-tests=error -R RaftWire --output-on-failure
ctest --test-dir build --no-tests=error -L integration -V
```

The serial er05_integration test runs both sizes with isolated mkdtemp
directories and a 180-second CTest deadline. Its base port is 12000 plus
10 times the test PID modulo 1500 (modulo taken before multiplication),
plus the voter count. Use an isolated CI worker with those ports free.
It checks malformed connections, SIGKILL of the leader, majority progress
past compaction, catchup, minority timeout, recovery, a full restart,
cached CAS replay, GET and CLI smoke calls. The ER-03 checker consumes
the sequential client API history including the unknown and retry. The
separate CLI smoke calls use other keys. The test logs member, request,
applied index and history verdict to stderr. A fixture reaps children
and removes its own directory on normal exit or assertion failure. A
parent death signal stops orphaned nodes on hard timeout. That case
can leave the printed temporary directory for manual inspection.

## Start and fail over

Run the Bash block once for three members. For five, repeat in a fresh
shell with `n=5 g=705 base=17705` on the first line. For subsequent
new clusters choose fresh positive group IDs. Members 1 through n bind
127.0.0.1 on ports base through base+n-1. Use free unprivileged ports.
The parent path for mktemp must be on trusted local storage.

```bash
n=3 g=703 base=17703
root=$(mktemp -d) || exit 1
echo "Keep $root for recovery"
cli() { ./build/egalis_loopback "$g" "$n" "$base" "$@"; }
start() {
  ./build/egalis_loopback "$g" "$n" "$base" "$1" "$2" "$root/$2" \
    >>"$root/member-$2.log" 2>&1 &
  pid[$2]=$!
}
for ((i=1; i<=n; i++)); do start create "$i"; done
cli call 41 1 PUT color blue
cli call 41 2 CAS color blue green
cli call 41 3 GET color
cli call 41 4 CAS-ABSENT another -
cli call 41 5 CAS another - literal

leader=
for ((i=1; i<=n; i++)); do
  state=$(cli status "$i")
  echo "$i $state"
  if [[ $state == leader* ]]; then leader=$i; fi
done
if [[ -n $leader ]]; then
  kill -KILL "${pid[$leader]}"
  wait "${pid[$leader]}" || true
  cli call 41 6 PUT color gold
  start recover "$leader"
  cli call 41 2 CAS color blue green  # cached success, observed blue
  cli call 41 7 GET color            # gold
fi
for ((i=1; i<=n; i++)); do kill -TERM "${pid[$i]}"; done
wait
```

To resume the stopped cluster in the same shell use
`for ((i=1; i<=n; i++)); do start recover "$i"; done`.
Inspect each member log for errors. Only use create once for a fresh
cluster. A failed startup, even a bind error, can leave a provisioned
directory. Never substitute an empty directory for a missing replica.
Quarantine real storage failures as required by ADR 0003.

## Client contract

Arguments are GROUP COUNT BASE then one of the following.

* `create NODE DIR` or `recover NODE DIR`
* `status NODE` reports the local role and applied index. It is advisory
  and does not prove a quorum or return user data.
* `call CLIENT SEQUENCE GET key`, `PUT key value`, `CAS key expected desired`
  or `CAS-ABSENT key desired`, all with the same call prefix. A dash is a
  literal value. IDs are positive unsigned 64-bit integers. Use one unique
  client and sequence pair per logical operation.

Followers return their nonleader status. The client redirects by trying
each configured voter on a fresh connection, up to 600 ms per attempt
and 5 seconds total plus polling and scheduling overhead. An isolated
leader can delay a sweep. All commands including reads go through Raft.
Success (exit 0) follows durable commit and application. GET prints a
quoted string or absent. CAS prints exchanged or unchanged and the prior
value. A changed command with an applied ID returns conflict (exit 3).
Timeout (exit 2), connection loss or interrupted execution can leave an
unknown outcome. Retry with the identical IDs and command. Exit 1
indicates invalid input or a fatal local error.

## Limits and protocol

Each connection carries one request and at most one direct client
response. Raft replies use new connections. An eight-byte big-endian
body length must be 1 to 524288. The body starts with EGALTCP and byte
1, group, destination member (responding member for responses) and tag.
Tags 1 through 8 are Vote, VoteReply, Append, AppendReply, InstallSnapshot,
Propose, Status and Response. Peer messages add sender and term. Fields
use the existing WAL scalar, entry, snapshot and KV encodings. Bad
frames close the connection. Unknown versions, nonmembers, mismatched
destinations, self-sends and wrong groups are rejected before dispatch.

A single thread owns Core, Wal, Application, timers and sockets. Poll
waits up to 10 ms with one accept per pass, one I/O call per ready
channel and reads of at most 16 KiB. Admission stops at 32 open channels
for incoming traffic and 48 total, with a two-second channel deadline.
Backpressure drops excess traffic. Core retries via heartbeat or a new
election. Ticks are 40 ms, heartbeat 80 ms, election 400–760 ms. SIGINT
or SIGTERM requests shutdown after the current pass. Disk writes and
fsync are synchronous, so slow storage can delay all deadlines. There
is no progress guarantee under sustained overload or partition.

Keys, values and expected values are at most 128 bytes each. Startup
checks the decoded WAL before application replay. The absolute log
index is capped at 512, including duplicate proposals and GETs.
Compaction every 16 applied entries preserves cached outcomes and
does not free admission capacity. These limits bound cache amplification
and snapshot transfer. The underlying WAL decoder still has its own
32 MiB record and container overhead. At capacity the leader declines
all proposals, even retries of cached requests, so clients can time out
with unknown outcomes. An uncommitted final entry may stay pending
after leadership changes because there is no room for a new-term entry.
Use fresh disposable clusters for additional runs. This is a bounded
correctness demo with no production availability guarantee.

## Static Multi-Raft

Use `split` in place of the numeric GROUP argument for two groups per
process. Every host uses the same count (3 or 5) and base port. Group 1
owns the empty key and every key whose first **unsigned byte** is less
than 0x6d. Group 2 owns all other keys, including `m` and keys starting
with high bytes. No locale or hash is involved. The C++ API accepts
embedded zeros, while shell arguments cannot carry them.

Each group has voters 1 through count. Member i listens on loopback
at base+i-1 for group 1 and base+count+i-1 for group 2. Reserve the
entire consecutive block of 2*count ports in 1024 through 65535. No
overlap with other clusters is permitted. There is **no cluster UUID**.
Never reuse ports with stale peers or clients, or mix storage from
different runs, even with identical counts. Keep all group identities,
membership, storage prefixes and addresses fixed. Split mode uses
EGALTCP version 2 with a voter count immediately before group and
EGALWAL version 2 with the existing explicit voter list. Both versions
bind the split at 0x6d. The numeric single-group mode retains version 1
and its original wire and storage formats. Neither mode accepts the
other's records. Split mode checks ownership on proposals, responses,
replicated entries, snapshot values and every cached command, including
absent GETs, before dispatch or recovery.

After the Linux build above, run this example in Bash with ports
18200-18205 free. Each host uses sibling WAL directories ending in
`.g1` and `.g2` under the same trusted parent.

```bash
n=3 base=18200
root=$(mktemp -d) || exit 1
echo "Keep $root for recovery"
split_cli() { ./build/egalis_loopback split "$n" "$base" "$@"; }
host() {
  ./build/egalis_loopback split "$n" "$base" "$1" "$2" "$root/$2" \
    >>"$root/member-$2.log" 2>&1 &
  pid[$2]=$!
}
for ((i=1; i<=n; i++)); do host create "$i"; done
split_cli call 7 1 CAS-ABSENT l left
split_cli call 7 1 CAS-ABSENT m right
for ((i=1; i<=n; i++)); do
  for g in 1 2; do echo "member $i group $g"; split_cli status "$i" "$g"; done
done
kill -KILL "${pid[1]}"
wait "${pid[1]}" || true
split_cli call 7 2 PUT l newer
split_cli call 7 2 GET m
host recover 1
split_cli call 7 1 CAS-ABSENT l left  # original cached exchange
split_cli call 7 3 GET l              # newer
for ((i=1; i<=n; i++)); do kill -TERM "${pid[$i]}"; done
wait
```

`status NODE GROUP` is advisory for the specified group only.
`call` selects the group from the key, then searches that group's
voters. A request identity is (group, client, sequence). Reuse across
groups is independent. Retry an unknown result with the exact same IDs
and command, including the key. A different key may select another
group and execute a new operation. The API rejects multi-key operations,
transactions, membership changes and migration. There is no cross-group
order, atomicity or consistent multi-key read.

Each group has its own election timer, quorum, log, apply index, KV
state, request cache and connection limits. The 512-position lifetime
capacity applies to each group separately. One thread alternates a
bounded pass per group with at most 5 ms poll waiting each, including
when a group lacks quorum. The fairness assumption is that CPU turns,
logging and synchronous storage calls complete promptly and the healthy
group has timely majority connectivity and bounded load. A network
partition can stall one group independently. Slow fsync can delay both.
Fatal storage errors stop the whole host. SIGKILL affects both groups.
Crash consistency applies to each WAL independently. Creation of both
directories is not atomic. Never repair incomplete provisioning by
creating an empty replacement for a live replica.

Run `ctest --test-dir build -R 'MultiRaft|er06_integration' -V --no-tests=error`.
The deterministic schedule fires group-specific timers, drops left
traffic, reboots both cells of a host from encoded images and checks
retries and final replicated state. The serial Linux test needs six
free ports starting at 27000 + 6 * (test PID modulo 800). It forks three
hosts and uses a test-only link wrapper for peer connect failures with
private control and acknowledgement pipes. It forces a left re-election
if leaders coincide, checks distinct serving leaders and a left stall
during right progress, then heals, kills and recovers a host, restarts
all hosts and checks cached CAS and later values. The ER-03 checker
partitions observed attempts by group and key. CLI smoke calls use
other keys. The production binary has no fault controls. As for ER-05,
a hard timeout may leave the printed temporary directory behind.
