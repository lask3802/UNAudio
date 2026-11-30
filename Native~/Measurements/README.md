# Measurements

The figures quoted in `README.md`, `CHANGELOG.md` and `Documentation/` for the AssetBundle
AudioClip reader and for opening untrusted Ogg Vorbis files come from the files under `logs/`.
Every log starts with the commit it was measured on, the date, the machine and the command.

All logs but the four named below were taken on commit
`1462fd4ed630a00925c992b6c278234d9fe536b6`, with builds made by `--clean-first` on that commit. "uncommitted_files" in a header is `git status --porcelain | wc -l`
when the header was written: modified and untracked files alike. It is 0 in every log that has
the field. The others:

- `macos_m1/*` and `waydroid/*` were measured away from the checkout (a `git archive` of the
  commit on the Mac, pushed binaries in Waydroid), so their headers carry the commit only.
- `linux/fuzz.txt`: its header was written when the run ended; the file says when it started.
- `linux/unity_player_bench_summary.txt` is computed from `unity_player_bench.txt`.
- Where a log's command line names a program or several steps rather than one of the scripts
  (the Unity runs, the APK probe, the comparisons with Unity, the bundle sweep, the fuzz run,
  the two files `remote_macos*.sh` do not write), its header and the program's output were put
  together by the session that ran it. Nothing in the output was edited.

- `pixel7a/gate.txt` and `iphone11/gate.txt` were taken on 2026-11-30 with the gate scripts
  of commit `3007b47`. The players on the phones are the ones built from `1462fd4` (their
  `build` line says so), so the library that ran is that commit's. The header of
  `iphone11/gate.txt` is written by `gate_ios.sh` and has no commit line. `gate_ios.sh` has
  changed since in one thing that matters to a reader of results: a run whose result came
  from a second start of the app now ends with exit status 3 instead of 0 (commit `fc4f50a`).
  The logged run is `started_once_more=no`, which ends with 0 before and after.
- The two `gate_selftest.txt` were taken on 2026-11-30 with the scripts of commit `fc4f50a`.

The commits after `1462fd4` change documentation, these logs and the device gate scripts;
`git diff 1462fd4 HEAD -- Native~/Source Native~/ThirdParty Native~/Tests Native~/Tools Native~/Measurements/scripts Runtime Tests`
shows five files, all under `Native~/Measurements/scripts`: `gate_ios.sh`, `gate_ios_find.py`,
`gate_selftest.sh`, a comment in `gate_android.sh`, and `unity/README.md`. Nothing that is
compiled into the library or a player changed.

Two logs are device measurements: one run of the device gate player on a Pixel 7a and one on
an iPhone 11. Everything else is a Linux desktop (x86-64, and 32-bit x86 code for one check), a
Mac mini (M1) and Waydroid (an Android 13 x86_64 container on the same desktop). On the phones
only that player ran: no unit test, no benchmark tool, no fuzzing. Nothing was run on Windows
or on 32-bit ARM. The other Unity players that were run are Linux Standalone players.

## What is where

