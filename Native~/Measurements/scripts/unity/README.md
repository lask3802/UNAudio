# How the benchmark and reference data were produced

These scripts live in a throwaway Unity project (6000.3.21f1) that takes the package from
this checkout (`"com.lask3802.unaudio": "file:<checkout>"` in `Packages/manifest.json`, and
`"testables": ["com.lask3802.unaudio"]`): `FixtureBuilder.cs` under `Assets/Editor`,
`BundleBench.cs` under `Assets/Bench` and `DeviceGate.cs` under `Assets/Gate` (the build methods create their scenes). The
native library built from the checkout goes to `Assets/Plugins/Linux/x86_64/libUNAudio.so`.
Everything runs headless (`-batchmode -nographics`).

1. Source signals: `python3 ../gen_signals.py <src>` and `python3 ../gen_song.py <src>/song.wav 120`
   (numpy). `raw_ogg.ogg` is `a44s.wav` encoded with any Vorbis encoder.
2. Import, build the Linux bundles and dump Unity's own decode of every clip
   (`AudioClip.GetData`, interleaved float32, `<bundle>__<clip>.f32`):
   `Unity -batchmode -nographics -quit -projectPath <proj> -executeMethod FixtureBuilder.All -srcDir <src> -outDir <out>`
3. Android and iOS bundles (the targets that keep MP3) and their reference decodes:
   `... -executeMethod FixtureBuilder.BuildMobile -outDir <out>`
4. The benchmark player: `... -executeMethod FixtureBuilder.BuildBenchPlayer -playerOut <dir>/bench.x86_64`,
   then `<dir>/bench.x86_64 -batchmode -nographics -bundle <out>/Linux/lz4/bench -runs 9 -benchOut <file>`.
5. EditMode tests: `Unity -batchmode -nographics -runTests -testPlatform EditMode -projectPath <proj> -testResults <xml>`.

`<out>` then holds `Linux/{lz4,lzma,raw}/{main,mini,sweep,bench}`, `Android/lz4/...`, `iOS/lz4/...`,
`ref/` and `ref_android/`. `bench_native.sh` wants the four benchmark bundles side by side as
`bench_linux`, `bench_android`, `bench_linux_lzma` and `bench_linux_raw`. The bundles and
reference decodes are not in the repository (about 200 MB); the fixtures under
`Native~/Tests/fixtures/bundles` are the `mini` set.

## The device gate player

`DeviceGate.cs` checks on a built player what the editor tests cannot: a bundle that came
through `UnityWebRequestAssetBundle` and Unity's cache, read by `UNAudioAssetBundles` and
compared with `AudioClip.GetData`; the bundle file inside the APK (`jar:file://`); and, on
the device's own output, time to ready, time to the first mixed frame and memory.

```
Unity -batchmode -nographics -quit -projectPath <proj> [-buildTarget Android|iOS] -executeMethod FixtureBuilder.BuildGate \
      -gateTarget Linux|Android|iOS -gateBundles <out>/<Linux|Android|iOS>/lz4 -gateCommit <commit> -playerOut <player path> [-gateDevelopment true]
<player>.x86_64 -batchmode -nographics -gateNull -gateOut <file>     # Linux, headless, Null device
sh ../gate_android.sh <gate.apk> <file>                               # a phone on adb
sh ../gate_ios.sh <Xcode project> <team id|auto> <device name|model> <file>   # on the Mac; works from ssh
sh ../gate_selftest.sh <scratch dir>                                  # the scripts against stand-ins for adb, launchctl, xcodebuild and devicectl
```

The Android build wants `libUNAudio.so` under `Assets/Plugins/Android/libs/<abi>/`, the iOS
build `libUNAudio.a` under `Assets/Plugins/iOS/`. `BuildGate` puts the bundle `main` into
StreamingAssets twice, as `gate_main` and as `gate_main.bundle`: Unity's Android build
stores only a few extensions uncompressed in the APK (`.bundle` among them), so the first
copy is deflated and can only be read through Unity, the second can be read in place.

`gate_ios.sh` needs nobody at the Mac: from a remote shell it runs itself as a one-off launchd
job in the session of the user logged in at the Mac's screen (where the login keychain with
the signing key is unlocked), relays the output and removes the job. `auto` takes the team
from a wildcard development profile already on the Mac, and a model such as `iPhone12,1`
finds the phone, so no name or id has to be typed or kept anywhere:
`ssh <mac> 'cd <dir> && sh gate_ios.sh <Xcode project> auto iPhone12,1 <file>'`. What still
has to be true: somebody is logged in at the Mac, the phone is attached, paired, unlocked and
in Developer Mode, and a profile that covers the phone exists (`GATE_ALLOW_PROVISIONING=1`
lets Xcode make one; without it the developer account is not touched).

Reading a result:

