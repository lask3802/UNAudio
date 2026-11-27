using System;
using System.Collections;
using System.Collections.Generic;
using System.IO;
using System.Runtime.InteropServices;
using UNAudio;
using UnityEngine;

/// <summary>
/// Physical acoustic loopback comparison: UNAudio vs Unity AudioSource (20 trials of 10 ms 2 kHz burst each).
/// - On Android / iOS (when compiled with UNA_NATIVE_ACOUSTIC_CAPTURE): calls native low-latency hardware-timestamped
///   capture (AAudio Input getTimestamp on Android, CoreAudio RemoteIO + AVAudioSession.inputLatency on iOS) so BOTH
///   UNAudio and Unity AudioSource share the exact same speaker, air path, mic, and hardware timestamp subtraction.
/// - On Linux Standalone: logs CLOCK_MONOTONIC Play() timestamps ("ACOUSTIC_CALL ...") to pair against an external
///   `una_device_probe listen` ALSA hw:3,0 capture process running on the exact same host clock.
/// </summary>
public class UNAudioAcousticBench : MonoBehaviour
{
    public int trials = 20;
    public bool quitWhenDone = true;

#if UNA_NATIVE_ACOUSTIC_CAPTURE && (UNITY_ANDROID || UNITY_IOS) && !UNITY_EDITOR
#if UNITY_IOS
    const string CapLib = "__Internal";
#else
    const string CapLib = "AcousticCapture";
#endif
    [DllImport(CapLib)] static extern int ac_start(out int outRate, out int outBurst);
    [DllImport(CapLib)] static extern void ac_arm(long tCallNs);
    [DllImport(CapLib)] static extern void ac_disarm();
    [DllImport(CapLib)] static extern int ac_poll(out long rawNs, out long hwTsNs, out double subMs, out double peak, out double noise);
    [DllImport(CapLib)] static extern void ac_stop();
#endif

    readonly List<string> m_Lines = new List<string>();
    string m_Status = "Starting Acoustic Loopback Benchmark...";

    class FilterProbe : MonoBehaviour
    {
        public volatile bool Armed;
        public volatile bool Triggered;
        public long TriggerHostNs;
        public int FirstNonZeroFrame;

