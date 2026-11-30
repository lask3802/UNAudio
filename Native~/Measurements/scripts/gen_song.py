
import numpy as np, wave, sys
sr = 44100; secs = float(sys.argv[2]); n = int(sr * secs)
rng = np.random.default_rng(42)
t = np.arange(n) / sr
out = np.zeros((n, 2))
bpm = 150.0; beat = 60.0 / bpm
# chords: stacked detuned saw-ish partials, changing every 2 beats
roots = [220.0, 174.61, 261.63, 196.0]
for ch in range(2):
    sig = np.zeros(n)
    for k, root in enumerate(roots):
        seg = ((t // (2 * beat)).astype(int) % len(roots)) == k
        for mult, amp in [(1, 0.20), (1.26, 0.14), (1.5, 0.14), (2, 0.08), (3, 0.05), (4.01, 0.03)]:
            f = root * mult * (1 + 0.002 * ch)
            sig += seg * amp * np.sin(2 * np.pi * f * t + 0.3 * np.sin(2 * np.pi * 5 * t))
    # hi-hat / snare: noise bursts on beats
    env = np.exp(-((t % (beat / 2)) * 40.0))
    sig += 0.12 * env * rng.standard_normal(n)
    kick = np.exp(-((t % beat) * 18.0)) * np.sin(2 * np.pi * 55 * (t % beat) * (1 + 3 * np.exp(-(t % beat) * 30)))
    sig += 0.35 * kick
    out[:, ch] = sig
out[int(0.01 * sr), :] = 0.95  # onset marker
out /= max(1.0, np.abs(out).max() / 0.95)
pcm = np.round(out * 32767).astype('<i2')
with wave.open(sys.argv[1], 'wb') as w:
    w.setnchannels(2); w.setsampwidth(2); w.setframerate(sr); w.writeframes(pcm.tobytes())
print('song', n, 'frames')
