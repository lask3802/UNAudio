
using System;
using System.Collections;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Text;
using UNAudio;
using UnityEngine;
using UnityEngine.Profiling;

// Loads the same clips out of the same AssetBundle three ways and reports, per way:
//   block_ms   time the calling (main) thread is stuck in the load call(s)
//   ready_ms   from the first call until the clip can be played
//   loaded_ms  until it is fully loaded / decoded
//   gc_bytes   managed bytes allocated by the load
//   mem_bytes  memory the loaded clip holds
public class BundleBench : MonoBehaviour
{
    static string Arg(string name, string def = null)
    {
        var a = Environment.GetCommandLineArgs();
        int i = Array.IndexOf(a, name);
        return i >= 0 && i + 1 < a.Length ? a[i + 1] : def;
    }

    static double Ms(long t0) => (Stopwatch.GetTimestamp() - t0) * 1000.0 / Stopwatch.Frequency;

    readonly StringBuilder m_Out = new StringBuilder();

    void Line(string way, string clip, string mode, double block, double ready, double loaded, long gc, long mem, string note = "")
    {
        string s = string.Format(CultureInfo.InvariantCulture,
            "way={0} clip={1} mode={2} block_ms={3:F3} ready_ms={4:F3} loaded_ms={5:F3} gc_bytes={6} mem_bytes={7} {8}",
            way, clip, mode, block, ready, loaded, gc, mem, note);
        m_Out.AppendLine(s);
        UnityEngine.Debug.Log("[bench] " + s);
    }

    IEnumerator Start()
    {
        string path = Arg("-bundle");
        int runs = int.Parse(Arg("-runs", "5"));
        Application.targetFrameRate = -1;
        QualitySettings.vSyncCount = 0;
        UNAudioEngine.Initialize(new UNAudioConfig { deviceType = UNAudioDeviceType.Null, bufferFrames = 256, sampleRate = 48000 });
        yield return null;
        yield return null;
        m_Out.AppendLine("unity=" + Application.unityVersion + " platform=" + Application.platform + " backend=" +
                         (Type.GetType("Mono.Runtime") != null ? "Mono" : "IL2CPP") + " dev=" + UnityEngine.Debug.isDebugBuild);

        var cases = new (string unityClip, string unaClip, UNAudioLoadMode mode)[]
        {
            ("song_vorbis_dol", "song_vorbis_dol", UNAudioLoadMode.Decode),   // Unity: Decompress On Load
            ("song_vorbis_cim", "song_vorbis_cim", UNAudioLoadMode.Stream),   // Unity: Compressed In Memory
            ("song_vorbis_str", "song_vorbis_str", UNAudioLoadMode.Stream),   // Unity: Streaming
            ("sfx_vorbis", "sfx_vorbis", UNAudioLoadMode.Decode),
            ("sfx_adpcm", "sfx_adpcm", UNAudioLoadMode.Decode),
            ("song_pcm", "song_pcm", UNAudioLoadMode.Decode),
        };

        foreach (var c in cases)
        {
            for (int r = 0; r < runs; r++)
            {
                // ── Unity AudioClip ──
                GC.Collect();
                yield return null;
                long gc0 = GC.GetTotalMemory(false);
                long t0 = Stopwatch.GetTimestamp();
                var ab = AssetBundle.LoadFromFile(path);
                var clip = ab.LoadAsset<AudioClip>(c.unityClip);
                if (clip.loadState != AudioDataLoadState.Loaded) clip.LoadAudioData();
                double block = Ms(t0);
                while (clip.loadState == AudioDataLoadState.Loading) yield return null;
                double loaded = Ms(t0);
                long gc = GC.GetTotalMemory(false) - gc0;
                long mem = Profiler.GetRuntimeMemorySizeLong(clip);
                Line("unity_audioclip", c.unityClip, clip.loadType.ToString(), block, loaded, loaded, gc, mem, "state=" + clip.loadState);
                ab.Unload(true);
                yield return null;

                // ── UNAudio, bundle file read natively ──
                GC.Collect();
                yield return null;
                gc0 = GC.GetTotalMemory(false);
                t0 = Stopwatch.GetTimestamp();
                var nb = UNAudioBundle.Open(path);
                var uc = nb.LoadClip(c.unaClip, new UNAudioLoadOptions { mode = c.mode });
                block = Ms(t0);
                while (!uc.IsReady && !uc.IsFailed) { UNAudioEngine.Update(); System.Threading.Thread.Yield(); }
                double ready = Ms(t0);
                while (!uc.IsLoaded && !uc.IsFailed) { UNAudioEngine.Update(); System.Threading.Thread.Yield(); }
                loaded = Ms(t0);
                gc = GC.GetTotalMemory(false) - gc0;
                Line("unaudio_file", c.unaClip, c.mode.ToString(), block, ready, loaded, gc, uc.Info.MemoryBytes, "failed=" + uc.IsFailed);
                uc.Dispose();
                nb.Dispose();
                yield return null;

                // ── UNAudio, through a bundle Unity has opened ──
                GC.Collect();
                yield return null;
                gc0 = GC.GetTotalMemory(false);
                t0 = Stopwatch.GetTimestamp();
                ab = AssetBundle.LoadFromFile(path);
                uc = UNAudioAssetBundles.LoadClip(ab, c.unaClip, new UNAudioLoadOptions { mode = c.mode });
                block = Ms(t0);
                while (!uc.IsReady && !uc.IsFailed) { UNAudioEngine.Update(); System.Threading.Thread.Yield(); }
                ready = Ms(t0);
                while (!uc.IsLoaded && !uc.IsFailed) { UNAudioEngine.Update(); System.Threading.Thread.Yield(); }
                loaded = Ms(t0);
                gc = GC.GetTotalMemory(false) - gc0;
                Line("unaudio_assetbundle", c.unaClip, c.mode.ToString(), block, ready, loaded, gc, uc.Info.MemoryBytes, "failed=" + uc.IsFailed);
                uc.Dispose();
                ab.Unload(true);
                yield return null;
            }
        }
        File.WriteAllText(Arg("-benchOut", "bench.txt"), m_Out.ToString());
        UNAudioEngine.Shutdown();
        Application.Quit(0);
    }
}
