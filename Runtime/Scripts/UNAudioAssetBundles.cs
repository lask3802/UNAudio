using System;
using System.Collections.Generic;
using System.Threading.Tasks;
using UNAudio.Native;
using Unity.Collections;
using Unity.Collections.LowLevel.Unsafe;
using Unity.IO.LowLevel.Unsafe;
using UnityEngine;

namespace UNAudio
{
    /// <summary>
    /// Loading audio out of an AssetBundle Unity has opened. The bundle can carry:
    /// <list type="bullet">
    /// <item>AudioClips with any import settings (PCM, ADPCM, Vorbis, MP3; any Load Type). This is
    /// the default path: the compressed data is read through Unity's file system straight into
    /// native memory and decoded by the native engine. Unity never creates the AudioClip, and
    /// there is no managed copy. It works however the bundle was loaded (file, memory, stream,
    /// APK, Unity's download cache).</item>
    /// <item><see cref="UNAudioAsset"/>s (imported .ogg/.wav/.mp3/.flac) or plain
    /// <see cref="TextAsset"/>s (.bytes files with Ogg/WAV/MP3/FLAC data), read from the asset's
    /// native memory.</item>
    /// </list>
    /// To read a bundle file without Unity opening it at all, use <see cref="UNAudioBundle"/>.
    /// </summary>
    public static class UNAudioAssetBundles
    {
        /// <summary>
        /// Loads <paramref name="assetName"/> from the bundle asynchronously and starts decoding it.
        /// Completes when the clip is playable.
        /// </summary>
        public static async Task<UNAudioClip> LoadClipAsync(AssetBundle bundle, string assetName,
                                                            UNAudioLoadOptions? options = null)
        {
            if (bundle == null) throw new ArgumentNullException(nameof(bundle));
            var o = options ?? UNAudioLoadOptions.Default;

            // AudioClips first, natively: asking Unity for the object would make it load the clip.
            UNAudioClip clip = null;
            uint table = await MountAsync(bundle);
            int index = table != 0 ? UNAudioBundle.Find(table, assetName) : -1;
            if (index >= 0)
            {
                var read = BeginClipRead(table, index);
                try
                {
                    await read.Completion();
                }
                catch
                {
                    read.Abandon();
                    throw;
                }
                clip = read.Load(o);
            }
            else
            {
                // Without the native table an untyped request would have Unity load the AudioClip
                // only to be told it cannot be used: ask for the two types that can be played.
                UnityEngine.Object obj = table != 0
                    ? await LoadAssetAsync(bundle, assetName)
                    : (UnityEngine.Object)await LoadTypedAsync<UNAudioAsset>(bundle, assetName) ?? await LoadTypedAsync<TextAsset>(bundle, assetName);
                clip = obj switch
                {
                    UNAudioAsset a => a.Load(options),
                    TextAsset t => UNAudioClip.Load(t, o),
                    null when table == 0 && bundle.Contains(assetName) => throw NotReadableNatively(bundle, assetName),
                    null => throw new UNAudioException(UNAudioResult.InvalidArgument, $"'{assetName}' not found in bundle '{bundle.name}'"),
                    _ => throw new UNAudioException(UNAudioResult.InvalidArgument, $"'{assetName}' is a {obj.GetType().Name}, not audio"),
                };
            }
            try
            {
                return await clip.WhenReady;
            }
            catch
            {
                // The caller never receives this clip, so it cannot release it.
                clip.Dispose();
                throw;
            }
        }

        /// <summary>
        /// Loads every <see cref="UNAudioAsset"/> in the bundle and starts their shared clips
        /// (<see cref="UNAudioAsset.Clip"/>), e.g. during a loading screen. Completes when all of
        /// them are playable; a clip that fails to load faults the task (the others stay loaded).
        /// The clips are released when the assets unload, or with <see cref="UNAudioAsset.Unload"/>.
        /// </summary>
        public static async Task<UNAudioAsset[]> PreloadAsync(AssetBundle bundle)
        {
            if (bundle == null) throw new ArgumentNullException(nameof(bundle));
            var assets = await LoadAllAsync(bundle);
            var ready = new Task<UNAudioClip>[assets.Length];
            for (int i = 0; i < assets.Length; i++) ready[i] = assets[i].LoadAsync();
            await Task.WhenAll(ready);
            return assets;
        }

