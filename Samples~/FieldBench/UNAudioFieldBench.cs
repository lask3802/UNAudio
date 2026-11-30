using System;
using System.Collections;
using System.Collections.Generic;
using System.IO;
using System.Threading.Tasks;
using UNAudio;
using UnityEngine;
using UnityEngine.Networking;

/// <summary>
/// Cross-platform UNAudio field benchmark harness (Linux Player, Android, iOS).
/// Benchmarks:
///   1. Direct compressed audio loading from AssetBundles (UNAudioAsset & plain .bytes TextAsset)
///      across OGG, MP3, FLAC, WAV in Decode & Stream modes, Copy & Borrow, measuring native RAM
///      and managed allocation on Mono (note: Unity IL2CPP's GC.GetAllocatedBytesForCurrentThread
///      is uninstrumented and returns 0; Editor Mono asserts fixed wrapper allocation < 2048 B).
///   2. Side-by-side comparison vs Unity built-in AudioClip/AudioSource:
///      - Output buffer & backend-reported latency (NOT acoustic loopback)
///      - Play() -> backend-reported presentation time & scheduled sample accuracy
///      - 64-voice main-thread submission cost & native mixer CPU load
///      - Sustained playback drift, DLL-smoothed AudibleTime step error vs Unity dspTime staircase,
///        device xruns (una_stats.device_xruns), and starved frames.
/// Pair with Native~/Tests/gen_bench_fixtures.sh to generate matching fixtures.
/// Writes structured JSON lines ("BENCH_JSON ...") to Debug.Log and persistentDataPath/unaudio_bench_result.txt.
/// </summary>
public class UNAudioFieldBench : MonoBehaviour
{
    public bool quitWhenDone = true;
    public float longRunSeconds = 20f;

    readonly List<string> m_LogLines = new List<string>();
    string m_Status = "Starting UNAudio Field Benchmark...";

    class FilterProbe : MonoBehaviour
    {
        public volatile bool Armed;
        public volatile bool Triggered;
        public long TriggerHostNs;
        public int FirstNonZeroFrame;
        public int CallbackFrames;

        void OnAudioFilterRead(float[] data, int channels)
        {
            if (!Armed || Triggered) return;
            long now = UNAudioClock.HostTimeNs;
            int frames = data.Length / Math.Max(1, channels);
            for (int f = 0; f < frames; f++)
            {
                if (Math.Abs(data[f * channels]) > 0.001f)
                {
                    TriggerHostNs = now;
                    FirstNonZeroFrame = f;
                    CallbackFrames = frames;
                    Triggered = true;
                    Armed = false;
                    return;
                }
            }
        }
    }

    void Start()
    {
        Application.runInBackground = true;
        Application.targetFrameRate = 60;
        Screen.sleepTimeout = SleepTimeout.NeverSleep;
        StartCoroutine(RunAll());
    }

    void OnGUI()
    {
        GUI.skin.label.fontSize = Math.Max(16, Screen.height / 40);
        GUILayout.BeginArea(new Rect(20, 20, Screen.width - 40, Screen.height - 40));
        GUILayout.Label($"UNAudio Field Bench ({Application.platform})");
        GUILayout.Label(m_Status);
        int start = Math.Max(0, m_LogLines.Count - 18);
        for (int i = start; i < m_LogLines.Count; i++)
            GUILayout.Label(m_LogLines[i]);
        GUILayout.EndArea();
    }

    void Emit(string tag, string jsonBody)
    {
        string line = $"BENCH_JSON {{\"tag\":\"{tag}\",{jsonBody}}}";
        Debug.Log(line);
        m_LogLines.Add($"{tag}: {jsonBody.Substring(0, Math.Min(110, jsonBody.Length))}");
    }

    static double Percentile(List<double> vals, double p)
    {
        if (vals.Count == 0) return 0;
        var sorted = new List<double>(vals);
        sorted.Sort();
        int idx = (int)Math.Round(p * (sorted.Count - 1));
        return sorted[Math.Max(0, Math.Min(sorted.Count - 1, idx))];
    }

