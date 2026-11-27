"""Is a bundle's internal file name CAB-<MD4 of the bundle's name>?

    python3 -I cab_names.py <una_bundle_probe> <bundle file>...

The bundle name is taken to be the file name (what BuildPipeline.BuildAssetBundles writes).
Prints, per bundle, the name the rule predicts and the name its clips' resources carry.
"""
import os
import struct
import subprocess
import sys


def md4(data):
    def lrot(x, n):
        return ((x << n) | (x >> (32 - n))) & 0xffffffff
    msg = data + b'\x80' + b'\x00' * ((55 - len(data)) % 64) + struct.pack('<Q', len(data) * 8)
    h = [0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476]
    for off in range(0, len(msg), 64):
        x = struct.unpack('<16I', msg[off:off + 64])
        a, b, c, d = h
        for i in range(16):
            a, b, c, d = d, lrot((a + ((b & c) | (~b & d)) + x[i]) & 0xffffffff, [3, 7, 11, 19][i % 4]), b, c
        for i in range(16):
            k = (i % 4) * 4 + i // 4
            a, b, c, d = d, lrot((a + ((b & c) | (b & d) | (c & d)) + x[k] + 0x5a827999) & 0xffffffff, [3, 5, 9, 13][i % 4]), b, c
        for i in range(16):
            k = [0, 8, 4, 12, 2, 10, 6, 14, 1, 9, 5, 13, 3, 11, 7, 15][i]
            a, b, c, d = d, lrot((a + (b ^ c ^ d) + x[k] + 0x6ed9eba1) & 0xffffffff, [3, 9, 11, 15][i % 4]), b, c
        h = [(p + q) & 0xffffffff for p, q in zip(h, (a, b, c, d))]
    return struct.pack('<4I', *h).hex()


assert md4(b'abc') == 'a448017aaf21d8525fc10ae87aa6729d'
probe = sys.argv[1]
for path in sys.argv[2:]:
    name = os.path.basename(path)
    expect = 'CAB-' + md4(name.encode())
    out = subprocess.run([probe, 'list', path], capture_output=True, text=True).stdout
    found = sorted({line.split('resource=')[1].strip().split('/')[1] for line in out.splitlines() if 'resource=archive:/' in line})
    print('bundle=%s predicted=%s found=%s match=%s' % (name, expect, ','.join(found), found == [expect]))
