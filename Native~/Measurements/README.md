# Measurements

The figures quoted in `README.md`, `CHANGELOG.md` and `Documentation/` for the AssetBundle
AudioClip reader come from the files under `logs/`. Every log starts with the commit it was
measured on, the date, the machine and the command.

All logs were taken on commit `39fb1cd6d500d65fdfa32427f673aea314017a59`
with builds made by `--clean-first`, except the two named below. "uncommitted_files" in a
header is `git status --porcelain | wc -l` when the header was written: modified and
untracked files alike. It is 0 in every log but these:

- `linux/ogg_headers.txt` and `linux/codebook_sizes.txt` were taken on `fb6201c`, which
  differs from `39fb1cd` by one comment in `stb_vorbis.c` and the two scripts that produce
  them. Documentation files were being edited at the time; each header says how the source
  was checked to be as committed.
- `linux/fuzz.txt`: the run started on a clean tree; its header was written when it ended.
- `macos_m1/*` and `waydroid/*` were measured away from the checkout (a `git archive` of the
  commit on the Mac, pushed binaries in Waydroid), so their headers carry the commit only.
- `linux/unity_player_bench_summary.txt` is computed from `unity_player_bench.txt`.

The commits after `39fb1cd` change documentation, logs and measurement scripts, and that one
comment; `git diff 39fb1cd HEAD -- Native~/Source Native~/ThirdParty Native~/Tests Runtime Tests`
shows it.

Nothing here is a device measurement: Linux desktop, a Mac mini (M1) and Waydroid (an Android
13 x86_64 container on the same desktop). No phone was attached, and nothing was run on
Windows or iOS. The Unity players that were run are Linux Standalone players.

## What is where

| Log | What it is | Produced by |
|---|---|---|
| `linux/tests_release.log`, `tests_asan_ubsan.log`, `tests_tsan.log` | whole gtest output, 120 tests each | `scripts/run_tests.sh` |
| `macos_m1/tests_release.log`, `waydroid/tests_release.log` | the same on macOS arm64 and in Waydroid | `scripts/remote_macos.sh`, `scripts/remote_waydroid.sh` |
| `macos_m1/build.log`, `macos_m1/ios_build.log` | compiler, and the iOS static library build with its exported symbol count (compile only) | `scripts/remote_macos.sh` |
| `linux/symbols.txt`, `android_build/symbols.txt` | exported symbols of `libUNAudio.so` (Linux, Android x86_64 / arm64-v8a / armeabi-v7a; the two ARM builds were not run) | `scripts/symbols.sh` |
| `android_build/apk_jar_probe.txt` | the bundles inside an APK built by Unity (IL2CPP), read in place by the Linux build of the probe: which entries the APK stores uncompressed, and what reading them gives. The app was not run | `unzip -v`, `una_bundle_probe cost` / `decode` on `jar:file://` paths |
| `linux/pipewire_regression.log` | `Native~/Tests/test_linux_pipewire.sh` | that script |
| `linux/editmode.txt` | Unity 6000.3.21f1 EditMode run, one line per test | see `scripts/unity/README.md` |
| `linux/unity_player_bench.txt`, `unity_player_bench_summary.txt` | loading the same clips three ways inside a Linux Standalone Player, 9 runs each, and their medians | `scripts/unity/BundleBench.cs`, `scripts/player_summary.py` |
| `linux/gate_linux_player.txt` | the device gate player run headless on Linux (Mono, Null device): a bundle through `UnityWebRequestAssetBundle` and Unity's cache read by `UNAudioAssetBundles` and compared with `AudioClip.GetData`, the bundle file read natively, load timings | `scripts/unity/DeviceGate.cs` (the same player has not been run on a phone; `scripts/gate_android.sh` and `gate_ios.sh` are for that and have not been exercised on a device either) |
| `*/native_bench.txt` | per-stage timings (`decode`, best of 7) and the whole engine path (`engine`, median of 7); on macOS and Waydroid also the operating system's decoders | `scripts/bench_native.sh` |
| `linux/unpack_budget.txt` | what hostile and edge-of-budget files cost: time of Open and of every clip read, budget, peak memory | `scripts/unpack_budget.sh` |
| `linux/accuracy_vs_unity.txt` | UNAudio's decode of every clip against Unity's `AudioClip.GetData` | `scripts/compare_unity.py` |
| `linux/vorbis_variants.txt` | 238 Vorbis encodings (rates, channels, quality), decoded and aligned with their source | `scripts/vorbis_variants.py` |
| `linux/loadtype_banks.txt` | the banks Unity stores for one source under the three Load Types, compared byte by byte | `scripts/loadtype_banks.py` |
| `linux/mp3_bands.txt` | energy per band of one MP3 clip as decoded by UNAudio, Unity and ffmpeg | `scripts/mp3_bands.py` |
| `linux/cab_names.txt` | internal file name of 8 bundles against `CAB-` + MD4(bundle name) | `scripts/cab_names.py` |
| `linux/bundle_sweep.txt` | every bundle of a production project (Unity 6000.0.47f1 to 6000.0.60f1, Android and iOS, LZ4) opened, read and decoded; totals only | `scripts/sweep_bundles.sh`, `scripts/summarize_sweep.py` |
| `linux/fuzz.txt` | mutation fuzzing under ASan + UBSan, 8 processes for 480 s: bundles, banks and plain Ogg files | `scripts/fuzz_mutate.cpp` |
| `linux/vorbis_seek_levels.txt` | the vendored stb_vorbis seeking in a stream without usable page positions, at five optimization levels, before and after the fix | `scripts/vorbis_seek_levels.sh` |
| `linux/ogg_headers.txt` | the vendored stb_vorbis opening damaged Ogg headers, before and after the fixes: exit status, time, peak memory | `scripts/ogg_headers.sh` |
| `linux/codebook_sizes.txt` | codebook sizes of 250 real Vorbis streams, against the limits put on a setup header | `scripts/codebook_sizes.sh` |