    static string PlatformFolder()
    {
#if UNITY_ANDROID && !UNITY_EDITOR
        return "Android";
#elif UNITY_IOS && !UNITY_EDITOR
        return "iOS";
#elif UNITY_STANDALONE_OSX || UNITY_EDITOR_OSX
        return "OSX";
#else
        return "Linux";
#endif
    }

    IEnumerator EnsureBundleFile(string fileName, Action<string> onReady)
    {
        string dstDir = Path.Combine(Application.persistentDataPath, "unaudio_bundles");
        Directory.CreateDirectory(dstDir);
        string dst = Path.Combine(dstDir, fileName);
        string src = Path.Combine(Application.streamingAssetsPath, "bundles", PlatformFolder(), fileName);

#if UNITY_ANDROID && !UNITY_EDITOR
        using (var req = UnityWebRequest.Get(src))
        {
            yield return req.SendWebRequest();
            if (req.result != UnityWebRequest.Result.Success)
            {
                Emit("error", $"\"stage\":\"copy_{fileName}\",\"msg\":\"{req.error}\"");
                onReady(null);
                yield break;
            }
            File.WriteAllBytes(dst, req.downloadHandler.data);
        }
#else
        if (!File.Exists(src))
        {
            Emit("error", $"\"stage\":\"missing_{fileName}\",\"path\":\"{src.Replace("\\", "/")}\"");
            onReady(null);
            yield break;
        }
        File.Copy(src, dst, true);
        yield return null;
#endif
        onReady(dst);
    }