        void OnAudioFilterRead(float[] data, int channels)
        {
            if (!Armed || Triggered) return;
            long now = UNAudioClock.HostTimeNs;
            int frames = data.Length / Math.Max(1, channels);
            for (int f = 0; f < frames; f++)
            {
                if (Math.Abs(data[f * channels]) > 0.002f)
                {
                    TriggerHostNs = now;
                    FirstNonZeroFrame = f;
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
        StartCoroutine(Run());
    }

    void OnGUI()
    {
        GUI.skin.label.fontSize = Math.Max(16, Screen.height / 40);
        GUILayout.BeginArea(new Rect(20, 20, Screen.width - 40, Screen.height - 40));
        GUILayout.Label($"UNAudio Acoustic Loopback ({Application.platform})");
        GUILayout.Label(m_Status);
        int s = Math.Max(0, m_Lines.Count - 16);
        for (int i = s; i < m_Lines.Count; i++) GUILayout.Label(m_Lines[i]);
        GUILayout.EndArea();
    }

    void LogLine(string s)
    {
        Debug.Log(s);
        m_Lines.Add(s);
    }

    static double Pct(List<double> v, double p)
    {
        if (v.Count == 0) return 0;
        var s = new List<double>(v);
        s.Sort();
        int idx = (int)Math.Round(p * (s.Count - 1));
        return s[Math.Max(0, Math.Min(s.Count - 1, idx))];
    }

    static byte[] BuildBurst2kWav(int rate, out float[] monoSamples)
    {
        int n = rate / 100; // 10 ms
        int rise = Math.Max(1, rate / 2000); // 0.5 ms
        int fall = Math.Max(1, rate / 500);  // 2.0 ms
        monoSamples = new float[n];
        byte[] wav = new byte[44 + n * 4];
        using (var ms = new MemoryStream(wav))
        using (var bw = new BinaryWriter(ms))
        {
            bw.Write(new[] { 'R', 'I', 'F', 'F' });
            bw.Write(36 + n * 4);
            bw.Write(new[] { 'W', 'A', 'V', 'E', 'f', 'm', 't', ' ' });
            bw.Write(16);
            bw.Write((short)1);
            bw.Write((short)2);
            bw.Write(rate);
            bw.Write(rate * 4);
            bw.Write((short)4);
            bw.Write((short)16);
            bw.Write(new[] { 'd', 'a', 't', 'a' });
            bw.Write(n * 4);
            for (int i = 0; i < n; i++)
            {
                double env = 1.0;
                if (i < rise) env = 0.5 - 0.5 * Math.Cos(Math.PI * i / rise);
                else if (i > n - fall) env = 0.5 - 0.5 * Math.Cos(Math.PI * (n - i) / fall);
                double val = 0.90 * env * Math.Sin(2.0 * Math.PI * 2000.0 * i / rate);
                monoSamples[i] = (float)val;
                short s = (short)Math.Round(val * 32767.0);
                bw.Write(s);
                bw.Write(s);
            }
        }
        return wav;
    }

    IEnumerator Run()
    {
        yield return new WaitForSeconds(0.5f);

        // Reference Unity Microphone so Unity auto-injects RECORD_AUDIO / NSMicrophoneUsageDescription.
        int micCount = Microphone.devices != null ? Microphone.devices.Length : 0;
        bool nativeCap = false;
        int capRate = 48000, capBurst = 0;
#if UNA_NATIVE_ACOUSTIC_CAPTURE && (UNITY_ANDROID || UNITY_IOS) && !UNITY_EDITOR
        int rc = ac_start(out capRate, out capBurst);
        nativeCap = (rc == 0);
        LogLine($"ACOUSTIC_CAP {{\"ok\":{(nativeCap ? "true" : "false")},\"rc\":{rc},\"rate\":{capRate},\"burst\":{capBurst},\"unity_mics\":{micCount}}}");
#else
        LogLine($"ACOUSTIC_CAP {{\"mode\":\"external_listen\",\"unity_mics\":{micCount}}}");
#endif

        UNAudioEngine.Initialize(UNAudioConfig.Default);
        yield return new WaitForSeconds(0.5f);
        var dev = UNAudioEngine.Device;
        AudioSettings.GetDSPBufferSize(out int uBuf, out int uNum);
        int uRate = AudioSettings.outputSampleRate;
        double uRingMs = uRate > 0 ? (uBuf * uNum) * 1000.0 / uRate : 0.0;
        double uRemRingMs = uRate > 0 ? (uBuf * Math.Max(1, uNum - 1)) * 1000.0 / uRate : 0.0;

        LogLine($"ACOUSTIC_ENV {{\"platform\":\"{Application.platform}\",\"una_backend\":\"{dev.Backend}\"," +
                $"\"una_rate\":{dev.SampleRate},\"una_period\":{dev.BufferFrames},\"una_live_lat_ms\":{dev.LatencySeconds * 1000.0:F2}," +
                $"\"unity_rate\":{uRate},\"unity_dsp_buf\":{uBuf},\"unity_dsp_num\":{uNum},\"unity_ring_ms\":{uRingMs:F2} }}");

        byte[] wav = BuildBurst2kWav(48000, out float[] mono);
        var unaClip = UNAudioClip.Load(wav, UNAudioLoadOptions.Default, "burst2k");
        yield return unaClip.WaitUntilLoaded();

        var unityClip = AudioClip.Create("burst2k_unity", mono.Length, 1, 48000, false);
        unityClip.SetData(mono, 0);
        var go = new GameObject("UnityAcousticProbe");
        var src = go.AddComponent<AudioSource>();
        src.clip = unityClip;
        src.volume = 0.90f;
        src.playOnAwake = false;
        var fp = go.AddComponent<FilterProbe>();
        if (FindAnyObjectByType<AudioListener>() == null) go.AddComponent<AudioListener>();

        yield return new WaitForSeconds(0.6f); // let noise floor calibrate

        // ── Phase 1: UNAudio (20 trials) ──
        m_Status = $"Phase 1/2: UNAudio ({trials} trials)...";
        var unaRaw = new List<double>();
        var unaHw = new List<double>();
        var unaSub = new List<double>();
        var unaRep = new List<double>();
        double lastNoise = 0;

        for (int t = 0; t < trials; t++)
        {
            long startedDsp = -1;
            UNAudioVoice targetV = default;
            Action<UNAudioVoice, long> handler = (v, dsp) => { if (v == targetV) startedDsp = dsp; };
            UNAudioEngine.VoiceStarted += handler;

            long tCall = UNAudioClock.HostTimeNs;
#if UNA_NATIVE_ACOUSTIC_CAPTURE && (UNITY_ANDROID || UNITY_IOS) && !UNITY_EDITOR
            if (nativeCap) ac_arm(tCall);
#endif
            targetV = unaClip.Play(new UNAudioPlayParams { volume = 0.90f, pitch = 1.0f });

            long deadline = tCall + 350000000L;
            bool gotHit = false;
            long rawNs = 0, hwNs = 0;
            double subMs = 0, peak = 0;
            while (UNAudioClock.HostTimeNs < deadline)
            {
#if UNA_NATIVE_ACOUSTIC_CAPTURE && (UNITY_ANDROID || UNITY_IOS) && !UNITY_EDITOR
                if (nativeCap && !gotHit && ac_poll(out rawNs, out hwNs, out subMs, out peak, out lastNoise) == 1)
                    gotHit = true;
#endif
                if ((gotHit || !nativeCap) && startedDsp >= 0) break;
                yield return null;
            }
#if UNA_NATIVE_ACOUSTIC_CAPTURE && (UNITY_ANDROID || UNITY_IOS) && !UNITY_EDITOR
            if (nativeCap) ac_disarm();
#endif
            UNAudioEngine.VoiceStarted -= handler;

            double repMs = startedDsp >= 0 ? (UNAudioClock.HostNsOfFrame(startedDsp) - tCall) * 1e-6 : -1.0;
            if (repMs >= 0) unaRep.Add(repMs);
            if (gotHit)
            {
                unaRaw.Add((rawNs - tCall) * 1e-6);
                unaHw.Add((hwNs - tCall) * 1e-6);
                unaSub.Add(subMs);
            }
            LogLine($"ACOUSTIC_CALL {{\"engine\":\"unaudio\",\"trial\":{t},\"call_ns\":{tCall},\"reported_ms\":{repMs:F2},\"got\":{(gotHit ? "true" : "false")},\"hw_ms\":{(gotHit ? (hwNs - tCall) * 1e-6 : -1.0):F2} }}");
            yield return new WaitForSeconds(0.32f);
        }

        // Pause between phases
        yield return new WaitForSeconds(0.5f);

        // ── Phase 2: Unity AudioSource (20 trials) ──
        m_Status = $"Phase 2/2: Unity AudioSource ({trials} trials)...";
        var uniRaw = new List<double>();
        var uniHw = new List<double>();
        var uniSub = new List<double>();
        var uniRingEst = new List<double>();

        for (int t = 0; t < trials; t++)
        {
            src.Stop();
            yield return new WaitForSeconds(0.05f);
            fp.Triggered = false;
            fp.Armed = true;

            long tCall = UNAudioClock.HostTimeNs;
#if UNA_NATIVE_ACOUSTIC_CAPTURE && (UNITY_ANDROID || UNITY_IOS) && !UNITY_EDITOR
            if (nativeCap) ac_arm(tCall);
#endif
            src.Play();

            long deadline = tCall + 400000000L;
            bool gotHit = false;
            long rawNs = 0, hwNs = 0;
            double subMs = 0, peak = 0;
            while (UNAudioClock.HostTimeNs < deadline)
            {
#if UNA_NATIVE_ACOUSTIC_CAPTURE && (UNITY_ANDROID || UNITY_IOS) && !UNITY_EDITOR
                if (nativeCap && !gotHit && ac_poll(out rawNs, out hwNs, out subMs, out peak, out lastNoise) == 1)
                    gotHit = true;
#endif
                if ((gotHit || !nativeCap) && fp.Triggered) break;
                yield return null;
            }
#if UNA_NATIVE_ACOUSTIC_CAPTURE && (UNITY_ANDROID || UNITY_IOS) && !UNITY_EDITOR
            if (nativeCap) ac_disarm();
#endif
            double ringEst = fp.Triggered
                ? (fp.TriggerHostNs - tCall) * 1e-6 + (fp.FirstNonZeroFrame * 1000.0 / Math.Max(1, uRate)) + uRemRingMs
                : -1.0;
            if (ringEst >= 0) uniRingEst.Add(ringEst);
            if (gotHit)
            {
                uniRaw.Add((rawNs - tCall) * 1e-6);
                uniHw.Add((hwNs - tCall) * 1e-6);
                uniSub.Add(subMs);
            }
            LogLine($"ACOUSTIC_CALL {{\"engine\":\"unity\",\"trial\":{t},\"call_ns\":{tCall},\"ring_est_ms\":{ringEst:F2},\"got\":{(gotHit ? "true" : "false")},\"hw_ms\":{(gotHit ? (hwNs - tCall) * 1e-6 : -1.0):F2} }}");
            yield return new WaitForSeconds(0.32f);
        }

#if UNA_NATIVE_ACOUSTIC_CAPTURE && (UNITY_ANDROID || UNITY_IOS) && !UNITY_EDITOR
        if (nativeCap) ac_stop();
#endif
        unaClip.Dispose();
        UNAudioEngine.Shutdown();

        LogLine($"ACOUSTIC_SUMMARY_JSON {{\"platform\":\"{Application.platform}\",\"trials\":{trials}," +
                $"\"una_detected\":{unaHw.Count},\"una_raw_p50_ms\":{Pct(unaRaw, 0.5):F2},\"una_sub_p50_ms\":{Pct(unaSub, 0.5):F2}," +
                $"\"una_hw_min_ms\":{Pct(unaHw, 0):F2},\"una_hw_p50_ms\":{Pct(unaHw, 0.5):F2},\"una_hw_p95_ms\":{Pct(unaHw, 0.95):F2},\"una_hw_max_ms\":{Pct(unaHw, 1):F2},\"una_reported_p50_ms\":{Pct(unaRep, 0.5):F2}," +
                $"\"unity_detected\":{uniHw.Count},\"unity_raw_p50_ms\":{Pct(uniRaw, 0.5):F2},\"unity_sub_p50_ms\":{Pct(uniSub, 0.5):F2}," +
                $"\"unity_hw_min_ms\":{Pct(uniHw, 0):F2},\"unity_hw_p50_ms\":{Pct(uniHw, 0.5):F2},\"unity_hw_p95_ms\":{Pct(uniHw, 0.95):F2},\"unity_hw_max_ms\":{Pct(uniHw, 1):F2},\"unity_ring_est_p50_ms\":{Pct(uniRingEst, 0.5):F2}," +
                $"\"delta_unity_minus_una_ms\":{(Pct(uniHw, 0.5) - Pct(unaHw, 0.5)):F2},\"noise_2k\":{lastNoise:F4} }}");
        LogLine("ACOUSTIC_DONE");

        try
        {
            File.WriteAllLines(Path.Combine(Application.persistentDataPath, "unaudio_acoustic_result.txt"), m_Lines);
        }
        catch (Exception) { }

        m_Status = "ACOUSTIC BENCHMARK DONE!";
#if UNITY_STANDALONE
        if (quitWhenDone) Application.Quit(0);
#endif
    }
}
