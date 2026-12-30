# ER-07 — measured loopback baseline

[Branch run 52662376142](https://github.com/anishsbala/Egalis/actions/runs/52662376142)
measured revision 90cf5d86a51e69f32c009635c7a785e8a11ebbbe. All 2,400
measured requests completed without transport errors. A CAS comparison
that returns false is a completed operation. Two groups were slower than
one in all 12 matched pairs.
For uniform keys at four clients, one group sustained 1,327–1,456 calls/s
versus 182–308 with two groups.

The Linux runner reported Ubuntu 24.04.5, kernel 7.0.0-1018-aws x86_64,
Intel Xeon 6975P-C, four available processors, 16,078,396 kB memory,
65,536 open files permitted and /tmp filesystem type reported as ext2/ext3.
GCC 13.3.0 built Release. Python 3.12.3 generated the fixed seed 707 stream.
Three voter processes used real file and directory fsync. Each fresh
cluster ran 12 warmup calls followed by 100 calls with 32-byte values,
50 GET, 30 PUT and 20 CAS. Expected split routing was 50/50 across groups on
uniform trials and 90/10 on hot trials. Assignment was fixed, concurrent
completion order varied. No artificial delay was configured.

Rates below show all three trials. Latency percentiles pool their 300
measurements per row using nearest rank. Replication includes queueing
between a durable local proposal and processing the decisive response.
Commit includes the proposal and durable decision, before KV application.

| Workload | Clients | Groups | ops/s by trial | Client p50 / p95 / p99 (ms) | Replication / commit p50 (ms) |
|---|---:|---:|---|---|---|
| uniform | 1 | 1 | 709.72, 793.08, 815.12 | 1.267 / 1.776 / 1.921 | 0.467 / 1.137 |
| uniform | 1 | 2 | 29.94, 20.61, 30.58 | 36.853 / 56.866 / 58.143 | 15.295 / 16.142 |
| uniform | 4 | 1 | 1326.84, 1375.57, 1456.39 | 2.812 / 3.757 / 4.077 | 1.346 / 2.019 |
| uniform | 4 | 2 | 182.17, 307.98, 299.2 | 4.582 / 52.204 / 74.240 | 2.003 / 2.614 |
| hot | 1 | 1 | 821.33, 821.33, 856.8 | 1.160 / 1.558 / 1.749 | 0.450 / 1.053 |
| hot | 1 | 2 | 21.85, 25.46, 21.57 | 42.422 / 57.195 / 57.895 | 15.295 / 16.229 |
| hot | 4 | 1 | 1318.9, 1435.26, 1471.17 | 2.798 / 3.597 / 4.244 | 1.299 / 1.970 |
| hot | 4 | 2 | 61.11, 55.48, 64.54 | 75.277 / 93.891 / 101.736 | 42.196 / 42.850 |

| Groups | Sync calls | Sync time (s) | Core time (s) | Final WAL bytes (range) |
|---:|---:|---:|---:|---:|
| 1 | 9768 | 1.179 | 1.679 | 35724–35908 |
| 2 | 12416 | 1.781 | 2.421 | 35700–36444 |

Sync and core wall times aggregate overlapping intervals across all hosts,
including initialization, warmup and shutdown. WAL size measures retained
bytes after shutdown. See [method and definitions](README.md).

At one client, split median replication exceeded 15 ms for both profiles,
while single-group medians stayed below 0.5 ms. Each split host can wait
5 ms on the other group per turn. This is a plausible contributor to
latency across multiple network turns. The measurements do not isolate
that effect from routing, leader placement, storage or VM scheduling.
The split showed no speedup. Retain this correctness baseline and defer
scheduler changes until a controlled experiment can isolate the cost.
These small samples describe one runner and provide limited tail precision.

## Reproduce the analysis

Run from the repository root with GitHub CLI access to the run logs.
Keep raw logs under ignored build storage. The report rejects missing
trials, wrong operation assignments and inconsistent rates or percentiles.

```sh
mkdir -p build
gh run view 52662376142 --log > build/er07.log
sed -n 's/^.*Z ER07 \({.*}\)$/\1/p' build/er07.log > build/er07.jsonl
python3 bench/report.py build/er07.jsonl
```

The Windows export used UTF-8 with CRLF, SHA-256
54dc50dc4390d929fc539ca7bf617bbfac4163c174ce0845b03bbf16feaeb042.
Line endings affect the digest. After GitHub log expiry use the benchmark
guide to measure a new run and keep its revision separate.
