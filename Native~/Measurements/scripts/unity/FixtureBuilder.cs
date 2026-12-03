
using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Text;
using Unity.Collections;
using Unity.Collections.LowLevel.Unsafe;
using Unity.IO.LowLevel.Unsafe;
using UnityEditor;
using UnityEditor.SceneManagement;
using UnityEngine;

public static unsafe class FixtureBuilder
{
    static string Arg(string name, string def = null)
    {
        var a = Environment.GetCommandLineArgs();
        int i = Array.IndexOf(a, name);
        return i >= 0 && i + 1 < a.Length ? a[i + 1] : def;
    }

    // No player built here connects to a profiler or debugger, whatever the editor's Build
    // Settings say (Autoconnect Profiler, Script Debugging, Wait For Managed Debugger, Deep
    // Profiling Support): the options passed to BuildPlayer never ask for it either. The settings
    // stay off in the project afterwards. The bench player is still a Development build, so it
    // has a player connection; it just does not connect to a profiler or debugger.
    static void NoDebugConnection()
    {
        EditorUserBuildSettings.connectProfiler = false;
        EditorUserBuildSettings.allowDebugging = false;
        EditorUserBuildSettings.waitForManagedDebugger = false;
        EditorUserBuildSettings.buildWithDeepProfilingSupport = false;
    }

    static readonly AudioCompressionFormat[] Formats =
        { AudioCompressionFormat.Vorbis, AudioCompressionFormat.MP3, AudioCompressionFormat.PCM, AudioCompressionFormat.ADPCM };
    static readonly AudioClipLoadType[] Loads =
        { AudioClipLoadType.DecompressOnLoad, AudioClipLoadType.CompressedInMemory, AudioClipLoadType.Streaming };

    static string Short(AudioClipLoadType l) => l == AudioClipLoadType.DecompressOnLoad ? "dol" : l == AudioClipLoadType.CompressedInMemory ? "cim" : "str";

    static void Make(string srcDir, string src, string dst, AudioCompressionFormat fmt, AudioClipLoadType load,
                     float quality, int rate, StringBuilder log)
    {
        Directory.CreateDirectory(Path.GetDirectoryName(dst));
        if (!File.Exists(dst)) File.Copy(Path.Combine(srcDir, src), dst);
        AssetDatabase.ImportAsset(dst, ImportAssetOptions.ForceSynchronousImport);
        var imp = (AudioImporter)AssetImporter.GetAtPath(dst);
        var s = imp.defaultSampleSettings;
        s.loadType = load;
        s.compressionFormat = fmt;
        s.quality = quality;
        s.preloadAudioData = true;
        if (rate > 0) { s.sampleRateSetting = AudioSampleRateSetting.OverrideSampleRate; s.sampleRateOverride = (uint)rate; }
        else s.sampleRateSetting = AudioSampleRateSetting.PreserveSampleRate;
        imp.defaultSampleSettings = s;
        imp.forceToMono = false;
        imp.loadInBackground = false;
        imp.SaveAndReimport();
        var e = ((AudioImporter)AssetImporter.GetAtPath(dst)).defaultSampleSettings;
        log.AppendLine(string.Join("\t", dst, "req=" + fmt + "/" + load + "/q" + quality.ToString(CultureInfo.InvariantCulture) + "/r" + rate,
            "eff=" + e.compressionFormat + "/" + e.loadType + "/q" + e.quality.ToString(CultureInfo.InvariantCulture) + "/" + e.sampleRateSetting + "/" + e.sampleRateOverride));
    }

