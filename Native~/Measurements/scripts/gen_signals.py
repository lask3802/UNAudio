
import numpy as np, wave, sys, os
out = sys.argv[1]
def chirp(n, sr, f0, f1):
    t = np.arange(n) / sr
    k = (f1 - f0) / (n / sr)
    return np.sin(2*np.pi*(f0*t + 0.5*k*t*t))
def sig(sr, secs, ch, seed):
    n = int(round(sr*secs))
    rng = np.random.default_rng(seed)
    x = np.zeros((n, ch))
    for c in range(ch):
        a = int(0.1*n); b = int(0.9*n)
        f0, f1 = (100, min(10000, sr*0.4)) if c % 2 == 0 else (min(10000, sr*0.4), 100)
        env = np.hanning(b-a)
        x[a:b, c] = 0.3 * chirp(b-a, sr, f0*(1+0.1*c), f1) * env
        x[:, c] += 0.02 * rng.standard_normal(n)
        imp = int(0.05*n) + 37*c          # impulse at a known sample, different per channel
        x[imp, c] = 0.9 if c % 2 == 0 else -0.9
    return x
def save(name, sr, secs, ch, seed):
    x = sig(sr, secs, ch, seed)
    pcm = np.clip(np.round(x*32767), -32768, 32767).astype('<i2')
    with wave.open(os.path.join(out, name + '.wav'), 'wb') as w:
        w.setnchannels(ch); w.setsampwidth(2); w.setframerate(sr); w.writeframes(pcm.tobytes())
    print(name, sr, ch, len(pcm), 'impulses', [int(0.05*len(pcm)) + 37*c for c in range(ch)])
save('a44s', 44100, 2.0, 2, 1)     # main: stereo 2 s
save('b48m', 48000, 1.0, 1, 2)     # main: mono 1 s
save('m22m', 22050, 0.25, 1, 3)    # mini (repo fixture)
save('m44s', 44100, 0.25, 2, 4)    # mini (repo fixture)
save('x6', 24000, 0.1, 6, 8)       # mini 5.1 (repo fixture)
save('s48s', 48000, 0.5, 2, 5)     # sweep source
save('s48m', 48000, 0.5, 1, 6)     # sweep source mono
save('c48x6', 48000, 0.5, 6, 7)    # 5.1
for i, r in enumerate([12000, 16000, 24000, 32000, 37800]):
    save('r%d' % r, r, 0.5, 2, 10 + i)
