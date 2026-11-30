#!/usr/bin/env python3
"""Builds the Ogg Vorbis files Native~/Tests/test_bundle.cpp uses to check what the vendored
stb_vorbis does with a setup header whose sizes cannot be trusted.

    python3 -I gen_ogg_setup_fixtures.py <Native~/Tests/fixtures>

  damaged_ogg_lookup1_overflow.ogg   one codebook, 65536 entries of 16385 dimensions, lookup
                                     type 1: the expanded table needs 4 GB, a size that wrapped
                                     to 256 KB, and on arm64 the whole 4 GB were written
  damaged_ogg_lookup1_table.ogg      the same with 8191 dimensions: 2 GB allocated and filled
  damaged_ogg_lookup2_values.ogg     the same with lookup type 2: 3.2 GB for values the file
                                     does not contain
  damaged_ogg_residue_classdata.ogg  a residue whose class book has 65536 entries of 65535
                                     dimensions: 4.3 GB of classification tables
  ogg_setup_within_budget.ogg        a complete stream with a codebook whose expanded lookup
                                     table takes 6.3 MB of the 8 MB a setup header may allocate
  ogg_setup_over_budget.ogg          the same with two such codebooks
  ogg_sixteen_submaps.ogg            a complete stream (four silent frames) with a mapping of
                                     16 submaps, the most the format allows
  ogg_residue_partitions.ogg         a complete stream of 8 channels and blocks of 8192 whose
                                     residue (type 2) has 32768 partitions of one value: the
                                     most a residue can ask of the decoder's scratch memory

The first three have the layout of the files the review of this code was done with, byte for
byte.
"""
import os
import struct
import sys


def _crc_table():
    table = []
    for i in range(256):
        r = i << 24
        for _ in range(8):
            r = ((r << 1) ^ 0x04C11DB7) & 0xFFFFFFFF if r & 0x80000000 else (r << 1) & 0xFFFFFFFF
        table.append(r)
    return table


_CRC = _crc_table()


def page(packets, seq, flags, granule=0):
    """One Ogg page holding whole packets."""
    segments = bytearray()
    for p in packets:
        n = len(p)
        while n >= 255:
            segments.append(255)
            n -= 255
        segments.append(n)
    assert len(segments) <= 255
    data = bytearray(b'OggS' + bytes([0, flags]) + struct.pack('<qIII', granule, 1234, seq, 0)
                     + bytes([len(segments)]) + bytes(segments) + b''.join(packets))
    crc = 0
    for x in data:
        crc = ((crc << 8) & 0xFFFFFFFF) ^ _CRC[((crc >> 24) ^ x) & 0xFF]
    data[22:26] = struct.pack('<I', crc)
    return bytes(data)