    IEnumerator RunAll()
    {
        yield return new WaitForSeconds(0.5f);

        AudioSettings.GetDSPBufferSize(out int unityDspBuf, out int unityDspNum);
        int unityRate = AudioSettings.outputSampleRate;
        double unityRingMs = unityRate > 0 ? (unityDspBuf * unityDspNum) * 1000.0 / unityRate : 0.0;

        Emit("env",
            $"\"platform\":\"{Application.platform}\"," +
            $"\"device\":\"{Escape(SystemInfo.deviceModel)}\"," +
            $"\"os\":\"{Escape(SystemInfo.operatingSystem)}\"," +
            $"\"cpu\":\"{Escape(SystemInfo.processorType)}\"," +
            $"\"cores\":{SystemInfo.processorCount}," +
            $"\"unity\":\"{Application.unityVersion}\"," +
            $"\"unity_rate\":{unityRate},\"unity_dsp_buf\":{unityDspBuf},\"unity_dsp_num\":{unityDspNum}," +
            $"\"unity_dsp_ring_ms\":{unityRingMs:F2}");

        m_Status = "1/5 Initializing UNAudio...";
        long initT0 = System.Diagnostics.Stopwatch.GetTimestamp();
        var initRes = UNAudioEngine.Initialize(UNAudioConfig.Default);
        double initMs = (System.Diagnostics.Stopwatch.GetTimestamp() - initT0) * 1000.0 / System.Diagnostics.Stopwatch.Frequency;
        if (initRes != UNAudioResult.Ok && initRes != UNAudioResult.AlreadyInitialized)
        {
            Emit("error", $"\"stage\":\"una_init\",\"result\":\"{initRes}\"");
            FinishAndMaybeQuit();
            yield break;
        }

        yield return new WaitForSeconds(0.4f);
        var dev = UNAudioEngine.Device;
        Emit("una_device",
            $"\"backend\":\"{dev.Backend}\",\"rate\":{dev.SampleRate},\"ch\":{dev.Channels}," +
            $"\"period\":{dev.BufferFrames},\"period_ms\":{dev.BufferSeconds * 1000.0:F2}," +
            $"\"latency_frames\":{dev.LatencyFrames},\"latency_ms\":{dev.LatencySeconds * 1000.0:F2}," +
            $"\"audible_lag_ms\":{UNAudioClock.OutputLatency * 1000.0:F2}," +
            $"\"exclusive\":{(dev.Exclusive ? "true" : "false")},\"init_ms\":{initMs:F2}");

        m_Status = "2/5 Loading AssetBundles...";
        string unaBundlePath = null, rawBundlePath = null, unityBundlePath = null;
        yield return EnsureBundleFile("unaudio_assets.bundle", p => unaBundlePath = p);
        yield return EnsureBundleFile("unaudio_rawbytes.bundle", p => rawBundlePath = p);
        yield return EnsureBundleFile("unity_audioclip.bundle", p => unityBundlePath = p);
        if (unaBundlePath == null || rawBundlePath == null || unityBundlePath == null)
        {
            FinishAndMaybeQuit();
            yield break;
        }

        var unaBundle = AssetBundle.LoadFromFile(unaBundlePath);
        string[] bgmAssets = { "bgm_48k_120s_ogg", "bgm_44k_120s_ogg", "bgm_44k_120s_mp3", "bgm_48k_120s_flac", "bgm_48k_120s_wav" };
        {
            var warmAsset = unaBundle.LoadAsset<UNAudioAsset>("hit_48k_ogg");
            var wc = warmAsset.Load();
            yield return wc.WaitUntilLoaded();
            wc.Dispose();
        }

        foreach (string assetName in bgmAssets)
        {
            long tLoad0 = UNAudioClock.HostTimeNs;
            var req = unaBundle.LoadAssetAsync<UNAudioAsset>(assetName);
            yield return req;
            var asset = req.asset as UNAudioAsset;
            double abLoadMs = (UNAudioClock.HostTimeNs - tLoad0) * 1e-6;
            if (asset == null)
            {
                Emit("error", $"\"stage\":\"ab_load\",\"asset\":\"{assetName}\"");
                continue;
            }
            int compBytes = asset.Data != null ? (int)asset.Data.dataSize : 0;

            long gcBefore = GC.GetAllocatedBytesForCurrentThread();
            long tDec0 = UNAudioClock.HostTimeNs;
            var clip = asset.Load(new UNAudioLoadOptions { mode = UNAudioLoadMode.Decode, sampleFormat = UNAudioSampleFormat.Int16, borrow = false });
            long gcBytes = GC.GetAllocatedBytesForCurrentThread() - gcBefore;
            long tReady = 0;
            while (!clip.IsLoaded && !clip.IsFailed)
            {
                if (tReady == 0 && clip.IsReady) tReady = UNAudioClock.HostTimeNs;
                yield return null;
            }
            long tLoaded = UNAudioClock.HostTimeNs;
            if (tReady == 0) tReady = tLoaded;
            double readyMs = (tReady - tDec0) * 1e-6;
            double decodeMs = (tLoaded - tDec0) * 1e-6;
            var info = clip.Info;
            double rtf = decodeMs > 0 ? info.Length / (decodeMs * 1e-3) : 0;
            clip.Dispose();

            long gcSB = GC.GetAllocatedBytesForCurrentThread();
            long tStr0 = UNAudioClock.HostTimeNs;
            var sclip = asset.Load(new UNAudioLoadOptions { mode = UNAudioLoadMode.Stream, borrow = true });
            long gcStreamBytes = GC.GetAllocatedBytesForCurrentThread() - gcSB;
            while (!sclip.IsLoaded && !sclip.IsFailed) yield return null;
            double streamOpenMs = (UNAudioClock.HostTimeNs - tStr0) * 1e-6;
            long streamMem = sclip.Info.MemoryBytes;
            bool streamBorrowHeld = !sclip.IsSourceReleased;
            sclip.Dispose();

            Emit("ab_unaudio",
                $"\"asset\":\"{assetName}\",\"format\":\"{asset.Format}\",\"comp_bytes\":{compBytes}," +
                $"\"ab_load_ms\":{abLoadMs:F2},\"gc_decode_bytes\":{gcBytes},\"gc_stream_bytes\":{gcStreamBytes}," +
                $"\"ready_ms\":{readyMs:F2},\"decode_ms\":{decodeMs:F2},\"rtf\":{rtf:F1}," +
                $"\"dur_s\":{info.Length:F2},\"src_rate\":{info.SourceSampleRate},\"stored_rate\":{info.SampleRate}," +
                $"\"pcm_bytes\":{info.MemoryBytes},\"stream_open_ms\":{streamOpenMs:F2}," +
                $"\"stream_mem_bytes\":{streamMem},\"borrow_held\":{(streamBorrowHeld ? "true" : "false")}," +
                $"\"ok\":{(info.State == UNAudioClipState.Loaded ? "true" : "false")}");
        }

        {
            var rawBundle = AssetBundle.LoadFromFile(rawBundlePath);
            string[] rawNames = { "raw_bgm_ogg", "raw_bgm_mp3", "raw_bgm_flac" };
            foreach (string rn in rawNames)
            {
                long gc0 = GC.GetAllocatedBytesForCurrentThread();
                long t0 = UNAudioClock.HostTimeNs;
                var task = UNAudioAssetBundles.LoadClipAsync(rawBundle, rn, UNAudioLoadOptions.Streaming);
                while (!task.IsCompleted) yield return null;
                long gcAlloc = GC.GetAllocatedBytesForCurrentThread() - gc0;
                double ms = (UNAudioClock.HostTimeNs - t0) * 1e-6;
                var rc = task.Result;
                bool ok = rc != null && rc.IsReady && rc.Length > 100.0;
                Emit("ab_rawbytes",
                    $"\"asset\":\"{rn}\",\"ms\":{ms:F2},\"gc_bytes\":{gcAlloc},\"dur_s\":{(rc != null ? rc.Length : 0):F2}," +
                    $"\"mem_bytes\":{(rc != null ? rc.Info.MemoryBytes : 0)},\"ok\":{(ok ? "true" : "false")}");
                rc?.Dispose();
            }

            var surviveClip = UNAudioAssetBundles.LoadClip(rawBundle, "raw_hit_ogg", UNAudioLoadOptions.Default);
            bool releasedImmediately = surviveClip.IsSourceReleased;
            rawBundle.Unload(true);
            yield return surviveClip.WaitUntilLoaded();
            var sv = surviveClip.Play(new UNAudioPlayParams { volume = 0.05f, pitch = 1f });
            yield return new WaitForSeconds(0.15f);
            bool survived = surviveClip.IsLoaded && UNAudioEngine.GetStats().PeakLeft > 0.0001f;
            sv.Stop();
            surviveClip.Dispose();
            Emit("ab_unload_survival",
                $"\"source_released_immediately\":{(releasedImmediately ? "true" : "false")},\"survived\":{(survived ? "true" : "false")}");
        }

        var unityBundle = AssetBundle.LoadFromFile(unityBundlePath);
        string[] unityClipNames = { "unity_bgm_48k_decompress", "unity_bgm_48k_compressed", "unity_bgm_48k_streaming", "unity_bgm_44k_mp3_decompress" };
        foreach (string un in unityClipNames)
        {
            long gc0 = GC.GetAllocatedBytesForCurrentThread();
            long t0 = UNAudioClock.HostTimeNs;
            var req = unityBundle.LoadAssetAsync<AudioClip>(un);
            yield return req;
            var ac = req.asset as AudioClip;
            if (ac != null && ac.loadState != AudioDataLoadState.Loaded)
            {
                ac.LoadAudioData();
                while (ac.loadState == AudioDataLoadState.Loading) yield return null;
            }
            double ms = (UNAudioClock.HostTimeNs - t0) * 1e-6;
            long gcAlloc = GC.GetAllocatedBytesForCurrentThread() - gc0;
            long runtimeMem = ac != null ? UnityEngine.Profiling.Profiler.GetRuntimeMemorySizeLong(ac) : 0;
            Emit("ab_unity_audioclip",
                $"\"asset\":\"{un}\",\"load_type\":\"{(ac != null ? ac.loadType.ToString() : "null")}\"," +
                $"\"load_ms\":{ms:F2},\"gc_bytes\":{gcAlloc},\"dur_s\":{(ac != null ? ac.length : 0):F2}," +
                $"\"freq\":{(ac != null ? ac.frequency : 0)},\"runtime_mem_bytes\":{runtimeMem}," +
                $"\"ok\":{(ac != null && ac.loadState == AudioDataLoadState.Loaded ? "true" : "false")}");
        }

        m_Status = "3/5 Measuring Backend-Reported Presentation Latency...";
        var unaHitAsset = unaBundle.LoadAsset<UNAudioAsset>("hit_48k_ogg");
        var unaHitClip = unaHitAsset.Load(UNAudioLoadOptions.Default);
        yield return unaHitClip.WaitUntilLoaded();

        var unaReportedLat = new List<double>();
        var unaMixLat = new List<double>();
        for (int i = 0; i < 15; i++)
        {
            long startedDsp = -1;
            UNAudioVoice targetV = default;
            Action<UNAudioVoice, long> handler = (v, dsp) => { if (v == targetV) startedDsp = dsp; };
            UNAudioEngine.VoiceStarted += handler;
            long mixBefore = UNAudioClock.MixFrame;
            long tCall = UNAudioClock.HostTimeNs;
            targetV = unaHitClip.Play(new UNAudioPlayParams { volume = 0.05f, pitch = 1f });
            double deadline = Time.realtimeSinceStartupAsDouble + 1.0;
            while (startedDsp < 0 && Time.realtimeSinceStartupAsDouble < deadline) yield return null;
            UNAudioEngine.VoiceStarted -= handler;
            if (startedDsp >= 0)
            {
                long presentNs = UNAudioClock.HostNsOfFrame(startedDsp);
                unaReportedLat.Add((presentNs - tCall) * 1e-6);
                unaMixLat.Add((startedDsp - mixBefore) * 1000.0 / Math.Max(1, dev.SampleRate));
            }
            targetV.Stop();
            yield return new WaitForSeconds(0.05f);
        }

        int schedExact = 0;
        for (int i = 0; i < 10; i++)
        {
            long targetDsp = UNAudioClock.EarliestScheduleFrame(0.04) + i * 17;
            long gotDsp = -1;
            UNAudioVoice targetV = default;
            Action<UNAudioVoice, long> handler = (v, dsp) => { if (v == targetV) gotDsp = dsp; };
            UNAudioEngine.VoiceStarted += handler;
            targetV = unaHitClip.Play(new UNAudioPlayParams { volume = 0.05f, pitch = 1f, startDspFrame = targetDsp });
            double deadline = Time.realtimeSinceStartupAsDouble + 1.0;
            while (gotDsp < 0 && Time.realtimeSinceStartupAsDouble < deadline) yield return null;
            UNAudioEngine.VoiceStarted -= handler;
            if (gotDsp == targetDsp) schedExact++;
            targetV.Stop();
            yield return new WaitForSeconds(0.02f);
        }

        Emit("latency_unaudio",
            $"\"trials\":{unaReportedLat.Count},\"reported_present_min_ms\":{Percentile(unaReportedLat, 0):F2}," +
            $"\"reported_present_p50_ms\":{Percentile(unaReportedLat, 0.5):F2},\"reported_present_p99_ms\":{Percentile(unaReportedLat, 0.99):F2}," +
            $"\"reported_present_max_ms\":{Percentile(unaReportedLat, 1):F2},\"mix_p50_ms\":{Percentile(unaMixLat, 0.5):F2}," +
            $"\"sched_exact\":{schedExact},\"sched_total\":10");

        var unityHitClip = unityBundle.LoadAsset<AudioClip>("unity_hit_48k");
        if (unityHitClip != null && unityHitClip.loadState != AudioDataLoadState.Loaded)
        {
            unityHitClip.LoadAudioData();
            while (unityHitClip.loadState == AudioDataLoadState.Loading) yield return null;
        }
        var probeGo = new GameObject("UnityAudioProbe");
        var probeSrc = probeGo.AddComponent<AudioSource>();
        probeSrc.clip = unityHitClip;
        probeSrc.volume = 0.05f;
        probeSrc.playOnAwake = false;
        var probeFilter = probeGo.AddComponent<FilterProbe>();
        if (FindAnyObjectByType<AudioListener>() == null) probeGo.AddComponent<AudioListener>();
        yield return new WaitForSeconds(0.1f);

        var unityDspLat = new List<double>();
        var unityRingEstLat = new List<double>();
        double remainingRingMs = unityRate > 0 ? (unityDspBuf * Math.Max(1, unityDspNum - 1)) * 1000.0 / unityRate : 0.0;
        for (int i = 0; i < 15; i++)
        {
            probeSrc.Stop();
            yield return new WaitForSeconds(0.06f);
            probeFilter.Triggered = false;
            probeFilter.Armed = true;
            long tCall = UNAudioClock.HostTimeNs;
            probeSrc.Play();
            double deadline = Time.realtimeSinceStartupAsDouble + 1.0;
            while (!probeFilter.Triggered && Time.realtimeSinceStartupAsDouble < deadline) yield return null;
            if (probeFilter.Triggered)
            {
                double dspMs = (probeFilter.TriggerHostNs - tCall) * 1e-6 +
                               (probeFilter.FirstNonZeroFrame * 1000.0 / Math.Max(1, unityRate));
                unityDspLat.Add(dspMs);
                unityRingEstLat.Add(dspMs + remainingRingMs);
            }
        }
        probeSrc.Stop();

        Emit("latency_unity_audiosource",
            $"\"trials\":{unityDspLat.Count},\"dsp_min_ms\":{Percentile(unityDspLat, 0):F2}," +
            $"\"dsp_p50_ms\":{Percentile(unityDspLat, 0.5):F2},\"dsp_p99_ms\":{Percentile(unityDspLat, 0.99):F2}," +
            $"\"dsp_max_ms\":{Percentile(unityDspLat, 1):F2},\"ring_extra_ms\":{remainingRingMs:F2}," +
            $"\"ring_est_p50_ms\":{Percentile(unityRingEstLat, 0.5):F2}," +
            $"\"ring_est_max_ms\":{Percentile(unityRingEstLat, 1):F2}");

        m_Status = "4/5 Measuring 64-Voice CPU Load...";
        {
            var voices = new UNAudioVoice[64];
            long t0 = UNAudioClock.HostTimeNs;
            for (int i = 0; i < 64; i++)
                voices[i] = unaHitClip.Play(new UNAudioPlayParams { volume = 0.005f, pitch = 1.0f, loop = true, pan = (i % 7 - 3) / 3f });
            double play64Ms = (UNAudioClock.HostTimeNs - t0) * 1e-6;
            yield return new WaitForSeconds(0.3f);
            UNAudioEngine.GetStats();
            double cpuSum = 0; float cpuPeak = 0; int n = 0;
            double endT = Time.realtimeSinceStartupAsDouble + 2.0;
            while (Time.realtimeSinceStartupAsDouble < endT)
            {
                var st = UNAudioEngine.GetStats();
                cpuSum += st.CpuLoad;
                if (st.CpuLoadPeak > cpuPeak) cpuPeak = st.CpuLoadPeak;
                n++;
                yield return null;
            }
            var finalSt = UNAudioEngine.GetStats();
            UNAudioEngine.StopAll();
            Emit("cpu_64voices_unaudio",
                $"\"play64_main_ms\":{play64Ms:F3},\"cpu_avg_pct\":{(n > 0 ? cpuSum / n * 100.0 : 0):F3}," +
                $"\"cpu_peak_pct\":{cpuPeak * 100.0:F3},\"device_xruns\":{finalSt.DeviceXRuns},\"starved\":{finalSt.StarvedFrames},\"active\":{finalSt.ActiveVoices}");
        }
        {
            var srcs = new AudioSource[64];
            for (int i = 0; i < 64; i++)
            {
                var go = new GameObject($"US_{i}");
                srcs[i] = go.AddComponent<AudioSource>();
                srcs[i].clip = unityHitClip;
                srcs[i].volume = 0.005f;
                srcs[i].loop = true;
            }
            long t0 = UNAudioClock.HostTimeNs;
            for (int i = 0; i < 64; i++) srcs[i].Play();
            double play64Ms = (UNAudioClock.HostTimeNs - t0) * 1e-6;
            yield return new WaitForSeconds(1.0f);
            for (int i = 0; i < 64; i++) { srcs[i].Stop(); Destroy(srcs[i].gameObject); }
            Emit("cpu_64voices_unity", $"\"play64_main_ms\":{play64Ms:F3}");
        }

        m_Status = $"5/5 Running {longRunSeconds:F0}s Drift & Underrun Test...";
        {
            var bgmAsset = unaBundle.LoadAsset<UNAudioAsset>("bgm_48k_120s_ogg");
            var bgmClip = bgmAsset.Load(new UNAudioLoadOptions { mode = UNAudioLoadMode.Stream, borrow = true });
            yield return bgmClip.WaitUntilLoaded();
            var bgmVoice = bgmClip.Play(new UNAudioPlayParams { volume = 0.15f, pitch = 1f, loop = true });
            yield return new WaitForSeconds(1.5f);

            long startHost = UNAudioClock.HostTimeNs;
            double startAudible = UNAudioClock.AudibleTime;
            long prevHost = startHost;
            double prevAudible = startAudible;
            int backwards = 0, sfxFired = 0;
            var stepErrs = new List<double>();
            var lags = new List<double>();
            double cpuSum = 0; float cpuPeak = 0; int cpuN = 0;
            UNAudioEngine.GetStats();
            double nextSfx = Time.realtimeSinceStartupAsDouble + 0.25;
            double endT = Time.realtimeSinceStartupAsDouble + longRunSeconds;
            while (Time.realtimeSinceStartupAsDouble < endT)
            {
                yield return null;
                long nowH = UNAudioClock.HostTimeNs;
                double nowA = UNAudioClock.AudibleTime;
                double expected = (nowH - prevHost) * 1e-9;
                double got = nowA - prevAudible;
                if (got < 0) backwards++;
                stepErrs.Add(Math.Abs(got - expected) * 1000.0);
                lags.Add(UNAudioClock.OutputLatency * 1000.0);
                prevHost = nowH;
                prevAudible = nowA;

                var st = UNAudioEngine.GetStats();
                cpuSum += st.CpuLoad;
                if (st.CpuLoadPeak > cpuPeak) cpuPeak = st.CpuLoadPeak;
                cpuN++;

                if (Time.realtimeSinceStartupAsDouble >= nextSfx)
                {
                    unaHitClip.Play(new UNAudioPlayParams { volume = 0.04f, pitch = 1f });
                    sfxFired++;
                    nextSfx += 0.25;
                }
            }
            long endHost = UNAudioClock.HostTimeNs;
            double endAudible = UNAudioClock.AudibleTime;
            double wallS = (endHost - startHost) * 1e-9;
            double ppm = wallS > 0 ? ((endAudible - startAudible) / wallS - 1.0) * 1e6 : 0;
            var endSt = UNAudioEngine.GetStats();
            bgmVoice.Stop();
            bgmClip.Dispose();

            Emit("longrun_unaudio",
                $"\"duration_s\":{wallS:F2},\"sfx_fired\":{sfxFired},\"ppm\":{ppm:F1}," +
                $"\"dll_step_p50_ms\":{Percentile(stepErrs, 0.5):F4},\"dll_step_p99_ms\":{Percentile(stepErrs, 0.99):F4}," +
                $"\"dll_step_max_ms\":{Percentile(stepErrs, 1):F4},\"backwards\":{backwards}," +
                $"\"lag_p50_ms\":{Percentile(lags, 0.5):F2},\"lag_max_ms\":{Percentile(lags, 1):F2}," +
                $"\"device_xruns\":{endSt.DeviceXRuns},\"starved\":{endSt.StarvedFrames},\"dropped\":{endSt.DroppedCommands},\"late\":{endSt.LateCommands}," +
                $"\"cpu_avg_pct\":{(cpuN > 0 ? cpuSum / cpuN * 100.0 : 0):F3},\"cpu_peak_pct\":{cpuPeak * 100.0:F3}");
        }

        {
            var unityBgm = unityBundle.LoadAsset<AudioClip>("unity_bgm_48k_streaming");
            if (unityBgm != null && unityBgm.loadState != AudioDataLoadState.Loaded)
            {
                unityBgm.LoadAudioData();
                while (unityBgm.loadState == AudioDataLoadState.Loading) yield return null;
            }
            probeSrc.clip = unityBgm;
            probeSrc.volume = 0.15f;
            probeSrc.loop = true;
            probeSrc.Play();
            yield return new WaitForSeconds(0.5f);

            long startH = UNAudioClock.HostTimeNs;
            double startDsp = AudioSettings.dspTime;
            int startSamp = probeSrc.timeSamples;
            long prevH = startH;
            double prevDsp = startDsp;
            int prevSamp = startSamp;
            int dspStalls = 0, sampleStalls = 0, frames = 0;
            var dspSteps = new List<double>();
            var sampleStepErrs = new List<double>();
            double endT = Time.realtimeSinceStartupAsDouble + 10.0;
            while (Time.realtimeSinceStartupAsDouble < endT)
            {
                yield return null;
                frames++;
                long h = UNAudioClock.HostTimeNs;
                double dsp = AudioSettings.dspTime;
                int samp = probeSrc.timeSamples;
                double dWall = (h - prevH) * 1e-9;
                double dDsp = dsp - prevDsp;
                if (dDsp == 0) dspStalls++;
                else dspSteps.Add(dDsp * 1000.0);
                if (samp == prevSamp) sampleStalls++;
                double dSampS = (samp - prevSamp) / (double)Math.Max(1, unityBgm.frequency);
                if (dSampS >= 0) sampleStepErrs.Add(Math.Abs(dSampS - dWall) * 1000.0);
                prevH = h; prevDsp = dsp; prevSamp = samp;
            }
            long endH = UNAudioClock.HostTimeNs;
            double wallS = (endH - startH) * 1e-9;
            double dspPpm = wallS > 0 ? ((AudioSettings.dspTime - startDsp) / wallS - 1.0) * 1e6 : 0;
            probeSrc.Stop();
            Emit("longrun_unity_audiosource",
                $"\"duration_s\":{wallS:F2},\"frames\":{frames},\"dsp_ppm\":{dspPpm:F1}," +
                $"\"dsp_stall_frames\":{dspStalls},\"sample_stall_frames\":{sampleStalls}," +
                $"\"dsp_step_p50_ms\":{Percentile(dspSteps, 0.5):F2},\"dsp_step_max_ms\":{Percentile(dspSteps, 1):F2}," +
                $"\"sample_err_p50_ms\":{Percentile(sampleStepErrs, 0.5):F2},\"sample_err_p99_ms\":{Percentile(sampleStepErrs, 0.99):F2}," +
                $"\"sample_err_max_ms\":{Percentile(sampleStepErrs, 1):F2}");
        }

        unaHitClip.Dispose();
        unaBundle.Unload(true);
        unityBundle.Unload(true);
        UNAudioEngine.Shutdown();

        Emit("done", "\"status\":\"OK\"");
        m_Status = "BENCHMARK COMPLETE!";
        SaveReport();
        FinishAndMaybeQuit();
    }

    void SaveReport()
    {
        try
        {
            string outPath = Path.Combine(Application.persistentDataPath, "unaudio_bench_result.txt");
            File.WriteAllLines(outPath, m_LogLines);
            Debug.Log($"BENCH_SAVED {outPath}");
        }
        catch (Exception e)
        {
            Debug.LogWarning($"SaveReport failed: {e}");
        }
    }

    void FinishAndMaybeQuit()
    {
#if UNITY_STANDALONE
        if (quitWhenDone) Application.Quit(0);
#endif
    }

    static string Escape(string s) => (s ?? "").Replace("\\", "\\\\").Replace("\"", "\\\"");
}
