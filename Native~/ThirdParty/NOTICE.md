# Third-party material in Native~/ThirdParty

| File | Origin | License |
|---|---|---|
| `stb_vorbis.c` | Sean Barrett, https://github.com/nothings/stb | public domain / MIT |
| `dr_mp3.h`, `dr_flac.h` | David Reid, https://github.com/mackron/dr_libs | public domain / MIT-0 |
| `fsb_vorbis_setups.inc` | The 161 Vorbis setup headers of FMOD's FSB5 format, as collected in python-fsb5 (`fsb5/vorbis_headers.py`, https://github.com/HearthSim/python-fsb5, Copyright (c) 2016 Simon Pinfold), repacked with LZMA by `Native~/Tools/gen_fsb_vorbis_setups.py` | MIT |

`stb_vorbis.c` carries local changes, each marked `UNAudio:` in the file.

Seeking and the CRC table: the CRC table can be built once by the host
(`UNA_STB_CRC_INIT_ONCE`), and the eight asserts that guarded the seek state in
`seek_to_sample_coarse`, `stb_vorbis_seek_frame` and `stb_vorbis_seek` are run-time checks that
fail the seek, because a Release build compiles asserts out and a damaged stream then read out of
bounds; `get_seek_page_info` checks its two reads, which at the end of the data left the page
search looping on stale bytes. `get32_packet` and one mask in the codebook decode no longer
shift a negative or overflowing int.

The comment header (`start_decoder`): its lengths and its count are bounded by the input and
its list is zeroed before use (a failed allocation used to leave `vorbis_deinit` freeing
pointers that were never set: the crashes reported as CVE-2023-45679 and CVE-2023-45680, by the
description of those reports; not checked against upstream's own fix).

The setup header (`start_decoder`, from the codebooks to the modes) was read field by field
for what it allocates and what it indexes:

- A codebook may declare at most 65536 entries, all codebooks of a stream 262144. Every entry
  is sorted when the book is read, so these two bound the time an open can take; the largest
  book measured has 6561 entries. A stream within the format that goes beyond them is refused.
- Everything allocated from the setup header on comes out of one budget,
  `UNAUDIO_SETUP_BYTES` (8 MB a stream), counted in `setup_malloc`; a temporary block may not be
  larger than the budget, and neither allocator takes a negative size. The streams measured need
  under half a megabyte (`Native~/Measurements/logs/linux/vorbis_setup_sizes.txt`). This is what
  ends a residue's class tables, which are one block per entry of the class book, each as long
  as that book has dimensions (4.2 GB from a file of 218 bytes).
- The lookup table of a codebook (entries x dimensions floats) is checked against what the
  budget has left before it is allocated: upstream passes its byte count through an `int`,
  where it can wrap to a small number that is then written past.
- `lookup1_values` is computed in integers. Upstream converts `floor(pow(r, dim))` to `int`,
  which is undefined when the power is out of range and came out differently on x86 and arm64.
- A mapping holds 16 submap floor and residue numbers. Upstream holds 15 and reads up to 16,
  the last floor number landing on the first residue number.
- The error returns of the codebook loop free the temporary arrays they left allocated.
- A sparse codebook none of whose entries is in use gets the one-element `sorted_values` the
  decoder reads when a decode fails. Upstream leaves the pointer null, and a floor or residue
  that names such a book makes the decoder read at address -4.
- The block `decode_residue` keeps its classifications in is allocated once in
  `start_decoder`, for the largest residue of the stream and out of the budget. Upstream takes
  it from the stack with `alloca` on every packet, sized by three fields of the residue: 2 MB
  for an 8-channel stream, on decoder threads that may have 512 KB. (The size `start_decoder`
  computes for it now counts the channels of a type 2 residue, as the decoder does.)

The fixed-size arrays the setup header indexes, against the widest value the field read from the
file can take:

| Array | Size | Index comes from | Largest |
|---|---|---|---|
| `floor_types`, `floor_config` | 64 | floor count, 6 bits + 1 | 64 |
| `Floor0.book_list` | 16 | number of books, 4 bits + 1 (floor 0 is then refused) | 16 |
| `Floor1.partition_class_list` | 32 | partitions, 5 bits | 31 |
| `Floor1.class_dimensions`, `class_subclasses`, `class_masterbooks`, `subclass_books[16]` | 16 | partition class, 4 bits | 15 |
| `Floor1.subclass_books[][8]` | 8 | 1 << subclasses, 2 bits | 8 |
| `Floor1.Xlist`, `sorted_order`, `neighbors`, the local `p` | 250 | 2 + partitions x class dimensions (3 bits + 1) | 2 + 31 x 8 |
| `residue_types`, `residue_config` | 64 | residue count, 6 bits + 1 | 64 |
| the local `residue_cascade`, `residue_books` (allocated) | 64 | classifications, 6 bits + 1 | 64 |
| `Mapping.submap_floor`, `submap_residue` | 16 (upstream 15) | submaps, 4 bits + 1 | 16 |
| `Mapping.chan` (allocated, one per channel) | channels | coupling steps (checked against the channel count), channel number | channels |
| `mode_config` | 64 | mode count, 6 bits + 1 | 64 |
| `channel_buffers`, `previous_window`, `finalY` | `STB_VORBIS_MAX_CHANNELS` | channels (checked in the identification header) | 8 |

Codebook, floor, residue and mapping numbers are each compared with their count where they are
read, as upstream does. What was not read this way: the decoding of audio packets (floor
curves, residues, the inverse MDCT), apart from the stack block above, and the other asserts in
the file. Those are covered by the fuzzing described under `Native~/Measurements`, not by an
audit. The other block the decoder takes from the stack is the inverse MDCT's, at most 16 KB.
`STB_VORBIS_DIVIDES_IN_RESIDUE` is refused with `#error`: with that option the decoder writes
past its classification rows (found by review; upstream as well), and it is not used here.
One change there came out of that fuzzing: `codebook_decode_deinterleave_repeat` computes
what is left of a block with the sign upstream has wrong, which let it read past a codebook
entry (and write up to two frames past the length it was given, inside the channel buffer).

`dr_flac.h` carries one local change, marked `UNAudio:`: its binary-search seek no longer
converts the result of a division by zero to an integer, which is undefined (the value was
clamped to the same range either way).

The FSB5, UnityFS and serialized-file readers under `Native~/Source` are original code written
from the format descriptions in vgmstream (ISC), python-fsb5 (MIT) and UnityPy (MIT). The LZMA
decoder follows the public-domain LZMA specification by Igor Pavlov.

## python-fsb5 license (MIT)

Copyright (c) 2016 Simon Pinfold

Permission is hereby granted, free of charge, to any person obtaining a copy of this software and
associated documentation files (the "Software"), to deal in the Software without restriction,
including without limitation the rights to use, copy, modify, merge, publish, distribute,
sublicense, and/or sell copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all copies or
substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT
NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND
NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM,
DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT
OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