| Log | What it is | Produced by |
|---|---|---|
| `linux/tests_release.log`, `tests_asan_ubsan.log`, `tests_tsan.log` | whole gtest output, 129 tests each; the sanitizer flags are in each header (UBSan with `float-cast-overflow` added) | `scripts/run_tests.sh` |
| `macos_m1/tests_release.log`, `waydroid/tests_release.log` | the same on macOS arm64 and in Waydroid | `scripts/remote_macos.sh`, `scripts/remote_waydroid.sh` |
| `macos_m1/tests_asan_ubsan.log` | the same on macOS arm64, built by clang with ASan + UBSan | `scripts/remote_macos_asan.sh` |
| `macos_m1/build.log`, `macos_m1/ios_build.log` | compiler, and the iOS static library build with its exported symbol count (compile only) | `scripts/remote_macos.sh` |
| `macos_m1/gate_ios_unsigned_build.txt` | `xcodebuild` of the Xcode project Unity exported for the device gate player, without signing: it compiles and links (the signed build that ran on the phone is not logged) | the command in its header |
| `linux/symbols.txt`, `android_build/symbols.txt` | exported symbols of `libUNAudio.so` (Linux, Android x86_64 / arm64-v8a / armeabi-v7a; the two ARM builds were not run) | `scripts/symbols.sh` |
| `android_build/apk_jar_probe.txt` | the bundles inside an APK built by Unity (IL2CPP), read in place by the Linux build of the probe: which entries the APK stores uncompressed, and what reading them gives. The app was not run | `unzip -v`, `una_bundle_probe cost` / `decode` on `jar:file://` paths |
| `linux/pipewire_regression.log` | `Native~/Tests/test_linux_pipewire.sh` | that script |
| `linux/editmode.txt` | Unity 6000.3.21f1 EditMode run, one line per test | see `scripts/unity/README.md` |
| `linux/unity_player_bench.txt`, `unity_player_bench_summary.txt` | loading the same clips three ways inside a Linux Standalone Player, 9 runs each, and their medians | `scripts/unity/BundleBench.cs`, `scripts/player_summary.py` |
| `linux/gate_linux_player.txt` | the device gate player run headless on Linux (Mono, Null device): a bundle through `UnityWebRequestAssetBundle` and Unity's cache read by `UNAudioAssetBundles` and compared with `AudioClip.GetData`, the bundle file read natively, load timings. Its first line names the commit and library it was built from | `scripts/unity/DeviceGate.cs` |
| `pixel7a/gate.txt`, `iphone11/gate.txt` | the same player (IL2CPP, Development build) on a Pixel 7a (Android 17) and an iPhone 11 (iOS 26.5), through the phone's own output device: the cache and comparison checks, the bundle inside the APK or the app, and five loads of each of seven clips with time to ready, time to the first mixed frame, memory, xruns. One run each | `scripts/gate_android.sh` (adb on the Mac the phone is attached to), `scripts/gate_ios.sh` (from ssh) |
| `linux/gate_selftest.txt`, `macos_m1/gate_selftest.txt` | `gate_android.sh`, `gate_ios.sh` and `gate_ios_find.py` against stand-ins for adb, launchctl, security, xcodebuild, plutil and devicectl (48 cases), then against 53 copies of the scripts with one check removed each. This says what they do with the tools' answers, not that the real tools take those options; that part is the two device runs above | `scripts/gate_selftest.sh` |
| `*/native_bench.txt` | per-stage timings (`decode`, best of 7) and the whole engine path (`engine`, median of 7); on macOS and Waydroid also the operating system's decoders | `scripts/bench_native.sh` |
| `linux/unpack_budget.txt` | what hostile and edge-of-budget files cost: time of Open and of every clip read, budget, peak memory | `scripts/unpack_budget.sh` |
| `linux/accuracy_vs_unity.txt` | UNAudio's decode of every clip against Unity's `AudioClip.GetData` | `scripts/compare_unity.py` |
| `linux/vorbis_variants.txt` | 238 Vorbis encodings (rates, channels, quality), decoded and aligned with their source | `scripts/vorbis_variants.py` |
| `linux/loadtype_banks.txt` | the banks Unity stores for one source under the three Load Types, compared byte by byte | `scripts/loadtype_banks.py` |
| `linux/mp3_bands.txt` | energy per band of one MP3 clip as decoded by UNAudio, Unity and ffmpeg | `scripts/mp3_bands.py` |
| `linux/cab_names.txt` | internal file name of 8 bundles against `CAB-` + MD4(bundle name) | `scripts/cab_names.py` |
| `linux/bundle_sweep.txt` | every bundle of a production project (Unity 6000.0.47f1 to 6000.0.60f1, Android and iOS, LZ4) opened, read and decoded; totals only | `scripts/sweep_bundles.sh`, `scripts/summarize_sweep.py` |
| `linux/vorbis_seek_levels.txt` | the vendored stb_vorbis seeking in a stream without usable page positions, at five optimization levels, before and after the fix | `scripts/vorbis_seek_levels.sh` |
| `linux/ogg_headers.txt` | the vendored stb_vorbis opening Ogg files whose headers cannot be trusted, before all of the header fixes (commit `f190814`) and now: exit status, time, peak memory; the setup-header files again as 32-bit x86 code; every `.ogg` fixture under ASan + UBSan in a 32-bit build | `scripts/ogg_headers.sh` |
| `macos_m1/ogg_headers.txt` | the setup-header files on arm64, before this round's fixes (the `stb_vorbis.c` of commit `be607ee`, whose SHA-256 is in the header) and now, and what ASan + UBSan report for the first of them before | `scripts/remote_macos_asan.sh` |
| `linux/vorbis_setup_sizes.txt` | what real setup headers make stb_vorbis allocate, and their codebook sizes, against the limits: FMOD's 161 embedded setups (each with every channel count it opens with), the Vorbis clips of two test bundles, the four good `.ogg` fixtures | `scripts/vorbis_setup_sizes.sh` |
| `linux/vorbis_setup_mutations.txt` | each setup-header and decode fix taken out of a copy of stb_vorbis, and the tests that then fail (ASan + UBSan) | `scripts/vorbis_setup_mutations.py` |
| `linux/fuzz.txt` | 12 processes of 480 s: bundles, banks, Ogg files (any byte; headers only) and generated Vorbis streams; 10 under ASan + UBSan, 2 without a sanitizer watching time and peak memory per input; then two leak-check processes | `scripts/fuzz_mutate.cpp` |
| `macos_m1/fuzz_ogg_headers.txt` | the header mutation and generator modes on arm64 under clang's ASan + UBSan, 4 processes of 300 s | `scripts/remote_macos_asan.sh` |
| `linux/fuzz_setup_mode_check.txt` | the same two modes run on the code before this round's fixes (`be607ee`): what each can find in a setup header | `scripts/fuzz_setup_mode_check.sh` |

