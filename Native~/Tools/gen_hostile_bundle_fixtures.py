#!/usr/bin/env python3
"""Builds the LZMA archives Native~/Tests/test_bundle.cpp uses to check that the bundle reader
neither trusts declared sizes nor decodes an LZMA block more than once.

    python3 gen_hostile_bundle_fixtures.py <Native~/Tests/fixtures/bundles>

  hostile_lzma_clip_2gb.bin  a valid archive of a few hundred bytes whose only clip claims
                             1.9 GB of data that the LZMA stream does not contain
  lzma_spread_clips.bin      200 clips, each 70 KB apart from the next in the serialized file
                             (so each is a separate read), 14 MB unpacked, a few KB packed
"""
import lzma
import struct
import sys
import os


def clip_object(name, offset, size):
    src = b'archive:/CAB-x/CAB-x.resource'
    o = struct.pack('<I', len(name)) + name + b'\x00' * ((-len(name)) % 4)
    o += struct.pack('<IIIII', 1, 2, 44100, 16, 0x3F800000) + b'\x00' * 12
    o += struct.pack('<I', len(src)) + src + b'\x00' * ((-len(src)) % 4)
    o += struct.pack('<QQI', offset, size, 1)
    return o


def serialized(objects, gap):
    """Format 22, no type trees, one AudioClip type; `gap` zero bytes after every object."""
    data = b''
    rows = []
    for i, o in enumerate(objects):
        rows.append((i + 1, len(data), len(o)))
        data += o + b'\x00' * gap
        data += b'\x00' * ((-len(data)) % 8)
    body = b'6000.3.21f1\x00' + struct.pack('<I', 19) + b'\x00'
    body += struct.pack('<I', 1) + struct.pack('<i', 83) + b'\x00' + struct.pack('<h', -1) + b'\x00' * 16
    body += struct.pack('<I', len(rows))
    for path_id, start, size in rows:
        body += b'\x00' * ((-(48 + len(body))) % 4)
        body += struct.pack('<qQII', path_id, start, size, 0)
    data_offset = (48 + len(body) + 15) & ~15
    hdr = b'\x00' * 8 + struct.pack('>I', 22) + b'\x00' * 8
    hdr += struct.pack('>IQQQ', len(body), data_offset + len(data), data_offset, 0)
    f = hdr + body
    return f + b'\x00' * (data_offset - len(f)) + data


def archive(ser, resource_real, resource_claimed):
    """UnityFS, one LZMA block holding the serialized file and `resource_real`; the directory
    says the resource node is `resource_claimed` bytes long."""
    plain = ser + resource_real
    filters = [{'id': lzma.FILTER_LZMA1, 'preset': 6, 'dict_size': 1 << 19, 'lc': 3, 'lp': 0, 'pb': 2}]
    stream = bytes([(2 * 5 + 0) * 9 + 3]) + struct.pack('<I', 1 << 19) + lzma.compress(plain, format=lzma.FORMAT_RAW, filters=filters)
    unpacked = len(ser) + resource_claimed
    info = b'\x00' * 16 + struct.pack('>I', 1) + struct.pack('>IIH', unpacked, len(stream), 1)
    info += struct.pack('>I', 2) + struct.pack('>QQI', 0, len(ser), 4) + b'CAB-x\x00'
    info += struct.pack('>QQI', len(ser), resource_claimed, 0) + b'CAB-x.resource\x00'
    h = b'UnityFS\x00' + struct.pack('>I', 6) + b'5.x.x\x00' + b'6000.3.21f1\x00'
    total = len(h) + 20 + len(info) + len(stream)
    h += struct.pack('>QIII', total, len(info), len(info), 0)
    return h + info + stream


def main(out):
    claimed = 1900 * 1000 * 1000
    ser = serialized([clip_object(b'huge', 0, claimed)], 0)
    open(os.path.join(out, 'hostile_lzma_clip_2gb.bin'), 'wb').write(archive(ser, b'FSB5' + b'\x00' * 1000, claimed))

    clips = [clip_object(b'clip%03d' % i, i * 16, 16) for i in range(200)]
    ser = serialized(clips, 70 * 1024)
    resource = b''.join(struct.pack('<IIII', i, 0, 0, 0) for i in range(200))
    open(os.path.join(out, 'lzma_spread_clips.bin'), 'wb').write(archive(ser, resource, len(resource)))


if __name__ == '__main__':
    main(sys.argv[1])