The Unity bundles, Unity's reference decodes and the production project's bundles are not in
the repository; `scripts/unity/README.md` says how the first two are built. The test fixtures
under `Native~/Tests/fixtures` are the small set, and the LZMA ones are rebuilt by
`Native~/Tools/gen_hostile_bundle_fixtures.py`.

## Where the documentation's figures come from

| Figure | Log |
|---|---|
| 120 gtests on Linux (Release, ASan + UBSan, TSan), macOS M1, Waydroid | the five `tests_*.log`: `[  PASSED  ] 120 tests.` |
| 44 exported `una_*` symbols, 0 others | `linux/symbols.txt`, `android_build/symbols.txt`, `macos_m1/ios_build.log`, `linux/pipewire_regression.log` |
| EditMode 37/37 | `linux/editmode.txt`, first line after the header |
| player table of the Performance Guide (blocking, ready, loaded, memory, managed bytes) | `linux/unity_player_bench_summary.txt` |
| stage and engine tables | `linux/`, `macos_m1/`, `waydroid/native_bench.txt` |
| LZ4 against LZMA read time; first-use cost of the Vorbis setup table (`first_use=1` row minus the best-of-7 row, `convert_ms`) | `*/native_bench.txt` |
| built-in against platform decoders: AudioToolbox 2.5x slower, MediaCodec 4.8x (MP3) and 5.9x (Vorbis) on 120 s clips, 55x on a 0.25 s effect | `decode_ms` of the `decoder=AudioToolbox` / `MediaCodec` rows over the `built-in` rows of the same clip in `macos_m1/` and `waydroid/native_bench.txt` |
| PCM and ADPCM equal to Unity sample for sample, Vorbis within 5.3e-5, all at lag 0 | `linux/accuracy_vs_unity.txt`, the `summary` lines |
| UNAudio's MP3 decode within 3.6e-7 of ffmpeg (the repository's MP3 test files) | `linux/tests_release.log`, the lines `max abs(ours - ffmpeg)` is printed on (the log writes it with vertical bars) |
| Unity's MP3 output lower between 16 and 22 kHz | `linux/mp3_bands.txt` (one 48 kHz mono clip) |
| 238 Vorbis variants decode, minimum correlation 0.667, Unity's stored sample rates | `linux/vorbis_variants.txt` |
| the three Load Types store the same audio data; 8 header bytes differ | `linux/loadtype_banks.txt` |
| unpack budget table, refusal times, cost of reading every clip of an LZMA archive | `linux/unpack_budget.txt` |
| 6866 clips of a production project read and decoded; Unity versions read and refused | `linux/bundle_sweep.txt` |
| a bundle out of Unity's cache is read natively (28 clips, none created by Unity, 4 compared with `GetData`) | `linux/gate_linux_player.txt`, the `cache` and `vfs` lines |
| an APK stores `.bundle` uncompressed and a bundle without an extension deflated; the first is read in place, the second refused | `android_build/apk_jar_probe.txt` |
| damaged Ogg headers: exit 139 and 134 before, 4.8 s and 2.0 GB for a 2 GB vendor length, 1.1 s and 177 MB for the oversized codebook | `linux/ogg_headers.txt` |
| largest real codebook 6561 entries, most in one stream 13411 | `linux/codebook_sizes.txt` |
| fuzzing: 464732 bundle inputs, 350299 bank inputs, 1494566 Ogg inputs, no report | `linux/fuzz.txt` |

Not in any log here: the list of extensions Unity's Android build leaves uncompressed in an APK
(`.unity3d`, `.ress`, `.resource`, `.obb`, `.bundle`, `.unityexp`), which is the `noCompress` line of
the Gradle project Unity 6000.3.21f1 generated for the gate APK
(`Library/Bee/Android/Prj/IL2CPP/Gradle/launcher/build.gradle`); the log only shows the two
cases that were tried, `.bundle` and no extension. Nor the 529 frames by which AudioToolbox and MediaCodec lead the built-in MP3
decoder (a constant in the code; the test `PlatformDecoder.KeepsTheBuiltInTimeline` checks the
result of compensating for it), and the Ogg fuzz rounds run before `39fb1cd` (described at the
end of `linux/fuzz.txt`). Figures in the documentation that are older than this directory
(the output latency and mixer measurements, the device results of earlier versions) are not
covered either.

## Running them again

```sh
cmake -S Native~ -B build -DCMAKE_BUILD_TYPE=Release -DUNAUDIO_BUILD_TESTS=ON && cmake --build build
S=Native~/Measurements/scripts
sh $S/run_tests.sh build/UNAudioTests Native~/Tests/fixtures
sh $S/unpack_budget.sh build/una_bundle_probe . /tmp/una_budget
sh $S/vorbis_seek_levels.sh . /tmp/una_seek f190814
sh $S/ogg_headers.sh . /tmp/una_ogg f190814
sh $S/bench_native.sh build/una_bundle_probe <dir with bench_linux, bench_android, ...>
python3 $S/compare_unity.py build/una_bundle_probe <bundle> <dir of Unity's decodes> /tmp/una_cmp
```

The header comment of each script gives its arguments. `compare_unity.py`, `vorbis_variants.py`
and `mp3_bands.py` need numpy (and scipy, ffmpeg). The device gate player, for a phone:
`scripts/unity/README.md`.
