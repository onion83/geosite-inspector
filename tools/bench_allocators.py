#!/usr/bin/env python3
"""Randomized, whole-process allocator comparison; never changes library defaults."""
import argparse
import datetime
import hashlib
import json
import os
import pathlib
import platform
import random
import statistics
import subprocess
import time

ROOT = pathlib.Path(__file__).resolve().parents[1]

def varint(data, pos):
    number = shift = 0
    while True:
        byte = data[pos]
        pos += 1
        number |= (byte & 127) << shift
        if byte < 128:
            return number, pos
        shift += 7

def fields(data):
    pos = 0
    while pos < len(data):
        key, pos = varint(data, pos)
        wire = key & 7
        if wire == 0:
            value, pos = varint(data, pos)
        elif wire == 2:
            length, pos = varint(data, pos)
            value = data[pos:pos+length]
            pos += length
        elif wire in (1, 5):
            pos += {1: 8, 5: 4}[wire]
            continue
        else:
            raise ValueError('unsupported protobuf wire type')
        yield key >> 3, value

def corpus(dat, output, rng):
    candidates = []
    for field, group in fields(dat):
        if field != 1:
            continue
        entries = list(fields(group))
        tag = next(v.decode().lower() for k, v in entries if k == 1)
        for k, value in entries:
            if k != 2:
                continue
            r = list(fields(value))
            kind = next((v for k, v in r if k == 1), 0)
            if kind not in (2, 3):
                continue
            name = next(v.decode().lower().removesuffix('.') for k, v in r if k == 2)
            if len(name) > 220:
                continue
            attrs = [next(v.decode() for k, v in fields(a) if k == 1) for k, a in r if k == 3]
            candidates.append((name, tag, attrs))
    if len(candidates) < 256:
        raise ValueError('representative database with at least 256 rules required')
    chosen = rng.sample(candidates, 256)
    all_queries = [(name, '') for name, _, _ in chosen]
    all_queries += [('sub.' + name, '') for name, _, _ in chosen[:128]]
    all_queries += [(f'absent-{i:04d}.allocator-benchmark.invalid', '') for i in range(128)]
    tags = [(name, tag + ('@' + rng.choice(attrs) if attrs else '')) for name, tag, attrs in chosen]
    tags += [('sub.' + name, tag) for name, tag, _ in chosen[:128]]
    tags += [(f'absent-{i:04d}.allocator-benchmark.invalid', chosen[i][1]) for i in range(128)]
    for name, rows in [('all', all_queries), ('tags', tags)]:
        rng.shuffle(rows)
        (output / f'{name}.tsv').write_text(''.join(f'{q}\t{t}\n' for q, t in rows))

