using System;

namespace UNAudio
{
    /// <summary>Result codes returned by the native engine.</summary>
    public enum UNAudioResult
    {
        Ok = 0,
        InvalidArgument = -1,
        NotInitialized = -2,
        AlreadyInitialized = -3,
        DeviceError = -4,
        OutOfMemory = -5,
        UnsupportedFormat = -6,
        InvalidHandle = -7,
        QueueFull = -8,
        NoFreeVoice = -9,
        NotReady = -10,
        IOError = -11,
        TooManyClips = -12,
        AbiMismatch = -13,
        /// <summary>Data failed to decode or seek after a successful open (corrupt stream, borrowed bytes changed).</summary>
        DecodeError = -14,
    }

    /// <summary>
    /// Which decoder turns a compressed clip into PCM when it is decoded whole. Stream clips always
    /// use the built-in decoders (sample-accurate seek and loop, many at once).
    /// </summary>
    public enum UNAudioDecoder
    {
        /// <summary>The default for the platform: the built-in decoders everywhere (they measured faster; see PlatformCompatibility.md).</summary>
        Auto = 0,
        /// <summary>Built-in decoders: the same samples on every platform.</summary>
        Software = 1,
        /// <summary>
        /// The operating system's decoder where it has one for the format (iOS/macOS AudioToolbox: MP3;
        /// Android MediaCodec: Vorbis, MP3), otherwise built-in. Same length and timing as the built-in
        /// decoders, slower to start.
        /// </summary>
        Platform = 2,
    }

    public enum UNAudioDeviceType
    {
        /// <summary>Platform backend: WASAPI, CoreAudio, AAudio/OpenSL ES (Oboe), PipeWire, ALSA.</summary>
        Default = 0,
        /// <summary>Real-time paced thread that discards output (CI, servers, batchmode).</summary>
        Null = 1,
        /// <summary>No audio thread; call <see cref="UNAudioEngine.Render"/> yourself (offline, tests).</summary>
        Manual = 2,
    }

    public enum UNAudioBackend
    {
        None = 0, Manual = 1, Null = 2, Wasapi = 3, CoreAudio = 4, AAudio = 5, OpenSLES = 6, Alsa = 7, PipeWire = 8,
    }

    public enum UNAudioLoadMode
    {
        /// <summary>Decode the whole clip to PCM on a worker. Playable as soon as the first slice is decoded.</summary>
        Decode = 0,
        /// <summary>Keep the compressed data; each voice decodes ahead on the stream thread. For music.</summary>
        Stream = 1,
        /// <summary>
        /// Let the engine choose once it has read the header: <see cref="Stream"/> for a clip whose PCM would be
        /// larger than <see cref="UNAudioConfig.autoStreamBytes"/> and at least twice its compressed size,
        /// <see cref="Decode"/> for everything else. <see cref="UNAudioClipInfo.Mode"/> says which, once the clip is ready.
        /// </summary>
        Auto = 2,
    }

    public enum UNAudioSampleFormat
    {
        /// <summary>16-bit PCM: half the memory of Float32, ~96 dB dynamic range.</summary>
        Int16 = 0,
        Float32 = 1,
    }

    public enum UNAudioClipState
    {
        Invalid = -1,
        /// <summary>Header not parsed yet.</summary>
        Loading = 0,
        /// <summary>Playable; decoding continues in the background.</summary>
        Ready = 1,
        /// <summary>Fully decoded (or stream prepared).</summary>
        Loaded = 2,
        Failed = 3,
    }

    public enum UNAudioVoiceState
    {
        /// <summary>Handle is stale or was never valid.</summary>
        Invalid = 0,
        /// <summary>Play was issued; the mixer has not seen it yet.</summary>
        Pending = 1,
        /// <summary>Waiting for its start frame (or for stream data).</summary>
        Scheduled = 2,
        Playing = 3,
        Paused = 4,
        Ended = 5,
    }

    /// <summary>Engine configuration. Zero means "let the engine choose".</summary>
    [Serializable]
    public struct UNAudioConfig
    {
        public UNAudioDeviceType deviceType;
        /// <summary>0 = device native rate (recommended: avoids a resampler in the OS mixer).</summary>
        public int sampleRate;
        /// <summary>0 = lowest period the device supports.</summary>
        public int bufferFrames;
        /// <summary>Request an exclusive / unshared stream (WASAPI exclusive, AAudio exclusive).</summary>
        public bool exclusive;
        /// <summary>0 = 128.</summary>
        public int maxVoices;
        /// <summary>0 = 1024.</summary>
        public int maxClips;
        /// <summary>0 = auto (1 or 2 decoder threads).</summary>
        public int decodeThreads;
        /// <summary>Which decoder decodes whole clips (<see cref="UNAudioLoadMode.Decode"/>).</summary>
        public UNAudioDecoder decoder;
        /// <summary>
        /// <see cref="UNAudioLoadMode.Auto"/> streams a compressed clip whose decoded PCM would be larger than this
        /// many bytes. 0 = 4 MiB (about 22 s of 48 kHz stereo 16-bit).
        /// </summary>
        public int autoStreamBytes;

        public static UNAudioConfig Default => default;
    }

