using System;
using System.Collections;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Text;
using UNAudio;
using UnityEngine;
using UnityEngine.Networking;
using UnityEngine.Profiling;

// Checks on a real player what the editor tests cannot: AudioClips out of a bundle that came
// through UnityWebRequestAssetBundle and Unity's cache (the route a game's downloaded bundles
// take), the bundle file inside the APK, and what loading costs on the device's own output.
// Bundles: StreamingAssets/gate_main (short clips of every format) and gate_bench (a 120 s
// song and effects), built for the player's platform. One line per result, to the log
// ("[gate] ...") and to <persistentDataPath>/gate.txt (or -gateOut <file>). The file is written
// whole, and only then is its last line logged: a file that exists is a finished run. The last
// line is "gate=done" when the run reached its end (which is not every check passing: a
// section that could not run says so in its own line) or "gate=aborted ..." after an exception.
public class DeviceGate : MonoBehaviour
{
    static string Arg(string name, string def = null)
    {
        var a = Environment.GetCommandLineArgs();
        int i = Array.IndexOf(a, name);
        return i >= 0 && i + 1 < a.Length ? a[i + 1] : def;
    }

    static bool Flag(string name) => Array.IndexOf(Environment.GetCommandLineArgs(), name) >= 0;
    static double Ms(long t0) => (Stopwatch.GetTimestamp() - t0) * 1000.0 / Stopwatch.Frequency;
    static string F(double v) => v.ToString("F3", CultureInfo.InvariantCulture);
    static string Url(string path) => path.Contains("://") ? path : "file://" + path;

    readonly StringBuilder m_Out = new StringBuilder();
    string m_OutPath;
    bool m_Finished;

    void Line(string s)
    {
        m_Out.AppendLine(s);
        UnityEngine.Debug.Log("[gate] " + s);
    }

    // Resident set size in KiB (Linux, Android); -1 where /proc is not there (iOS), and the
    // lines then say rss_delta_kb=unavailable rather than a zero that looks like a measurement.
    static long RssKb()
    {
        try
        {
            string[] p = File.ReadAllText("/proc/self/statm").Split(' ');
            return long.Parse(p[1]) * Environment.SystemPageSize / 1024;  // pages are 4 KB or 16 KB
        }
        catch
        {
            return -1;
        }
    }

    // Writes the result whole (to a temporary name, then renamed) and only then logs the last
    // line, so a result file that exists is a finished run.
    void Finish(string lastLine)
    {
        if (m_Finished) return;
        m_Finished = true;
        lastLine = lastLine.Replace('\n', '_').Replace('\r', '_');  // the last line is one line
        m_Out.AppendLine(lastLine);
        try
        {
            File.WriteAllText(m_OutPath + ".part", m_Out.ToString());
            if (File.Exists(m_OutPath)) File.Delete(m_OutPath);
            File.Move(m_OutPath + ".part", m_OutPath);
        }
        catch (Exception e)
        {
            lastLine = "gate=aborted could_not_write_the_result=" + e.Message.Replace(' ', '_').Replace('\n', '_');
            if (Application.isBatchMode) Application.Quit(2);
        }
        UnityEngine.Debug.Log("[gate] " + lastLine);
    }

    // An exception in a coroutine ends it without a word: say so in the result and stop,
    // rather than leave the scripts waiting for a line that will not come.
    // Only an exception out of this class is the end of the run: UNAudio itself logs the
    // exceptions of event handlers it has caught, and goes on.
    void OnLog(string condition, string stackTrace, LogType type)
    {
        if (type != LogType.Exception || m_Finished) return;
        string where = (stackTrace ?? "").Split('\n').FirstOrDefault(l => l.Length > 0) ?? "";
        if (!(stackTrace ?? "").Contains("DeviceGate"))
        {
            m_Out.AppendLine("exception_logged=" + condition.Replace(' ', '_').Replace('\n', '_') + " at=" + where.Trim().Replace(' ', '_'));
            return;
        }
        Finish("gate=aborted exception=" + condition.Replace(' ', '_') + " at=" + where.Trim().Replace(' ', '_'));
        if (Application.isBatchMode || Flag("-gateQuit")) Application.Quit(1);
    }