        /// <summary>
        /// Synchronous variant: the compressed data is read now (as <c>AssetBundle.LoadAsset</c> would);
        /// decoding still runs in the background.
        /// </summary>
        public static UNAudioClip LoadClip(AssetBundle bundle, string assetName, UNAudioLoadOptions? options = null)
        {
            if (bundle == null) throw new ArgumentNullException(nameof(bundle));
            var o = options ?? UNAudioLoadOptions.Default;
            uint table = Mount(bundle);
            int index = table != 0 ? UNAudioBundle.Find(table, assetName) : -1;
            if (index >= 0)
            {
                var read = BeginClipRead(table, index);
                read.Complete();
                return read.Load(o);
            }
            var a = bundle.LoadAsset<UNAudioAsset>(assetName);
            if (a != null) return a.Load(options);
            var t = bundle.LoadAsset<TextAsset>(assetName);
            if (t != null) return UNAudioClip.Load(t, o);
            if (table == 0 && bundle.Contains(assetName)) throw NotReadableNatively(bundle, assetName);
            throw new UNAudioException(UNAudioResult.InvalidArgument, $"'{assetName}' not found in bundle '{bundle.name}'");
        }

        /// <summary>
        /// The AudioClips of a bundle Unity has opened, as the native reader sees them (none if the
        /// bundle cannot be read natively: see <see cref="CanReadNatively"/>).
        /// </summary>
        public static unsafe UNAudioBundleClipInfo[] GetAudioClips(AssetBundle bundle)
        {
            if (bundle == null) throw new ArgumentNullException(nameof(bundle));
            uint table = Mount(bundle);
            int n = table != 0 ? UNAudioNative.una_bundle_clip_count(table) : 0;
            var clips = new UNAudioBundleClipInfo[Math.Max(n, 0)];
            for (int i = 0; i < clips.Length; i++)
            {
                una_bundle_clip_info info;
                UNAudioNative.una_bundle_get_clip_info(table, i, &info);
                clips[i] = new UNAudioBundleClipInfo(UNAudioBundle.ClipString(table, i, 0), UNAudioBundle.ClipString(table, i, 1), info);
            }
            return clips;
        }

        /// <summary>
        /// Whether the bundle's object table was found in Unity's file system and understood. False
        /// for a bundle whose internal file name is not derived from its name the way
        /// <c>BuildPipeline.BuildAssetBundles</c> does it, or whose serialized format is not supported.
        /// </summary>
        public static bool CanReadNatively(AssetBundle bundle) => bundle != null && Mount(bundle) != 0;

        /// <summary>
        /// Why <see cref="CanReadNatively"/> is false for this bundle, in words; null when it can be read.
        /// </summary>
        public static string GetNativeReadError(AssetBundle bundle)
        {
            if (bundle == null) throw new ArgumentNullException(nameof(bundle));
            if (Mount(bundle) != 0) return null;
            return s_MountErrors.TryGetValue(bundle, out string why) ? why : "the bundle could not be read";
        }

        static UNAudioException NotReadableNatively(AssetBundle bundle, string assetName) =>
            new UNAudioException(UNAudioResult.UnsupportedFormat,
                $"'{assetName}' in bundle '{bundle.name}' is neither a UNAudioAsset nor a TextAsset, and the bundle's AudioClips cannot be read natively: {GetNativeReadError(bundle)}");

        // ── Bundles Unity has mounted ────────────────────────────────

