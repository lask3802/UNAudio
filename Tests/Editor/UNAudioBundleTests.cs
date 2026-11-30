using System.Collections;
using System.IO;
using System.Linq;
using NUnit.Framework;
using UNAudio.Native;
using UnityEditor;
using UnityEngine;
using UnityEngine.TestTools;
using static UNAudio.Tests.UNAudioTestUtil;

namespace UNAudio.Tests
{
    /// <summary>
    /// AudioClips with ordinary Unity import settings, built into an AssetBundle, read back by the
    /// native engine: from the bundle file (<see cref="UNAudioBundle"/>) and through a bundle
    /// Unity has opened (<see cref="UNAudioAssetBundles"/>). The source is a 0.25 s, 44.1 kHz
    /// stereo signal with an impulse at frame 551 (left) and 588 (right), a chirp and noise.
    /// </summary>
    public class UNAudioBundleTests
    {
        const string AssetDir = "Assets/__UNAudioClipBundleTest";
        const string BundleDir = "Temp/UNAudioClipBundleTest";
        const string BundleName = "unaudio_clips";
        const int Frames = 11025;
        const int ImpulseLeft = 551;

        static string BundlePath => Path.GetFullPath(Path.Combine(BundleDir, BundleName));

        static void AddClip(string name, AudioCompressionFormat format, AudioClipLoadType load)
        {
            string path = AssetDir + "/" + name + ".wav";
            File.WriteAllBytes(path, File.ReadAllBytes(Path.GetFullPath(FixtureDir + "/impulse_44k_stereo.bytes")));
            AssetDatabase.ImportAsset(path, ImportAssetOptions.ForceSynchronousImport);
            var importer = (AudioImporter)AssetImporter.GetAtPath(path);
            var s = importer.defaultSampleSettings;
            s.compressionFormat = format;
            s.loadType = load;
            s.quality = 0.7f;
            s.sampleRateSetting = AudioSampleRateSetting.PreserveSampleRate;
            importer.defaultSampleSettings = s;
            importer.forceToMono = false;
            importer.SaveAndReimport();
        }

        [OneTimeSetUp]
        public void BuildBundle()
        {
            if (AssetDatabase.IsValidFolder(AssetDir)) AssetDatabase.DeleteAsset(AssetDir);
            AssetDatabase.CreateFolder("Assets", "__UNAudioClipBundleTest");
            // Ordinary AudioClips: nothing about them is set up for UNAudio.
            AddClip("clip_vorbis", AudioCompressionFormat.Vorbis, AudioClipLoadType.CompressedInMemory);
            AddClip("clip_adpcm", AudioCompressionFormat.ADPCM, AudioClipLoadType.DecompressOnLoad);
            AddClip("clip_pcm", AudioCompressionFormat.PCM, AudioClipLoadType.Streaming);

            Directory.CreateDirectory(BundleDir);
            var assets = new[] { "clip_vorbis", "clip_adpcm", "clip_pcm" }.Select(n => AssetDir + "/" + n + ".wav").ToArray();
            var builds = new[] { new AssetBundleBuild { assetBundleName = BundleName, assetNames = assets } };
            var manifest = BuildPipeline.BuildAssetBundles(BundleDir, builds,
                BuildAssetBundleOptions.ForceRebuildAssetBundle | BuildAssetBundleOptions.ChunkBasedCompression,
                EditorUserBuildSettings.activeBuildTarget);
            Assert.IsNotNull(manifest, "BuildAssetBundles failed");
            // Everything below comes from the bundle file.
            AssetDatabase.DeleteAsset(AssetDir);
        }

        [OneTimeTearDown]
        public void Cleanup()
        {
            UNAudioEngine.Shutdown();
            AssetBundle.UnloadAllAssetBundles(true);
            if (AssetDatabase.IsValidFolder(AssetDir)) AssetDatabase.DeleteAsset(AssetDir);
            if (Directory.Exists(BundleDir)) Directory.Delete(BundleDir, true);
        }

        [TearDown]
        public void TearDown()
        {
            UNAudioEngine.Shutdown();
            AssetBundle.UnloadAllAssetBundles(true);
        }

        static int PeakFrame(float[] interleaved, int channel, int from, int to)
        {
            int best = from;
            for (int i = from; i < to; i++)
                if (Mathf.Abs(interleaved[i * 2 + channel]) > Mathf.Abs(interleaved[best * 2 + channel])) best = i;
            return best;
        }