    public static void Import()
    {
        string srcDir = Arg("-srcDir");
        var log = new StringBuilder();
        {
            foreach (var src in new[] { "a44s", "b48m" })
                foreach (var f in Formats)
                    foreach (var l in Loads)
                        Make(srcDir, src + ".wav", $"Assets/Fix/Main/{src}_{f.ToString().ToLowerInvariant()}_{Short(l)}.wav", f, l, 0.7f, 0, log);
            foreach (var f in new[] { AudioCompressionFormat.Vorbis, AudioCompressionFormat.PCM, AudioCompressionFormat.ADPCM })
                Make(srcDir, "c48x6.wav", $"Assets/Fix/Main/c48x6_{f.ToString().ToLowerInvariant()}_dol.wav", f, AudioClipLoadType.DecompressOnLoad, 0.7f, 0, log);
            Make(srcDir, "raw_ogg.ogg", "Assets/Fix/Main/oggsrc_vorbis_cim.ogg", AudioCompressionFormat.Vorbis, AudioClipLoadType.CompressedInMemory, 0.5f, 0, log);
            // Bench: a 120 s song and a short effect, as a rhythm game ships them.
            Make(srcDir, "song.wav", "Assets/Fix/Bench/song_vorbis_cim.wav", AudioCompressionFormat.Vorbis, AudioClipLoadType.CompressedInMemory, 0.7f, 0, log);
            Make(srcDir, "song.wav", "Assets/Fix/Bench/song_vorbis_dol.wav", AudioCompressionFormat.Vorbis, AudioClipLoadType.DecompressOnLoad, 0.7f, 0, log);
            Make(srcDir, "song.wav", "Assets/Fix/Bench/song_vorbis_str.wav", AudioCompressionFormat.Vorbis, AudioClipLoadType.Streaming, 0.7f, 0, log);
            Make(srcDir, "song.wav", "Assets/Fix/Bench/song_adpcm.wav", AudioCompressionFormat.ADPCM, AudioClipLoadType.CompressedInMemory, 0.7f, 0, log);
            Make(srcDir, "song.wav", "Assets/Fix/Bench/song_pcm.wav", AudioCompressionFormat.PCM, AudioClipLoadType.DecompressOnLoad, 0.7f, 0, log);
            Make(srcDir, "m44s.wav", "Assets/Fix/Bench/sfx_vorbis.wav", AudioCompressionFormat.Vorbis, AudioClipLoadType.DecompressOnLoad, 0.7f, 0, log);
            Make(srcDir, "m44s.wav", "Assets/Fix/Bench/sfx_adpcm.wav", AudioCompressionFormat.ADPCM, AudioClipLoadType.DecompressOnLoad, 0.7f, 0, log);
            Make(srcDir, "m44s.wav", "Assets/Fix/Bench/sfx_pcm.wav", AudioCompressionFormat.PCM, AudioClipLoadType.DecompressOnLoad, 0.7f, 0, log);
            Make(srcDir, "song.wav", "Assets/Fix/BenchMp3/song_mp3.wav", AudioCompressionFormat.MP3, AudioClipLoadType.CompressedInMemory, 0.7f, 0, log);

            // Mini: the set checked into the repository as test fixtures (short clips).
            var dol = AudioClipLoadType.DecompressOnLoad;
            Make(srcDir, "m22m.wav", "Assets/Fix/Mini/m22m_vorbis.wav", AudioCompressionFormat.Vorbis, dol, 0.5f, 0, log);
            Make(srcDir, "m44s.wav", "Assets/Fix/Mini/m44s_vorbis.wav", AudioCompressionFormat.Vorbis, dol, 0.5f, 0, log);
            Make(srcDir, "m44s.wav", "Assets/Fix/Mini/m44s_vorbis_cim.wav", AudioCompressionFormat.Vorbis, AudioClipLoadType.CompressedInMemory, 0.9f, 0, log);
            Make(srcDir, "m22m.wav", "Assets/Fix/Mini/m22m_adpcm.wav", AudioCompressionFormat.ADPCM, dol, 0.5f, 0, log);
            Make(srcDir, "m44s.wav", "Assets/Fix/Mini/m44s_adpcm.wav", AudioCompressionFormat.ADPCM, dol, 0.5f, 0, log);
            Make(srcDir, "m22m.wav", "Assets/Fix/Mini/m22m_pcm.wav", AudioCompressionFormat.PCM, dol, 0.5f, 0, log);
            Make(srcDir, "m22m.wav", "Assets/Fix/Mini/m22m_pcm_str.wav", AudioCompressionFormat.PCM, AudioClipLoadType.Streaming, 0.5f, 0, log);
            Make(srcDir, "x6.wav", "Assets/Fix/Mini/x6_adpcm.wav", AudioCompressionFormat.ADPCM, dol, 0.5f, 0, log);
            Make(srcDir, "x6.wav", "Assets/Fix/Mini/x6_vorbis.wav", AudioCompressionFormat.Vorbis, dol, 0.5f, 0, log);
            // MP3 only exists on mobile targets: these two go into the Android / iOS bundles only.
            Make(srcDir, "m22m.wav", "Assets/Fix/MiniMp3/m22m_mp3.wav", AudioCompressionFormat.MP3, dol, 0.5f, 0, log);
            Make(srcDir, "m44s.wav", "Assets/Fix/MiniMp3/m44s_mp3.wav", AudioCompressionFormat.MP3, dol, 0.5f, 0, log);
            foreach (var dir in new[] { "Main", "Mini" })
                if (!File.Exists($"Assets/Fix/{dir}/raw_ogg.bytes")) File.Copy(Path.Combine(srcDir, "raw_ogg.ogg"), $"Assets/Fix/{dir}/raw_ogg.bytes");

            int[] rates = { 8000, 11025, 16000, 22050, 24000, 32000, 44100, 48000, 96000, 192000 };
            int[] quals = { 1, 10, 20, 30, 40, 50, 60, 70, 80, 90, 100 };
            foreach (var src in new[] { "s48s", "s48m" })
                foreach (var r in rates)
                    foreach (var q in quals)
                        Make(srcDir, src + ".wav", $"Assets/Fix/Sweep/sw_{src}_{r}_{q}.wav", AudioCompressionFormat.Vorbis,
                             AudioClipLoadType.CompressedInMemory, q / 100f, r, log);
            foreach (var src in new[] { "r12000", "r16000", "r24000", "r32000", "r37800" })
                foreach (var q in new[] { 1, 50, 100 })
                    Make(srcDir, src + ".wav", $"Assets/Fix/Sweep/sw_{src}_0_{q}.wav", AudioCompressionFormat.Vorbis,
                         AudioClipLoadType.CompressedInMemory, q / 100f, 0, log);
            foreach (var q in new[] { 1, 50, 100 })
                Make(srcDir, "c48x6.wav", $"Assets/Fix/Sweep/sw_c48x6_0_{q}.wav", AudioCompressionFormat.Vorbis,
                     AudioClipLoadType.CompressedInMemory, q / 100f, 0, log);
        }
        AssetDatabase.Refresh();
        AssetDatabase.SaveAssets();
        File.WriteAllText(Arg("-outDir") + "/import.tsv", log.ToString());
    }

