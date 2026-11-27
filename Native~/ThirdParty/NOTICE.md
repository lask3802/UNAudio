# Third-party material in Native~/ThirdParty

| File | Origin | License |
|---|---|---|
| `stb_vorbis.c` | Sean Barrett, https://github.com/nothings/stb | public domain / MIT |
| `dr_mp3.h`, `dr_flac.h` | David Reid, https://github.com/mackron/dr_libs | public domain / MIT-0 |
| `fsb_vorbis_setups.inc` | The 161 Vorbis setup headers of FMOD's FSB5 format, as collected in python-fsb5 (`fsb5/vorbis_headers.py`, https://github.com/HearthSim/python-fsb5, Copyright (c) 2016 Simon Pinfold), repacked with LZMA by `Native~/Tools/gen_fsb_vorbis_setups.py` | MIT |

`stb_vorbis.c` carries local changes, each marked `UNAudio:` in the file: the CRC table can be
built once by the host (`UNA_STB_CRC_INIT_ONCE`), and the eight asserts that guarded the seek state
in `seek_to_sample_coarse`, `stb_vorbis_seek_frame` and `stb_vorbis_seek` are run-time checks that
fail the seek, because a Release build compiles asserts out and a damaged stream then read out of
bounds; `get_seek_page_info` checks its two reads, which at the end of the data left the page
search looping on stale bytes. In `start_decoder`, the lengths and the count of the comment
header are bounded by the input and its list is zeroed before use (a failed allocation used to
leave `vorbis_deinit` freeing pointers that were never set: the crashes reported as
CVE-2023-45679 and CVE-2023-45680, by the description of those reports; not checked against
upstream's own fix), and a codebook may declare at most 65536 entries, all codebooks of a
stream 262144. `get32_packet` and one mask in the codebook decode no longer shift a negative
or overflowing int. The other asserts in the file are unchanged, and the rest of the setup
header is parsed as upstream parses it.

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