The Unity bundles, Unity's reference decodes and the production project's bundles are not in
the repository; `scripts/unity/README.md` says how the first two are built. The test fixtures
under `Native~/Tests/fixtures` are the small set; the LZMA ones are rebuilt by
`Native~/Tools/gen_hostile_bundle_fixtures.py` and eight of the Ogg ones by
`Native~/Tools/gen_ogg_setup_fixtures.py`.

## Where the documentation's figures come from

| Figure | Log |
|---|---|
| 129 gtests on Linux (Release, ASan + UBSan, TSan), macOS M1 (Release, ASan + UBSan), Waydroid | the six `tests_*.log`: `[  PASSED  ] 129 tests.` |
| 44 exported `una_*` symbols, 0 others | `linux/symbols.txt`, `android_build/symbols.txt`, `macos_m1/ios_build.log`, `linux/pipewire_regression.log` |
| EditMode 37/37 | `linux/editmode.txt`, first line after the header |
| player table of the Performance Guide (blocking, ready, loaded, memory, managed bytes) | `linux/unity_player_bench_summary.txt` |
| stage and engine tables | `linux/`, `macos_m1/`, `waydroid/native_bench.txt` |
| LZ4 against LZMA read time; first-use cost of the Vorbis setup table (`first_use=1` row minus the best-of-7 row, `convert_ms`) | `*/native_bench.txt` |
| built-in against platform decoders: AudioToolbox 2.5x slower, MediaCodec 4.9x (MP3) and 5.6x (Vorbis) on 120 s clips, 53x on a 0.25 s effect | `decode_ms` of the `decoder=AudioToolbox` / `MediaCodec` rows over the `built-in` rows of the same clip in `macos_m1/` and `waydroid/native_bench.txt` |
| PCM and ADPCM equal to Unity sample for sample, Vorbis within 5.3e-5, all at lag 0 | `linux/accuracy_vs_unity.txt`, the `summary` lines |
| UNAudio's MP3 decode within 3.6e-7 of ffmpeg (the repository's MP3 test files) | `linux/tests_release.log`, the lines `max abs(ours - ffmpeg)` is printed on (the log writes it with vertical bars) |
| Unity's MP3 output lower between 16 and 22 kHz | `linux/mp3_bands.txt` (one 48 kHz mono clip) |
| 238 Vorbis variants decode, minimum correlation 0.667, Unity's stored sample rates | `linux/vorbis_variants.txt` |
| the three Load Types store the same audio data; 8 header bytes differ | `linux/loadtype_banks.txt` |
| unpack budget table, refusal times, cost of reading every clip of an LZMA archive | `linux/unpack_budget.txt` |
| 6866 clips of a production project read and decoded; Unity versions read and refused | `linux/bundle_sweep.txt` (`files=19453 opened=11566 opened_with_clips=4016`) |
| a bundle out of Unity's cache is read natively (28 clips, none created by Unity, 4 compared with `GetData`, 28 frame counts checked) | `linux/gate_linux_player.txt`, `pixel7a/gate.txt`, `iphone11/gate.txt`: the `cache` and `vfs` lines |
| the phone table of the Performance Guide (call, ready, first mixed frame, all decoded, memory; Unity's own load of the same clips; Pixel 7a RSS) | the `device way=` lines of `pixel7a/gate.txt` and `iphone11/gate.txt`: medians of the five runs of a clip and mode, `block_ms`, `ready_ms`, `first_mix_ms`, `loaded_ms`, `clip_bytes`, `peak_clip_bytes_seen`, `rss_delta_kb` |
| relative error against Unity on the phones: 0 for PCM and ADPCM, 1.19e-4 for Vorbis, 5.57e-2 for MP3 | the four `compared=yes` lines of each phone's log, `rel_err` |
| an APK stores `.bundle` uncompressed and a bundle without an extension deflated; the first is read in place, the second refused | `android_build/apk_jar_probe.txt` |
| comment header: exit 139 and 134 before; 4.4 s and 2.0 GiB for a 2 GB vendor length; 1.0 s and 179 MiB for the oversized codebook | `linux/ogg_headers.txt`, the `before` rows (`peak_rss_kb` / 2^20 and / 2^10) |
| setup header: 3.0 GiB and 2.4 s to refuse (lookup values); 4.0 GiB and 16.1 s, and the file opened (residue class tables); exit 139 for the empty codebook, on 64-bit and 32-bit x86 | `linux/ogg_headers.txt` |
| the same on arm64: exit 138 where a byte count wrapped; 12.4 s for the class tables; the heap-buffer-overflow WRITE that ASan reports | `macos_m1/ogg_headers.txt` |
| real streams need at most 0.44 MiB of the 8 MiB setup budget; largest codebook 6561 entries, most in one stream 19391 | `linux/vorbis_setup_sizes.txt`, the three `summary` lines |
| eight changes of this round (the lookup table check, the budget, both, 15 submaps, the stack block, the empty codebook, the residue clamp, the float `lookup1_values`) each make a test fail when taken out | `linux/vorbis_setup_mutations.txt`: no line but `mutation=none` has `failed=none` |
| fuzzing: 361036 bundle inputs, 372973 bank inputs, 324795 + 885204 Ogg inputs, 1080084 generated streams (456563 opened and decoded), no report | `linux/fuzz.txt`, the `totals` line |
| header mutation finds nothing in the code before the fixes (1110129 and 1128799 inputs in 60 s each), the generator ends each of its two 60 s runs in a crash or a timeout | `linux/fuzz_setup_mode_check.txt` |

Not in any log here:

- The list of extensions Unity's Android build leaves uncompressed in an APK (`.unity3d`,
  `.ress`, `.resource`, `.obb`, `.bundle`, `.unityexp`): it is the `noCompress` line of the Gradle
  project Unity 6000.3.21f1 generated for the gate APK
  (`Library/Bee/Android/Prj/IL2CPP/Gradle/launcher/build.gradle`); the log only shows the two
  cases that were tried, `.bundle` and no extension.
