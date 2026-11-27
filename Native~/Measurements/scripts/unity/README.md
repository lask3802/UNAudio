# How the benchmark and reference data were produced

These two scripts live in a throwaway Unity project (6000.3.21f1) that takes the package from
this checkout (`"com.lask3802.unaudio": "file:<checkout>"` in `Packages/manifest.json`, and
`"testables": ["com.lask3802.unaudio"]`): `FixtureBuilder.cs` under `Assets/Editor`,
`BundleBench.cs` under `Assets/Bench` on an object of the scene `Assets/Bench.unity`. The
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