        // Unity mounts a loaded bundle as archive:/CAB-<md4 of the bundle name>/, with the object
        // table in a file of the same name and the audio data in "<that>.resource". The table is
        // parsed once per bundle by the native reader and kept until the bundle is unloaded.
        // The object table is read whole into a native buffer; a serialized file larger than this
        // (objects with a lot of inline data) is left to Unity's own loading.
        const long kMaxTableBytes = 256L << 20;
        const long kMaxBankBytes = int.MaxValue;

        static readonly Dictionary<AssetBundle, uint> s_Tables = new Dictionary<AssetBundle, uint>();
        static readonly Dictionary<AssetBundle, string> s_MountErrors = new Dictionary<AssetBundle, string>();  // for tables that are 0
        static readonly List<AssetBundle> s_Gone = new List<AssetBundle>();

        static bool TryGetTable(AssetBundle bundle, out uint table)
        {
            // Unloaded bundles compare equal to null: close their tables.
            foreach (var kv in s_Tables)
                if (kv.Key == null) s_Gone.Add(kv.Key);
            foreach (var gone in s_Gone)
            {
                UNAudioNative.una_bundle_close(s_Tables[gone]);
                s_Tables.Remove(gone);
                s_MountErrors.Remove(gone);
            }
            s_Gone.Clear();
            if (s_Tables.TryGetValue(bundle, out table))
            {
                // An engine shutdown closes every native bundle; a closed handle is rejected.
                if (table == 0 || UNAudioNative.una_bundle_clip_count(table) >= 0) return true;
                s_Tables.Remove(bundle);
            }
            table = 0;
            return false;
        }

        static string TablePath(AssetBundle bundle)
        {
            string cab = "CAB-" + Md4.Hex(bundle.name);
            return "archive:/" + cab + "/" + cab;
        }

        static uint Mount(AssetBundle bundle)
        {
            if (TryGetTable(bundle, out uint table)) return table;
            string path = TablePath(bundle);
            long size = FileSize(path);
            string why = SizeProblem(bundle, path, size);
            if (why == null)
            {
                var read = new VfsRead(path, 0, size);
                read.Complete();
                table = OpenTable(read, path, out why);
            }
            s_Tables[bundle] = table;
            if (table == 0) s_MountErrors[bundle] = why;
            return table;
        }

        static async Task<uint> MountAsync(AssetBundle bundle)
        {
            if (TryGetTable(bundle, out uint table)) return table;
            string path = TablePath(bundle);
            long size = FileSize(path);
            string why = SizeProblem(bundle, path, size);
            if (why == null)
            {
                var read = new VfsRead(path, 0, size);
                try
                {
                    await read.Completion();
                }
                catch
                {
                    read.Abandon();
                    throw;
                }
                table = OpenTable(read, path, out why);
            }
            // While the read was in flight the bundle may have been unloaded, or another load
            // of the same bundle may have mounted it first: either way this table is surplus.
            if (bundle == null)
            {
                if (table != 0) UNAudioNative.una_bundle_close(table);
                return 0;
            }
            if (TryGetTable(bundle, out uint existing))
            {
                if (table != 0 && table != existing) UNAudioNative.una_bundle_close(table);
                return existing;
            }
            s_Tables[bundle] = table;
            if (table == 0) s_MountErrors[bundle] = why;
            return table;
        }

        // Null when the object table at `path` can be read whole; otherwise why not.
        static string SizeProblem(AssetBundle bundle, string path, long size)
        {
            if (size <= 0)
                return $"Unity has no file '{path}' mounted for it. The bundle's internal file name is not CAB-<MD4 of the bundle name '{bundle.name}'>, " +
                       "as with scene bundles and bundles not built by BuildPipeline.BuildAssetBundles. UNAudioBundle.Open(path) reads the bundle file whatever its internal names are";
            if (size > kMaxTableBytes)
                return $"its serialized file is {size} bytes, more than the {kMaxTableBytes >> 20} MB that are read natively";
            return null;
        }