    static string[] Under(string dir) =>
        AssetDatabase.FindAssets("", new[] { dir }).Select(AssetDatabase.GUIDToAssetPath).Where(p => !AssetDatabase.IsValidFolder(p)).Distinct().OrderBy(p => p).ToArray();

    static void Build(string outDir, BuildTarget target, BuildAssetBundleOptions opt, params string[] sets)
    {
        Directory.CreateDirectory(outDir);
        // "A+B" puts the assets of both folders into bundle "a".
        var builds = sets.Select(s => new AssetBundleBuild
        {
            assetBundleName = s.Split('+')[0].ToLowerInvariant(),
            assetNames = s.Split('+').SelectMany(d => Under("Assets/Fix/" + d)).ToArray()
        }).ToArray();
        var m = BuildPipeline.BuildAssetBundles(outDir, builds, opt | BuildAssetBundleOptions.ForceRebuildAssetBundle, target);
        if (m == null) throw new Exception("bundle build failed: " + outDir);
        Debug.Log("[fix] built " + outDir + " : " + string.Join(",", m.GetAllAssetBundles()));
    }

    public static void BuildLinux()
    {
        string o = Arg("-outDir") + "/Linux";
        Build(o + "/lz4", BuildTarget.StandaloneLinux64, BuildAssetBundleOptions.ChunkBasedCompression, "Main", "Mini", "Sweep", "Bench");
        Build(o + "/lzma", BuildTarget.StandaloneLinux64, BuildAssetBundleOptions.None, "Main", "Mini", "Bench");
        Build(o + "/raw", BuildTarget.StandaloneLinux64, BuildAssetBundleOptions.UncompressedAssetBundle, "Main", "Mini", "Bench");
        Build(o + "/notree", BuildTarget.StandaloneLinux64, BuildAssetBundleOptions.ChunkBasedCompression | BuildAssetBundleOptions.DisableWriteTypeTree, "Mini");
        // The options the Lanota project builds with.
        Build(o + "/lz4strip", BuildTarget.StandaloneLinux64, BuildAssetBundleOptions.ChunkBasedCompression | BuildAssetBundleOptions.AssetBundleStripUnityVersion, "Mini");
    }

