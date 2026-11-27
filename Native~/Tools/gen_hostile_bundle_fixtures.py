#!/usr/bin/env python3
"""Builds the LZMA archives Native~/Tests/test_bundle.cpp uses to check that the bundle reader
neither trusts declared sizes, nor decodes an LZMA block more than once, nor unpacks more than
a call's budget allows.

    python3 -I gen_hostile_bundle_fixtures.py <Native~/Tests/fixtures/bundles>
    python3 -I gen_hostile_bundle_fixtures.py --bomb <out file> <gap bytes> <clip bytes>

  hostile_lzma_clip_2gb.bin    a valid archive of a few hundred bytes whose only clip claims
                               1.9 GB of data that the LZMA stream does not contain
  lzma_spread_clips.bin        200 clips, each 70 KB apart from the next in the serialized file
                               (so each is a separate read), 14 MB unpacked, a few KB packed
  hostile_lzma_bomb_3gb.bin    480 KB that really unpack to 3.4 GB: 1.5 GB of zeros before the
                               clip object, then a 1.9 GB clip of zeros (--bomb with
                               1500000000 1900000000; about 15 s to compress)
  hostile_lzma_clip_100mb.bin  15 KB whose single clip really unpacks to 100 MB (--bomb with
                               0 100000000): the table opens, the clip is over the budget
  lzma_many_files.bin          400 one-clip serialized files 37.5 KB apart in one 15 MB LZMA
                               block, listed in the directory last file first: read one by
                               one in that order, each costs a pass over all that is stored
                               before it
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


def bomb(gap, clip):
    """One LZMA block: a one-clip serialized file whose object lies `gap` zero bytes into the
    data, then a resource of `clip` bytes ('FSB5' and zeros). Everything it declares is real."""
    o = clip_object(b'bomb', 0, clip)
    body = b'6000.3.21f1\x00' + struct.pack('<I', 19) + b'\x00'
    body += struct.pack('<I', 1) + struct.pack('<i', 83) + b'\x00' + struct.pack('<h', -1) + b'\x00' * 16
    body += struct.pack('<I', 1)
    body += b'\x00' * ((-(48 + len(body))) % 4)
    body += struct.pack('<qQII', 1, gap, len(o), 0)
    data_offset = (48 + len(body) + 15) & ~15
    ser_len = data_offset + gap + len(o)
    hdr = b'\x00' * 8 + struct.pack('>I', 22) + b'\x00' * 8 + struct.pack('>IQQQ', len(body), ser_len, data_offset, 0)
    head = hdr + body
    head += b'\x00' * (data_offset - len(head))
    filters = [{'id': lzma.FILTER_LZMA1, 'preset': 1, 'dict_size': 1 << 20, 'lc': 3, 'lp': 0, 'pb': 2,
                'nice_len': 273, 'mode': lzma.MODE_FAST, 'mf': lzma.MF_HC4}]
    c = lzma.LZMACompressor(format=lzma.FORMAT_RAW, filters=filters)
    parts = [bytes([(2 * 5 + 0) * 9 + 3]) + struct.pack('<I', 1 << 20), c.compress(head)]
    zero = b'\x00' * (64 << 20)

    def zeros(n):
        while n > 0:
            k = min(n, len(zero))
            parts.append(c.compress(zero[:k]))
            n -= k
    zeros(gap)
    parts.append(c.compress(o))
    parts.append(c.compress(b'FSB5'))
    zeros(clip - 4)
    parts.append(c.flush())
    stream = b''.join(parts)
    unpacked = ser_len + clip
    assert unpacked < 2 ** 32
    info = b'\x00' * 16 + struct.pack('>I', 1) + struct.pack('>IIH', unpacked, len(stream), 1)
    info += struct.pack('>I', 2) + struct.pack('>QQI', 0, ser_len, 4) + b'CAB-x\x00'
    info += struct.pack('>QQI', ser_len, clip, 0) + b'CAB-x.resource\x00'
    h = b'UnityFS\x00' + struct.pack('>I', 6) + b'5.x.x\x00' + b'6000.3.21f1\x00'
    total = len(h) + 20 + len(info) + len(stream)
    h += struct.pack('>QIII', total, len(info), len(info), 0)
    return h + info + stream


def many_files(count, spacing):
    """One LZMA block of `count` one-clip serialized files, each `spacing` bytes after the
    previous one, and a 16-byte resource at the end. The directory lists the files in reverse."""
    plain = b''
    nodes = []
    for i in range(count):
        ser = serialized([clip_object(b'clip%03d' % i, 0, 16)], 0)
        nodes.append((len(plain), len(ser), 4, b'CAB-%03d' % i))
        plain += ser + b'\x00' * (spacing - len(ser))
    nodes.reverse()
    nodes.append((len(plain), 16, 0, b'CAB-x.resource'))
    plain += b'FSB5' + b'\x00' * 12
    filters = [{'id': lzma.FILTER_LZMA1, 'preset': 6, 'dict_size': 1 << 19, 'lc': 3, 'lp': 0, 'pb': 2}]
    stream = bytes([(2 * 5 + 0) * 9 + 3]) + struct.pack('<I', 1 << 19) + lzma.compress(plain, format=lzma.FORMAT_RAW, filters=filters)
    info = b'\x00' * 16 + struct.pack('>I', 1) + struct.pack('>IIH', len(plain), len(stream), 1)
    info += struct.pack('>I', len(nodes))
    for offset, size, flags, name in nodes:
        info += struct.pack('>QQI', offset, size, flags) + name + b'\x00'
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

    open(os.path.join(out, 'hostile_lzma_bomb_3gb.bin'), 'wb').write(bomb(1500 * 1000 * 1000, 1900 * 1000 * 1000))
    open(os.path.join(out, 'hostile_lzma_clip_100mb.bin'), 'wb').write(bomb(0, 100 * 1000 * 1000))
    open(os.path.join(out, 'lzma_many_files.bin'), 'wb').write(many_files(400, 37500))


if __name__ == '__main__':
    if sys.argv[1] == '--bomb':
        open(sys.argv[2], 'wb').write(bomb(int(sys.argv[3]), int(sys.argv[4])))
    else:
        main(sys.argv[1])