- The first line, `build`, is what the player was built from: the commit given as
  `-gateCommit` and the SHA-256 of each native library that went into the Unity project. The
  scripts' own header only says where and when they ran. Unity's Android build strips the
  library it puts into the APK, so the file in the APK is smaller and has another SHA-256 (the
  arm64 one: 8.6 MB given, 0.8 MB in the APK): to check that a device ran this build, compare
  the GNU build ID (`readelf -n`), which stripping keeps.
- Exit status of the scripts: 0 is a whole result of this run (it begins with `build` and
  ends with `gate=done`), and from the app's first start. `gate_ios.sh` ends with **3** when
  it has a whole result but only of a second start: no result had come by a third of the wait
  and it started the app again; the header then says `# started_once_more=yes`, and the
  script does not print `ok:`. That is not a pass. With a Development build
  (`-gateDevelopment true`), a first start that gives no result is the stall seen on the
  iPhone 11: the Local Network prompt that iOS shows when the build's player connection starts
  its broadcast, which stops Unity until it is answered (`Documentation/AssetBundleAudioClips.md`,
  section 7.2); count such a run as one more occurrence of it, whatever the second start's
  figures say. A non-Development build has no player connection, so there the cause is not
  known and has to be looked for. Anything else is 1 (2 for wrong
  arguments).
- Exit status 0 is not a verdict on the checks, and nothing the scripts print is one. Their
  closing summary only finds lines that say `error=` or `failed`, which is how a section that
  could not run reports itself. A check that ran and failed is a value in its own line, and
  these have to be looked at, by a person or by whatever consumes the result:
  - `vfs engine=manual init=` that is not `Ok`; a `device init=` line (written only when the
    engine did not start on the device's output: the device section then ends there, with no
    `device way=` lines at all, so lines that are missing count too: 35 `device way=unaudio_file`
    and 5 `device way=unity_audioclip` in a whole run of this player);
  - `vfs loaded=` and `frames_match=` below the number of clips (per clip: `loaded=False`,
    `frames_match=False`), and `file ... loaded=` below its count;
  - `unity_had_clip_after_unaudio_load=True`;
  - a `rel_err` that is not what the format gives (0 for PCM and ADPCM, about 1e-4 for Vorbis,
    about 6e-2 for MP3 against Unity's decoder; the measured values are in
    `Documentation/AssetBundleAudioClips.md`, section 6.4);
  - `first_mix_ms=-1` (the voice did not start within 2 s), `starved` or `xruns` above 0;
  - in the `device way=seek_ahead` lines (a Decode clip played as soon as it is Ready and sent
    to 2 s before its end or to its middle; three clips, two targets, three runs: 18 lines, 12
    for a bundle without MP3) a `silence_ms` far above a device period: the voice waited for
    the decode, which is what these lines are there to show (`in_order_to_target_ms` is how
    long it would have waited for the decode from the start of the clip), or `started=no`;
  - in the `device way=release_in_fade` lines (a clip released while its only voice fades out
    over 250 ms; 6 lines, 3 without MP3) a `starved` above 0 (the fade was cut), a
    `decode_ended_ms` or `clip_freed_ms` of -1 (not seen within 5 s), or `started=no`;
  - an `exception_logged=` line (an exception Unity logged while the player ran).

  This list is what the player writes today, not a complete definition of failure: there is
  no single pass or fail line in a result.
- The last line is `gate=done`, or `gate=aborted ...` when an exception stopped the player.
  The player deletes an earlier result when it starts and writes its file whole before it logs
  that line; the scripts remove the app before they install it (reinstalling keeps an app's
  data) and exit non-zero unless the result begins with `build` and ends with `gate=done`.
- `gate=done` says the run reached its end, not that every check passed (see above): a
  section that could not run says so in its own line, and the scripts print those lines. On
  Android `file name=no_extension open=error` is expected (the deflated copy).
- `vfs clip=...` lines: `compared=yes` is a sample-by-sample comparison with
  `AudioClip.GetData`, made only for 44.1 kHz stereo Decompress On Load clips (4 of the 28
  in the `main` bundle); the other lines check that the clip loads and, in `frames_match`,
  that its length is Unity's (converted to the engine's rate where the clip has another).
- Memory: `rss_delta_kb` is read from `/proc` and says `unavailable` on iOS, where the only
  memory figure is `clip_bytes`, UNAudio's own count of what its clips hold.
- The player is not a Development build unless `FixtureBuilder.BuildGate` was given
  `-gateDevelopment true` (`dev=` in the `unity=` line says which); the logs of 2026-11-30 and
  earlier come from Development builds. No build connects to a profiler or debugger, whatever
  the editor's Build Settings say: `FixtureBuilder` switches Autoconnect Profiler, Script
  Debugging, Wait For Managed Debugger and Deep Profiling Support off in the project it runs in,
  and they stay off. The Android script reads the result with `run-as`, which
  only a Development build allows, or from the app's external files directory when the file
  is not in the internal one (a non-Development build, and the Pixel 7a's Development build):
  `result_from=` in the header says which.
  UNAudio's native timings are not affected; Unity's own `AudioClip` load times, printed for
  scale, and managed overhead may differ from a release build of a game.
