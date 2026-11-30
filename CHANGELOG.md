# Changelog

All notable changes to this project will be documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

### Added

- Linux native PipeWire backend (`PipeWireDevice.cpp`, `UNA_BACKEND_PIPEWIRE = 8` / `UNAudioBackend.PipeWire`) loaded dynamically via `dlopen("libpipewire-0.3.so.0")` so `libUNAudio.so` carries zero hard runtime dependency on PipeWire and automatically falls back to ALSA (`LinuxDevice.cpp`, override via `UNAUDIO_LINUX_BACKEND=pipewire|alsa`). Uses a process-wide shared `pw_thread_loop`/`pw_context` (`PwRuntime`, eliminating per-Open libpipewire context leaks), RT process callback (`PW_STREAM_FLAG_RT_PROCESS`), `pw_stream_get_time_n()` presentation timestamps, live `latencyFrames` / `periodFrames` reporting, `seq_cst` Dekker `GateRender()` teardown, and automatic disconnect recovery — both while playing and while suspended (`pw_core_events.error` + stream `ERROR`/`UNCONNECTED` → `UNA_EVENT_DEVICE_LOST` → 3× PipeWire retry → ALSA fallback → `UNA_EVENT_DEVICE_CHANGED`, plus 5-second background probing to automatically return from fallback ALSA to native PipeWire once the daemon comes back).
- Native C ABI v3 (`UNA_API_VERSION 3`): added `int64_t device_xruns` to `una_stats` (`UNAudioStats.DeviceXRuns`) implemented across PipeWire (`pw_time.ticks` gaps + callback budget overruns), ALSA (`EPIPE` + wall-clock stalls `> 2 × max(buffer, 2 × period)` to catch long stalls on virtual `pipewire-alsa`), Android Oboe (`getXRunCount()`, preserving `liveXruns_` into `closedXruns_` across stream reopens), and Apple CoreAudio (`mSampleTime` gaps), plus `UNA_EVENT_DEVICE_LOST = 21` (`UNAudioEngine.DeviceLost`).
- Linker version script (`Native~/Source/Engine/unaudio.map`) on Linux and Android so `libUNAudio.so` strictly exports only the 36 `una_*` C ABI symbols (0 stray C++ symbols).
- `option(UNAUDIO_PIPEWIRE "Build Linux native PipeWire backend (dlopen)" ON)` in `Native~/CMakeLists.txt` requiring `libpipewire-0.3>=0.3.50` (`FATAL_ERROR` if missing when ON, preventing silent degradation to ALSA-only builds).
- Automated Linux regression & reproducibility tooling: `Native~/Tests/test_linux_pipewire.sh` (7-step suite: symbols/DT_NEEDED, PipeWire engine probe, F3 non-exclusive low-latency asserting `backend=8`, forced ALSA, `dlopen` failure fallback, F2 active disconnect recovery, and N1 suspended-disconnect resume recovery verifying `EVENT UNA_EVENT_DEVICE_LOST` occurs after `PASS suspend`; passes 7/7 on Release, TSan, and ASan with strict third-party-only ALSA suppressions and 0 UNAudio suppressions), `Native~/Tests/run_linux_soak.sh` (reproducible pinned-sink 30-minute soak runner with real `/proc` `VmRSS`/`RssAnon`/`VmHWM` + `pw-top` monitoring), headless PipeWire + WirePlumber CI job in `.github/workflows/native-build.yml`, `Native~/Tests/gen_bench_fixtures.sh`, `Samples~/FieldBench/` (`UNAudioFieldBench.cs`, `UNAudioAcousticBench.cs` guarded behind `UNA_NATIVE_ACOUSTIC_CAPTURE` so default Package Manager imports compile cleanly without native capture plugins, `pair_linux_acoustic.py` for Linux Unity onset pairing, plus test-only capture sources under `NativeCapture~/` including `una_ios_field_v3.mm`, registered in `package.json`), and `una_device_probe field / disconnect / loopback / listen / openclose` subcommands (24-sample 2 kHz matched-filter onset detector with randomized inter-trial phase jitter; note: `loopback` on `pipewire-alsa` monitor path is not yet delay-calibrated).
- Development/Editor safety check in `UNAudioClip` (`CheckBorrowedSource`) that logs an error if a `borrow = true` `TextAsset` is destroyed (e.g. via `AssetBundle.Unload(true)`) before `clip.IsSourceReleased`.

### Fixed