        [Test]
        public void Md4GivesUnitysInternalBundleFileName()
        {
            Assert.AreEqual("a448017aaf21d8525fc10ae87aa6729d", Md4.Hex("abc"));  // RFC 1320
            Assert.AreEqual("31d6cfe0d16ae931b73c59d7e0c089c0", Md4.Hex(""));
            Assert.AreEqual("043f8582f241db351ce627e153e7f0e4",
                Md4.Hex("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789"));
        }

        [UnityTest]
        public IEnumerator BundleFileIsReadWithoutUnityLoadingIt()
        {
            StartManual(44100);
            using (var bundle = UNAudioBundle.Open(BundlePath))
            {
                Assert.IsTrue(bundle.IsOpen);
                Assert.AreEqual(3, bundle.ClipCount);
                Assert.AreEqual(-1, bundle.FindClip("nope"));
                Assert.IsTrue(bundle.Contains("Assets/__UNAudioClipBundleTest/clip_vorbis.wav"));

                var info = bundle.GetClipInfo(bundle.FindClip("clip_vorbis"));
                Assert.AreEqual("clip_vorbis", info.Name);
                Assert.AreEqual("assets/__unaudioclipbundletest/clip_vorbis.wav", info.Path);
                Assert.AreEqual(UNAudioUnityFormat.Vorbis, info.Format);
                Assert.AreEqual(UNAudioUnityLoadType.CompressedInMemory, info.LoadType);
                Assert.AreEqual(2, info.Channels);
                Assert.AreEqual(44100, info.SampleRate);
                Assert.AreEqual(0.25, info.Length, 1e-3);
                Assert.Greater(info.DataBytes, 0);
                Assert.AreEqual(UNAudioUnityFormat.PCM, bundle.GetClipInfo(bundle.FindClip("clip_pcm")).Format);
                Assert.AreEqual(UNAudioUnityLoadType.Streaming, bundle.GetClipInfo(bundle.FindClip("clip_pcm")).LoadType);

                foreach (var name in new[] { "clip_vorbis", "clip_adpcm", "clip_pcm" })
                {
                    var clip = bundle.LoadClip(name, new UNAudioLoadOptions { sampleFormat = UNAudioSampleFormat.Float32 });
                    Assert.IsTrue(clip.IsSourceReleased, "nothing of the caller's is borrowed");
                    yield return Wait(() => clip.IsLoaded || clip.IsFailed);
                    Assert.IsTrue(clip.IsLoaded, name);
                    Assert.AreEqual(name, clip.Name);
                    Assert.AreEqual(2, clip.Channels);
                    Assert.AreEqual(44100, clip.SampleRate);
                    // ADPCM pads the clip to whole 64-frame blocks, exactly as Unity's own clip is.
                    Assert.AreEqual(name == "clip_adpcm" ? 11072 : Frames, clip.Frames, name);

                    const int start = 512;
                    var voice = clip.PlayScheduled(UNAudioClock.MixFrame + start);
                    float[] o = Render(start + Frames);
                    for (int i = 0; i < start * 2; i++) Assert.AreEqual(0f, o[i]);
                    // ADPCM cannot follow a one-sample impulse: its own encoding moves the peak a few frames
                    // (Unity's decode of the same clip does the same; see the comparison against GetData below).
                    Assert.AreEqual(start + ImpulseLeft, PeakFrame(o, 0, 0, start + Frames), name == "clip_adpcm" ? 4 : 0,
                        name + ": impulse position");
                    voice.Stop();
                    clip.Dispose();
                }

                var task = bundle.LoadClipAsync("clip_adpcm", UNAudioLoadOptions.Streaming);
                yield return Wait(() => task.IsCompleted);
                Assert.IsFalse(task.IsFaulted, task.Exception?.ToString());
                task.Result.Dispose();

                Assert.Throws<UNAudioException>(() => bundle.LoadClip("nope"));
            }
            Assert.Throws<UNAudioException>(() => UNAudioBundle.Open(Path.GetFullPath("Temp/no_such_bundle")));
        }