    // Standalone coerces MP3 to PCM in the default settings, so MP3 needs per-platform overrides.
    public static void Mp3Overrides()
    {
        var log = new StringBuilder();
        foreach (var p in Under("Assets/Fix/Main").Concat(Under("Assets/Fix/MiniMp3")).Concat(Under("Assets/Fix/BenchMp3")).Where(p => p.Contains("_mp3")))
        {
            var imp = (AudioImporter)AssetImporter.GetAtPath(p);
            foreach (var plat in new[] { "Android", "iOS" })
            {
                var s = imp.defaultSampleSettings;
                s.compressionFormat = AudioCompressionFormat.MP3;
                s.quality = 0.7f;
                bool ok = imp.SetOverrideSampleSettings(plat, s);
                var e = imp.GetOverrideSampleSettings(plat);
                log.AppendLine($"{p}\t{plat}\tset={ok}\teff={e.compressionFormat}/{e.loadType}/q{e.quality.ToString(CultureInfo.InvariantCulture)}");
            }
            imp.SaveAndReimport();
        }
        File.WriteAllText(Arg("-outDir") + "/mp3_overrides.tsv", log.ToString());
    }

    public static void BuildMobile()
    {
        Mp3Overrides();
        string o = Arg("-outDir");
        Build(o + "/Android/lz4", BuildTarget.Android, BuildAssetBundleOptions.ChunkBasedCompression, "Main", "Mini+MiniMp3", "Sweep", "Bench+BenchMp3");
        Build(o + "/Android/lz4strip", BuildTarget.Android, BuildAssetBundleOptions.ChunkBasedCompression | BuildAssetBundleOptions.AssetBundleStripUnityVersion, "Mini+MiniMp3");
        Build(o + "/iOS/lz4", BuildTarget.iOS, BuildAssetBundleOptions.ChunkBasedCompression, "Main", "Mini+MiniMp3", "Bench+BenchMp3");
    }

    public static void Dump()
    {
        string o = Arg("-outDir");
        string inDir = Arg("-bundleDir", o + "/Linux/lz4");
        string refDir = Arg("-refDir", o + "/ref");
        Directory.CreateDirectory(refDir);
        var log = new StringBuilder();
        foreach (var bn in new[] { "main", "mini" })
        {
            var bundle = AssetBundle.LoadFromFile(inDir + "/" + bn);
            if (bundle == null) { log.AppendLine("LOAD FAILED " + bn); continue; }
            foreach (var name in bundle.GetAllAssetNames())
            {
                var obj = bundle.LoadAsset(name);
                var asText = bundle.LoadAsset<TextAsset>(name);
                var asClip = bundle.LoadAsset<AudioClip>(name);
                var sb = new StringBuilder();
                sb.Append(bn).Append('\t').Append(name).Append("\ttype=").Append(obj == null ? "null" : obj.GetType().Name)
                  .Append("\tLoadAsset<TextAsset>=").Append(asText == null ? "null" : "TextAsset(" + asText.dataSize + ")")
                  .Append("\tLoadAsset<AudioClip>=").Append(asClip == null ? "null" : "AudioClip");
                if (asClip != null)
                {
                    var c = asClip;
                    sb.Append($"\tfreq={c.frequency}\tch={c.channels}\tsamples={c.samples}\tloadType={c.loadType}\tloadState={c.loadState}\tpreload={c.preloadAudioData}");
                    bool loaded = c.loadState == AudioDataLoadState.Loaded || c.LoadAudioData();
                    var data = new float[c.samples * c.channels];
                    bool ok = false;
                    try { ok = c.GetData(data, 0); } catch (Exception e) { sb.Append("\tGetDataEx=" + e.GetType().Name); }
                    double sum = 0; foreach (var v in data) sum += Math.Abs(v);
                    sb.Append($"\tGetData={ok}\tabsSum={sum.ToString("F3", CultureInfo.InvariantCulture)}");
                    if (ok && sum > 0)
                    {
                        var bytes = new byte[data.Length * 4];
                        Buffer.BlockCopy(data, 0, bytes, 0, bytes.Length);
                        File.WriteAllBytes(refDir + "/" + bn + "__" + Path.GetFileNameWithoutExtension(name) + ".f32", bytes);
                    }
                }
                if (obj is TextAsset t)
                {
                    long g0 = GC.GetAllocatedBytesForCurrentThread();
                    var d1 = t.GetData<byte>();
                    long g1 = GC.GetAllocatedBytesForCurrentThread();
                    var d2 = t.GetData<byte>();
                    long g2 = GC.GetAllocatedBytesForCurrentThread();
                    var managed = t.bytes;
                    long g3 = GC.GetAllocatedBytesForCurrentThread();
                    long p1 = (long)NativeArrayUnsafeUtility.GetUnsafeReadOnlyPtr(d1), p2 = (long)NativeArrayUnsafeUtility.GetUnsafeReadOnlyPtr(d2);
                    string magic = Encoding.ASCII.GetString(new[] { d1[0], d1[1], d1[2], d1[3] });
                    sb.Append($"\tGetData.len={d1.Length}\tptr1=0x{p1:x}\tptr2=0x{p2:x}\tsamePtr={p1 == p2}\tmagic={magic}\tgcGetData1={g1 - g0}\tgcGetData2={g2 - g1}\tgcBytes={g3 - g2}\tbytes.Length={managed.Length}");
                }
                log.AppendLine(sb.ToString());
            }
            bundle.Unload(true);
        }
        File.WriteAllText(Arg("-dumpOut", o + "/dump.tsv"), log.ToString());
    }

