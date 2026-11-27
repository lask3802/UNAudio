using System;
using System.Text;
using System.Threading.Tasks;
using UNAudio.Native;
using Unity.Collections;
using Unity.Collections.LowLevel.Unsafe;

namespace UNAudio
{
    /// <summary>
    /// An AssetBundle file read by the native engine: the AudioClips inside are loaded straight
    /// from the file into native memory and decoded there, whatever their Unity import settings
    /// (PCM, ADPCM, Vorbis, MP3; any Load Type). Unity does not have to load the bundle, no
    /// AudioClip is created and no managed copy of the audio is made.
    /// <para>
    /// Use this when you know where the bundle file is. For a bundle Unity has already opened
    /// (also from memory, a stream, the APK or Unity's cache) use
    /// <see cref="UNAudioAssetBundles.LoadClip(UnityEngine.AssetBundle,string,UNAudioLoadOptions?)"/>.
    /// </para>
    /// Supported bundles: uncompressed, LZ4 (ChunkBasedCompression) and LZMA. An LZMA bundle has
    /// no random access, so each clip costs unpacking everything stored before it; prefer LZ4.
    /// Encrypted bundles are not supported.
    /// </summary>
    public sealed class UNAudioBundle : IDisposable
    {
        uint m_Handle;
        readonly string m_Name;

        UNAudioBundle(uint handle, string name)
        {
            m_Handle = handle;
            m_Name = name;
        }

        /// <summary>
        /// Opens a bundle file and reads its directory (not the audio). <paramref name="offset"/> and
        /// <paramref name="length"/> select a bundle stored inside a larger file; leave them 0 for a
        /// plain file. On Android a <c>jar:file://...apk!/assets/...</c> path (a file under
        /// StreamingAssets) is opened in place when the APK stores it uncompressed. Unity's Android
        /// build only does that for a few extensions (<c>.bundle</c>, <c>.unity3d</c>, <c>.resource</c>,
        /// <c>.ress</c>, <c>.obb</c>, <c>.unityexp</c>): a bundle named without one of them is deflated
        /// in the APK and cannot be opened this way (<see cref="UNAudioResult.IOError"/>).
        /// </summary>
        public static unsafe UNAudioBundle Open(string path, long offset = 0, long length = 0)
        {
            if (string.IsNullOrEmpty(path)) throw new ArgumentException("No path", nameof(path));
            var utf8 = Encoding.UTF8.GetBytes(path + "\0");
            uint handle;
            int rc;
            fixed (byte* p = utf8)
                rc = UNAudioNative.una_bundle_open_file(p, offset, length, &handle);
            if (rc == (int)UNAudioResult.IOError && path.StartsWith("jar:", StringComparison.Ordinal))
                throw new UNAudioException(UNAudioResult.IOError,
                    $"Open bundle '{path}' (only an entry the APK stores without compression can be read in place: give the bundle file " +
                    "the extension .bundle, or load it with AssetBundle.LoadFromFile and UNAudioAssetBundles)");
            UNAudioException.ThrowIfFailed(rc, $"Open bundle '{path}'");
            return new UNAudioBundle(handle, System.IO.Path.GetFileName(path));
        }

        /// <summary>Opens a bundle held in memory; the bytes are copied.</summary>
        public static unsafe UNAudioBundle Open(NativeArray<byte> data, string name = null)
        {
            if (!data.IsCreated || data.Length == 0) throw new ArgumentException("No data", nameof(data));
            uint handle;
            UNAudioException.ThrowIfFailed(
                UNAudioNative.una_bundle_open_memory(NativeArrayUnsafeUtility.GetUnsafeReadOnlyPtr(data), data.Length, 1, &handle),
                $"Open bundle '{name}'");
            return new UNAudioBundle(handle, name);
        }

        /// <summary>Opens a bundle held in managed memory; the bytes are copied.</summary>
        public static unsafe UNAudioBundle Open(byte[] data, string name = null)
        {
            if (data == null || data.Length == 0) throw new ArgumentException("No data", nameof(data));
            uint handle;
            fixed (byte* p = data)
                UNAudioException.ThrowIfFailed(UNAudioNative.una_bundle_open_memory(p, data.Length, 1, &handle), $"Open bundle '{name}'");
            return new UNAudioBundle(handle, name);
        }

        public string Name => m_Name;