        [UnityTest]
        public IEnumerator AssetBundleRouteNeverMakesUnityLoadTheAudioClip()
        {
            StartManual(44100);
            var ab = AssetBundle.LoadFromFile(BundlePath);
            Assert.IsNotNull(ab);
            Assert.IsTrue(UNAudioAssetBundles.CanReadNatively(ab));
            var listed = UNAudioAssetBundles.GetAudioClips(ab);
            CollectionAssert.AreEquivalent(new[] { "clip_vorbis", "clip_adpcm", "clip_pcm" }, listed.Select(c => c.Name).ToArray());

            var task = UNAudioAssetBundles.LoadClipAsync(ab, "clip_vorbis",
                new UNAudioLoadOptions { sampleFormat = UNAudioSampleFormat.Float32 });
            yield return Wait(() => task.IsCompleted);
            Assert.IsFalse(task.IsFaulted, task.Exception?.ToString());
            var clip = task.Result;
            yield return Wait(() => clip.IsLoaded);
            Assert.AreEqual(Frames, clip.Frames);
            Assert.IsTrue(clip.IsSourceReleased, "the compressed bank was handed back once it was rewritten");

            var sync = UNAudioAssetBundles.LoadClip(ab, "Assets/__UNAudioClipBundleTest/clip_pcm.wav",
                new UNAudioLoadOptions { sampleFormat = UNAudioSampleFormat.Float32 });
            yield return Wait(() => sync.IsLoaded || sync.IsFailed);
            Assert.IsTrue(sync.IsLoaded);

            // The point of the native path: Unity has not created any of these AudioClips.
            var unityClips = Resources.FindObjectsOfTypeAll<AudioClip>().Select(c => c.name).ToArray();
            CollectionAssert.DoesNotContain(unityClips, "clip_vorbis");
            CollectionAssert.DoesNotContain(unityClips, "clip_pcm");

            // Same samples as Unity's own decode of the same asset (PCM: exact).
            var unityPcm = ab.LoadAsset<AudioClip>("clip_adpcm");
            Assert.IsNotNull(unityPcm);
            Assert.AreEqual(AudioClipLoadType.DecompressOnLoad, unityPcm.loadType);
            var reference = new float[unityPcm.samples * 2];
            Assert.IsTrue(unityPcm.GetData(reference, 0));
            var adpcm = UNAudioAssetBundles.LoadClip(ab, "clip_adpcm", new UNAudioLoadOptions { sampleFormat = UNAudioSampleFormat.Float32 });
            yield return Wait(() => adpcm.IsLoaded || adpcm.IsFailed);
            Assert.IsTrue(adpcm.IsLoaded);
            Assert.AreEqual(unityPcm.samples, adpcm.Frames);
            const int start = 256;
            var voice = adpcm.PlayScheduled(UNAudioClock.MixFrame + start);
            float[] o = Render(start + unityPcm.samples);
            double dot = 0, refEnergy = 0;
            for (int i = 0; i < reference.Length; i++)
            {
                dot += o[start * 2 + i] * (double)reference[i];
                refEnergy += reference[i] * (double)reference[i];
            }
            double gain = dot / refEnergy, error = 0;
            for (int i = 0; i < reference.Length; i++)
            {
                double e = o[start * 2 + i] - gain * reference[i];
                error += e * e;
            }
            Assert.AreEqual(1.0, gain, 1e-3, "mixer gain at volume 1, centre pan");
            Assert.Less(System.Math.Sqrt(error / refEnergy), 1e-4, "UNAudio output vs AudioClip.GetData");
            voice.Stop();

            // Decoded clips do not need the bundle any more.
            ab.Unload(true);
            voice = clip.PlayScheduled(UNAudioClock.MixFrame + 256);
            o = Render(256 + Frames);
            Assert.Greater(Rms(o, 0, 256, 256 + Frames), 0.01);
            clip.Dispose();
            sync.Dispose();
            adpcm.Dispose();
        }

        [UnityTest]
        public IEnumerator BundleThatCannotBeReadNativelySaysWhyBeforeUnityLoadsTheClip()
        {
            StartManual(44100);
            var ab = AssetBundle.LoadFromFile(BundlePath);
            Assert.IsNotNull(ab);
            // Unity mounted the bundle under the name it was built with; under another name the
            // native route does not find it, as with a bundle whose internal file is not CAB-<md4>.
            ab.name = "renamed_after_loading";
            Assert.IsFalse(UNAudioAssetBundles.CanReadNatively(ab));
            StringAssert.Contains("CAB-<MD4 of the bundle name 'renamed_after_loading'>", UNAudioAssetBundles.GetNativeReadError(ab));
            Assert.AreEqual(0, UNAudioAssetBundles.GetAudioClips(ab).Length);

            var sync = Assert.Throws<UNAudioException>(() => UNAudioAssetBundles.LoadClip(ab, "clip_vorbis"));
            Assert.AreEqual(UNAudioResult.UnsupportedFormat, sync.Result);
            StringAssert.Contains("cannot be read natively", sync.Message);

            var task = UNAudioAssetBundles.LoadClipAsync(ab, "clip_vorbis");
            yield return Wait(() => task.IsCompleted);
            Assert.IsTrue(task.IsFaulted);
            var failure = task.Exception.GetBaseException() as UNAudioException;
            Assert.IsNotNull(failure, task.Exception.ToString());
            Assert.AreEqual(UNAudioResult.UnsupportedFormat, failure.Result);
            StringAssert.Contains("cannot be read natively", failure.Message);

            // Saying so did not cost a load of the clip by Unity.
            CollectionAssert.DoesNotContain(Resources.FindObjectsOfTypeAll<AudioClip>().Select(c => c.name).ToArray(), "clip_vorbis");

            // A name the bundle does not have is still "not found".
            var missing = Assert.Throws<UNAudioException>(() => UNAudioAssetBundles.LoadClip(ab, "nope"));
            Assert.AreEqual(UNAudioResult.InvalidArgument, missing.Result);
            ab.Unload(true);
        }