- PipeWire `exclusive = true` no longer sets `PW_STREAM_FLAG_EXCLUSIVE` (which blocked other desktop apps from using the sink); instead it requests a shared 128-frame graph quantum via `node.latency`.
- PipeWire `Start()` now holds the PipeWire thread-loop lock continuously across `announcePending_`, `OnDeviceChanged()`, `renderEnabled_ = true`, and `stream_set_active(true)`, closing the window where a format change could be missed.
- Removed `SetCurrentThreadRole(AudioRealtime)` from the PipeWire RT data callback (only sets thread name; thread priority is delegated to PipeWire `module-rt` / `rtkit`).
- Fixed zero-delay sink `latencyFrames` tracking (`latencyMeasured_` flag) and made `Engine::GetClock()` compute `AudibleNow(const ClockSnapshot&, int64_t)` from the same clock snapshot so `audible_frame` never exceeds `mix_frame` on zero-delay synthetic sinks even under TSan.
- Linux disconnect recovery (`LinuxDevice.cpp`): fixed suspended PipeWire disconnect (N1) so `SignalLost()` records pending loss while stopped and `Start()`/`Resume` emits `OnDeviceLost()`, tears down the dead stream, and recovers instead of failing permanently with `UNA_E_DEVICE`; fixed `recoveryMutex_` vs PipeWire loop lock inversion (N4) by closing discarded streams outside `recoveryMutex_`; added 5-second background probing to return to PipeWire after ALSA fallback (N5).
- Linux ALSA backend (`AlsaDevice.cpp`): update live `measuredLatencyFrames_` from `snd_pcm_delay()` in `PresentTimeNs()` (fixing 2× under-reporting on `pipewire-alsa`), emit `OnDeviceLost()` on reconnect, expose `XRunCount()` counting both `EPIPE` and wall-clock stalls `> 2 × max(buffer, 2 × period)` (N6, catching long stalls on `pipewire-alsa` without false positives in the 1×–2× range), use 2-period buffering for low-latency/exclusive, use overflow-safe `FramesToNs()`, and support `UNAUDIO_ALSA_DEVICE`.
- Android Oboe backend (`OboeDevice.cpp`): accumulate `liveXruns_` into `closedXruns_` before reopening streams in `OnStreamError()` so `device_xruns` never decreases across stream restarts (N7).
- CI & probe checks (N9): fixed `.github/workflows/native-build.yml` `! readelf ... | grep` `set -e` pitfall; strengthened `test_linux_pipewire.sh` Step 3 to force `UNAUDIO_LINUX_BACKEND=pipewire` and assert `backend=8` on both streams; tightened `device_probe` resume check to assert `|ppm| < 2000`.
- Native seek tests (`test_formats.cpp`, `test_stream.cpp`): drain the queued `Seek` command on `ManualEngine` with one `Render()` call before sleeping 50 ms for `StreamService` refill, fixing the seek-before-render race (verified at HEAD: 93/93 on Linux Rel/ASan/TSan, plus 93/93 & `StreamLoopAndSeekMatchDecoded` 5/5 repeat PASS on both Pixel 7a and iPhone 11; Waydroid arm64 92/93 was recorded before `9bdf68d` and has not been re-run).

### Verified