    // Can AsyncReadManager read the files of a bundle Unity has mounted (archive:/CAB-...)?
    public static void VfsProbe()
    {
        string o = Arg("-outDir");
        string path = Arg("-bundle");
        string cab = Arg("-cab");
        var log = new StringBuilder();
        foreach (var how in new[] { "file", "memory", "stream" })
        {
            AssetBundle bundle = null;
            FileStream fs = null;
            if (how == "file") bundle = AssetBundle.LoadFromFile(path);
            else if (how == "memory") bundle = AssetBundle.LoadFromMemory(File.ReadAllBytes(path));
            else { fs = new FileStream(path, FileMode.Open, FileAccess.Read); bundle = AssetBundle.LoadFromStream(fs); }
            log.AppendLine($"== loaded via {how}: name={bundle.name}");
            foreach (var suffix in new[] { "", ".resource" })
            {
                string p = $"archive:/{cab}/{cab}{suffix}";
                FileInfoResult info;
                var ih = AsyncReadManager.GetFileInfo(p, &info);
                ih.JobHandle.Complete();
                var buf = (byte*)UnsafeUtility.Malloc(64, 16, Allocator.Persistent);
                var cmd = new ReadCommand { Offset = 0, Size = 64, Buffer = buf };
                var rh = AsyncReadManager.Read(p, &cmd, 1);
                rh.JobHandle.Complete();
                var sb = new StringBuilder();
                for (int i = 0; i < 12; i++) sb.Append(buf[i].ToString("x2"));
                log.AppendLine($"{p}\tinfoState={info.FileState}\tsize={info.FileSize}\tread={rh.Status}\tbytesRead={rh.GetBytesRead()}\thead={sb}");
                rh.Dispose();
                UnsafeUtility.Free(buf, Allocator.Persistent);
            }
            bundle.Unload(true);
            fs?.Dispose();
            // after unload the mount should be gone
            {
                string p = $"archive:/{cab}/{cab}";
                FileInfoResult info;
                var ih = AsyncReadManager.GetFileInfo(p, &info);
                ih.JobHandle.Complete();
                log.AppendLine($"after Unload: infoState={info.FileState}");
            }
        }
        File.WriteAllText(o + "/vfs_probe.tsv", log.ToString());
    }

    public static void BuildBenchPlayer()
    {
        var scene = EditorSceneManager.NewScene(NewSceneSetup.EmptyScene, NewSceneMode.Single);
        var go = new GameObject("bench");
        go.AddComponent(Type.GetType("BundleBench, Assembly-CSharp"));
        Directory.CreateDirectory("Assets/Bench");
        EditorSceneManager.SaveScene(scene, "Assets/Bench/Bench.unity");
        NoDebugConnection();
        var opts = new BuildPlayerOptions
        {
            scenes = new[] { "Assets/Bench/Bench.unity" },
            locationPathName = Arg("-playerOut"),
            target = BuildTarget.StandaloneLinux64,
            options = BuildOptions.Development,
        };
        var report = BuildPipeline.BuildPlayer(opts);
        Debug.Log("[fix] player build: " + report.summary.result + " " + report.summary.totalErrors + " errors");
        if (report.summary.result != UnityEditor.Build.Reporting.BuildResult.Succeeded) EditorApplication.Exit(1);
    }