        // 0 when the native reader does not understand the table (the caller falls back to Unity
        // for the asset types Unity can hand over), with the reason in `why`.
        static unsafe uint OpenTable(VfsRead read, string path, out string why)
        {
            uint table = 0;
            why = null;
            if (read.Failed)
            {
                why = $"reading '{path}' through Unity's file system failed";
            }
            else
            {
                int rc = UNAudioNative.una_bundle_open_memory((void*)read.Buffer, read.Size, 1, &table);
                if (rc < 0)
                {
                    table = 0;
                    // The serialized file format version: big-endian, 8 bytes into the file.
                    byte* b = (byte*)read.Buffer;
                    string version = read.Size >= 12 ? ((b[8] << 24) | (b[9] << 16) | (b[10] << 8) | b[11]).ToString() : "unknown";
                    why = $"the native reader refused its serialized file ({(UNAudioResult)rc}). The file's format version is {version}; UNAudio reads version 22 " +
                          "(written by the Unity 6000.0 and 6000.3 editors it was tested with)";
                }
            }
            read.Abandon();  // the native side copied what it keeps
            return table;
        }

        static unsafe long FileSize(string path)
        {
            FileInfoResult info;
            var handle = AsyncReadManager.GetFileInfo(path, &info);
            handle.JobHandle.Complete();  // metadata of a mounted archive: no disk access
            bool ok = handle.Status == ReadStatus.Complete && info.FileState == FileState.Exists;
            handle.Dispose();
            return ok ? info.FileSize : 0;
        }

        static unsafe ClipRead BeginClipRead(uint table, int index)
        {
            una_bundle_clip_info info;
            UNAudioException.ThrowIfFailed(UNAudioNative.una_bundle_get_clip_info(table, index, &info), "Bundle clip");
            string resource = UNAudioBundle.ClipString(table, index, 2);
            string name = UNAudioBundle.ClipString(table, index, 0);
            if (string.IsNullOrEmpty(resource) || info.data_bytes <= 0)
                throw new UNAudioException(UNAudioResult.UnsupportedFormat, $"AudioClip '{name}' has no data in the bundle");
            // The table's numbers are only believed as far as the resource file backs them.
            long resourceSize = FileSize(resource);
            if (info.data_offset < 0 || info.data_bytes > kMaxBankBytes || info.data_offset > resourceSize - info.data_bytes)
                throw new UNAudioException(UNAudioResult.UnsupportedFormat, $"AudioClip '{name}' points outside '{resource}'");
            return new ClipRead(new VfsRead(resource, info.data_offset, info.data_bytes), name);
        }

        /// <summary>One read through Unity's file system into a native buffer.</summary>
        sealed class VfsRead
        {
            public IntPtr Buffer;
            public readonly long Size;
            ReadHandle m_Handle;
            IntPtr m_Command;  // the ReadCommand, which must outlive the read

            public unsafe VfsRead(string path, long offset, long size)
            {
                Size = size;
                Buffer = (IntPtr)UnsafeUtility.Malloc(size, 16, Allocator.Persistent);
                if (Buffer == IntPtr.Zero) throw new UNAudioException(UNAudioResult.OutOfMemory, $"Reading '{path}'");
                var command = (ReadCommand*)UnsafeUtility.Malloc(sizeof(ReadCommand), 8, Allocator.Persistent);
                if (command == null)
                {
                    UnsafeUtility.Free((void*)Buffer, Allocator.Persistent);
                    Buffer = IntPtr.Zero;
                    throw new UNAudioException(UNAudioResult.OutOfMemory, $"Reading '{path}'");
                }
                command->Offset = offset;
                command->Size = size;
                command->Buffer = (void*)Buffer;
                m_Command = (IntPtr)command;
                m_Handle = AsyncReadManager.Read(path, command, 1);
            }

            public bool Failed { get; private set; }

            public void Complete()
            {
                m_Handle.JobHandle.Complete();
                Finish();
            }

            public async Task Completion()
            {
                while (m_Handle.Status == ReadStatus.InProgress) await Task.Yield();
                Finish();
            }

