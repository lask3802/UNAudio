"""Rewrites an Ogg Vorbis file so that every audio page claims the position 0x1FFFFFFFF, whose
low half is the value stb_vorbis uses for "this page has no position".

    python3 -I gen_ogg_no_position.py <in.ogg> <out.ogg>
"""
import sys


def checksum(page):
    crc = 0
    for b in page:
        crc ^= b << 24
        for _ in range(8):
            crc = ((crc << 1) ^ 0x04C11DB7) & 0xFFFFFFFF if crc & 0x80000000 else (crc << 1) & 0xFFFFFFFF
    return crc


data = bytearray(open(sys.argv[1], 'rb').read())
at = 0
page = 0
while at + 27 <= len(data):
    assert data[at:at + 4] == b'OggS'
    segments = data[at + 26]
    size = 27 + segments + sum(data[at + 27:at + 27 + segments])
    if page >= 2:  # after the two header pages
        data[at + 6:at + 14] = b'\xff\xff\xff\xff\x01\x00\x00\x00'
        data[at + 22:at + 26] = b'\x00\x00\x00\x00'
        data[at + 22:at + 26] = checksum(data[at:at + size]).to_bytes(4, 'little')
    at += size
    page += 1
open(sys.argv[2], 'wb').write(data)