- Native & Linux regressions: 93/93 gtest PASS at HEAD across Linux (Release / ASan+UBSan / TSan), Android Pixel 7a (93/93 + `StreamLoopAndSeekMatchDecoded` 5/5 PASS; an earlier pre-`9bdf68d` 3× repeat had 1/3 failure), iPhone 11 (93/93 + `StreamLoopAndSeekMatchDecoded` 5/5 PASS), plus macOS M4 (Apple Clang 0 warnings), Waydroid x86_64 (93/93; arm64 `ndk_translation` recorded 92/93 before `9bdf68d` and has not been re-run), and iOS Simulator; `test_linux_pipewire.sh` **7/7 PASS** on Release, TSan (suppressing only third-party `libasound` `snd_pcm_area_copy`/`snd_pcm_sw_params_current`, 0 UNAudio suppressions), and ASan/LSan (suppressing only third-party `_snd_pcm_pipewire_open`, 0 UNAudio leaks); `una_device_probe openclose 10` under `ASAN_OPTIONS=detect_leaks=1:halt_on_error=1` (`OPENCLOSE_OK cycles=10`, `exit=0`, 0 leaks); strictly 36 `una_*` / 0 other symbols on Linux & Android; Unity 6000.3 EditMode 32/32 PASS (`UNA_API_VERSION 3`).
- Real hardware field benchmarks across all 5 target environments (strictly distinguishing backend-reported presentation + scheduling latency from real physical speaker→mic acoustic loopback; AssetBundle `TextAsset.GetData<byte>()` makes zero proportional `byte[]` copy with Editor Mono wrapper allocation `< 2048 B`; raw benchmark logs are archived outside this package repo):
  - **Physical acoustic loopback (20/20 trials on all 3 platforms, flat-top 10 ms 2 kHz burst with 0.5 ms Hann rise / 2.0 ms Hann fall + 24-sample quadrature matched filter; shared capture/air offset cancels in the same-path `Unity − UNAudio` delta; reported ratios include shared residual offset and compare differing Unity configs)**:
    - **iOS iPhone 11 (`AVAudioSessionModeDefault` AND `AVAudioSessionModeMeasurement`)**:
      - **`AVAudioSessionModeDefault`** (Unity IL2CPP App, `PlayAndRecord | DefaultToSpeaker | ModeDefault`, 48 kHz RemoteIO 128f; 10-trial null control 0/10 FP): UNAudio **19.57 ms** p50 (`18.33–20.72`, raw 25.32, input sub −5.86, reported 16.26, offset +3.31 ms) vs Unity `AudioSource` (FMOD default 24 kHz 1024×4) **181.70 ms** (`152.16–192.10`, raw 185.67, sub −4.08) — same-path delta **+162.13 ms** (measured ratio **9.28×**), `+8.82 ms` above `ModeMeasurement` (`10.75 ms`), tracking the `+7.65 ms` CoreAudio `outputLatency` shift (`10.10` vs `2.46 ms`). Untouched `CategorySoloAmbient` and `CategoryPlayback + ModeDefault` report identical `live_lat = 12.77 ms` @ 128f / `11.44 ms` @ 64f (pure `CategoryPlayback` acoustic without mic and native 64f `ModeDefault` were not directly measured).
      - **`AVAudioSessionModeMeasurement`**: Native UNAudio RemoteIO 64f **8.57 ms** p50 (`8.15–9.57`, raw 12.49, reported 6.51), RemoteIO 128f **10.91 ms** (`9.65–11.84`, raw 14.61, reported 8.68); same-path Unity IL2CPP comparison: UNAudio **10.75 ms** (`9.40–11.99`) vs Unity `AudioSource` (24 kHz 1024×4) **177.88 ms** (`143.17–183.16`) — same-path delta **+167.12 ms** (measured ratio 16.55×).
    - **Android Pixel 7a** built-in speaker → built-in mic (AAudio LowLatency Input `getTimestamp(CLOCK_MONOTONIC)` subtracting ~6.4–7.2 ms input HAL delay): Native UNAudio (AAudio MMAP 96f) **26.23 ms** p50 (raw 33.43, reported 14.21). Same-path Unity IL2CPP APK comparison: UNAudio **25.25 ms** vs Unity `AudioSource` (`BestLatency` 256×4, FMOD ring estimate 22.67 ms) **103.80 ms** (~70–81 ms above FMOD ring estimate, source unattributed) — same-path delta **+78.54 ms** (measured ratio 4.11×).
    - **Linux** desktop speakers (ALCS1200A) → Logitech C510 (`hw:3,0`, direct ALSA capture subtracting ring + filter half-window ~0.71–0.98 ms): PipeWire 128f **21.15 ms** p50 (raw 21.90, reported 4.47), PipeWire 256f **24.48 ms** (raw 24.93, reported 7.09), ALSA fallback 256f **39.84 ms** (raw 40.57, reported 24.78). Same-path Unity Standalone Player comparison (paired via `Samples~/FieldBench/pair_linux_acoustic.py`): UNAudio **23.93 ms** vs Unity `AudioSource` (FMOD 48 kHz 1024×4) **89.52 ms** — same-path delta **+65.59 ms** (measured ratio 3.74×).
  - Linux x64 (Omarchy 7.2, PipeWire 1.6.9, default sink G535 USB, non-RT `TS nice 0`): PipeWire 256f backend-reported 15.96 ms / present p50 18.09 ms (128f 13.31 / 15.51 ms), ALSA fallback 31.98 ms, Unity Standalone Player OK.
  - Android Pixel 7a (Tensor G2, Android 17): AAudio MMAP LowLatency burst 96, backend-reported 14.12 ms / present p50 13.64 ms, 60 s Oboe logcat 0 xruns + HEAD 60 s Oboe check (including N7) `FIELD BENCH OK` (30,869 cb, 0 xrun), OpenSL ES fallback & Unity IL2CPP APK OK.
  - iPhone 11 (A13 Bionic, iOS 26.5): RemoteIO 128f backend-reported 12.77 ms / present p50 15.70 ms (60 s +15.1 ppm / DLL step p99 0.0006 ms / 0 starved), 64f 11.44 / 14.29 ms (15 s), suspend/resume & Unity IL2CPP App OK.
  - Waydroid (Android 13): AAudio Shared/None (burst 960, 40.00 ms) + Unity IL2CPP APK OK; macOS M4 (7.40 ms CoreAudio) & iOS Simulator (26.3 native + 18.3 Unity IL2CPP App) OK.
  - Long-run soaks with API v3 `una_stats.device_xruns`:
    - **Android Pixel 7a — 30-min `FIELD BENCH OK` (0 failed)**: AAudio MMAP 96f = 2.0 ms, 18–19 concurrent voices + 7,199 SFX, natural system loadavg 3.99–5.40 (no external stress workers): **900,878 callbacks, 0 device_xruns, 0 starved, 0 steady discontinuities, 0.0 ppm drift, 1.585% avg CPU, VmRSS 42.3 → 45.6 MiB** (+3,424 kB; ~2.6 MB explained by probe `ClockSample` vector, remainder unattributed).
    - **iOS iPhone 11 — 10-min `IOS_SOAK_OK` (0 failed)**: `AVAudioSessionCategoryPlayback` + `AVAudioSessionModeDefault`, RemoteIO 128f (live 12.77 ms), 1 streaming BGM + 16 looping voices + 2,399 SFX: **225,161 callbacks, 0 device_xruns, 0 starved, 0 dropped, 0 steady discontinuities, +17.7 ppm drift, DLL p99 0.0029 ms, 0.614% avg / 4.84% peak CPU, real `mach_task_basic_info` RSS 55.9 → 56.5 MiB** (+576 kB).
    - **Linux — NO 0-xrun passing 30-minute soak yet on non-RT `TS nice 0` (`ulimit -r = 0`)**: two reproducible 30-minute pinned-ALCS1200A runs via `Native~/Tests/run_linux_soak.sh` stayed locked at 48 kHz / 256f (15× `pw-top`) with real changing `/proc` `VmRSS` and flat glibc `heap_uord_kb` (`20494` / `20494→20498 kB`), 0 starved, 0 dropped, 0 backwards, but exited `FIELD BENCH FAILED (2 failed)` due to non-RT scheduling preemptions (4× nice-10 sha256 loadavg 3.90–14.58: `337,774` cb, `1 xrun` / `1 disc` at `loadavg=12.71`, VmRSS 56.8 → 62.6 MiB; natural desktop loadavg 3.04–8.86: `337,764` cb, `6 xruns` / `1 disc`, `cpu_peak=127.6%`, VmRSS 35.0 → 39.1 → 30.7 MiB). Earlier `linux_soak_30m.log` (4 xrun, 2 disc, constant `79,628 kB` RSS suspicious monitoring defect, inferred ~44.1 kHz/128 mid-run shift) is superseded; an early `run_g535_soak.sh` attempt aborted at 2 s due to an argument-order error (`duration_s=0.0`).

