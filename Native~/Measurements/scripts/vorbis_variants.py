"""Decodes every clip of the Vorbis sweep bundle (sample rates x channels x quality) and checks
each against the source signal Unity encoded it from.

    python3 vorbis_variants.py <una_bundle_probe> <sweep bundle> <dir of source .wav> <scratch dir>

The clips are named sw_<source>_<requested rate>_<quality>; Unity resamples to its own set of
rates, which is what the summary is grouped by. Needs numpy and scipy.
"""
import json
import os
import re
import subprocess
import sys
import wave
from math import gcd

import numpy as np
from scipy.signal import resample_poly

probe, bundle, srcdir, tmp = sys.argv[1:5]
os.makedirs(tmp, exist_ok=True)


def load_wav(path):
    with wave.open(path, 'rb') as w:
        ch, sr, n = w.getnchannels(), w.getframerate(), w.getnframes()
        x = np.frombuffer(w.readframes(n), dtype='<i2').reshape(-1, ch).astype(np.float64) / 32768.0
    return x, sr


cache = {}


def reference(src, rate):
    if (src, rate) not in cache:
        x, sr = load_wav(os.path.join(srcdir, src + '.wav'))
        g = gcd(rate, sr)
        cache[(src, rate)] = resample_poly(x[:, 0], rate // g, sr // g) if rate != sr else x[:, 0]
    return cache[(src, rate)]


listing = subprocess.run([probe, 'list', bundle], capture_output=True, text=True).stdout.strip().split('\n')
bad = []
by_rate = {}
requested = {}
channels = set()
decoded = 0
for line in listing:
    cols = line.split('\t')
    name = cols[1]
    out = os.path.join(tmp, name + '.f32')
    r = subprocess.run([probe, 'decode', bundle, name, out, 'software', '1'], capture_output=True, text=True)
    m = dict(re.findall(r'(\w+)=([\w.\-]+)', r.stdout))
    if r.returncode != 0 or 'frames' not in m:
        bad.append((name, 'decode failed'))
        continue
    ch, rate, frames = int(m['ch']), int(m['rate']), int(m['frames'])
    x = np.fromfile(out, dtype='<f4').reshape(-1, ch)
    os.remove(out)
    decoded += 1
    channels.add(ch)
    declared = round(float(cols[7].rstrip('s')) * rate)
    if len(x) != frames or abs(frames - declared) > 1:
        bad.append((name, 'frames', frames, len(x), declared))
        continue
    parts = name.split('_')
    if len(parts) >= 3 and parts[2].isdigit():
        requested.setdefault(int(parts[2]), set()).add(rate)
    ref = reference(parts[1], rate)
    k = min(len(ref), frames)
    a = x[:k, 0].astype(np.float64)
    b = ref[:k]
    size = 1 << int(np.ceil(np.log2(2 * k)))
    c = np.fft.irfft(np.fft.rfft(a, size) * np.conj(np.fft.rfft(b, size)), size)
    maxlag = 400
    lags = np.concatenate([np.arange(0, maxlag + 1), np.arange(-maxlag, 0)])
    vals = np.concatenate([c[:maxlag + 1], c[-maxlag:]])
    lag = int(lags[np.argmax(vals)])
    corr = float(vals.max() / (np.linalg.norm(a) * np.linalg.norm(b) + 1e-12))
    d = by_rate.setdefault(rate, {'clips': 0, 'max_abs_lag': 0, 'min_corr': 1.0})
    d['clips'] += 1
    d['max_abs_lag'] = max(d['max_abs_lag'], abs(lag))
    d['min_corr'] = round(min(d['min_corr'], corr), 3)
    if abs(lag) > 3 or corr < 0.5:
        bad.append((name, 'alignment', lag, round(corr, 3)))
print('clips=%d decoded=%d bad=%d channel_counts=%s' % (len(listing), decoded, len(bad), sorted(channels)))
for rate in sorted(by_rate):
    print('stored_rate=%d %s' % (rate, json.dumps(by_rate[rate])))
for rate in sorted(requested):
    print('requested_rate=%d stored_as=%s' % (rate, sorted(requested[rate])))
for b in bad[:20]:
    print('bad', b)