            unsafe void Finish()
            {
                Failed = m_Handle.Status != ReadStatus.Complete;
                m_Handle.Dispose();
                UnsafeUtility.Free((void*)m_Command, Allocator.Persistent);
                m_Command = IntPtr.Zero;
            }

            /// <summary>Hands the buffer over; the new owner frees it.</summary>
            public IntPtr Take()
            {
                var b = Buffer;
                Buffer = IntPtr.Zero;
                return b;
            }

            /// <summary>Frees the buffer (after the read finished).</summary>
            public unsafe void Abandon()
            {
                if (m_Command != IntPtr.Zero)
                {
                    // Still reading into the buffer: wait before freeing it.
                    m_Handle.JobHandle.Complete();
                    Finish();
                }
                if (Buffer != IntPtr.Zero) UnsafeUtility.Free((void*)Buffer, Allocator.Persistent);
                Buffer = IntPtr.Zero;
            }
        }

        sealed class ClipRead
        {
            readonly VfsRead m_Read;
            readonly string m_Name;

            public ClipRead(VfsRead read, string name)
            {
                m_Read = read;
                m_Name = name;
            }

            public void Complete() => m_Read.Complete();
            public Task Completion() => m_Read.Completion();
            public void Abandon() => m_Read.Abandon();

            /// <summary>Gives the compressed bank to the engine, which reads it in place and frees it.</summary>
            public UNAudioClip Load(UNAudioLoadOptions options)
            {
                if (m_Read.Failed)
                {
                    m_Read.Abandon();
                    throw new UNAudioException(UNAudioResult.IOError, $"Reading AudioClip '{m_Name}' from its bundle");
                }
                return UNAudioClip.LoadOwnedBuffer(m_Read.Take(), m_Read.Size, options, m_Name);
            }
        }

        // ── UNAudioAsset / TextAsset ─────────────────────────────────

        static Task<UNAudioAsset[]> LoadAllAsync(AssetBundle bundle)
        {
            var tcs = new TaskCompletionSource<UNAudioAsset[]>(TaskCreationOptions.RunContinuationsAsynchronously);
            var request = bundle.LoadAllAssetsAsync<UNAudioAsset>();
            request.completed += _ =>
            {
                try
                {
                    var all = request.allAssets;
                    var assets = new UNAudioAsset[all.Length];
                    for (int i = 0; i < all.Length; i++) assets[i] = (UNAudioAsset)all[i];
                    tcs.TrySetResult(assets);
                }
                catch (Exception e)
                {
                    tcs.TrySetException(e);
                }
            };
            return tcs.Task;
        }

        static Task<T> LoadTypedAsync<T>(AssetBundle bundle, string assetName) where T : UnityEngine.Object
        {
            var tcs = new TaskCompletionSource<T>(TaskCreationOptions.RunContinuationsAsynchronously);
            var request = bundle.LoadAssetAsync<T>(assetName);
            request.completed += _ =>
            {
                try
                {
                    tcs.TrySetResult(request.asset as T);
                }
                catch (Exception e)
                {
                    tcs.TrySetException(e);  // e.g. the bundle was unloaded before the request completed
                }
            };
            return tcs.Task;
        }

        static Task<UnityEngine.Object> LoadAssetAsync(AssetBundle bundle, string assetName)
        {
            var tcs = new TaskCompletionSource<UnityEngine.Object>(TaskCreationOptions.RunContinuationsAsynchronously);
            var request = bundle.LoadAssetAsync<UnityEngine.Object>(assetName);
            request.completed += _ =>
            {
                try
                {
                    // A UNAudioAsset's TextAsset sub-object can win the name lookup; prefer the main asset.
                    var main = request.asset;
                    if (main is TextAsset)
                    {
                        var asset = bundle.LoadAsset<UNAudioAsset>(assetName);
                        if (asset != null) main = asset;
                    }
                    tcs.TrySetResult(main);
                }
                catch (Exception e)
                {
                    // e.g. the bundle was unloaded before the request completed
                    tcs.TrySetException(e);
                }
            };
            return tcs.Task;
        }
    }
}