## [2.1.0] - 2026-10-24

### Added

- MP3 (MPEG-1/2/2.5 Layer III, dr_mp3) and FLAC (4–32-bit, up to 8 channels, dr_flac) decoding in decode and stream mode, detected from the content. MP3 is gapless (LAME / Lavf / Lavc Info tags; matches ffmpeg sample for sample); seeking is sample-exact in both. The importer override now also covers `.mp3` and `.flac`.
- SIMD mixer: SSE2 and NEON kernels for the 1:1 and cubic paths, int16 conversion, the master stage and the resampler's dot product, each tested against a scalar reference (`UNAUDIO_SIMD=OFF` builds the scalar path). On x64 with 64 voices, 1.6–1.9× faster for 1:1 voices and about 2× for cubic and live resampling; 256 stereo 1:1 voices gain 1.2× (memory bound).
- Stream failures reach C#: `UNA_E_DECODE`, `UNA_EVENT_VOICE_ERROR` (value = `una_result`) followed by `VOICE_ENDED` at the frame after the last decoded one; `UNAudioEngine.VoiceError`, `UNAudioVoice.Error`, `UNAudioPlayer.Error` / `LastError`. Covers open and seek failures and data that stops decoding before the length counted at load (corruption the format can detect, borrowed bytes changed after load); files truncated before loading fail to load or load shorter instead. See the per-format table in `Documentation/API.md`.
- Preload: `UNAudioAsset.PreloadAudioData` (importer option) starts the shared clip once the asset is loaded and the engine is running; `UNAudioAssetBundles.PreloadAsync(bundle)`.

