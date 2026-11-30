# Changelog

All notable changes to this project will be documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

### Added

- **AudioClips straight out of AssetBundles, with their ordinary Unity import settings.** The native engine reads the bundle itself (UnityFS archives stored raw, LZ4 or LZMA; serialized file format 22 with or without type trees), takes the clip's FSB5 bank into native memory and decodes it there: PCM16 and IMA ADPCM in place, Vorbis rebuilt as Ogg from FMOD's setup-header table (161 setups, 41 KB LZMA-packed), MP3 with FMOD's frame padding removed. No AudioClip is created by Unity and no managed copy of the audio is made. Checked against `AudioClip.GetData` on bundles built by Unity 6000.3.21f1 for Linux and Android: PCM and ADPCM equal sample for sample at 16 bits, Vorbis very nearly (its error is in the report) at zero lag, MP3 with the same frame count at zero lag (its sample values differ from Unity's decoder, and match ffmpeg). Also read, on Linux only: the Android and iOS bundles of a production project on Unity 6000.0.47f1 to 6000.0.60f1. What was run where, every measured figure and the log it comes from are in one document, `Documentation/AssetBundleAudioClips.md`; this changelog does not repeat them.
  - C#: `UNAudioBundle` (opens a bundle file natively; Unity never loads it) and `UNAudioAssetBundles.LoadClip` / `LoadClipAsync(AssetBundle, name)`, which now take AudioClip assets by reading the bundle's object table and the clip's bank through `AsyncReadManager` from `archive:/CAB-<md4(bundle name)>/` into native buffers. `GetAudioClips`, `CanReadNatively`, `GetNativeReadError`, `UNAudioBundleClipInfo`. A bundle that cannot be read this way says why, before Unity is asked to load the AudioClip.
  - Native C ABI v4 (`UNA_API_VERSION 4`, 44 exported symbols): `una_bundle_open_file` (also a range inside a file, and `jar:file://<apk>!/<entry>` for APK entries stored without compression, which Unity's Android build does for `.bundle` and a few other extensions but not for a bundle without an extension), `una_bundle_open_memory`, `una_bundle_close`, `una_bundle_clip_count`, `una_bundle_get_clip_info`, `una_bundle_get_clip_name`, `una_bundle_find_clip`, `una_clip_load_bundle`; `una_clip_load_memory` and `una_probe` accept FSB5 banks.
  - A bundle is treated as untrusted input. Every `Open` and every clip read has an unpack budget of max(2 MB, 16 x the file size), capped at 4 GB, checked before anything is unpacked, so the time and memory of a call follow the size of the file; a clip's bank is at most 512 MB; archive nodes and objects may not overlap. An LZMA archive is decoded in one forward pass per call. Legitimate bundles that compress better than 16:1 (mostly digital silence) are refused with `UnsupportedFormat`. This is a set of limits and tests, not a proof: see `Documentation/AssetBundleAudioClips.md` (section 6.5) for what was and was not verified.
  - `una_bundle_probe` developer tool (`list`, `extract`, `fsb`, `decode`, `file`, `engine`, `cost`, `sweep`) and 36 new gtests (129 in all at that point; 168 with those of the entries below) on bundles built by Unity 6000.3.21f1 (LZ4 + stripped Unity version, LZMA, uncompressed, no type tree, Android with MP3), on damaged archives, banks and Ogg files found by fuzzing, and on files built by reviewers to cost time or memory out of proportion to their size. Where they were run at this version, and where not, is in `Documentation/AssetBundleAudioClips.md` (section 2). The logs, and the scripts that produce every figure quoted there, are in `Native~/Measurements`.
- **`UNAudioLoadMode.Auto` / `UNA_LOAD_AUTO`.** The engine picks Decode or Stream for a clip once it has read its header: Stream when the PCM in the requested sample format would be larger than `UNAudioConfig.autoStreamBytes` (`una_config.auto_stream_bytes`, 0 = 4 MiB) and at least twice the size of the compressed data, Decode otherwise. `UNAudioLoadOptions.Auto`; `clip.Info.Mode` (`una_clip_info.mode`) reports the choice from Ready on. The default mode is still Decode. `una_config` keeps its size (the field takes one of the reserved slots).
  - On phones: a Unity IL2CPP player that loads the test bundle natively out of Unity's cache, compares it with Unity's own decode and loads clips through the phone's output device was run on a Pixel 7a and on an iPhone 11. The results are in `Documentation/AssetBundleAudioClips.md` (section 5.3), with two findings from the iPhone that are not explained yet (section 7): decoding a whole clip in the background is slower there than on the Pixel and than Unity's own blocking decode, and some starts of the player after a fresh install wrote no result until the app was started again (the gate script ends such a run with exit status 3, not as a pass). The native unit tests were not run on the phones.
- **A voice sent ahead of the decode is served first.** A Decode clip is playable while the rest of it is still being decoded; a voice that seeks, or starts (`UNAudioPlayParams.startFrame`), in a part that is not decoded yet used to get silence until the decode from the start of the clip reached it. The worker now decodes from that position first (a second decoder on the same data) and the frames in between afterwards, so the silence no longer grows with the distance. `clip.Info.DecodedFrames` (`una_clip_info.decoded_frames`) still means "decoded from the start without a gap". No API change. Behaviour, limits and measurements: `Documentation/AssetBundleAudioClips.md`, sections 3.4 and 4.3.
- **Releasing a clip ends the decode nobody will hear.** `clip.Dispose()` (`una_clip_release`) on a Decode clip that is still decoding used to leave the decode running to the end for as long as any voice held the clip, a voice fading out or one already stopped and not yet collected included. It now runs to the end only while a voice that was not told to stop plays the clip (`Play` then `Dispose` still plays the whole clip). Otherwise it ends at once, or as soon as the frames the fading voices can still reach are decoded, and the compressed data is freed then; the PCM stays until those voices end, as before. Voices of that clip that have ended are collected by the release itself (their handles become invalid then, not at the next update). No API change, and one change of behaviour that comes with it: a voice that is already fading out can be made to end sooner by another `Stop` or `StopAll`, not later. A longer fade used to start over from the gain the voice had reached; it is ignored now, because what the voice may still read of a released clip is settled by the first stop. Behaviour, limits and measurements: `Documentation/AssetBundleAudioClips.md`, sections 3.3 and 4.2.
- `UNAudioConfig.decoder` / `una_config.decoder` (`Auto`, `Software`, `Platform`): optional operating-system decoders for whole-clip decodes, AudioToolbox for MP3 on Apple platforms and MediaCodec for Vorbis and MP3 on Android, aligned to the built-in decoders' timeline. `Auto` stays on the built-in decoders, which measured faster than both (`Documentation/AssetBundleAudioClips.md`, section 6.3; AudioToolbox on an M1, MediaCodec in Waydroid, neither on a phone).
- Linux native PipeWire backend (`PipeWireDevice.cpp`, `UNA_BACKEND_PIPEWIRE = 8` / `UNAudioBackend.PipeWire`) loaded dynamically via `dlopen("libpipewire-0.3.so.0")` so `libUNAudio.so` carries zero hard runtime dependency on PipeWire and automatically falls back to ALSA (`LinuxDevice.cpp`, override via `UNAUDIO_LINUX_BACKEND=pipewire|alsa`). Uses a process-wide shared `pw_thread_loop`/`pw_context` (`PwRuntime`, eliminating per-Open libpipewire context leaks), RT process callback (`PW_STREAM_FLAG_RT_PROCESS`), `pw_stream_get_time_n()` presentation timestamps, live `latencyFrames` / `periodFrames` reporting, `seq_cst` Dekker `GateRender()` teardown, and automatic disconnect recovery (`pw_core_events.error` + stream `ERROR`/`UNCONNECTED` → `UNA_EVENT_DEVICE_LOST` → 3× PipeWire retry → ALSA fallback → `UNA_EVENT_DEVICE_CHANGED`).
- Native C ABI v3 (`UNA_API_VERSION 3`): added `int64_t device_xruns` to `una_stats` (`UNAudioStats.DeviceXRuns`) implemented across PipeWire (`pw_time.ticks` gaps + callback budget overruns), ALSA (`EPIPE`), Android Oboe (`getXRunCount()`), and Apple CoreAudio (`mSampleTime` gaps), plus `UNA_EVENT_DEVICE_LOST = 21` (`UNAudioEngine.DeviceLost`).
- Linker version script (`Native~/Source/Engine/unaudio.map`) on Linux and Android so `libUNAudio.so` strictly exports only the `una_*` C ABI symbols (0 stray C++ symbols).
- `option(UNAUDIO_PIPEWIRE "Build Linux native PipeWire backend (dlopen)" ON)` in `Native~/CMakeLists.txt` requiring `libpipewire-0.3>=0.3.50` (`FATAL_ERROR` if missing when ON, preventing silent degradation to ALSA-only builds).
- Automated Linux regression & reproducibility tooling: `Native~/Tests/test_linux_pipewire.sh` (symbols/DT_NEEDED, PipeWire engine probe, non-exclusive low-latency, forced ALSA, `dlopen` failure fallback, and `pw-cli destroy` disconnect recovery), headless PipeWire + WirePlumber CI job in `.github/workflows/native-build.yml`, `Native~/Tests/gen_bench_fixtures.sh`, `Samples~/FieldBench/UNAudioFieldBench.cs`, and `una_device_probe field / disconnect / loopback` subcommands.
- Development/Editor safety check in `UNAudioClip` (`CheckBorrowedSource`) that logs an error if a `borrow = true` `TextAsset` is destroyed (e.g. via `AssetBundle.Unload(true)`) before `clip.IsSourceReleased`.

### Fixed

- Seeking in a damaged Ogg Vorbis stream (a standalone `.ogg` or a bundled Vorbis clip) could read and write out of bounds in Release builds, or never return: stb_vorbis guarded its seek state with asserts only. Those are run-time checks now and a failed seek leaves the decoder at the start of the stream.
- Opening a standalone `.ogg` whose headers cannot be trusted. What each cost before the fix (time and peak memory, from `Native~/Measurements/logs/linux/ogg_headers.txt` and `logs/macos_m1/ogg_headers.txt`) is in `Documentation/AssetBundleAudioClips.md`, section 6.5:
  - Comment header: a crash in Release builds (stb_vorbis freed pointers it had never set when an allocation failed), or seconds and gigabytes for a file of a few hundred bytes (a vendor length of 2 GB was allocated and filled a byte at a time). Its lengths are bounded by the input.
  - Codebook entries: a file of a few KB whose codebook declares millions of entries cost time and memory out of all proportion to its size. A codebook is bounded by 65536 entries, a stream by 262144.
  - Setup header allocations: a file of a few hundred bytes made stb_vorbis write past the end of a block on arm64, where the table was meant to be 4 GB (a byte count that wrapped, behind a float-to-int conversion that is undefined and differs from x86); other files of that size took gigabytes and seconds to refuse, or to open. What a stream keeps from its setup header on (codebook, floor, residue and mapping tables, the decoder's buffers) now comes out of one budget of 8 MiB (many times what the measured streams need), and a temporary block used while opening may not be larger than 8 MiB, `lookup1_values` is computed in integers, and a mapping holds the 16 submaps the format allows. A stream that goes beyond the budget is refused even when it is within the format.
  - Decoding: the decoder took up to 2 MB of stack for a residue, where the default stack of a secondary thread on Apple platforms is 512 KB (now allocated once at open); a floor or residue that named a sparse codebook with no entry in use made it read at address -4 (a crash at open on every platform, from a file of about 1 KB); a type 2 residue could read past its codebook entry at the end of a block.
  - What was and was not verified is in `Documentation/AssetBundleAudioClips.md` (section 6.5): the setup header was read field by field, and eight of the changes above were each taken out to see a test fail (`Native~/Measurements/logs/linux/vorbis_setup_mutations.txt`; the entry limits are not among them and no test fails without them); audio packet decoding was fuzzed, not audited, so a `.ogg` from an untrusted source should still be treated as a risk.
- FLAC: a seek in a truncated file converted the result of a division by zero to an integer (undefined behaviour; the value was clamped to the same range either way).
- PipeWire `exclusive = true` no longer sets `PW_STREAM_FLAG_EXCLUSIVE` (which blocked other desktop apps from using the sink); instead it requests a shared 128-frame graph quantum via `node.latency`.
- PipeWire `Start()` now holds the PipeWire thread-loop lock continuously across `announcePending_`, `OnDeviceChanged()`, `renderEnabled_ = true`, and `stream_set_active(true)`, closing the window where a format change could be missed.
- Removed `SetCurrentThreadRole(AudioRealtime)` from the PipeWire RT data callback (only sets thread name; thread priority is delegated to PipeWire `module-rt` / `rtkit`).
- Fixed zero-delay sink `latencyFrames` tracking (`latencyMeasured_` flag) and made `Engine::GetClock()` compute `AudibleNow(const ClockSnapshot&, int64_t)` from the same clock snapshot so `audible_frame` never exceeds `mix_frame` on zero-delay synthetic sinks even under TSan.
- Linux ALSA backend (`AlsaDevice.cpp`): update live `measuredLatencyFrames_` from `snd_pcm_delay()` in `PresentTimeNs()` (fixing 2× under-reporting on `pipewire-alsa`), emit `OnDeviceLost()` on reconnect, expose `XRunCount()`, use 2-period buffering for low-latency/exclusive, use overflow-safe `FramesToNs()`, and support `UNAUDIO_ALSA_DEVICE`.
- Native seek tests (`test_formats.cpp`, `test_stream.cpp`): drain the queued `Seek` command on `ManualEngine` with one `Render()` call before sleeping 50 ms for `StreamService` refill, eliminating cold-core / TSan false-starvation flakes without relaxing assertions.

### Verified

- (Recorded at API v3, before the AssetBundle AudioClip reader above; what was run for API v4 is listed in `Documentation/AssetBundleAudioClips.md`, section 2.) Native & Linux regressions: 93/93 gtest PASS across Linux (Release / ASan+UBSan / TSan), macOS M4 (Apple Clang 0 warnings), Android Pixel 7a, Waydroid (x86_64 & arm64), iOS Simulator, and iPhone 11; `test_linux_pipewire.sh` 6/6 PASS (Release + TSan disconnect 0 warnings); ASan 10× Open/Close 0 B leaked; strictly 36 `una_*` / 0 other symbols on Linux & Android; Unity 6000.3 EditMode 32/32 PASS (`UNA_API_VERSION 3`).
- Real hardware field benchmarks across all 5 target environments (note: presentation latencies below are backend-reported presentation + scheduling delay, NOT physical acoustic loopback; physical acoustic/analog loopback is unmeasured; Linux digital PipeWire monitor loopback verified 20/20 at 1.14 ms p50; AssetBundle `TextAsset.GetData<byte>()` makes zero proportional `byte[]` copy with Editor Mono wrapper allocation `< 2048 B`):
  - Linux x64 (Omarchy 7.2, PipeWire 1.6.9, G535 USB, non-RT `TS nice 0`): PipeWire 256f backend-reported 15.96 ms / present p50 18.09 ms (128f 13.31 / 15.51 ms), ALSA fallback 31.98 ms, Unity Standalone Player OK.
  - Android Pixel 7a (Tensor G2, Android 17): AAudio MMAP LowLatency burst 96, backend-reported 14.12 ms / present p50 13.64 ms, 60 s Oboe logcat 0 xruns, OpenSL ES fallback & Unity IL2CPP APK OK.
  - iPhone 11 (A13 Bionic, iOS 26.5): RemoteIO 128f backend-reported 12.77 ms / present p50 15.70 ms (64f 11.44 / 14.29 ms), 60 s +15.1 ppm / DLL step p99 0.0006 ms / 0 starved, suspend/resume & Unity IL2CPP App OK.
  - Waydroid (Android 13): AAudio Shared/None (burst 960, 40.00 ms) + Unity IL2CPP APK OK; macOS M4 (7.40 ms CoreAudio) & iOS Simulator (26.3 native + 18.3 Unity IL2CPP App) OK.
  - 30-minute CPU-loaded soaks with API v3 `una_stats.device_xruns`: Android Pixel 7a (AAudio MMAP 96f = 2.0 ms, 18–19 concurrent voices + 7,199 SFX + 2 CPU workers, loadavg ~4.5): **900,878 callbacks, 0 device_xruns, 0 starved, 0 steady discontinuities, 0.0 ppm drift, 1.585% avg CPU**; Linux G535 USB (PipeWire, 34–35 concurrent voices + 7,199 SFX + 12 sha256 CPU workers, non-RT `TS nice 0`, loadavg peak 16.57): **533,975 callbacks, 4 device_xruns (0.00075%, caught by v3 counter when graph quantum shrank under loadavg 14–16 without rtkit), 0 starved, 0 dropped, 0 backwards, VmRSS constant 79,628 → 79,628 kB (+0 kB)**.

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
