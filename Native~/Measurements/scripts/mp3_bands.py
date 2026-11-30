"""Energy per frequency band of one MP3 clip as decoded by UNAudio, by Unity and by ffmpeg.

    python3 mp3_bands.py <ours.f32> <unity GetData.f32> <rate> <clip's .fsb bank> <scratch .mp3>

Shows where Unity's MP3 decoder stops. Needs numpy and ffmpeg.
"""
import struct
import subprocess
import sys

import numpy as np

ours = np.fromfile(sys.argv[1], dtype='<f4')
ref = np.fromfile(sys.argv[2], dtype='<f4')
rate = int(sys.argv[3])
fsb = open(sys.argv[4], 'rb').read()
hs, nt, ds = struct.unpack_from('<III', fsb, 12)
open(sys.argv[5], 'wb').write(fsb[60 + hs + nt:])
ff = np.frombuffer(subprocess.run(['ffmpeg', '-v', 'error', '-f', 'mp3', '-i', sys.argv[5], '-f', 'f32le', '-'],
                                  capture_output=True).stdout, dtype='<f4')
n = min(len(ours), len(ref))
edges = [0, 4000, 8000, 12000, 16000, 18000, 20000, 22000, 24000]


def band(x):
    spectrum = np.abs(np.fft.rfft(x[:n] * np.hanning(n))) ** 2
    f = np.fft.rfftfreq(n, 1 / rate)
    return [round(10 * np.log10(spectrum[(f >= a) & (f < b)].sum() + 1e-30), 1) for a, b in zip(edges[:-1], edges[1:])]


print('band edges (Hz)', edges, '; energy in dB')
print('unaudio       ', band(ours))
print('unity         ', band(ref))
print('ffmpeg        ', band(np.concatenate([ff, np.zeros(max(0, n - len(ff)), dtype='<f4')])))
print('unaudio-unity ', band(ours[:n] - ref[:n]))
print('frames (samples): unaudio', len(ours), 'unity', len(ref), 'ffmpeg', len(ff))
