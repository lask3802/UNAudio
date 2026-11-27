# Third-party material in Native~/ThirdParty

| File | Origin | License |
|---|---|---|
| `stb_vorbis.c` | Sean Barrett, https://github.com/nothings/stb | public domain / MIT |
| `dr_mp3.h`, `dr_flac.h` | David Reid, https://github.com/mackron/dr_libs | public domain / MIT-0 |
| `fsb_vorbis_setups.inc` | The 161 Vorbis setup headers of FMOD's FSB5 format, as collected in python-fsb5 (`fsb5/vorbis_headers.py`, https://github.com/HearthSim/python-fsb5, Copyright (c) 2016 Simon Pinfold), repacked with LZMA by `Native~/Tools/gen_fsb_vorbis_setups.py` | MIT |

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