        /// <summary>False once disposed, or once the engine was shut down (which closes every bundle).</summary>
        public bool IsOpen
        {
            get
            {
                bool open = m_Handle != 0 && UNAudioNative.una_bundle_clip_count(m_Handle) >= 0;
                GC.KeepAlive(this);
                return open;
            }
        }

        /// <summary>Number of AudioClips in the bundle.</summary>
        public int ClipCount
        {
            get
            {
                int n = UNAudioNative.una_bundle_clip_count(m_Handle);
                GC.KeepAlive(this);  // the finalizer closes the handle: not while a call is using it
                UNAudioException.ThrowIfFailed(n, $"Bundle '{m_Name}'");
                return n;
            }
        }

        public unsafe UNAudioBundleClipInfo GetClipInfo(int index)
        {
            una_bundle_clip_info i;
            UNAudioException.ThrowIfFailed(UNAudioNative.una_bundle_get_clip_info(m_Handle, index, &i), $"Bundle '{m_Name}' clip {index}");
            var info = new UNAudioBundleClipInfo(ClipString(m_Handle, index, 0), ClipString(m_Handle, index, 1), i);
            GC.KeepAlive(this);
            return info;
        }

        /// <summary>
        /// Index of a clip by asset path, file name (with or without extension) or clip name,
        /// case-insensitive like <c>AssetBundle.LoadAsset</c>; -1 when the bundle has no such AudioClip.
        /// </summary>
        public int FindClip(string name)
        {
            int index = Find(m_Handle, name);
            GC.KeepAlive(this);
            if (index == (int)UNAudioResult.InvalidHandle) throw new UNAudioException(UNAudioResult.InvalidHandle, $"Bundle '{m_Name}' is closed");
            return index < 0 ? -1 : index;
        }

        public bool Contains(string name) => FindClip(name) >= 0;

        /// <summary>
        /// Starts loading a clip; returns at once. The data is read from the bundle file, unpacked and
        /// decoded on native worker threads (<see cref="UNAudioClip.WhenReady"/> tells when it is playable).
        /// </summary>
        public UNAudioClip LoadClip(string name, UNAudioLoadOptions options = default)
        {
            int index = FindClip(name);
            if (index < 0) throw new UNAudioException(UNAudioResult.InvalidArgument, $"No AudioClip '{name}' in bundle '{m_Name}'");
            return LoadClip(index, options);
        }

        public UNAudioClip LoadClip(int index, UNAudioLoadOptions options = default)
        {
            var clip = UNAudioClip.LoadFromBundle(m_Handle, index, options, ClipString(m_Handle, index, 0));
            GC.KeepAlive(this);
            return clip;
        }

        /// <summary>Loads a clip and completes when it is playable.</summary>
        public async Task<UNAudioClip> LoadClipAsync(string name, UNAudioLoadOptions options = default)
        {
            var clip = LoadClip(name, options);
            try
            {
                return await clip.WhenReady;
            }
            catch
            {
                clip.Dispose();  // the caller never receives it
                throw;
            }
        }

        /// <summary>Closes the file. Clips that are loading finish; loaded clips are not affected.</summary>
        public void Dispose()
        {
            if (m_Handle != 0) UNAudioNative.una_bundle_close(m_Handle);
            m_Handle = 0;
            GC.SuppressFinalize(this);
        }

        ~UNAudioBundle()
        {
            // The native call is thread-safe; a stale handle (engine shut down) is rejected there.
            if (m_Handle != 0) UNAudioNative.una_bundle_close(m_Handle);
        }

        internal static unsafe int Find(uint handle, string name)
        {
            if (string.IsNullOrEmpty(name)) return -1;
            var utf8 = Encoding.UTF8.GetBytes(name + "\0");
            fixed (byte* p = utf8) return UNAudioNative.una_bundle_find_clip(handle, p);
        }

        /// <summary>which: 0 = clip name, 1 = asset path, 2 = Unity path of the resource file.</summary>
        internal static unsafe string ClipString(uint handle, int index, int which)
        {
            byte* small = stackalloc byte[256];
            int n = UNAudioNative.una_bundle_get_clip_name(handle, index, which, small, 256);
            if (n < 0) return null;
            if (n < 256) return Encoding.UTF8.GetString(small, n);
            var big = new byte[n + 1];
            fixed (byte* p = big)
            {
                UNAudioNative.una_bundle_get_clip_name(handle, index, which, p, big.Length);
                return Encoding.UTF8.GetString(p, n);
            }
        }
    }
}
