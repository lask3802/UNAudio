# Measurements

The figures of the AssetBundle AudioClip reader and of opening untrusted Ogg Vorbis files come
from the files under `logs/`. Every log starts with the commit it was measured on, the date,
the machine and the command.

**The figures themselves, what was run where, what each log is and which figure comes from
which part of which log are in one document: `Documentation/AssetBundleAudioClips.md`**
(sections 2 and 4 to 7, appendices A to C). This file only says how to run the measurements
again; it quotes no result (the comments below only say what a run costs).

## Running them again

```sh
cmake -S Native~ -B build -DCMAKE_BUILD_TYPE=Release -DUNAUDIO_BUILD_TESTS=ON && cmake --build build
S=Native~/Measurements/scripts
sh $S/run_tests.sh build/UNAudioTests Native~/Tests/fixtures
sh $S/unpack_budget.sh build/una_bundle_probe . /tmp/una_budget
sh $S/vorbis_seek_levels.sh . /tmp/una_seek f190814
sh $S/ogg_headers.sh . /tmp/una_ogg f190814          # takes 4 GB and a minute: it runs the code before the fixes
python3 -I $S/vorbis_setup_mutations.py . /tmp/una_mutations
sh $S/gate_selftest.sh /tmp/una_gate                 # about 40 minutes: every case again for each mutant of the scripts
sh $S/switch_stress.sh . /tmp/una_switch release asan tsan   # needs ffmpeg for its four inputs; three builds of the library
UNA_LIBRARY_COMMIT=<commit> sh $S/switch_stress.sh <a tree of that commit> /tmp/una_switch_before release asan tsan   # the same tool on an earlier library
sh $S/seek_exact.sh . build <bundles and audio files>   # a seek against the same frames decoded from the start
sh $S/bench_native.sh build/una_bundle_probe <dir with bench_linux, bench_android, ...>
python3 $S/compare_unity.py build/una_bundle_probe <bundle> <dir of Unity's decodes> /tmp/una_cmp
```

The header comment of each script gives its arguments. `compare_unity.py`, `vorbis_variants.py`
and `mp3_bands.py` need numpy (and scipy, ffmpeg). The device gate player, for a phone:
`scripts/unity/README.md`.
