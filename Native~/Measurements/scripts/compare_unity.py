"""UNAudio's decode of every clip of a bundle against what Unity decoded from the same clip.

    python3 compare_unity.py <una_bundle_probe> <bundle> <ref dir> <scratch dir>

<ref dir> holds Unity's AudioClip.GetData of each clip as interleaved float32,
<bundle file name>__<clip name>.f32, written by unity/FixtureBuilder.cs (Dump). One line per
clip, then the worst case per codec. Needs numpy.
"""
import json
import os
import re
import subprocess
import sys

import numpy as np

probe, bundle, refdir, tmp = sys.argv[1:5]
os.makedirs(tmp, exist_ok=True)
prefix = os.path.basename(bundle)
subprocess.run([probe, 'extract', bundle, tmp, prefix], check=True, capture_output=True)
CODEC = {15: 'vorbis', 2: 'pcm', 7: 'adpcm', 11: 'mpeg'}


def lag_of(a, b, maxlag=3000):
    """L such that a[n] ~ b[n - L]: mono mixdown, FFT cross-correlation."""
    n = min(len(a), len(b))
    x = a[:n].mean(axis=1)
    y = b[:n].mean(axis=1)
    size = 1 << int(np.ceil(np.log2(2 * n)))
    c = np.fft.irfft(np.fft.rfft(x, size) * np.conj(np.fft.rfft(y, size)), size)
    lags = np.concatenate([np.arange(0, maxlag + 1), np.arange(-maxlag, 0)])
    vals = np.concatenate([c[:maxlag + 1], c[-maxlag:]])
    return int(lags[np.argmax(vals)])


worst = {}
for f in sorted(os.listdir(tmp)):
    if not f.startswith(prefix + '__') or not f.endswith('.fsb'):
        continue
    name = f[len(prefix) + 2:-4]
    out = os.path.join(tmp, f[:-4] + '.f32')
    r = subprocess.run([probe, 'fsb', os.path.join(tmp, f), out], capture_output=True, text=True)
    m = dict(re.findall(r'(\w+)=([\d.\-]+)', r.stdout))
    row = {'clip': name, 'rc': r.returncode}
    refp = os.path.join(refdir, prefix + '__' + name + '.f32')
    if r.returncode != 0 or not os.path.exists(refp):
        row['note'] = 'decode failed' if r.returncode else 'no reference'
        print(json.dumps(row))
        continue
    ch = int(m['ch'])
    codec = CODEC.get(int(m['codec']), m['codec'])
    ours = np.fromfile(out, dtype='<f4').reshape(-1, ch)
    ref = np.fromfile(refp, dtype='<f4').reshape(-1, ch)
    n = min(len(ours), len(ref))
    d = ours[:n] - ref[:n]
    rms = float(np.sqrt((d ** 2).mean()))
    sig = float(np.sqrt((ref[:n] ** 2).mean()))
    row.update(codec=codec, ch=ch, rate=int(m['rate']), frames=len(ours), unity_frames=len(ref), lag=lag_of(ours, ref),
               max_err=float(np.abs(d).max()), snr_db=round(20 * np.log10(sig / max(rms, 1e-12)), 1),
               int16_equal=bool(np.array_equal(np.round(ours[:n] * 32768).astype(np.int32), np.round(ref[:n] * 32768).astype(np.int32))),
               unity_is_int16=bool(np.array_equal(ref * 32768, np.round(ref * 32768))))
    if ch > 2:  # which of our channels is each of Unity's
        row['unity_ch_to_ours'] = [int(np.argmin([float(np.abs(ours[:n, k] - ref[:n, c]).mean()) for k in range(ch)])) for c in range(ch)]
    print(json.dumps(row))
    w = worst.setdefault(codec, {'clips': 0, 'frames_equal': True, 'max_abs_lag': 0, 'max_err': 0.0, 'min_snr_db': 999.0, 'int16_equal': True})
    w['clips'] += 1
    w['frames_equal'] &= len(ours) == len(ref)
    w['max_abs_lag'] = max(w['max_abs_lag'], abs(row['lag']))
    w['max_err'] = max(w['max_err'], row['max_err'])
    w['min_snr_db'] = min(w['min_snr_db'], row['snr_db'])
    w['int16_equal'] &= row['int16_equal']
for codec, w in sorted(worst.items()):
    print('summary bundle=%s codec=%s clips=%d frames_equal=%s max_abs_lag=%d max_err=%.3e min_snr_db=%.1f int16_equal=%s'
          % (prefix, codec, w['clips'], w['frames_equal'], w['max_abs_lag'], w['max_err'], w['min_snr_db'], w['int16_equal']))