def cpu_stat():
    path = pathlib.Path('/sys/fs/cgroup/cpu.stat')
    return {k: int(v) for k, v in (line.split() for line in path.read_text().splitlines())} if path.exists() else {}

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--dat', type=pathlib.Path, required=True)
    parser.add_argument('--jemalloc', type=pathlib.Path, required=True)
    parser.add_argument('--mimalloc', type=pathlib.Path)
    parser.add_argument('--rounds', type=int, default=5)
    parser.add_argument('--output', type=pathlib.Path, default=ROOT/'build/allocator-benchmark')
    args = parser.parse_args()
    if args.rounds < 3:
        parser.error('at least 3 rounds required')
    output = args.output.resolve()
    output.mkdir(parents=True, exist_ok=True)
    dat = args.dat.resolve()
    data = dat.read_bytes()
    corpus(data, output, random.Random(20261223))
    del data
    allocators = {'glibc': None, 'jemalloc': str(args.jemalloc.resolve())}
    if args.mimalloc:
        allocators['mimalloc'] = str(args.mimalloc.resolve())
    for path in allocators.values():
        if path and not pathlib.Path(path).is_file():
            parser.error(f'missing allocator library: {path}')
    available = sorted(os.sched_getaffinity(0))
    if len(available) < 4:
        parser.error('4 allowed CPUs required for the concurrent cases')
    cpus = available[:4]
    # name, corpus, type, threads, requests per worker, synchronous reload count
    cases = [
        ('load', 'all', 4, 1, 0, 0),
        ('all-1', 'all', 4, 1, 20000, 0),
        ('all-4', 'all', 4, 4, 20000, 0),
        ('domain-1', 'all', 2, 1, 50000, 0),
        ('domain-4', 'all', 2, 4, 50000, 0),
        ('tag-1', 'tags', 4, 1, 30000, 0),
        ('tag-4', 'tags', 4, 4, 30000, 0),
        ('reload', 'all', 4, 1, 0, 3),
    ]
    hashes = {str(p.relative_to(ROOT)): hashlib.sha256(p.read_bytes()).hexdigest() for p in [ROOT/'src/geosite.c', ROOT/'build/libgeosite.so', ROOT/'tests/bench_allocators.c']}
    hashes.update({path: hashlib.sha256(pathlib.Path(path).read_bytes()).hexdigest() for path in allocators.values() if path})
    metadata = {'started_utc': datetime.datetime.now(datetime.timezone.utc).isoformat(), 'platform': platform.platform(),
                'libc': platform.libc_ver(), 'cpus': cpus, 'cpu_quota': pathlib.Path('/sys/fs/cgroup/cpu.max').read_text().strip(),
                'dat': str(dat), 'dat_bytes': dat.stat().st_size, 'dat_sha256': hashlib.sha256(dat.read_bytes()).hexdigest(),
                'rounds': args.rounds, 'allocators': allocators, 'hashes': hashes, 'cases': cases,
                'method': 'warm file cache; 512-query corpus; 512 warmup queries/worker; acquire/search/release per request; no purge or allocator tuning'}
    (output/'metadata.json').write_text(json.dumps(metadata, indent=2)+'\n')
    env = {k: v for k, v in os.environ.items() if k not in ('LD_PRELOAD', 'MALLOC_CONF', 'GLIBC_TUNABLES') and not k.startswith(('MIMALLOC_', 'MALLOC_'))}
    # Prime the OS file cache identically before all measurements.
    dat.read_bytes()
    rows = []
    signatures = {}
    rng = random.Random(20261224)
    start = time.monotonic()
    with (output/'raw.jsonl').open('w', buffering=1) as raw:
        for trial in range(args.rounds):
            jobs = [(a, c) for a in allocators for c in cases]
            rng.shuffle(jobs)
            for allocator, (name, corpus_name, kind, threads, iterations, reloads) in jobs:
                run_env = dict(env)
                path = allocators[allocator]
                if path:
                    run_env['LD_PRELOAD'] = path
                origin = pathlib.Path(path).name if path else 'libc.so.6'
                command = [str(ROOT/'build/bench-allocators'), str(dat), str(output/f'{corpus_name}.tsv'),
                           str(kind), str(threads), str(iterations), str(reloads), origin]
                affinity = cpus[:threads]
                before = cpu_stat()
                result = subprocess.run(command, env=run_env, check=True, text=True, capture_output=True,
                                        preexec_fn=lambda: os.sched_setaffinity(0, affinity), timeout=120)
                after = cpu_stat()
                row = json.loads(result.stdout)
                row.update(allocator=allocator, case=name, trial=trial, threads=threads, iterations=iterations,
                           cpu_delta={k: after[k]-before.get(k, 0) for k in after})
                identity = (row['signature'], row['checksum'], row['groups'], row['rules'], row['corpus_size'])
                if name in signatures and signatures[name] != identity:
                    raise RuntimeError(f'allocator result mismatch in {name}: {identity} != {signatures[name]}')
                signatures[name] = identity
                raw.write(json.dumps(row)+'\n')
                rows.append(row)
            print(f'round {trial+1}/{args.rounds} complete ({time.monotonic()-start:.1f}s)', flush=True)
    metrics = ['load_ms', 'rss_before_kib', 'rss_loaded_kib', 'rss_queried_kib', 'rss_reloaded_kib', 'rss_closed_kib',
               'peak_kib', 'wall_ms', 'qps', 'p50_us', 'p95_us', 'p99_us', 'reload_ms']
    summary = []
    for name, *_ in cases:
        for allocator in allocators:
            group = [row for row in rows if row['case'] == name and row['allocator'] == allocator]
            summary.append({'case': name, 'allocator': allocator, 'samples': len(group),
                            'metrics': {m: {'median': statistics.median(r[m] for r in group),
                                            'min': min(r[m] for r in group), 'max': max(r[m] for r in group)} for m in metrics}})
    (output/'summary.json').write_text(json.dumps(summary, indent=2)+'\n')
    print(f'Results: {output}', flush=True)

if __name__ == '__main__':
    main()
