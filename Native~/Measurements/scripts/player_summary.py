"""Medians of the Unity player benchmark (unity/BundleBench.cs).

    python3 -I player_summary.py <unity_player_bench.txt>
"""
import collections
import statistics
import sys

groups = collections.OrderedDict()
for line in open(sys.argv[1]):
    if not line.startswith('way='):
        continue
    d = dict(p.split('=', 1) for p in line.split() if '=' in p)
    groups.setdefault((d['clip'], d['way'], d['mode']), []).append(d)
for (clip, way, mode), rows in groups.items():
    med = lambda k: statistics.median(float(r[k]) for r in rows)
    print('clip=%s way=%s mode=%s runs=%d block_ms=%.3f ready_ms=%.3f loaded_ms=%.3f gc_bytes=%d gc_bytes_max=%d mem_bytes=%d'
          % (clip, way, mode, len(rows), med('block_ms'), med('ready_ms'), med('loaded_ms'), med('gc_bytes'),
             max(int(r['gc_bytes']) for r in rows), med('mem_bytes')))