class Bits:
    """Vorbis bit packing: least significant bit first."""

    def __init__(self):
        self.bits = []

    def w(self, value, count):
        for i in range(count):
            self.bits.append((value >> i) & 1)

    def bytes(self):
        out = bytearray((len(self.bits) + 7) // 8)
        for i, b in enumerate(self.bits):
            if b:
                out[i // 8] |= 1 << (i % 8)
        return bytes(out)


def ilog(n):
    r = 0
    while n > 0:
        r += 1
        n >>= 1
    return r


def codebook(bw, entries, dimensions, lookup, length, values=0):
    """A codebook whose entries all have one codeword length; `values` 1-bit lookup values."""
    for x in (0x42, 0x43, 0x56):
        bw.w(x, 8)
    bw.w(dimensions, 16)
    bw.w(entries, 24)
    bw.w(1, 1)                       # ordered
    bw.w(length - 1, 5)
    bw.w(entries, ilog(entries))     # all of them have this length
    bw.w(lookup, 4)
    if lookup:
        bw.w(0, 32)                  # minimum value
        bw.w(0, 32)                  # delta value
        bw.w(0, 4)                   # value bits - 1
        bw.w(0, 1)                   # sequence_p
        for _ in range(values):
            bw.w(0, 1)


def ident(channels=1, blocks=0xB8):
    """Identification header; blocks 0xB8 = short blocks of 256 and long blocks of 2048."""
    return b'\x01vorbis' + struct.pack('<IBIiiiBB', 0, channels, 44100, 0, 0, 0, blocks, 1)


IDENT = ident()
COMMENT = b'\x03vorbis' + struct.pack('<II', 0, 0) + b'\x01'


def one_codebook(entries, dimensions, lookup):
    """Headers only; the setup packet stops after its one codebook."""
    bw = Bits()
    bw.w(0, 8)                       # codebook count - 1
    codebook(bw, entries, dimensions, lookup, 16, 64)
    setup = b'\x05vorbis' + bw.bytes() + bytes(64)
    return page([IDENT], 0, 2) + page([COMMENT], 1, 0) + page([setup], 2, 0)


def stream(books, class_book, floors=1, submap_floors=(0,), channels=1, blocks=0xB8, residue=(0, 0, 0, 1), long_blocks=False):
    """A complete stream: the given codebooks, floors of type 1 without partitions, one
    residue (type, begin, end, partition size) without books, one mapping, one mode, four
    silent frames."""
    bw = Bits()
    bw.w(len(books) - 1, 8)
    for book in books:
        codebook(bw, *book)
    bw.w(0, 6)                       # one time-domain transform, unused
    bw.w(0, 16)
    bw.w(floors - 1, 6)
    for _ in range(floors):
        bw.w(1, 16)                  # floor type 1
        bw.w(0, 5)                   # no partitions
        bw.w(0, 2)                   # multiplier 1
        bw.w(0, 4)                   # range bits
    bw.w(0, 6)                       # one residue
    bw.w(residue[0], 16)             # type
    bw.w(residue[1], 24)             # begin
    bw.w(residue[2], 24)             # end
    bw.w(residue[3] - 1, 24)         # partition size - 1
    bw.w(0, 6)                       # classifications - 1
    bw.w(class_book, 8)
    bw.w(0, 3)                       # the one class has no books
    bw.w(0, 1)
    bw.w(0, 6)                       # one mapping
    bw.w(0, 16)                      # type 0
    submaps = len(submap_floors)
    if submaps > 1:
        bw.w(1, 1)
        bw.w(submaps - 1, 4)
    else:
        bw.w(0, 1)
    bw.w(0, 1)                       # no channel coupling
    bw.w(0, 2)                       # reserved
    if submaps > 1:
        for _ in range(channels):
            bw.w(0, 4)               # every channel uses submap 0
    for floor in submap_floors:
        bw.w(0, 8)                   # unused
        bw.w(floor, 8)
        bw.w(0, 8)                   # residue 0
    bw.w(0, 6)                       # one mode
    bw.w(1 if long_blocks else 0, 1)
    bw.w(0, 16)                      # window type
    bw.w(0, 16)                      # transform type
    bw.w(0, 8)                       # mapping 0
    bw.w(1, 1)                       # framing
    setup = b'\x05vorbis' + bw.bytes()
    # An audio packet of one byte: an audio packet, mode 0, (long blocks: both neighbours
    # long,) floors that are unused. Each frame after the first gives half a block.
    audio = [b'\x06' if long_blocks else b'\x00'] * 4
    half = (1 << (blocks >> 4 if long_blocks else blocks & 15)) // 2
    return page([ident(channels, blocks)], 0, 2) + page([COMMENT], 1, 0) + page([setup], 2, 0) + page(audio, 3, 4, 3 * half)


def main():
    out = sys.argv[1]
    small = (2, 1, 0, 1)             # two entries, one dimension, no lookup, 1-bit codewords
    big = (65536, 24, 1, 16, 1)      # 6.3 MB of expanded lookup table and 0.9 MB of codewords
    files = {
        'damaged_ogg_lookup1_overflow.ogg': one_codebook(65536, 16385, 1),
        'damaged_ogg_lookup1_table.ogg': one_codebook(65536, 8191, 1),
        'damaged_ogg_lookup2_values.ogg': one_codebook(65536, 8191, 2),
        'damaged_ogg_residue_classdata.ogg': stream([(65536, 65535, 0, 16)], 0),
        'ogg_setup_within_budget.ogg': stream([small, big], 0),
        'ogg_setup_over_budget.ogg': stream([small, big, big], 0),
        'ogg_sixteen_submaps.ogg': stream([small], 0, floors=2, submap_floors=[0] * 15 + [1]),
        'ogg_residue_partitions.ogg': stream([small], 0, channels=8, blocks=0xD8, residue=(2, 0, 32768, 1), long_blocks=True),
    }
    for name, data in files.items():
        with open(os.path.join(out, name), 'wb') as f:
            f.write(data)
        print(name, len(data))


if __name__ == '__main__':
    main()