### Fixed

- Android (Oboe): `SL_IID_*` constants exported from executables crashed ARM translation at load; `isMMapUsed` on OpenSL ES streams crashed; legacy AAudio's frozen early timestamps were taken as anchors (audible clock 90–130 ms off); anchors on resampled streams jittered by ~7 ms.
- `una_get_device_info` returned the latency from Init although the Android backend refines it later; the clock counted ordinary jitter on tiny (2-frame) callbacks as discontinuities.
- Apple: the iOS static plugin was built without warnings, `-O3` or hidden visibility; the null device thread ran at default QoS.
- NaN in the mix becomes silence instead of reaching the device.
- tvOS / visionOS use `__Internal` like iOS.

### Verified

- macOS (M4, arm64 NEON and x86_64 under Rosetta), iOS 26.3 / 18.3 simulators and the Android emulator (x86_64 native, arm64 under ARM translation), in addition to Windows and Linux (ASan, TSan); Unity EditMode on Windows and macOS; a Unity Android player on the emulator. 93 native tests, 32 Unity EditMode tests.

## [2.0.0] - 2026-10-24

Complete rewrite. Nothing from 0.1.0 is API compatible.

### Added

- Native engine with a C ABI (`una_*`, `Native~/Include/unaudio.h`): separate clips and voices, generation-checked handles, lock-free command/event queues, an audio thread that never locks, allocates or decodes.
- Sample-accurate scheduling of play / stop / pause / resume / seek / volume / pan / pitch / bus pause at any dsp frame, independent of buffer size; optional catch-up for late starts.
- Output clock: per-callback presentation timestamps smoothed by a delay-locked loop; per-voice timeline segments give latency-compensated, monotonic "audible" positions (negative before a scheduled start).
- Async decoding on a native worker pool: Ogg Vorbis (stb_vorbis) and WAV (PCM 8/16/24/32, float 32/64, EXTENSIBLE); playable after the first 8192 frames; int16 or float32 storage; polyphase windowed-sinc resampling to the device rate with sample-exact seeking; surround downmix.
- Streaming mode for long music: per-voice block ring filled by a stream thread, seek and loop without timeline drift.
- Mixer: 1:1 fast path, cubic interpolation for pitch / live resampling, exact linear ramps, 16 buses, master, peak and CPU statistics.
- Backends: WASAPI (IAudioClient3 shared / exclusive, MMCSS, default-device follow), CoreAudio (AUHAL / RemoteIO), Oboe (AAudio / OpenSL ES), ALSA, plus Null (real-time paced) and Manual (caller-driven) devices.
- Unity layer: `UNAudioEngine` (PlayerLoop driven, editor reload/play-mode safe), `UNAudioClip` (TextAsset / NativeArray / byte[] / span / file; zero managed copy from AssetBundles; optional borrow), `UNAudioVoice`, `UNAudioClock`, `UNAudioAsset`, `UNAudioAssetBundles`, `UNAudioPlayer`.
- `.ogg` / `.wav` importer override that stores the original bytes untouched.
- Tests: 58 native gtest cases (also run under ASan and TSan on Linux); 20 Unity EditMode tests including an import → AssetBundle → load → decode → sample-exact playback round trip.
- Tools: `una_device_probe` (real device latency), `una_bench` (mixer throughput).

- `una_set_suspended` / `UNAudioEngine.SetSuspended`: stop the output stream without tearing the engine down; the Unity layer suspends on `OnApplicationPause` (`SuspendWhenPaused`).

### Fixed

- stb_vorbis 1.22 residue type 2 decoding of streams with more than two channels (5.1 files decoded as noise).
- stb_vorbis rebuilt its global CRC table on every open, racing with decoders on other threads (found with TSan).

### Changed

- Native sources moved to `Native~/` so Unity no longer imports C++ files into the project.
- Minimum Unity version is 6000.0.

### Removed

- 0.1.0 scaffolding: MP3 / FLAC decoder stubs, `UNAudioSource`, `UNAudioListener`, `UNAudioBridge`, old samples and tests.

## [0.1.0] - 2026-02-19

- Initial scaffold (stub decoders and outputs).
