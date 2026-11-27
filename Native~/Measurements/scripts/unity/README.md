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
      -gateTarget Linux|Android|iOS -gateBundles <out>/<Linux|Android|iOS>/lz4 -playerOut <player path>
<player>.x86_64 -batchmode -nographics -gateNull -gateOut <file>     # Linux, headless, Null device
sh ../gate_android.sh <gate.apk> <file>                               # a phone on adb
sh ../gate_ios.sh <Xcode project> <team id> <device name> <file>      # on the Mac, in its own Terminal
```

The Android build wants `libUNAudio.so` under `Assets/Plugins/Android/libs/<abi>/`, the iOS
build `libUNAudio.a` under `Assets/Plugins/iOS/`. `BuildGate` puts the bundle `main` into
StreamingAssets twice, as `gate_main` and as `gate_main.bundle`: Unity's Android build
stores only a few extensions uncompressed in the APK (`.bundle` among them), so the first
copy is deflated and can only be read through Unity, the second can be read in place.
