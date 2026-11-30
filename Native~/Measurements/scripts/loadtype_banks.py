"""Are the banks Unity stores for one source under the three Load Types the same bytes?

    python3 -I loadtype_banks.py <dir of banks written by 'una_bundle_probe extract'>

Compares <x>_cim.fsb, <x>_dol.fsb and <x>_str.fsb (Compressed In Memory, Decompress On Load,
Streaming) for every <x> that has all three.
"""
import os
import sys

d = sys.argv[1]
names = sorted(f[:-8] for f in os.listdir(d) if f.endswith('_cim.fsb'))
for n in names:
    banks = []
    for kind in ('cim', 'dol', 'str'):
        p = os.path.join(d, '%s_%s.fsb' % (n, kind))
        banks.append(open(p, 'rb').read() if os.path.exists(p) else None)
    if None in banks:
        continue
    a = banks[0]
    same_size = all(len(b) == len(a) for b in banks)
    diff = sorted({i for b in banks[1:] for i in range(min(len(a), len(b))) if a[i] != b[i]})
    # FSB5 header: 60 bytes; sizes of the sample headers and the name table at offsets 12 and 16
    data_at = 60 + int.from_bytes(a[12:16], 'little') + int.from_bytes(a[16:20], 'little')
    payload_equal = all(b[data_at:] == a[data_at:] for b in banks)
    print('%s bytes=%d same_size=%s differing_offsets=%s audio_data_equal=%s'
          % (n.split('__')[-1], len(a), same_size, diff if len(diff) <= 16 else '%d bytes' % len(diff), payload_equal))
