#!/usr/bin/env python3
"""Render allocator benchmark measurements; interpretation belongs in the experiment note."""
import json
import pathlib
import sys

folder = pathlib.Path(sys.argv[1])
summary = json.loads((folder/'summary.json').read_text())
index = {(r['case'], r['allocator']): r['metrics'] for r in summary}
allocators = list(dict.fromkeys(r['allocator'] for r in summary))
metadata = json.loads((folder/'metadata.json').read_text())
rows = [json.loads(line) for line in (folder/'raw.jsonl').read_text().splitlines()]
print(f"数据：{metadata['dat_bytes']:,} 字节，SHA-256 `{metadata['dat_sha256']}`。")
print(f"{metadata['rounds']} 轮，{len(rows)} 个独立进程，累计 {sum(r['threads']*r['iterations'] for r in rows):,} 次计时查询。")
print()
print('| 场景 / 指标（中位数） | ' + ' | '.join(allocators) + ' |')
print('|---|' + '---:|'*len(allocators))
for case, metric, divisor, title in [
    ('load','load_ms',1,'完整加载 ms，越低越好'),
    ('load','rss_loaded_kib',1024,'加载后 RSS MiB'),
    ('load','peak_kib',1024,'加载进程峰值 RSS MiB'),
    ('reload','reload_ms',1,'重载平均 ms，越低越好'),
    ('reload','peak_kib',1024,'重载进程峰值 RSS MiB'),
    ('reload','rss_reloaded_kib',1024,'三次重载后 RSS MiB'),
    ('reload','rss_closed_kib',1024,'重载并 close 后 RSS MiB'),
    ('all-1','qps',1,'全部类型，1 线程 QPS'),
    ('all-4','qps',1,'全部类型，4 线程 QPS'),
    ('domain-1','qps',1,'仅后缀，1 线程 QPS'),
    ('domain-4','qps',1,'仅后缀，4 线程 QPS'),
    ('tag-1','qps',1,'指定分类/属性，1 线程 QPS'),
    ('tag-4','qps',1,'指定分类/属性，4 线程 QPS'),
]:
    print('| '+title+' | '+' | '.join(f"{index[case,a][metric]['median']/divisor:,.2f}" for a in allocators)+' |')
print('\n查询尾延迟：每格为 P50 / P95 / P99，单位 μs，各指标分别取五轮中位数。\n')
print('| 场景 | ' + ' | '.join(allocators)+' |')
print('|---|'+'---:|'*len(allocators))
for case in ('all-1','all-4','domain-1','domain-4','tag-1','tag-4'):
    print('| '+case+' | '+' | '.join(' / '.join(f"{index[case,a][m]['median']:.2f}" for m in ('p50_us','p95_us','p99_us')) for a in allocators)+' |')
print('\nQPS 的最小值—最大值；用于观察云端噪声，不是置信区间。\n')
print('| 场景 | '+' | '.join(allocators)+' |')
print('|---|'+'---:|'*len(allocators))
for case in ('all-1','all-4','domain-1','domain-4','tag-1','tag-4'):
    print('| '+case+' | '+' | '.join(f"{index[case,a]['qps']['min']:,.0f}—{index[case,a]['qps']['max']:,.0f}" for a in allocators)+' |')
print('\nCPU 配额：`'+metadata['cpu_quota']+'`；选定 CPU：`'+str(metadata['cpus'])+'`。')
for allocator in allocators:
    group = [r for r in rows if r['allocator'] == allocator]
    print(f"{allocator}: cgroup 节流总计 {sum(r['cpu_delta'].get('throttled_usec',0) for r in group)/1e6:.3f}s，事件 {sum(r['cpu_delta'].get('nr_throttled',0) for r in group)}。这是整个 cgroup 的计数，不是单个请求耗时。")