        [UnityTest]
        public IEnumerator BundleLoadedFromMemoryStreamsNatively()
        {
            StartManual(44100);
            var ab = AssetBundle.LoadFromMemory(File.ReadAllBytes(BundlePath));
            Assert.IsNotNull(ab);
            Assert.IsTrue(UNAudioAssetBundles.CanReadNatively(ab));
            var clip = UNAudioAssetBundles.LoadClip(ab, "clip_vorbis", UNAudioLoadOptions.Streaming);
            yield return Wait(() => clip.IsReady || clip.IsFailed);
            Assert.IsTrue(clip.IsReady);
            // A Vorbis stream clip keeps the engine's own Ogg stream; the bank read from the bundle is released.
            yield return Wait(() => clip.IsSourceReleased);
            Assert.AreEqual(UNAudioLoadMode.Stream, clip.Info.Mode);
            var voice = clip.PlayScheduled(UNAudioClock.MixFrame + 256);
            System.Threading.Thread.Sleep(200);  // a stream voice primes on the stream thread
            float[] o = Render(256 + Frames);
            Assert.Greater(Rms(o, 0, 256, 256 + Frames), 0.01);
            Assert.AreEqual(UNAudioResult.Ok, voice.Error);
            voice.Stop();
            clip.Dispose();

            // An asset that is not an AudioClip still reports clearly.
            Assert.Throws<UNAudioException>(() => UNAudioAssetBundles.LoadClip(ab, "nope"));
            ab.Unload(true);
        }

        [UnityTest]
        public IEnumerator AutoModeDecodesAShortClipAndStreamsAboveTheLimit()
        {
            // The default limit is 4 MiB of PCM; a quarter of a second is far below it.
            StartManual(44100);
            using (var bundle = UNAudioBundle.Open(BundlePath))
            {
                var clip = bundle.LoadClip("clip_vorbis", UNAudioLoadOptions.Auto);
                yield return Wait(() => clip.IsLoaded || clip.IsFailed);
                Assert.IsTrue(clip.IsLoaded);
                Assert.AreEqual(UNAudioLoadMode.Decode, clip.Info.Mode);
                clip.Dispose();
            }

            // With the limit at 16 KiB the same clip (44 KiB as 16-bit PCM, a few KiB of Vorbis) is a
            // stream. The PCM clip is not: a stream of it would hold as many bytes as the decoded clip.
            UNAudioEngine.Shutdown();
            Assert.AreEqual(UNAudioResult.Ok, UNAudioEngine.Initialize(new UNAudioConfig
            {
                deviceType = UNAudioDeviceType.Manual, sampleRate = 44100, bufferFrames = 256, autoStreamBytes = 16 * 1024,
            }));
            using (var bundle = UNAudioBundle.Open(BundlePath))
            {
                var vorbis = bundle.LoadClip("clip_vorbis", UNAudioLoadOptions.Auto);
                var pcm = bundle.LoadClip("clip_pcm", UNAudioLoadOptions.Auto);
                yield return Wait(() => (vorbis.IsLoaded || vorbis.IsFailed) && (pcm.IsLoaded || pcm.IsFailed));
                Assert.IsTrue(vorbis.IsLoaded && pcm.IsLoaded);
                Assert.AreEqual(UNAudioLoadMode.Stream, vorbis.Info.Mode);
                Assert.AreEqual(UNAudioLoadMode.Decode, pcm.Info.Mode);

                var voice = vorbis.PlayScheduled(UNAudioClock.MixFrame + 256);
                System.Threading.Thread.Sleep(200);  // a stream voice primes on the stream thread
                float[] o = Render(256 + Frames);
                Assert.Greater(Rms(o, 0, 256, 256 + Frames), 0.01);
                Assert.AreEqual(UNAudioResult.Ok, voice.Error);
                voice.Stop();
                vorbis.Dispose();
                pcm.Dispose();
            }
        }
    }
}
