"""Run from the repository root. Only synthetic requests on trusted loopback."""
import argparse
import json
import math
import os
from pathlib import Path
import platform
import random
import signal
import subprocess
import tempfile


WARMUP = 12


def stream(profile):
    rng = random.Random(707)
    keys = ['a0'] * 90 + ['z' + str(i % 5) for i in range(10)]
    if profile == 'uniform':
        keys = [side + str(i) for side in 'az' for i in range(5)] * 10
    ops = list('GGGGGPPPCC' * 10)
    rng.shuffle(keys)
    rng.shuffle(ops)
    return [('P', 'az'[i % 2] + str(i // 2 % 5)) for i in range(WARMUP)] + list(zip(ops, keys))


def summarize(samples, elapsed_us, groups):
    done = [s for s in samples if s[3]]
    times = sorted(s[4] for s in done)
    row = dict(offered=len(samples), completed=len(done), errors=len(samples)-len(done),
               elapsed_us=elapsed_us, ops_s=round(1e6*len(done)/elapsed_us, 2),
               by_group=[sum(s[1] == g for s in done) for g in range(1, groups+1)])
    for p in (50, 95, 99):
        row[f'p{p}_us'] = times[math.ceil(p*len(times)/100)-1] if times else None
    return row


def stop_hosts(hosts):
    for host in hosts:
        host.terminate()
    for host in hosts:
        try:
            host.wait(timeout=2)
        except subprocess.TimeoutExpired:
            host.kill()
            host.wait()


def execute(binary, base, root, groups, workload, clients, voters, payload):
    common = [binary, str(base), str(voters), str(groups)]
    hosts = []
    work = stream(workload)
    try:
        for node in range(1, voters+1):
            hosts.append(subprocess.Popen(common + ['host', str(node), str(root / str(node))]))
        proc = subprocess.run(common + ['client', str(clients), str(payload), str(WARMUP)],
                              input=''.join(f'{op} {key}\n' for op, key in work),
                              capture_output=True, text=True, timeout=25)
        if proc.returncode:
            raise RuntimeError(proc.stderr or f'client exited {proc.returncode}')
    finally:
        stop_hosts(hosts)
    if any(host.returncode for host in hosts):
        raise RuntimeError('failed host or incomplete shutdown')

    return work, proc


def run_trial(binary, base, root, trial, groups, workload, clients, voters, payload):
    work, proc = execute(binary, base, root, groups, workload, clients, voters, payload)
    phases = {}
    totals = dict(fsync_count=0, fsync_us=0, core_us=0)
    for profile in sorted(root.glob('*.profile')):
        header, *rows = profile.read_text().splitlines()
        for key, value in zip(totals, map(int, header.split()), strict=True):
            totals[key] += value
        for line in rows:
            seq, leader, replication, commit = map(int, line.split())
            if seq in phases or replication < 0 or commit < replication:
                raise RuntimeError('ambiguous or invalid leader timings')
            phases[seq] = (replication, commit, leader)
    duration, *lines = proc.stdout.splitlines()
    samples = []
    for seq, line in enumerate(lines, WARMUP+1):
        op, key = work[seq-1]
        group = 1 if groups == 1 or key < 'm' else 2
        ok, us = map(int, line.split())
        samples.append([seq, group, op, ok, us, *phases.get(seq, (None, None, None))])
    if len(samples) != len(work)-WARMUP or len(list(root.glob('*.profile'))) != voters:
        raise RuntimeError('incomplete trial')
    size = sum(f.stat().st_size for f in root.glob('*/*') if f.is_file())
    return dict(trial=trial, groups=groups, workload=workload, clients=clients, voters=voters,
                payload=payload, warmup=WARMUP, base=base, wal_bytes=size, samples=samples,
                **summarize(samples, int(duration), groups), **totals)


def emit(row):
    print('ER07', json.dumps(row, separators=(',', ':')), flush=True)


def main():
    def interrupted(signum, frame):
        raise SystemExit(128 + signum)
    signal.signal(signal.SIGTERM, interrupted)
    parser = argparse.ArgumentParser()
    parser.add_argument('binary')
    parser.add_argument('--voters', type=int, choices=[3, 5], default=3)
    parser.add_argument('--payload', type=int, default=32)
    parser.add_argument('--base', type=int, default=18500)
    args = parser.parse_args()
    if not 1 <= args.payload <= 128 or not 1024 <= args.base <= 65536 - 240:
        parser.error('payload must be 1..128 and base must leave 240 unprivileged ports')
    emit(dict(environment=platform.platform(), python=platform.python_version(),
              revision=subprocess.check_output(['git', 'rev-parse', 'HEAD'], text=True).strip(),
              cpu_count=os.cpu_count(), temp=tempfile.gettempdir(), seed=707))
    failed = False
    base = args.base
    for trial in range(1, 4):
        for workload in ('uniform', 'hot'):
            for clients in (1, 4):
                for groups in ((1, 2) if trial % 2 else (2, 1)):
                    with tempfile.TemporaryDirectory(prefix='er07-') as tmp:
                        row = run_trial(args.binary, base, Path(tmp), trial, groups, workload,
                                        clients, args.voters, args.payload)
                        emit(row)
                        failed |= bool(row['errors'] or not row['fsync_count'] or not row['wal_bytes']
                                       or any(s[5] is None for s in row['samples']))
                        base += 10
    if failed:
        raise SystemExit('client errors or missing phase/storage data')


if __name__ == '__main__':
    main()
