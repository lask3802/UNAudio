#!/usr/bin/env python3
"""Writes every Vorbis setup header UNAudio carries for FSB5 banks (Native~/ThirdParty/
fsb_vorbis_setups.inc, 161 of them) as a header-only Ogg Vorbis stream, once for each channel
count from 1 to 8: a setup names channels in its mappings, so it opens only with the counts it
was made for. Used by vorbis_setup_sizes.sh.

    python3 -I fsb_setups_to_ogg.py <repo> <out dir>
"""
import lzma
import os
import re
import struct
import sys

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.join(sys.argv[1], 'Native~', 'Tools'))
from gen_ogg_setup_fixtures import COMMENT, page  # noqa: E402

text = open(os.path.join(sys.argv[1], 'Native~', 'ThirdParty', 'fsb_vorbis_setups.inc')).read()
body = text[text.index('kFsbVorbisSetupsLzma['):]
packed = bytes(int(x) for x in re.findall(r'\d+', body[body.index('{') + 1:body.index('}')]))
props, dict_size, unpacked = packed[0], struct.unpack('<I', packed[1:5])[0], struct.unpack('<I', packed[5:9])[0]
decoder = lzma.LZMADecompressor(format=lzma.FORMAT_RAW, filters=[{
    'id': lzma.FILTER_LZMA1, 'dict_size': dict_size, 'lc': props % 9, 'lp': (props // 9) % 5, 'pb': props // 45}])
blob = decoder.decompress(packed[9:], max_length=unpacked)
assert len(blob) == unpacked
count = struct.unpack('<I', blob[:4])[0]
os.makedirs(sys.argv[2], exist_ok=True)
written = 0
for i in range(count):
    setup_id, offset, size = struct.unpack('<III', blob[4 + 12 * i:16 + 12 * i])
    setup = blob[4 + 12 * count + offset:4 + 12 * count + offset + size]
    assert setup[:7] == b'\x05vorbis'
    for channels in range(1, 9):
        ident = b'\x01vorbis' + struct.pack('<IBIiiiBB', 0, channels, 44100, 0, 0, 0, 0xB8, 1)
        with open(os.path.join(sys.argv[2], 'setup_%08x_%dch.ogg' % (setup_id, channels)), 'wb') as f:
            f.write(page([ident], 0, 2) + page([COMMENT], 1, 0) + page([setup], 2, 0))
        written += 1
print('setups=%d files=%d' % (count, written))