    IEnumerator Start()
    {
        Application.targetFrameRate = 60;
        // A result left by an earlier run (reinstalling an app keeps its data) must not be
        // taken for this one.
        m_OutPath = Arg("-gateOut", Path.Combine(Application.persistentDataPath, "gate.txt"));
        Application.logMessageReceived += OnLog;
        if (File.Exists(m_OutPath)) File.Delete(m_OutPath);
        if (File.Exists(m_OutPath + ".part")) File.Delete(m_OutPath + ".part");
        string dir = Application.streamingAssetsPath;
#if ENABLE_IL2CPP
        const string backend = "IL2CPP";
#else
        const string backend = "Mono";
#endif
        // What this player was built from: written by FixtureBuilder.BuildGate.
        var build = Resources.Load<TextAsset>("gate_build");
        Line("build " + (build != null ? build.text.Trim() : "commit=unknown"));
        Line($"unity={Application.unityVersion} platform={Application.platform} backend={backend} dev={UnityEngine.Debug.isDebugBuild} rss={(RssKb() >= 0 ? "proc" : "unavailable")} " +
             $"model={SystemInfo.deviceModel.Replace(' ', '_')} os={SystemInfo.operatingSystem.Replace(' ', '_')} " +
             $"cpu={SystemInfo.processorType.Replace(' ', '_')} ram_mb={SystemInfo.systemMemorySize} streaming_assets={(dir.Contains("://") ? dir.Substring(0, dir.IndexOf(':')) : "file")}");
        // gate_main has no extension, so an APK stores it deflated; gate_main.bundle is the same
        // file under a name Unity's Android build leaves uncompressed.
        yield return CacheThenVfs(dir + "/gate_main");
        yield return BundleFile(dir + "/gate_main", "no_extension");
        yield return BundleFile(dir + "/gate_main.bundle", "dot_bundle");
        yield return OnTheDevice(dir + "/gate_bench.bundle");
        Finish("gate=done");
        UNAudioEngine.Shutdown();
        if (Application.isBatchMode || Flag("-gateQuit")) Application.Quit(0);
    }

    static float[] Render(int frames)
    {
        var buf = new float[frames * 2];
        var block = new float[256 * 2];
        for (int done = 0; done < frames; done += 256)
        {
            int n = Math.Min(256, frames - done);
            UNAudioEngine.Render(block, n);
            Array.Copy(block, 0, buf, done * 2, n * 2);
        }
        return buf;
    }

    // 1. The bundle goes through UnityWebRequestAssetBundle twice: the second time it comes out
    //    of Unity's cache. From that cached bundle every AudioClip is loaded by UNAudio through
    //    Unity's file system and, where Unity gives its own decode (Decompress On Load, 44.1 kHz
    //    stereo here), rendered and compared with AudioClip.GetData.
    IEnumerator CacheThenVfs(string path)
    {
        UNAudioEngine.Shutdown();
        var init = UNAudioEngine.Initialize(new UNAudioConfig { deviceType = UNAudioDeviceType.Manual, sampleRate = 44100, bufferFrames = 256 });
        Line($"vfs engine=manual init={init}");
        var cached = new CachedAssetBundle("gate_main", Hash128.Compute("unaudio-gate-" + DateTime.UtcNow.Ticks));
        for (int pass = 0; pass < 2; pass++)
        {
            bool wasCached = Caching.IsVersionCached(cached);
            long t0 = Stopwatch.GetTimestamp();
            using (var req = UnityWebRequestAssetBundle.GetAssetBundle(Url(path), cached, 0))
            {
                yield return req.SendWebRequest();
                if (req.result != UnityWebRequest.Result.Success)
                {
                    Line($"cache pass={pass} error={req.error.Replace(' ', '_')}");
                    yield break;
                }
                var ab = DownloadHandlerAssetBundle.GetContent(req);
                Line($"cache pass={pass} was_cached={wasCached} downloaded_bytes={req.downloadedBytes} request_ms={F(Ms(t0))} bundle_name={ab.name} " +
                     $"can_read_natively={UNAudioAssetBundles.CanReadNatively(ab)} why_not={(UNAudioAssetBundles.GetNativeReadError(ab) ?? "-").Replace(' ', '_')}");
                if (pass == 1) yield return CompareWithUnity(ab);
                ab.Unload(true);
            }
        }
    }

    IEnumerator CompareWithUnity(AssetBundle ab)
    {
        var listed = UNAudioAssetBundles.GetAudioClips(ab);
        Line($"vfs clips={listed.Length}");
        int ok = 0, compared = 0, framesChecked = 0, framesMatched = 0;
        foreach (var info in listed)
        {
            string n = info.Name;
            var task = UNAudioAssetBundles.LoadClipAsync(ab, n, new UNAudioLoadOptions { sampleFormat = UNAudioSampleFormat.Float32 });
            while (!task.IsCompleted)
            {
                UNAudioEngine.Update();
                yield return null;
            }
            if (task.IsFaulted)
            {
                Line($"vfs clip={n} error={task.Exception.GetBaseException().Message.Replace(' ', '_')}");
                continue;
            }
            var clip = task.Result;
            while (!clip.IsLoaded && !clip.IsFailed)
            {
                UNAudioEngine.Update();
                yield return null;
            }
            // Loading it this way must not have made Unity create the AudioClip.
            bool unityHasIt = Resources.FindObjectsOfTypeAll<AudioClip>().Any(c => c.name == n);
            var unity = ab.LoadAsset<AudioClip>(n);
            string cmp = "compared=no";
            if (clip.IsLoaded && unity != null && unity.loadType == AudioClipLoadType.DecompressOnLoad && unity.channels == 2 && unity.frequency == 44100)
            {
                var reference = new float[unity.samples * 2];
                unity.GetData(reference, 0);
                var voice = clip.PlayScheduled(UNAudioClock.MixFrame + 256);
                float[] o = Render(256 + unity.samples);
                double dot = 0, energy = 0, error = 0;
                for (int i = 0; i < reference.Length; i++)
                {
                    dot += o[512 + i] * (double)reference[i];
                    energy += reference[i] * (double)reference[i];
                }
                double gain = dot / energy;
                for (int i = 0; i < reference.Length; i++)
                {
                    double e = o[512 + i] - gain * reference[i];
                    error += e * e;
                }
                voice.Stop();
                cmp = $"compared=yes gain={F(gain)} rel_err={Math.Sqrt(error / energy).ToString("E2", CultureInfo.InvariantCulture)}";
                compared++;
            }
            // The clip is in the engine's rate: the same count as Unity's when the rates are
            // equal, otherwise Unity's length converted to it, give or take a frame.
            string framesMatch = "not_checked";
            if (unity != null && clip.IsLoaded)
            {
                double expected = unity.samples * (double)clip.SampleRate / unity.frequency;
                bool same = unity.frequency == clip.SampleRate ? clip.Frames == unity.samples : Math.Abs(clip.Frames - expected) <= 1.0;
                framesMatch = same ? "True" : "False";
                framesChecked++;
                if (same) framesMatched++;
            }
            if (clip.IsLoaded) ok++;
            Line($"vfs clip={n} format={info.Format} load_type={info.LoadType} loaded={clip.IsLoaded} frames={clip.Frames} rate={clip.SampleRate} " +
                 $"unity_samples={(unity != null ? unity.samples : -1)} unity_rate={(unity != null ? unity.frequency : -1)} frames_match={framesMatch} " +
                 $"unity_had_clip_after_unaudio_load={unityHasIt} {cmp}");
            clip.Dispose();
        }
        Line($"vfs loaded={ok}/{listed.Length} frames_match={framesMatched}/{framesChecked} compared_with_getdata={compared}");
    }

    // 2. The bundle file itself, read natively: on Android this is jar:file://<apk>!/assets/...
    IEnumerator BundleFile(string path, string label)
    {
        UNAudioBundle bundle = null;
        string error = null;
        long t0 = Stopwatch.GetTimestamp();
        try
        {
            bundle = UNAudioBundle.Open(path);
        }
        catch (Exception e)
        {
            error = e.Message;
        }
        if (bundle == null)
        {
            Line($"file name={label} open=error message={error.Replace(' ', '_')}");
            yield break;
        }
        Line($"file name={label} open=ok open_ms={F(Ms(t0))} clips={bundle.ClipCount}");
        int ok = 0;
        for (int i = 0; i < bundle.ClipCount; i++)
        {
            var info = bundle.GetClipInfo(i);
            UNAudioClip clip = null;
            try
            {
                clip = bundle.LoadClip(i, new UNAudioLoadOptions { sampleFormat = UNAudioSampleFormat.Int16 });
            }
            catch (Exception e)
            {
                Line($"file clip={info.Name} error={e.Message.Replace(' ', '_')}");
                continue;
            }
            while (!clip.IsLoaded && !clip.IsFailed)
            {
                UNAudioEngine.Update();
                yield return null;
            }
            if (clip.IsLoaded) ok++;
            else Line($"file clip={info.Name} failed");
            clip.Dispose();
        }
        Line($"file name={label} loaded={ok}/{bundle.ClipCount}");
        bundle.Dispose();
    }

    // 3. On the device's own output (or the Null device with -gateNull): how long until a clip
    //    can be played and until its first frame is mixed, and what it holds in memory. Voices
    //    play at volume 0. Unity's own AudioClip load of the same asset is timed for reference.
    IEnumerator OnTheDevice(string path)
    {
        UNAudioEngine.Shutdown();
        var config = UNAudioEngine.DefaultConfig;
        if (Flag("-gateNull")) config.deviceType = UNAudioDeviceType.Null;
        var init = UNAudioEngine.Initialize(config);
        if (init != UNAudioResult.Ok)
        {
            Line($"device init={init}");
            yield break;
        }
        for (int i = 0; i < 60; i++)
        {
            UNAudioEngine.Update();
            yield return null;  // let the backend report its measured latency
        }
        var d = UNAudioEngine.Device;
        Line($"device backend={d.Backend} rate={d.SampleRate} buffer_frames={d.BufferFrames} latency_frames={d.LatencyFrames} latency_ms={F(d.LatencySeconds * 1000)} exclusive={d.Exclusive}");

        UNAudioBundle file = null;
        try
        {
            file = UNAudioBundle.Open(path);
        }
        catch (Exception e)
        {
            Line($"device bundle=error message={e.Message.Replace(' ', '_')}");
        }
        if (file == null) yield break;

        var cases = new (string clip, UNAudioLoadMode mode)[]
        {
            ("song_vorbis_cim", UNAudioLoadMode.Stream), ("song_vorbis_dol", UNAudioLoadMode.Decode), ("sfx_vorbis", UNAudioLoadMode.Decode),
            ("song_adpcm", UNAudioLoadMode.Stream), ("song_pcm", UNAudioLoadMode.Decode), ("song_mp3", UNAudioLoadMode.Decode), ("song_mp3", UNAudioLoadMode.Stream),
        };
        int runs = int.Parse(Arg("-gateRuns", "5"));
        UNAudioVoice started = default;
        long startedAt = 0;
        Action<UNAudioVoice, long> onStarted = (v, frame) =>
        {
            if (v.Equals(started) && startedAt == 0) startedAt = Stopwatch.GetTimestamp();
        };
        UNAudioEngine.VoiceStarted += onStarted;
        foreach (var c in cases)
        {
            if (!file.Contains(c.clip)) continue;
            for (int r = 0; r < runs; r++)
            {
                GC.Collect();
                yield return null;
                long rss0 = RssKb(), clipMem0 = UNAudioEngine.GetStats().ClipMemoryBytes;
                long t0 = Stopwatch.GetTimestamp();
                var clip = file.LoadClip(c.clip, new UNAudioLoadOptions { mode = c.mode });
                double block = Ms(t0);
                while (!clip.IsReady && !clip.IsFailed)
                {
                    UNAudioEngine.Update();
                    System.Threading.Thread.Yield();
                }
                double ready = Ms(t0);
                if (clip.IsFailed)
                {
                    Line($"device clip={c.clip} mode={c.mode} failed");
                    clip.Dispose();
                    break;
                }
                startedAt = 0;
                var p = UNAudioPlayParams.Default;
                p.volume = 0f;
                started = clip.Play(p);
                long deadline = Stopwatch.GetTimestamp() + 2 * Stopwatch.Frequency;
                while (startedAt == 0 && Stopwatch.GetTimestamp() < deadline)
                {
                    UNAudioEngine.Update();
                    System.Threading.Thread.Yield();
                }
                double firstMix = startedAt != 0 ? (startedAt - t0) * 1000.0 / Stopwatch.Frequency : -1;
                long peakClipMem = UNAudioEngine.GetStats().ClipMemoryBytes - clipMem0;
                while (!clip.IsLoaded && !clip.IsFailed)
                {
                    UNAudioEngine.Update();
                    long m = UNAudioEngine.GetStats().ClipMemoryBytes - clipMem0;
                    if (m > peakClipMem) peakClipMem = m;
                    System.Threading.Thread.Yield();
                }
                double loaded = Ms(t0);
                long clipMem = UNAudioEngine.GetStats().ClipMemoryBytes - clipMem0;
                long rssNow = RssKb();
                string rss = rss0 >= 0 && rssNow >= 0 ? (rssNow - rss0).ToString(CultureInfo.InvariantCulture) : "unavailable";
                var stats = UNAudioEngine.GetStats();
                started.Stop();
                Line($"device way=unaudio_file clip={c.clip} mode={c.mode} run={r} block_ms={F(block)} ready_ms={F(ready)} first_mix_ms={F(firstMix)} loaded_ms={F(loaded)} " +
                     $"clip_bytes={clipMem} peak_clip_bytes_seen={peakClipMem} rss_delta_kb={rss} starved={stats.StarvedFrames} xruns={stats.DeviceXRuns}");
                clip.Dispose();
                yield return null;
            }
        }
        // A voice sent ahead of the decode: play a Decode clip as soon as it is Ready, then seek
        // (to 2 s before the end, or to the middle). silence_ms is what the voice was given for
        // frames that were not decoded yet (the engine's count of starved frames, at the device
        // rate), starving_until_ms when that count last rose, in_order_to_target_ms when the
        // frames decoded from the start of the clip without a gap got to the target.
        int aheadRuns = int.Parse(Arg("-gateAheadRuns", "3"));
        double deviceRate = d.SampleRate > 0 ? d.SampleRate : 48000;
        foreach (string name in new[] { "song_vorbis_dol", "song_mp3", "song_pcm" })
        {
            if (!file.Contains(name)) continue;
            foreach (string to in new[] { "2s_before_end", "middle" })
            {
                for (int r = 0; r < aheadRuns; r++)
                {
                    GC.Collect();
                    yield return null;
                    var clip = file.LoadClip(name, new UNAudioLoadOptions { mode = UNAudioLoadMode.Decode });
                    while (!clip.IsReady && !clip.IsFailed)
                    {
                        UNAudioEngine.Update();
                        System.Threading.Thread.Yield();
                    }
                    if (clip.IsFailed)
                    {
                        Line($"device way=seek_ahead clip={name} to={to} failed");
                        clip.Dispose();
                        break;
                    }
                    startedAt = 0;
                    var p = UNAudioPlayParams.Default;
                    p.volume = 0f;
                    started = clip.Play(p);
                    long deadline = Stopwatch.GetTimestamp() + 2 * Stopwatch.Frequency;
                    while (startedAt == 0 && Stopwatch.GetTimestamp() < deadline)
                    {
                        UNAudioEngine.Update();
                        System.Threading.Thread.Yield();
                    }
                    var info = clip.Info;
                    long target = to == "middle" ? info.Frames / 2 : info.Frames - 2L * info.SampleRate;
                    long starved0 = UNAudioEngine.GetStats().StarvedFrames, seen = starved0;
                    double starvingUntil = 0, inOrder = -1, loaded = -1;
                    long t0 = Stopwatch.GetTimestamp();
                    started.SeekFrame(target);
                    // until the clip is whole and nothing has been missing for 100 ms
                    while (Ms(t0) < 20000 && !clip.IsFailed)
                    {
                        UNAudioEngine.Update();
                        long now = UNAudioEngine.GetStats().StarvedFrames;
                        if (now != seen)
                        {
                            seen = now;
                            starvingUntil = Ms(t0);
                        }
                        if (inOrder < 0 && clip.Info.DecodedFrames > target) inOrder = Ms(t0);
                        if (loaded < 0 && clip.IsLoaded) loaded = Ms(t0);
                        if (loaded >= 0 && Ms(t0) > Math.Max(loaded, starvingUntil) + 100) break;
                        System.Threading.Thread.Yield();
                    }
                    Line($"device way=seek_ahead clip={name} to={to} run={r} started={(startedAt != 0 ? "yes" : "no")} decoded_s_at_seek={F(info.DecodedFrames / (double)info.SampleRate)} of_s={F(info.Length)} " +
                         $"silence_ms={F((seen - starved0) * 1000.0 / deviceRate)} starving_until_ms={F(starvingUntil)} in_order_to_target_ms={F(inOrder)} loaded_ms={F(loaded)} xruns={UNAudioEngine.GetStats().DeviceXRuns}");
                    started.Stop();
                    clip.Dispose();
                    yield return null;
                }
            }
        }

        // A clip released while its only voice fades out (0.25 s): when the decode of the clip
        // ended (no decode job left) and when the clip was freed (no live clip left), from the
        // call that stops the voice; starved is what the fade was given as silence.
        foreach (string name in new[] { "song_vorbis_dol", "song_mp3" })
        {
            if (!file.Contains(name)) continue;
            for (int r = 0; r < aheadRuns; r++)
            {
                GC.Collect();
                yield return null;
                long wait0 = Stopwatch.GetTimestamp();
                while (Ms(wait0) < 5000 && (UNAudioEngine.GetStats().DecodeJobs != 0 || UNAudioEngine.GetStats().LiveClips != 0))
                {
                    UNAudioEngine.Update();   // nothing left of the run before
                    System.Threading.Thread.Yield();
                }
                var clip = file.LoadClip(name, new UNAudioLoadOptions { mode = UNAudioLoadMode.Decode });
                while (!clip.IsReady && !clip.IsFailed)
                {
                    UNAudioEngine.Update();
                    System.Threading.Thread.Yield();
                }
                if (clip.IsFailed)
                {
                    Line($"device way=release_in_fade clip={name} failed");
                    clip.Dispose();
                    break;
                }
                startedAt = 0;
                var p = UNAudioPlayParams.Default;
                p.volume = 0f;
                started = clip.Play(p);
                long deadline = Stopwatch.GetTimestamp() + 2 * Stopwatch.Frequency;
                while (startedAt == 0 && Stopwatch.GetTimestamp() < deadline)
                {
                    UNAudioEngine.Update();
                    System.Threading.Thread.Yield();
                }
                var info = clip.Info;
                long starved0 = UNAudioEngine.GetStats().StarvedFrames;
                double decodeEnded = -1, freed = -1;
                long t0 = Stopwatch.GetTimestamp();
                started.Stop(0.25f);
                clip.Dispose();
                while (Ms(t0) < 5000 && (decodeEnded < 0 || freed < 0))
                {
                    UNAudioEngine.Update();
                    var s = UNAudioEngine.GetStats();
                    if (decodeEnded < 0 && s.DecodeJobs == 0) decodeEnded = Ms(t0);
                    if (freed < 0 && s.LiveClips == 0) freed = Ms(t0);
                    System.Threading.Thread.Yield();
                }
                Line($"device way=release_in_fade clip={name} run={r} started={(startedAt != 0 ? "yes" : "no")} fade_ms=250 decoded_s_at_stop={F(info.DecodedFrames / (double)info.SampleRate)} of_s={F(info.Length)} " +
                     $"decode_ended_ms={F(decodeEnded)} clip_freed_ms={F(freed)} starved={UNAudioEngine.GetStats().StarvedFrames - starved0} xruns={UNAudioEngine.GetStats().DeviceXRuns}");
                yield return null;
            }
        }

        UNAudioEngine.VoiceStarted -= onStarted;
        file.Dispose();

        // Unity's own load of the same assets, for scale.
        var ab = AssetBundle.LoadFromFile(path);
        if (ab != null)
        {
            foreach (string name in new[] { "song_vorbis_cim", "song_vorbis_dol", "sfx_vorbis", "song_pcm", "song_mp3" })
            {
                if (!ab.Contains(name)) continue;
                long t0 = Stopwatch.GetTimestamp();
                var clip = ab.LoadAsset<AudioClip>(name);
                if (clip == null) continue;
                if (clip.loadState != AudioDataLoadState.Loaded) clip.LoadAudioData();
                double block = Ms(t0);
                while (clip.loadState == AudioDataLoadState.Loading) yield return null;
                Line($"device way=unity_audioclip clip={name} mode={clip.loadType} block_ms={F(block)} loaded_ms={F(Ms(t0))} mem_bytes={Profiler.GetRuntimeMemorySizeLong(clip)}");
            }
            ab.Unload(true);
        }
    }
}
