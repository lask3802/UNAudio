
import sys, zlib, lzma, struct
sys.path.insert(0, sys.argv[1])
from fsb5 import vorbis_headers as v
keys = sorted(v.lookup)
bad = [k for k in keys if zlib.crc32(v.lookup[k]) & 0xffffffff != k]
print('entries', len(keys), 'crc_mismatch', len(bad))
index = b''; data = b''
for k in keys:
    b = v.lookup[k]
    assert b[:7] == b'\x05vorbis'
    index += struct.pack('<III', k, len(data), len(b)); data += b
blob = struct.pack('<I', len(keys)) + index + data
filters = [{'id': lzma.FILTER_LZMA1, 'preset': 9 | lzma.PRESET_EXTREME, 'dict_size': 1 << 20, 'lc': 3, 'lp': 0, 'pb': 2}]
comp = lzma.compress(blob, format=lzma.FORMAT_RAW, filters=filters)
# our own framing: props byte, dict size, uncompressed size, then the raw LZMA1 stream
props = (2 * 5 + 0) * 9 + 3
packed = bytes([props]) + struct.pack('<I', 1 << 20) + struct.pack('<I', len(blob)) + comp
print('raw', len(blob), 'packed', len(packed), 'crc32 raw', hex(zlib.crc32(blob)))
out = []
out.append('// FMOD FSB5 Vorbis setup headers (161 codebook sets), LZMA1-compressed.')
out.append('// Source: python-fsb5 (https://github.com/HearthSim/python-fsb5, MIT, fsb5/vorbis_headers.py).')
out.append('// Layout once unpacked: u32 count, count x { u32 crc32 (= FSB5 setup id), u32 offset, u32 size }, data.')
out.append('// Framing: props byte, u32 dictionary size, u32 unpacked size, raw LZMA1 stream.')
out.append('// Generated; see Native~/Tools/gen_fsb_vorbis_setups.py.')
out.append('static const unsigned int kFsbVorbisSetupsUnpackedCrc = 0x%08xu;' % zlib.crc32(blob))
out.append('static const unsigned char kFsbVorbisSetupsLzma[%d] = {' % len(packed))
for i in range(0, len(packed), 24):
    out.append(','.join(str(x) for x in packed[i:i+24]) + ',')
out.append('};')
open(sys.argv[2], 'w').write('\n'.join(out) + '\n')
