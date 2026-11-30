"""Totals of a sweep_bundles.sh run; prints no file names.

    python3 -I summarize_sweep.py <sweep.tsv> [<root the paths are relative to>]

With the root given, the Unity version in each opened archive's header is counted too.
"""
import collections
import sys

rows = [line.rstrip('\n').split('\t') for line in open(sys.argv[1])]
root = sys.argv[2] if len(sys.argv) > 2 else None


def fields(row):
    return {p.split('=')[0]: int(p.split('=')[1]) for p in row[1:]}


opened = [r for r in rows if r[1] == 'open=0']
# A file that did not open: was it a UnityFS archive at all?
refused = collections.Counter((r[1].replace('open=', 'una_result '), 'a UnityFS archive' if 'unityfs=1' in r else 'not a UnityFS archive')
                              for r in rows if r[1] != 'open=0')
keys = ('clips', 'outside', 'read_ok', 'decoded', 'length_ok', 'cab_named', 'vorbis', 'pcm', 'adpcm', 'mpeg')
total = collections.Counter()
use = []
versions = collections.Counter()
with_clips = 0
for r in opened:
    d = fields(r)
    for k in keys:
        total[k] += d[k]
    use.append((d['open_cost'] / d['budget'], d))
    if d['clips']:
        with_clips += 1
        if root:
            head = open(root + '/' + r[0], 'rb').read(64)
            if head[:8] == b'UnityFS\x00':
                names = head[12:].split(b'\x00')
                versions['UnityFS %d, Unity %s' % (int.from_bytes(head[8:12], 'big'), names[1].decode('ascii', 'replace'))] += 1
            else:
                versions['not an archive'] += 1
use.sort(key=lambda u: u[0], reverse=True)
print('files=%d opened=%d opened_with_clips=%d' % (len(rows), len(opened), with_clips))
for (result, kind), v in sorted(refused.items()):
    print('not_opened: %s, %s x%d' % (result, kind, v))
print(' '.join('%s=%d' % (k, total[k]) for k in keys))
worst = use[0][1]
print('open_cost/budget: max=%.4f (file_bytes=%d budget=%d open_cost=%d) p99=%.4f median=%.4f'
      % (use[0][0], worst['file_bytes'], worst['budget'], worst['open_cost'], use[len(use) // 100][0], use[len(use) // 2][0]))
for k, v in sorted(versions.items()):
    print('archives_with_clips: %s x%d' % (k, v))