    // The device gate player (Assets/Gate/DeviceGate.cs) with the two bundles of its platform in
    // StreamingAssets: -gateTarget Linux|Android|iOS -gateBundles <dir holding main and bench> -playerOut <path>
    // -gateCommit <commit the native library and this package are at>: goes into the player with
    // the SHA-256 of each native library of the target, and comes back as the "build" line.
    // The player is not a Development build unless -gateDevelopment true is given: a Development
    // build has Unity's player connection, whose broadcast makes iOS stop the first start of a
    // fresh install with its Local Network prompt (Documentation/AssetBundleAudioClips.md, 7.2).
    // Neither kind connects to a profiler or debugger (NoDebugConnection).
    public static void BuildGate()
    {
        string which = Arg("-gateTarget", "Linux");
        string bundles = Arg("-gateBundles");
        string[] libraries = which == "Android"
            ? new[] { "Assets/Plugins/Android/libs/arm64-v8a/libUNAudio.so", "Assets/Plugins/Android/libs/x86_64/libUNAudio.so" }
            : which == "iOS" ? new[] { "Assets/Plugins/iOS/libUNAudio.a" } : new[] { "Assets/Plugins/Linux/x86_64/libUNAudio.so" };
        string info = "commit=" + Arg("-gateCommit", "unknown") + " target=" + which;
        using (var sha = System.Security.Cryptography.SHA256.Create())
            foreach (string library in libraries)
                info += " " + library.Substring("Assets/Plugins/".Length) + "=" +
                        (File.Exists(library) ? BitConverter.ToString(sha.ComputeHash(File.ReadAllBytes(library))).Replace("-", "").ToLowerInvariant() : "missing");
        Directory.CreateDirectory("Assets/Gate/Resources");
        File.WriteAllText("Assets/Gate/Resources/gate_build.txt", info + "\n");
        Directory.CreateDirectory("Assets/StreamingAssets");
        File.Copy(bundles + "/main", "Assets/StreamingAssets/gate_main", true);
        File.Copy(bundles + "/main", "Assets/StreamingAssets/gate_main.bundle", true);
        if (File.Exists("Assets/StreamingAssets/gate_bench")) AssetDatabase.DeleteAsset("Assets/StreamingAssets/gate_bench");
        File.Copy(bundles + "/bench", "Assets/StreamingAssets/gate_bench.bundle", true);
        AssetDatabase.Refresh();
        var scene = EditorSceneManager.NewScene(NewSceneSetup.EmptyScene, NewSceneMode.Single);
        var go = new GameObject("gate");
        go.AddComponent(Type.GetType("DeviceGate, Assembly-CSharp"));
        Directory.CreateDirectory("Assets/Gate");
        EditorSceneManager.SaveScene(scene, "Assets/Gate/Gate.unity");
        BuildTarget target = BuildTarget.StandaloneLinux64;
        if (which == "Android")
        {
            target = BuildTarget.Android;
            var android = UnityEditor.Build.NamedBuildTarget.Android;
            PlayerSettings.SetScriptingBackend(android, ScriptingImplementation.IL2CPP);
            PlayerSettings.Android.targetArchitectures = AndroidArchitecture.ARM64 | AndroidArchitecture.X86_64;
            PlayerSettings.SetApplicationIdentifier(android, "com.unaudio.gate");
            PlayerSettings.Android.minSdkVersion = AndroidSdkVersions.AndroidApiLevel26;
            EditorUserBuildSettings.buildAppBundle = false;
        }
        else if (which == "iOS")
        {
            target = BuildTarget.iOS;
            PlayerSettings.SetApplicationIdentifier(UnityEditor.Build.NamedBuildTarget.iOS, Arg("-gateBundleId", "com.unaudio.gate"));
        }
        PlayerSettings.productName = "UNAudioGate";
        NoDebugConnection();
        var opts = new BuildPlayerOptions
        {
            scenes = new[] { "Assets/Gate/Gate.unity" },
            locationPathName = Arg("-playerOut"),
            target = target,
            options = string.Equals(Arg("-gateDevelopment", "false"), "true", StringComparison.OrdinalIgnoreCase) ? BuildOptions.Development : BuildOptions.None,
        };
        var report = BuildPipeline.BuildPlayer(opts);
        Debug.Log("[fix] gate player build (" + which + "): " + report.summary.result + " " + report.summary.totalErrors + " errors, " + report.summary.totalSize + " bytes");
        if (report.summary.result != UnityEditor.Build.Reporting.BuildResult.Succeeded) EditorApplication.Exit(1);
    }

    public static void All()
    {
        Import();
        BuildLinux();
        Dump();
    }
}