- The 529 frames by which AudioToolbox and MediaCodec lead the built-in MP3 decoder (a
  constant in the code; the test `PlatformDecoder.KeepsTheBuiltInTimeline` checks the result
  of compensating for it).
- Some figures in comments of the source and in `Native~/ThirdParty/NOTICE.md` are rounded
  from earlier runs or in other units: "1.1 s and 177 MB" for the oversized codebook is the
  run of an earlier commit (this one's is in the table above); "4.2 GB" and "3.2 GB" there are
  the `peak_rss_kb` of the class-table and lookup-value files divided by a million (4199144 and
  3147400 KB in this log), which the documentation gives as 4.0 and 3.0 GiB; "8 MB" for the
  budget is 8 << 20 bytes.
- Sizes of files: "149", "163", "218", "230 bytes", "7 KB" and "about 1 KB" are the sizes of the
  fixtures `damaged_ogg_comment_count.ogg`, `…_comment_partial.ogg`, `…_residue_classdata.ogg`,
  `…_lookup*.ogg`, `…_codebook_entries.ogg` (6597 bytes) and `…_empty_codebook.ogg` (1174 bytes)
  under `Native~/Tests/fixtures`. The "4 GB" of the lookup table whose size wrapped is 65536 x
  16385 floats, computed; the log shows the crash (exit 138) and ASan's report of a write past
  a block of 262144 bytes. The "41 KB" of FMOD's packed setup table is the size of the array in
  `Native~/ThirdParty/fsb_vorbis_setups.inc`.
- A mutation check for the comment header fixes, the codebook entry limits, the frees on the
  error returns and the `dr_flac.h` guard: none was made. The entry limits have no test of
  their own any more: with them taken out, `Vorbis.OversizedCodebookIsRefusedAtOnce` still
  passes, because the setup budget refuses that file first. What they are for is the time an
  open takes (every entry is sorted); that is reasoning, with one unlogged measurement behind
  it (a codebook of 600000 entries, the most the budget lets through, took 40 ms to refuse
  without the limits; one of 65536 entries takes 4 ms).
- That the library inside the gate APK is the one named in the player's `build` line: Unity
  strips it, so sizes and SHA-256 differ (`android_build/apk_jar_probe.txt` shows the size in
  the APK); the GNU build IDs of the two were compared by hand and are equal for arm64-v8a and
  x86_64.
- The "3.4 GB" that the 480 KB archive of the Performance Guide unpacks to: it is what its
  generator was asked for (1.5 GB + 1.9 GB, `Native~/Tools/gen_hostile_bundle_fixtures.py`);
  the log shows that the archive is refused, not how large it would become.
- That decoder threads have 512 KB of stack on Apple platforms: that is the documented default
  for secondary threads there, not something measured here; the test decodes on a thread
  given that size.
- Android on arm64 other than the gate player on the Pixel 7a: an attempt to run binaries
  built by the NDK for arm64-v8a and armeabi-v7a under qemu-user failed before `main` for a
  good file too, so nothing is claimed from it.
- The gate app that did not run on the iPhone 11: in 2 of the 9 starts after a fresh install
  that `gate_ios.sh` or its steps made without a console, the app's process was there and no
  result had been written after 50 s and after 6 minutes; none of 8 starts with `--console`
  did that. These were counted in the session; the log is the ninth start, which ran
  (`started_once_more=no`). The one time its container was listed it held Metal caches and no
  Unity bundle cache: it had stopped after the renderer came up and before the bundle
  download, a stretch that includes starting the UNAudio engine. Which line it stopped at is
  not known. A system dialog over the app and a hang in the engine's start are both possible;
  neither was ruled out. Started again, the app ran both times. The display was on and the
  phone not locked each time it was looked at. `gate_ios.sh` still starts the app once more
  when this happens, to bring back the figures of the build, and ends such a run with exit
  status 3 (never 0, never `ok:`): a result with `started_once_more=yes` is one more
  occurrence of this, not a pass.
- Why the whole-song decode in the background takes longer on the iPhone 11 than Unity's own
  (822 ms against 292 ms in the log): decoder threads are given `QOS_CLASS_UTILITY` on Apple
  platforms (`Native~/Source/Core/Platform.cpp`), which was read in the code and not varied
  on the phone.
- The Ogg fuzz rounds run before this commit, and the two faults the generator found on the
  way to it (described at the end of `linux/fuzz.txt`).
- Figures in the documentation that are older than this directory (the output latency and
  mixer measurements, the device results of earlier versions).

## Running them again

```sh
cmake -S Native~ -B build -DCMAKE_BUILD_TYPE=Release -DUNAUDIO_BUILD_TESTS=ON && cmake --build build
S=Native~/Measurements/scripts
sh $S/run_tests.sh build/UNAudioTests Native~/Tests/fixtures
sh $S/unpack_budget.sh build/una_bundle_probe . /tmp/una_budget
sh $S/vorbis_seek_levels.sh . /tmp/una_seek f190814
sh $S/ogg_headers.sh . /tmp/una_ogg f190814          # takes 4 GB and a minute: it runs the code before the fixes
python3 -I $S/vorbis_setup_mutations.py . /tmp/una_mutations
sh $S/gate_selftest.sh /tmp/una_gate                 # 40 minutes: 48 cases, again for each of 53 mutants
sh $S/bench_native.sh build/una_bundle_probe <dir with bench_linux, bench_android, ...>
python3 $S/compare_unity.py build/una_bundle_probe <bundle> <dir of Unity's decodes> /tmp/una_cmp
```

The header comment of each script gives its arguments. `compare_unity.py`, `vorbis_variants.py`
and `mp3_bands.py` need numpy (and scipy, ffmpeg). The device gate player, for a phone:
`scripts/unity/README.md`.