    public readonly struct UNAudioDeviceInfo
    {
        public readonly int SampleRate;
        public readonly int Channels;
        /// <summary>Frames per device period.</summary>
        public readonly int BufferFrames;
        /// <summary>Output latency reported by the backend, in frames.</summary>
        public readonly int LatencyFrames;
        public readonly bool Exclusive;
        public readonly UNAudioBackend Backend;

        internal UNAudioDeviceInfo(in Native.una_device_info i)
        {
            SampleRate = i.sample_rate;
            Channels = i.channels;
            BufferFrames = i.buffer_frames;
            LatencyFrames = i.latency_frames;
            Exclusive = i.exclusive != 0;
            Backend = (UNAudioBackend)i.backend;
        }

        public double LatencySeconds => SampleRate > 0 ? (double)LatencyFrames / SampleRate : 0.0;
        public double BufferSeconds => SampleRate > 0 ? (double)BufferFrames / SampleRate : 0.0;

        public override string ToString() =>
            $"{Backend} {SampleRate} Hz {Channels} ch, period {BufferFrames} ({BufferSeconds * 1000.0:F2} ms), " +
            $"latency {LatencyFrames} ({LatencySeconds * 1000.0:F2} ms){(Exclusive ? ", exclusive" : "")}";
    }

    public readonly struct UNAudioStats
    {
        public readonly long Callbacks;
        public readonly long FramesRendered;
        /// <summary>Frames of silence inserted because decoding or streaming fell behind.</summary>
        public readonly long StarvedFrames;
        /// <summary>Commands dropped because the queue was full.</summary>
        public readonly long DroppedCommands;
        /// <summary>Commands applied after the dsp frame they asked for.</summary>
        public readonly long LateCommands;
        public readonly int ActiveVoices;
        public readonly int LiveClips;
        public readonly int DecodeJobs;
        public readonly int Streams;
        /// <summary>Render time / period time of the last callback (1 = no headroom).</summary>
        public readonly float CpuLoad;
        public readonly float CpuLoadPeak;
        public readonly float PeakLeft;
        public readonly float PeakRight;
        public readonly long ClipMemoryBytes;
        /// <summary>Cumulative output xruns / underruns reported by the platform backend.</summary>
        public readonly long DeviceXRuns;

        internal UNAudioStats(in Native.una_stats s)
        {
            Callbacks = s.callbacks;
            FramesRendered = s.frames_rendered;
            StarvedFrames = s.starved_frames;
            DroppedCommands = s.dropped_commands;
            LateCommands = s.late_commands;
            ActiveVoices = s.active_voices;
            LiveClips = s.live_clips;
            DecodeJobs = s.decode_jobs;
            Streams = s.streams;
            CpuLoad = s.cpu_load;
            CpuLoadPeak = s.cpu_load_peak;
            PeakLeft = s.peak_left;
            PeakRight = s.peak_right;
            ClipMemoryBytes = s.clip_memory_bytes;
            DeviceXRuns = s.device_xruns;
        }
    }

    /// <summary>How Unity compressed an AudioClip (the values of <c>UnityEngine.AudioCompressionFormat</c>).</summary>
    public enum UNAudioUnityFormat
    {
        PCM = 0,
        Vorbis = 1,
        ADPCM = 2,
        MP3 = 3,
    }

    /// <summary>The Load Type an AudioClip was imported with (the values of <c>UnityEngine.AudioClipLoadType</c>).</summary>
    public enum UNAudioUnityLoadType
    {
        DecompressOnLoad = 0,
        CompressedInMemory = 1,
        Streaming = 2,
    }

    /// <summary>An AudioClip found in an AssetBundle by <see cref="UNAudioBundle"/>.</summary>
    public readonly struct UNAudioBundleClipInfo
    {
        /// <summary>AudioClip.name.</summary>
        public readonly string Name;
        /// <summary>Asset path as the bundle stores it (lower case), e.g. <c>assets/audio/song.ogg</c>.</summary>
        public readonly string Path;
        public readonly int Channels;
        public readonly int SampleRate;
        public readonly double Length;
        /// <summary>Import setting. UNAudio decodes every one of them; it does not change how a clip is loaded here.</summary>
        public readonly UNAudioUnityFormat Format;
        /// <summary>Import setting, for information: UNAudio loads by <see cref="UNAudioLoadOptions"/>, not by this.</summary>
        public readonly UNAudioUnityLoadType LoadType;
        /// <summary>Size of the compressed data in the bundle.</summary>
        public readonly long DataBytes;

        internal UNAudioBundleClipInfo(string name, string path, in UNAudio.Native.una_bundle_clip_info i)
        {
            Name = name;
            Path = path;
            Channels = i.channels;
            SampleRate = i.sample_rate;
            Length = i.length_seconds;
            Format = (UNAudioUnityFormat)i.unity_compression_format;
            LoadType = (UNAudioUnityLoadType)i.unity_load_type;
            DataBytes = i.data_bytes;
        }
    }

    public sealed class UNAudioException : Exception
    {
        public UNAudioResult Result { get; }

        public UNAudioException(UNAudioResult result, string message) : base($"{message}: {result}")
        {
            Result = result;
        }

        internal static void ThrowIfFailed(int result, string what)
        {
            if (result < 0) throw new UNAudioException((UNAudioResult)result, what);
        }
    }
}
