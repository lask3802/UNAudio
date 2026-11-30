// Unity AssetBundles and FSB5 banks. The bundles under fixtures/bundles were built by Unity
// 6000.3.21f1 from short test signals (an impulse, a chirp and noise) with every import
// format; manifest.tsv and the *.s16 files are Unity's own decode of the same clips
// (AudioClip.GetData on the Decompress On Load clips, which Unity keeps as 16-bit PCM).
//   linux_lz4     ChunkBasedCompression | AssetBundleStripUnityVersion
//   linux_lzma    BuildAssetBundleOptions.None
//   linux_raw     UncompressedAssetBundle
//   linux_notree  ChunkBasedCompression | DisableWriteTypeTree
//   android_lz4   as linux_lz4, built for Android: the only target here that stores MP3

#include "Bundle/UnityBundle.h"
#include "Core/Compression.h"
#include "Decode/Fsb.h"
#include "Decode/SourceDecoder.h"
#include "TestUtil.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <map>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#if !defined(_WIN32)
#  include <pthread.h>
#  include <sys/mman.h>
#endif

using namespace test;

namespace {

const char* const kLinuxBundles[] = {"bundles/linux_lz4.bundle", "bundles/linux_lzma.bundle",
                                     "bundles/linux_raw.bundle", "bundles/linux_notree.bundle"};

struct Ref {
    int channels = 0, rate = 0;
    int64_t frames = 0;
    uint32_t crc = 0;
    bool lossy = false;
};

std::map<std::string, Ref> Manifest() {
    std::map<std::string, Ref> out;
    const std::vector<uint8_t> raw = ReadFixture("bundles/manifest.tsv");
    std::istringstream in(std::string(raw.begin(), raw.end()));
    std::string line;
    while (std::getline(in, line)) {
        if (line.empty() || line[0] == '#') continue;
        std::istringstream cols(line);
        std::string name, crc, kind;
        Ref r;
        cols >> name >> r.channels >> r.rate >> r.frames >> crc >> kind;
        r.crc = static_cast<uint32_t>(std::stoul(crc, nullptr, 16));
        r.lossy = kind == "lossy";
        out[name] = r;
    }
    return out;
}

std::shared_ptr<una::UnityBundle> OpenFixture(const std::string& name, int* error = nullptr) {
    int rc = 0;
    auto b = una::UnityBundle::Open(una::OpenFileSource(FixturePath(name).c_str(), 0, 0), rc);
    if (error) *error = rc;
    return b;
}

std::vector<uint8_t> Bank(const una::UnityBundle& b, const char* clip) {
    std::vector<uint8_t> bank;
    const int index = b.Find(clip);
    if (index < 0 || b.ReadClip(index, bank) != UNA_OK) bank.clear();
    return bank;
}

// Interleaved float decode of everything the decoder has.
std::vector<float> DecodeInterleaved(una::SourceDecoder& d, int64_t limit = INT64_MAX) {
    const int ch = d.Format().channels;
    std::vector<std::vector<float>> buf(static_cast<size_t>(ch), std::vector<float>(1000));
    float* pl[una::kMaxSourceChannels];
    for (int c = 0; c < ch; ++c) pl[c] = buf[static_cast<size_t>(c)].data();
    std::vector<float> out;
    int64_t got = 0;
    while (got < limit) {
        const int n = d.Read(pl, static_cast<int>(std::min<int64_t>(1000, limit - got)));
        if (n <= 0) break;
        for (int i = 0; i < n; ++i)
            for (int c = 0; c < ch; ++c) out.push_back(pl[c][i]);
        got += n;
    }
    return out;
}

std::vector<uint8_t> ToInt16Bytes(const std::vector<float>& pcm) {
    std::vector<uint8_t> out(pcm.size() * 2);
    for (size_t i = 0; i < pcm.size(); ++i) {
        const int16_t s = static_cast<int16_t>(std::lround(pcm[i] * 32768.0f));
        out[2 * i] = static_cast<uint8_t>(s & 0xFF);
        out[2 * i + 1] = static_cast<uint8_t>((s >> 8) & 0xFF);
    }
    return out;
}

std::vector<float> ReadS16(const std::string& name) {
    const std::vector<uint8_t> raw = ReadFixture(name);
    std::vector<float> out(raw.size() / 2);
    for (size_t i = 0; i < out.size(); ++i)
        out[i] = static_cast<float>(static_cast<int16_t>(raw[2 * i] | (raw[2 * i + 1] << 8))) / 32768.0f;
    return out;
}

// Lag (in frames, within +-range) at which `a` lines up best with `b`; 0 = aligned.
int BestLag(const std::vector<float>& a, const std::vector<float>& b, int ch, int range) {
    const int64_t frames = static_cast<int64_t>(std::min(a.size(), b.size())) / ch;
    double best = -1e30;
    int bestLag = 0;
    for (int lag = -range; lag <= range; ++lag) {
        double sum = 0.0;
        for (int64_t i = range; i < frames - range; ++i)
            sum += static_cast<double>(a[static_cast<size_t>((i + lag) * ch)]) * b[static_cast<size_t>(i * ch)];
        if (sum > best) {
            best = sum;
            bestLag = lag;
        }
    }
    return bestLag;
}

} // namespace

TEST(Bundle, ListsTheClipsOfEveryArchiveKind) {
    for (const char* file : kLinuxBundles) {
        SCOPED_TRACE(file);
        int rc = 0;
        const auto b = OpenFixture(file, &rc);
        ASSERT_TRUE(b) << "una_result " << rc;
        ASSERT_EQ(b->Clips().size(), 9u);  // the bundle also holds a TextAsset, which is not a clip

        const int i = b->Find("assets/fix/mini/m44s_vorbis_cim.wav");
        ASSERT_GE(i, 0);
        const una::BundleClip& c = b->Clips()[static_cast<size_t>(i)];
        EXPECT_EQ(c.name, "m44s_vorbis_cim");
        EXPECT_EQ(c.path, "assets/fix/mini/m44s_vorbis_cim.wav");
        EXPECT_EQ(c.loadType, 1);           // Compressed In Memory
        EXPECT_EQ(c.compressionFormat, 1);  // Vorbis
        EXPECT_EQ(c.channels, 2);
        EXPECT_EQ(c.frequency, 44100);
        EXPECT_NEAR(c.lengthSeconds, 0.25f, 1e-3f);
        EXPECT_GE(c.node, 0);
        EXPECT_GT(c.size, 0u);

        // Like AssetBundle.LoadAsset: path, file name, name without extension; any case.
        EXPECT_EQ(b->Find("m44s_vorbis_cim.wav"), i);
        EXPECT_EQ(b->Find("m44s_vorbis_cim"), i);
        EXPECT_EQ(b->Find("Assets/Fix/Mini/M44S_Vorbis_CIM.wav"), i);
        EXPECT_EQ(b->Find("no_such_clip"), -1);
        EXPECT_EQ(b->Find(""), -1);
        EXPECT_EQ(b->Find("raw_ogg"), -1);  // a TextAsset

        const int s = b->Find("m22m_pcm_str");
        ASSERT_GE(s, 0);
        EXPECT_EQ(b->Clips()[static_cast<size_t>(s)].loadType, 2);           // Streaming
        EXPECT_EQ(b->Clips()[static_cast<size_t>(s)].compressionFormat, 0);  // PCM
    }
}

TEST(Bundle, EveryArchiveKindYieldsTheSameBanks) {
    const auto first = OpenFixture(kLinuxBundles[0]);
    ASSERT_TRUE(first);
    for (size_t k = 1; k < 4; ++k) {
        SCOPED_TRACE(kLinuxBundles[k]);
        const auto other = OpenFixture(kLinuxBundles[k]);
        ASSERT_TRUE(other);
        for (const una::BundleClip& c : first->Clips()) {
            const std::vector<uint8_t> a = Bank(*first, c.path.c_str());
            const std::vector<uint8_t> b = Bank(*other, c.path.c_str());
            ASSERT_FALSE(a.empty()) << c.name;
            EXPECT_TRUE(una::IsFsb5(a.data(), a.size())) << c.name;
            EXPECT_EQ(a, b) << c.name;
        }
    }
}

TEST(Bundle, OpensFromMemoryAndFromAnOffsetInsideAFile) {
    const std::vector<uint8_t> raw = ReadFixture("bundles/linux_lz4.bundle");
    ASSERT_FALSE(raw.empty());
    int rc = 0;
    const auto mem = una::UnityBundle::Open(una::OpenMemorySource(raw.data(), raw.size(), false), rc);
    ASSERT_TRUE(mem) << rc;
    EXPECT_EQ(mem->Clips().size(), 9u);

    // A bundle stored inside a larger file (an APK entry, a pack file): offset and length.
    const std::string packed = ::testing::TempDir() + "/una_bundle_packed.bin";
    FILE* f = std::fopen(packed.c_str(), "wb");
    ASSERT_TRUE(f);
    const std::vector<uint8_t> junk(777, 0xAB);
    std::fwrite(junk.data(), 1, junk.size(), f);
    std::fwrite(raw.data(), 1, raw.size(), f);
    std::fwrite(junk.data(), 1, junk.size(), f);
    std::fclose(f);
    const auto inside = una::UnityBundle::Open(una::OpenFileSource(packed.c_str(), 777, raw.size()), rc);
    ASSERT_TRUE(inside) << rc;
    EXPECT_EQ(Bank(*inside, "m22m_vorbis"), Bank(*mem, "m22m_vorbis"));
    EXPECT_FALSE(una::UnityBundle::Open(una::OpenFileSource(packed.c_str(), 0, 0), rc));  // junk first
    std::remove(packed.c_str());

    EXPECT_FALSE(una::UnityBundle::Open(una::OpenFileSource("/no/such/bundle", 0, 0), rc));
    EXPECT_EQ(rc, UNA_E_IO);
}

// The object table alone (the "CAB-<hash>" file of a bundle Unity has mounted): clips are
// listed with where their data is, for a caller that reads the resource file through Unity.
TEST(Bundle, ListsClipsOfABareSerializedFile) {
    const std::vector<uint8_t> cab = ReadFixture("bundles/linux_cab.serialized");
    ASSERT_FALSE(cab.empty());
    una_bundle table = 0;
    ASSERT_EQ(una_bundle_open_memory(cab.data(), static_cast<int64_t>(cab.size()), 1, &table), UNA_OK);
    una_bundle archive = 0;
    ASSERT_EQ(una_bundle_open_file(FixturePath("bundles/linux_lz4.bundle").c_str(), 0, 0, &archive), UNA_OK);
    ASSERT_EQ(una_bundle_clip_count(table), 9);
    for (int i = 0; i < 9; ++i) {
        una_bundle_clip_info a{}, b{};
        ASSERT_EQ(una_bundle_get_clip_info(table, i, &a), UNA_OK);
        ASSERT_EQ(una_bundle_get_clip_info(archive, i, &b), UNA_OK);
        EXPECT_EQ(a.available, 0);
        EXPECT_EQ(b.available, 1);
        EXPECT_EQ(a.data_offset, b.data_offset);
        EXPECT_EQ(a.data_bytes, b.data_bytes);
        EXPECT_EQ(a.path_id, b.path_id);
        char resource[128];
        ASSERT_GT(una_bundle_get_clip_name(table, i, 2, resource, sizeof(resource)), 0);
        EXPECT_EQ(std::strncmp(resource, "archive:/CAB-", 13), 0) << resource;
        EXPECT_NE(std::strstr(resource, ".resource"), nullptr) << resource;
    }
    EXPECT_EQ(una_bundle_find_clip(table, "m22m_adpcm"), una_bundle_find_clip(archive, "m22m_adpcm"));
    una_clip clip = 0;
    EXPECT_EQ(una_clip_load_bundle(table, 0, nullptr, &clip), UNA_E_IO);  // no data in here
    EXPECT_EQ(una_bundle_close(table), UNA_OK);
    EXPECT_EQ(una_bundle_close(archive), UNA_OK);
}

// Android keeps StreamingAssets inside the APK, uncompressed: "jar:file://<apk>!/<entry>".
TEST(Bundle, OpensAStoredEntryOfAZipInPlace) {
    const std::vector<uint8_t> raw = ReadFixture("bundles/linux_lz4.bundle");
    ASSERT_FALSE(raw.empty());
    auto u16 = [](std::vector<uint8_t>& v, uint32_t x) { v.push_back(uint8_t(x)); v.push_back(uint8_t(x >> 8)); };
    auto u32 = [](std::vector<uint8_t>& v, uint32_t x) { for (int i = 0; i < 4; ++i) v.push_back(uint8_t(x >> (8 * i))); };
    struct Entry { std::string name; std::vector<uint8_t> data; uint32_t method; uint32_t at = 0; };
    std::vector<Entry> entries = {{"assets/readme.txt", {'h', 'i'}, 0}, {"assets/bundles/mini", raw, 0},
                                  {"assets/deflated", {1, 2, 3}, 8}};
    std::vector<uint8_t> zip;
    for (Entry& e : entries) {
        e.at = static_cast<uint32_t>(zip.size());
        u32(zip, 0x04034b50); u16(zip, 20); u16(zip, 0); u16(zip, e.method); u16(zip, 0); u16(zip, 0);
        u32(zip, 0); u32(zip, uint32_t(e.data.size())); u32(zip, uint32_t(e.data.size()));
        u16(zip, uint32_t(e.name.size())); u16(zip, 3);
        zip.insert(zip.end(), e.name.begin(), e.name.end());
        zip.insert(zip.end(), 3, 0);  // an extra field, as zipalign leaves
        zip.insert(zip.end(), e.data.begin(), e.data.end());
    }
    const uint32_t dirAt = static_cast<uint32_t>(zip.size());
    for (const Entry& e : entries) {
        u32(zip, 0x02014b50); u16(zip, 20); u16(zip, 20); u16(zip, 0); u16(zip, e.method); u16(zip, 0); u16(zip, 0);
        u32(zip, 0); u32(zip, uint32_t(e.data.size())); u32(zip, uint32_t(e.data.size()));
        u16(zip, uint32_t(e.name.size())); u16(zip, 0); u16(zip, 0); u16(zip, 0); u16(zip, 0); u32(zip, 0); u32(zip, e.at);
        zip.insert(zip.end(), e.name.begin(), e.name.end());
    }
    const uint32_t dirSize = static_cast<uint32_t>(zip.size()) - dirAt;
    u32(zip, 0x06054b50); u16(zip, 0); u16(zip, 0); u16(zip, 3); u16(zip, 3); u32(zip, dirSize); u32(zip, dirAt); u16(zip, 0);

    const std::string apk = ::testing::TempDir() + "/una_bundle_test.apk";
    FILE* f = std::fopen(apk.c_str(), "wb");
    ASSERT_TRUE(f);
    std::fwrite(zip.data(), 1, zip.size(), f);
    std::fclose(f);

    int rc = 0;
    const auto direct = OpenFixture("bundles/linux_lz4.bundle");
    const auto inApk = una::UnityBundle::Open(una::OpenFileSource(("jar:file://" + apk + "!/assets/bundles/mini").c_str(), 0, 0), rc);
    ASSERT_TRUE(inApk) << rc;
    ASSERT_TRUE(direct);
    EXPECT_EQ(inApk->Clips().size(), 9u);
    EXPECT_EQ(Bank(*inApk, "m44s_adpcm"), Bank(*direct, "m44s_adpcm"));
    EXPECT_FALSE(una::OpenFileSource(("jar:file://" + apk + "!/assets/missing").c_str(), 0, 0));
    EXPECT_FALSE(una::OpenFileSource(("jar:file://" + apk + "!/assets/deflated").c_str(), 0, 0));  // compressed entry
    EXPECT_FALSE(una::OpenFileSource(("jar:file://" + apk).c_str(), 0, 0));
    std::remove(apk.c_str());
}

TEST(Fsb, DecodesWhatUnityDecodes) {
    const auto desktop = OpenFixture("bundles/linux_lz4.bundle");
    const auto mobile = OpenFixture("bundles/android_lz4.bundle");
    ASSERT_TRUE(desktop);
    ASSERT_TRUE(mobile);
    EXPECT_EQ(mobile->Clips().size(), 11u);
    const std::map<std::string, Ref> manifest = Manifest();
    ASSERT_EQ(manifest.size(), 10u);
    for (const auto& [name, ref] : manifest) {
        SCOPED_TRACE(name);
        const bool mp3 = name.find("mp3") != std::string::npos;
        const std::vector<uint8_t> bank = Bank(mp3 ? *mobile : *desktop, name.c_str());
        ASSERT_FALSE(bank.empty());
        una::FsbInfo info;
        ASSERT_TRUE(una::ParseFsb5(bank.data(), bank.size(), info));
        EXPECT_EQ(info.frames, ref.frames);
        auto dec = una::CreateSourceDecoder(bank.data(), bank.size());
        ASSERT_TRUE(dec);
        EXPECT_EQ(dec->Format().channels, ref.channels);
        EXPECT_EQ(dec->Format().sampleRate, ref.rate);
        EXPECT_EQ(dec->Format().totalFrames, ref.frames);
        const std::vector<float> pcm = DecodeInterleaved(*dec);
        ASSERT_EQ(static_cast<int64_t>(pcm.size()), ref.frames * ref.channels);

        if (!ref.lossy) {
            // PCM and ADPCM: bit for bit what Unity holds in memory.
            const std::vector<uint8_t> s16 = ToInt16Bytes(pcm);
            EXPECT_EQ(una::Crc32(s16.data(), s16.size()), ref.crc);
            continue;
        }
        const std::vector<float> unity = ReadS16("bundles/" + name + ".s16");
        ASSERT_EQ(unity.size(), pcm.size());
        EXPECT_EQ(BestLag(pcm, unity, ref.channels, 48), 0);
        double worst = 0.0, sq = 0.0;
        for (size_t i = 0; i < pcm.size(); ++i) {
            const double e = std::fabs(static_cast<double>(pcm[i]) - unity[i]);
            worst = std::max(worst, e);
            sq += e * e;
        }
        const double rms = std::sqrt(sq / static_cast<double>(pcm.size()));
        if (mp3 && ref.rate > 32000) {
            // Unity's MP3 decoder drops everything above 16 kHz; this one decodes the whole
            // band (as ffmpeg does), so the test signal's high noise shows up as a difference.
            EXPECT_LT(rms, 0.02);
        } else {
            // Same samples up to Unity's rounding to 16 bits (half an LSB is 1.5e-5).
            EXPECT_LT(worst, 2e-4);
            EXPECT_LT(rms, 4e-5);
        }
    }
}

TEST(Fsb, SeeksToTheExactFrame) {
    const auto desktop = OpenFixture("bundles/linux_lz4.bundle");
    const auto mobile = OpenFixture("bundles/android_lz4.bundle");
    ASSERT_TRUE(desktop);
    ASSERT_TRUE(mobile);
    for (const char* name : {"m44s_vorbis", "m44s_adpcm", "x6_adpcm", "m22m_pcm", "m44s_mp3", "x6_vorbis"}) {
        SCOPED_TRACE(name);
        const bool mp3 = std::strstr(name, "mp3") != nullptr;
        const std::vector<uint8_t> bank = Bank(mp3 ? *mobile : *desktop, name);
        ASSERT_FALSE(bank.empty());
        auto dec = una::CreateSourceDecoder(bank.data(), bank.size());
        ASSERT_TRUE(dec);
        const int ch = dec->Format().channels;
        const int64_t total = dec->Format().totalFrames;
        const std::vector<float> all = DecodeInterleaved(*dec);
        for (int64_t at : {total - 100, static_cast<int64_t>(1), total / 2 + 13, static_cast<int64_t>(63),
                           static_cast<int64_t>(64), static_cast<int64_t>(0)}) {
            ASSERT_TRUE(dec->Seek(at));
            const std::vector<float> part = DecodeInterleaved(*dec, 90);
            ASSERT_EQ(part.size(), static_cast<size_t>(90 * ch)) << at;
            double worst = 0.0;
            for (size_t i = 0; i < part.size(); ++i)
                worst = std::max(worst, std::fabs(static_cast<double>(part[i]) - all[static_cast<size_t>(at * ch) + i]));
            EXPECT_LT(worst, 1e-5) << "seek to " << at;
        }
        ASSERT_TRUE(dec->Seek(total));
        EXPECT_TRUE(DecodeInterleaved(*dec, 10).empty());
    }
}

TEST(Fsb, VorbisAndMpegBanksBecomeStandardStreams) {
    const auto desktop = OpenFixture("bundles/linux_lz4.bundle");
    const auto mobile = OpenFixture("bundles/android_lz4.bundle");
    ASSERT_TRUE(desktop);
    ASSERT_TRUE(mobile);
    std::vector<uint8_t> out;
    std::vector<uint8_t> bank = Bank(*desktop, "m44s_vorbis");
    EXPECT_EQ(una::DetectSourceKind(bank.data(), bank.size()), una::SourceKind::Fsb);
    ASSERT_EQ(una::ConvertFsb5(bank.data(), bank.size(), out), 1);
    EXPECT_EQ(una::DetectSourceKind(out.data(), out.size()), una::SourceKind::Vorbis);
    // The Ogg framing costs little: headers restored (a few KB) plus about 1 % of page overhead.
    EXPECT_LT(out.size(), bank.size() + 8192);
    auto ogg = una::CreateSourceDecoder(out.data(), out.size());
    ASSERT_TRUE(ogg);
    EXPECT_EQ(ogg->Format().totalFrames, 11025);
    EXPECT_FALSE(ogg->VorbisChannelOrder());  // FMOD keeps the WAVE channel order

    bank = Bank(*mobile, "m44s_mp3");
    ASSERT_EQ(una::ConvertFsb5(bank.data(), bank.size(), out), 1);
    EXPECT_EQ(una::DetectSourceKind(out.data(), out.size()), una::SourceKind::Mp3);
    EXPECT_LT(out.size(), bank.size());

    bank = Bank(*desktop, "m22m_pcm");
    EXPECT_EQ(una::ConvertFsb5(bank.data(), bank.size(), out), 0);
    bank = Bank(*desktop, "m44s_adpcm");
    EXPECT_EQ(una::ConvertFsb5(bank.data(), bank.size(), out), 0);
    EXPECT_LT(una::ConvertFsb5(bank.data(), 40, out), 0);
}

TEST(Fsb, SetupTableHoldsFmodsCodebooks) {
    const auto desktop = OpenFixture("bundles/linux_lz4.bundle");
    ASSERT_TRUE(desktop);
    for (const char* name : {"m22m_vorbis", "m44s_vorbis", "m44s_vorbis_cim", "x6_vorbis"}) {
        SCOPED_TRACE(name);
        const std::vector<uint8_t> bank = Bank(*desktop, name);
        una::FsbInfo info;
        ASSERT_TRUE(una::ParseFsb5(bank.data(), bank.size(), info));
        ASSERT_TRUE(info.hasVorbisSetup);
        std::vector<uint8_t> setup;
        ASSERT_TRUE(una::FsbVorbisSetup(info.vorbisSetupId, setup));
        ASSERT_GT(setup.size(), 7u);
        EXPECT_EQ(std::memcmp(setup.data(), "\x05vorbis", 7), 0);
        // FMOD names a setup by the CRC-32 of its bytes.
        EXPECT_EQ(una::Crc32(setup.data(), setup.size()), info.vorbisSetupId);
    }
    std::vector<uint8_t> setup;
    EXPECT_FALSE(una::FsbVorbisSetup(0x12345678u, setup));
}

TEST(Bundle, ApiLoadsDecodesAndStreamsClips) {
    ManualEngine engine(48000, 256);
    ASSERT_TRUE(engine.ok());
    una_bundle bundle = 0;
    ASSERT_EQ(una_bundle_open_file(FixturePath("bundles/linux_lz4.bundle").c_str(), 0, 0, &bundle), UNA_OK);
    ASSERT_NE(bundle, 0u);
    EXPECT_EQ(una_bundle_clip_count(bundle), 9);

    const int index = una_bundle_find_clip(bundle, "m44s_vorbis");
    ASSERT_GE(index, 0);
    una_bundle_clip_info bi{};
    ASSERT_EQ(una_bundle_get_clip_info(bundle, index, &bi), UNA_OK);
    EXPECT_EQ(bi.channels, 2);
    EXPECT_EQ(bi.sample_rate, 44100);
    EXPECT_EQ(bi.unity_compression_format, 1);
    EXPECT_EQ(bi.unity_load_type, 0);
    EXPECT_EQ(bi.available, 1);
    EXPECT_GT(bi.data_bytes, 0);
    const int64_t bankBytes = bi.data_bytes;
    char name[64];
    EXPECT_EQ(una_bundle_get_clip_name(bundle, index, 0, name, sizeof(name)), 11);
    EXPECT_STREQ(name, "m44s_vorbis");
    EXPECT_EQ(una_bundle_get_clip_name(bundle, index, 1, name, 8), 31);  // full length; copy truncated
    EXPECT_STREQ(name, "assets/");
    EXPECT_EQ(una_bundle_find_clip(bundle, "nope"), UNA_E_INVALID_ARG);
    EXPECT_EQ(una_bundle_get_clip_info(bundle, 99, &bi), UNA_E_INVALID_ARG);

    // Decode: keep the source rate so the frame count is Unity's.
    una_clip_params p{};
    p.struct_size = sizeof(p);
    p.mode = UNA_LOAD_DECODE;
    p.sample_format = UNA_SAMPLE_FLOAT32;
    p.flags = UNA_CLIP_FLAG_NO_RESAMPLE;
    una_clip decoded = 0;
    ASSERT_EQ(una_clip_load_bundle(bundle, index, &p, &decoded), UNA_OK);

    // Stream, started while the bundle is being closed: the load keeps it open.
    p.mode = UNA_LOAD_STREAM;
    p.flags = 0;
    una_clip streamed = 0;
    ASSERT_EQ(una_clip_load_bundle(bundle, una_bundle_find_clip(bundle, "m44s_adpcm"), &p, &streamed), UNA_OK);
    una_clip streamedVorbis = 0;
    ASSERT_EQ(una_clip_load_bundle(bundle, index, &p, &streamedVorbis), UNA_OK);
    EXPECT_EQ(una_bundle_close(bundle), UNA_OK);
    EXPECT_EQ(una_bundle_close(bundle), UNA_E_INVALID_HANDLE);
    EXPECT_EQ(una_bundle_clip_count(bundle), UNA_E_INVALID_HANDLE);
    una_clip none = 0;
    EXPECT_EQ(una_clip_load_bundle(bundle, index, &p, &none), UNA_E_INVALID_HANDLE);

    ASSERT_EQ(WaitClip(decoded, UNA_CLIP_LOADED), UNA_CLIP_LOADED);
    una_clip_info ci{};
    ASSERT_EQ(una_clip_get_info(decoded, &ci), UNA_OK);
    EXPECT_EQ(ci.source_rate, 44100);
    EXPECT_EQ(ci.stored_rate, 44100);
    EXPECT_EQ(ci.total_frames, 11025);
    EXPECT_EQ(ci.channels, 2);
    // The compressed source is gone once decoded: only the float PCM is left.
    EXPECT_EQ(ci.memory_bytes, 11025 * 2 * 4);

    ASSERT_EQ(WaitClip(streamed, UNA_CLIP_LOADED), UNA_CLIP_LOADED);
    ASSERT_EQ(WaitClip(streamedVorbis, UNA_CLIP_LOADED), UNA_CLIP_LOADED);
    ASSERT_EQ(una_clip_get_info(streamedVorbis, &ci), UNA_OK);
    // A stream clip holds the compressed stream only (here the rebuilt Ogg), not the bank too.
    EXPECT_GT(ci.memory_bytes, 0);
    EXPECT_LT(ci.memory_bytes, bankBytes + 8192);

    DrainEvents();
    for (una_clip clip : {decoded, streamed, streamedVorbis}) {
        una_play_params play = DefaultPlay();
        una_voice voice = 0;
        ASSERT_EQ(una_voice_play(clip, &play, &voice), UNA_OK);
        std::vector<float> out;
        // Stream voices fill on their own thread: give it time, then render the whole clip.
        for (int i = 0; i < 200 && una_voice_get_state(voice) != UNA_VOICE_ENDED; ++i) {
            engine.Render(256, &out);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        float peak = 0.0f;
        for (float s : out) peak = std::max(peak, std::fabs(s));
        EXPECT_GT(peak, 0.3f);  // the impulse
        EXPECT_EQ(una_voice_get_state(voice), UNA_VOICE_ENDED);
    }
    for (const una_event& e : DrainEvents()) {
        EXPECT_NE(e.type, UNA_EVENT_VOICE_ERROR);
        EXPECT_NE(e.type, UNA_EVENT_CLIP_FAILED);
    }
    una_clip_release(decoded);
    una_clip_release(streamed);
    una_clip_release(streamedVorbis);
}

TEST(Bundle, AutoModeFollowsTheStoredAndTheDecodedSize) {
    // A limit of one byte takes the size limit out of the way; what is left of the rule is
    // "stream when the PCM is at least twice the stored bytes".
    ManualEngine engine(48000, 256, 64, 1);
    ASSERT_TRUE(engine.ok());
    una_bundle bundle = 0;
    ASSERT_EQ(una_bundle_open_file(FixturePath("bundles/linux_lz4.bundle").c_str(), 0, 0, &bundle), UNA_OK);
    auto load = [&](const char* name, int mode, int flags) {
        una_clip_params p{};
        p.struct_size = sizeof(p);
        p.mode = mode;
        p.sample_format = UNA_SAMPLE_INT16;
        p.flags = flags;
        una_clip c = 0;
        EXPECT_EQ(una_clip_load_bundle(bundle, una_bundle_find_clip(bundle, name), &p, &c), UNA_OK);
        EXPECT_EQ(WaitClip(c, UNA_CLIP_LOADED), UNA_CLIP_LOADED);
        una_clip_info ci{};
        EXPECT_EQ(una_clip_get_info(c, &ci), UNA_OK);
        una_clip_release(c);
        return ci;
    };
    int streamed = 0, decoded = 0;
    for (const char* name : {"m44s_vorbis", "m22m_vorbis", "m44s_adpcm", "m22m_adpcm", "m22m_pcm"}) {
        for (int flags : {0, static_cast<int>(UNA_CLIP_FLAG_NO_RESAMPLE)}) {
            const int64_t stored = load(name, UNA_LOAD_STREAM, flags).memory_bytes;  // the stream the decoders read
            const int64_t pcm = load(name, UNA_LOAD_DECODE, flags).memory_bytes;
            const una_clip_info ci = load(name, UNA_LOAD_AUTO, flags);
            const bool stream = pcm >= 2 * stored;
            EXPECT_EQ(ci.mode, stream ? UNA_LOAD_STREAM : UNA_LOAD_DECODE) << name << " flags " << flags << " pcm " << pcm << " stored " << stored;
            EXPECT_EQ(ci.memory_bytes, stream ? stored : pcm) << name;
            (stream ? streamed : decoded) += 1;
        }
    }
    EXPECT_GT(streamed, 0);
    EXPECT_GT(decoded, 0);
    // Two that must not change sides: Vorbis decodes to many times its size, and PCM kept at its
    // own rate decodes to exactly what is stored.
    EXPECT_EQ(load("m44s_vorbis", UNA_LOAD_AUTO, 0).mode, UNA_LOAD_STREAM);
    EXPECT_EQ(load("m22m_pcm", UNA_LOAD_AUTO, UNA_CLIP_FLAG_NO_RESAMPLE).mode, UNA_LOAD_DECODE);
    EXPECT_EQ(una_bundle_close(bundle), UNA_OK);
}

TEST(Bundle, BorrowedBankIsReleasedAsSoonAsItIsRewritten) {
    ManualEngine engine(48000, 256);
    ASSERT_TRUE(engine.ok());
    const auto desktop = OpenFixture("bundles/linux_lz4.bundle");
    ASSERT_TRUE(desktop);
    std::vector<uint8_t> bank = Bank(*desktop, "m44s_vorbis");
    DrainEvents();
    const una_clip clip = LoadClip(bank, UNA_LOAD_STREAM, UNA_SAMPLE_INT16, UNA_CLIP_FLAG_BORROW);
    ASSERT_NE(clip, 0u);
    ASSERT_EQ(WaitClip(clip, UNA_CLIP_LOADED), UNA_CLIP_LOADED);
    bool released = false;
    for (int i = 0; i < 200 && !released; ++i) {
        for (const una_event& e : DrainEvents())
            if (e.type == UNA_EVENT_CLIP_SOURCE_RELEASED && e.handle == clip) released = true;
        if (!released) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    EXPECT_TRUE(released);
    // The engine reads its own Ogg stream now: the caller's bytes can go.
    std::fill(bank.begin(), bank.end(), uint8_t{0});
    una_play_params play = DefaultPlay();
    una_voice voice = 0;
    ASSERT_EQ(una_voice_play(clip, &play, &voice), UNA_OK);
    std::vector<float> out;
    for (int i = 0; i < 200 && una_voice_get_state(voice) != UNA_VOICE_ENDED; ++i) {
        engine.Render(256, &out);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    float peak = 0.0f;
    for (float s : out) peak = std::max(peak, std::fabs(s));
    EXPECT_GT(peak, 0.3f);
    for (const una_event& e : DrainEvents()) EXPECT_NE(e.type, UNA_EVENT_VOICE_ERROR);
    una_clip_release(clip);
}

TEST(Bundle, ProbeReadsABankWithoutAnEngine) {
    const auto desktop = OpenFixture("bundles/linux_lz4.bundle");
    ASSERT_TRUE(desktop);
    const std::vector<uint8_t> bank = Bank(*desktop, "x6_vorbis");
    una_clip_info info{};
    ASSERT_EQ(una_probe(bank.data(), static_cast<int64_t>(bank.size()), &info), UNA_OK);
    EXPECT_EQ(info.source_channels, 6);
    EXPECT_EQ(info.channels, 2);
    EXPECT_EQ(info.source_rate, 24000);
    EXPECT_EQ(info.total_frames, 2400);
}

// Damaged input must fail cleanly: every size and offset in these files is untrusted. Run
// under ASan/UBSan this is the memory-safety check of the readers.
TEST(Bundle, DamagedArchivesNeverCrash) {
    uint32_t seed = 12345;
    auto next = [&seed] {
        seed = seed * 1664525u + 1013904223u;
        return seed >> 8;
    };
    auto exercise = [](const std::vector<uint8_t>& bytes) {
        int rc = 0;
        const auto b = una::UnityBundle::Open(una::OpenMemorySource(bytes.data(), bytes.size(), false), rc);
        if (!b) return;
        for (size_t i = 0; i < b->Clips().size(); ++i) {
            std::vector<uint8_t> bank;
            if (b->ReadClip(static_cast<int>(i), bank) != UNA_OK) continue;
            auto dec = una::CreateSourceDecoder(bank.data(), bank.size());
            if (dec) DecodeInterleaved(*dec, 4096);
        }
    };
    for (const char* file : {"bundles/linux_lz4.bundle", "bundles/linux_lzma.bundle", "bundles/linux_raw.bundle",
                             "bundles/linux_notree.bundle", "bundles/android_lz4.bundle"}) {
        SCOPED_TRACE(file);
        const std::vector<uint8_t> good = ReadFixture(file);
        ASSERT_FALSE(good.empty());
        // Truncation, dense near the header and the directory.
        for (size_t cut : {size_t{0}, size_t{7}, size_t{47}, size_t{48}, size_t{60}, size_t{100}, size_t{200},
                           size_t{400}, size_t{1000}, good.size() / 4, good.size() / 2, good.size() - 1}) {
            std::vector<uint8_t> bad(good.begin(), good.begin() + static_cast<std::ptrdiff_t>(std::min(cut, good.size())));
            exercise(bad);
        }
        // Single and clustered byte damage; the first 4 KB hold the header, the block table,
        // the node list and the start of the object table.
        for (int round = 0; round < 400; ++round) {
            std::vector<uint8_t> bad = good;
            const size_t span = round % 2 ? std::min<size_t>(4096, bad.size()) : bad.size();
            const int hits = 1 + static_cast<int>(next() % 4);
            for (int h = 0; h < hits; ++h) bad[next() % span] = static_cast<uint8_t>(next());
            exercise(bad);
        }
    }
}

// Files built to cost far more than their size: each has to be refused at once. The damage
// tests above flip bytes at random and would never construct these.
namespace hostile {

void Put16(std::vector<uint8_t>& v, uint32_t x) { v.push_back(uint8_t(x)); v.push_back(uint8_t(x >> 8)); }
void Put32(std::vector<uint8_t>& v, uint32_t x) { for (int i = 0; i < 4; ++i) v.push_back(uint8_t(x >> (8 * i))); }
void Put64(std::vector<uint8_t>& v, uint64_t x) { for (int i = 0; i < 8; ++i) v.push_back(uint8_t(x >> (8 * i))); }
void PutBE32(std::vector<uint8_t>& v, uint32_t x) { for (int i = 3; i >= 0; --i) v.push_back(uint8_t(x >> (8 * i))); }
void PutBE64(std::vector<uint8_t>& v, uint64_t x) { for (int i = 7; i >= 0; --i) v.push_back(uint8_t(x >> (8 * i))); }
void PutString(std::vector<uint8_t>& v, const std::string& s) {
    Put32(v, uint32_t(s.size()));
    v.insert(v.end(), s.begin(), s.end());
    while (v.size() % 4) v.push_back(0);
}

struct Node { int level; int flags; int byteSize; };
struct Row { int64_t pathId; uint64_t start; uint32_t size; };

// A serialized file, format 22, with one type of class `classId` (with a type tree when
// `nodes` is not empty) and the given object table over `data`.
std::vector<uint8_t> SerializedFile(int classId, const std::vector<Node>& nodes, const std::vector<Row>& rows,
                                    const std::vector<uint8_t>& data) {
    std::vector<uint8_t> meta;
    const char version[] = "6000.3.21f1";
    meta.insert(meta.end(), version, version + sizeof(version));
    Put32(meta, 19);                       // target platform
    meta.push_back(nodes.empty() ? 0 : 1); // type trees
    Put32(meta, 1);                        // types
    Put32(meta, uint32_t(classId));
    meta.push_back(0);
    Put16(meta, 0xFFFF);
    meta.insert(meta.end(), 16, 0);        // type hash
    if (!nodes.empty()) {
        Put32(meta, uint32_t(nodes.size()));
        Put32(meta, 2);                    // string buffer: "x"
        for (const Node& n : nodes) {
            Put16(meta, 1);
            meta.push_back(uint8_t(n.level));
            meta.push_back(uint8_t(n.flags));
            Put32(meta, 0);
            Put32(meta, 0);
            Put32(meta, uint32_t(n.byteSize));
            Put32(meta, 0);
            Put32(meta, 0);
            Put64(meta, 0);
        }
        meta.push_back('x');
        meta.push_back(0);
        Put32(meta, 0);                    // type dependencies
    }
    Put32(meta, uint32_t(rows.size()));
    for (const Row& r : rows) {
        while (meta.size() % 4) meta.push_back(0);
        Put64(meta, uint64_t(r.pathId));
        Put64(meta, r.start);
        Put32(meta, r.size);
        Put32(meta, 0);
    }
    const uint64_t dataOffset = (48 + meta.size() + 15) & ~uint64_t{15};
    std::vector<uint8_t> file(8, 0);
    PutBE32(file, 22);
    file.insert(file.end(), 4, 0);
    file.insert(file.end(), 4, 0);         // little endian
    PutBE32(file, uint32_t(meta.size()));
    PutBE64(file, dataOffset + data.size());
    PutBE64(file, dataOffset);
    PutBE64(file, 0);
    file.insert(file.end(), meta.begin(), meta.end());
    file.resize(size_t(dataOffset), 0);
    file.insert(file.end(), data.begin(), data.end());
    return file;
}

// An AudioClip in the layout written without type trees.
std::vector<uint8_t> ClipObject(const std::string& name) {
    std::vector<uint8_t> o;
    PutString(o, name);
    Put32(o, 1); Put32(o, 2); Put32(o, 44100); Put32(o, 16); Put32(o, 0x3F800000);  // load type, channels, rate, bits, 1.0 s
    o.insert(o.end(), 4, 0);               // tracker, ambisonic, padding
    Put32(o, 0);                           // subsound
    o.insert(o.end(), 4, 0);               // preload, background, legacy 3D, padding
    PutString(o, "archive:/CAB-x/CAB-x.resource");
    Put64(o, 0);
    Put64(o, 1000);
    Put32(o, 1);                           // Vorbis
    return o;
}

struct ArchiveNode { uint64_t offset; uint64_t size; uint32_t flags; std::string path; };

// A UnityFS archive of one block: `packed` is stored as it is (blockFlags 0) or is an LZ4
// block (3) that unpacks to `unpackedSize`. Node flag 4 marks a serialized file. The
// directory follows the header, uncompressed.
std::vector<uint8_t> ArchiveOf(const std::vector<uint8_t>& packed, uint32_t unpackedSize, int blockFlags,
                               const std::vector<ArchiveNode>& nodes) {
    const std::vector<uint8_t>& serialized = packed;
    std::vector<uint8_t> info(16, 0);
    PutBE32(info, 1);
    PutBE32(info, unpackedSize);
    PutBE32(info, uint32_t(packed.size()));
    info.push_back(0);
    info.push_back(uint8_t(blockFlags));
    PutBE32(info, uint32_t(nodes.size()));
    for (const ArchiveNode& n : nodes) {
        PutBE64(info, n.offset);
        PutBE64(info, n.size);
        PutBE32(info, n.flags);
        info.insert(info.end(), n.path.begin(), n.path.end());
        info.push_back(0);
    }
    std::vector<uint8_t> file;
    const char magic[] = "UnityFS";
    file.insert(file.end(), magic, magic + sizeof(magic));
    PutBE32(file, 6);
    const char player[] = "5.x.x", engine[] = "6000.3.21f1";
    file.insert(file.end(), player, player + sizeof(player));
    file.insert(file.end(), engine, engine + sizeof(engine));
    PutBE64(file, file.size() + 20 + info.size() + serialized.size());
    PutBE32(file, uint32_t(info.size()));
    PutBE32(file, uint32_t(info.size()));
    PutBE32(file, 0);
    file.insert(file.end(), info.begin(), info.end());
    file.insert(file.end(), serialized.begin(), serialized.end());
    return file;
}

// A single serialized file, stored raw.
std::vector<uint8_t> Archive(const std::vector<uint8_t>& serialized) {
    return ArchiveOf(serialized, uint32_t(serialized.size()), 0, {{0, serialized.size(), 4, "CAB-x"}});
}

// An LZ4 block that unpacks to `unit` repeated up to `total` bytes: the unit as literals,
// one overlapping match for the rest, and the five closing literals the format asks for.
std::vector<uint8_t> Lz4Repeat(const std::vector<uint8_t>& unit, size_t total) {
    std::vector<uint8_t> out;
    auto extend = [&](size_t n) {  // a length nibble of 15 is continued in bytes
        for (; n >= 255; n -= 255) out.push_back(255);
        out.push_back(uint8_t(n));
    };
    const size_t match = total - unit.size() - 5;
    out.push_back(0xFF);
    extend(unit.size() - 15);
    out.insert(out.end(), unit.begin(), unit.end());
    Put16(out, uint32_t(unit.size()));
    extend(match - 4 - 15);
    out.push_back(0x50);
    for (size_t i = total - 5; i < total; ++i) out.push_back(unit[i % unit.size()]);
    return out;
}

int Open(const std::vector<uint8_t>& bytes, size_t* clips = nullptr) {
    int rc = 0;
    const auto b = una::UnityBundle::Open(una::OpenMemorySource(bytes.data(), bytes.size(), false), rc);
    if (clips) *clips = b ? b->Clips().size() : 0;
    return rc;
}

double Seconds(std::chrono::steady_clock::time_point since) {
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - since).count();
}

} // namespace hostile

TEST(Bundle, HostileFilesAreRefusedAtOnce) {
    using namespace hostile;
    // The builder itself is sound: one honest clip opens.
    const std::vector<uint8_t> clip = ClipObject("honest");
    size_t clips = 0;
    ASSERT_EQ(Open(SerializedFile(83, {}, {{1, 0, uint32_t(clip.size())}}, clip), &clips), UNA_OK);
    EXPECT_EQ(clips, 1u);

    // 1. Array elements that consume no input: an outer array of N arrays of 2N empty
    //    elements is 2 N^2 steps for 4 N bytes unless progress is demanded.
    {
        const int n = 16000;  // 64 KB of object, half a billion steps without the progress rule
        std::vector<uint8_t> data;
        Put32(data, uint32_t(n));
        for (int i = 0; i < n; ++i) Put32(data, uint32_t(2 * n));
        const std::vector<Node> nodes = {{0, 0, -1}, {1, 1, -1}, {2, 0, 4}, {2, 0, -1}, {3, 1, -1}, {4, 0, 4}, {4, 0, -1}, {5, 0, 0}};
        const auto start = std::chrono::steady_clock::now();
        EXPECT_EQ(Open(SerializedFile(83, nodes, {{1, 0, uint32_t(data.size())}}, data)), UNA_E_FORMAT);
        EXPECT_LT(Seconds(start), 1.0);
    }

    // 2. Twenty thousand table rows over the same object, whose name is 2 KB: every row
    //    would be parsed into its own copy. Objects never overlap in a real file.
    {
        const std::vector<uint8_t> big = ClipObject(std::string(2000, 'n'));
        std::vector<Row> rows;
        for (int i = 0; i < 20000; ++i) rows.push_back({i + 1, 0, uint32_t(big.size())});
        const auto start = std::chrono::steady_clock::now();
        EXPECT_EQ(Open(SerializedFile(83, {}, rows, big)), UNA_E_FORMAT);
        EXPECT_LT(Seconds(start), 1.0);
        // Side by side they are fine.
        std::vector<uint8_t> two = big;
        two.insert(two.end(), big.begin(), big.end());
        EXPECT_EQ(Open(SerializedFile(83, {}, {{1, 0, uint32_t(big.size())}, {2, big.size(), uint32_t(big.size())}}, two), &clips),
                  UNA_OK);
        EXPECT_EQ(clips, 2u);
    }

    // 3. Names longer than any asset path, and an object larger than any AudioClip.
    EXPECT_EQ(Open(SerializedFile(83, {}, {{1, 0, 0}}, {})), UNA_E_FORMAT);
    {
        const std::vector<uint8_t> longName = ClipObject(std::string(5000, 'n'));
        EXPECT_EQ(Open(SerializedFile(83, {}, {{1, 0, uint32_t(longName.size())}}, longName)), UNA_E_FORMAT);
        std::vector<uint8_t> fat = clip;
        fat.resize(100000, 0);
        EXPECT_EQ(Open(SerializedFile(83, {}, {{1, 0, uint32_t(fat.size())}}, fat)), UNA_E_FORMAT);
    }

    // 3b. Thousands of empty fields under every array element: each element consumes its one
    //     byte, yet walking it costs the whole subtree. The walk has a budget per object.
    {
        const int fields = 8000, elements = 60000;
        std::vector<Node> nodes = {{0, 0, -1}, {1, 1, -1}, {2, 0, 4}, {2, 0, -1}};
        nodes.insert(nodes.end(), fields, Node{3, 0, 0});
        nodes.push_back({3, 0, 1});
        std::vector<uint8_t> data;
        Put32(data, uint32_t(elements));
        data.insert(data.end(), elements, 1);
        const auto start = std::chrono::steady_clock::now();
        EXPECT_EQ(Open(SerializedFile(83, nodes, {{1, 0, uint32_t(data.size())}}, data)), UNA_E_FORMAT);
        EXPECT_LT(Seconds(start), 1.0);
    }

    // 3c. Two objects with the same path id: ids are unique, and a repeated one would have
    //     every row copy the same asset path.
    {
        std::vector<uint8_t> two = clip;
        two.insert(two.end(), clip.begin(), clip.end());
        EXPECT_EQ(Open(SerializedFile(83, {}, {{7, 0, uint32_t(clip.size())}, {7, clip.size(), uint32_t(clip.size())}}, two)),
                  UNA_E_FORMAT);
    }

    // 3d. An empty object placed exactly at the end of the archive: there is no block there to
    //     read from, and nothing to read.
    {
        ASSERT_EQ(Open(Archive(SerializedFile(83, {}, {{1, 0, uint32_t(clip.size())}}, clip)), &clips), UNA_OK);
        EXPECT_EQ(clips, 1u);  // the archive builder is sound
        EXPECT_EQ(Open(Archive(SerializedFile(83, {}, {{1, clip.size(), 0}}, clip))), UNA_E_FORMAT);
        EXPECT_EQ(Open(Archive(SerializedFile(83, {}, {{1, 0, uint32_t(clip.size())}, {2, clip.size(), 0}}, clip))), UNA_E_FORMAT);
    }

    // 4. 173-byte archives whose only block claims to unpack to 4 GB (LZ4, LZMA): the claim
    //    is checked against the bytes that could back it before anything is allocated.
    for (const char* file : {"bundles/hostile_lz4_block_4gb.bin", "bundles/hostile_lzma_block_4gb.bin"}) {
        SCOPED_TRACE(file);
        const std::vector<uint8_t> bytes = ReadFixture(file);
        ASSERT_EQ(bytes.size(), 173u);
        const auto start = std::chrono::steady_clock::now();
        EXPECT_NE(Open(bytes), UNA_OK);
        EXPECT_LT(Seconds(start), 0.5);
    }
}

// Small files that are honest about every size and still ask for far more work or memory than
// their bytes justify. Each case is refused (or, where the file is merely odd, read at a cost
// that follows its size); the time limits are far below what the same file cost before.
TEST(Bundle, WhatACallCostsFollowsTheSizeOfTheFile) {
    using namespace hostile;
    const std::vector<uint8_t> clip = ClipObject("c");

    // 1. Three thousand directory nodes over the same serialized file of 1000 clips: every node
    //    would be parsed, three million clips listed. Nodes never overlap in a real archive.
    {
        std::vector<uint8_t> data;
        std::vector<Row> rows;
        for (int i = 0; i < 1000; ++i) {
            rows.push_back({i + 1, data.size(), uint32_t(clip.size())});
            data.insert(data.end(), clip.begin(), clip.end());
        }
        const std::vector<uint8_t> ser = SerializedFile(83, {}, rows, data);
        size_t clips = 0;
        ASSERT_EQ(Open(Archive(ser), &clips), UNA_OK);
        ASSERT_EQ(clips, 1000u);
        const std::vector<ArchiveNode> nodes(3000, ArchiveNode{0, ser.size(), 4, "CAB-x"});
        const auto start = std::chrono::steady_clock::now();
        EXPECT_EQ(Open(ArchiveOf(ser, uint32_t(ser.size()), 0, nodes), &clips), UNA_E_FORMAT);
        EXPECT_LT(Seconds(start), 0.3);
        EXPECT_EQ(clips, 0u);
        // Empty nodes share nothing, wherever they are.
        std::vector<ArchiveNode> withEmpty = {{0, ser.size(), 4, "CAB-x"}, {0, 0, 0, "empty"}, {10, 0, 0, "empty2"}};
        EXPECT_EQ(Open(ArchiveOf(ser, uint32_t(ser.size()), 0, withEmpty), &clips), UNA_OK);
        EXPECT_EQ(clips, 1000u);
    }

    // 2. Forty thousand clips and forty thousand nodes: looking every clip's resource up in a
    //    list is 1.6 billion string comparisons. The file is honest, so it opens; the cost is
    //    clips + nodes.
    {
        const int n = 40000;
        std::vector<uint8_t> data;
        std::vector<Row> rows;
        for (int i = 0; i < n; ++i) {
            rows.push_back({i + 1, data.size(), uint32_t(clip.size())});
            data.insert(data.end(), clip.begin(), clip.end());
        }
        std::vector<uint8_t> ser = SerializedFile(83, {}, rows, data);
        std::vector<ArchiveNode> nodes = {{0, ser.size(), 4, "CAB-x"}};
        for (int i = 0; i < n; ++i) nodes.push_back({0, 0, 0, "CAB-x.resourc" + std::string(1, char('f' + i % 16))});
        nodes.push_back({ser.size(), 2000, 0, "CAB-x.resource"});
        ser.resize(ser.size() + 2000, 0);
        int rc = 0;
        const std::vector<uint8_t> bytes = ArchiveOf(ser, uint32_t(ser.size()), 0, nodes);
        const auto start = std::chrono::steady_clock::now();
        const auto b = una::UnityBundle::Open(una::OpenMemorySource(bytes.data(), bytes.size(), false), rc);
        EXPECT_LT(Seconds(start), 1.0);
        ASSERT_TRUE(b) << rc;
        ASSERT_EQ(b->Clips().size(), size_t(n));
        EXPECT_EQ(b->Clips()[size_t(n) - 1].node, n + 1);  // the last node: the one with that exact name
    }

    // 3. Thirty thousand one-byte objects whose type has thirty thousand empty fields: each
    //    walk is within what one object may cost, the file as a whole is 900 million visits.
    {
        const int n = 30000;
        std::vector<Node> nodes = {{0, 0, -1}};
        nodes.insert(nodes.end(), n, Node{1, 0, 0});
        std::vector<Row> rows;
        for (int i = 0; i < n; ++i) rows.push_back({i + 1, uint64_t(i), 1});
        const std::vector<uint8_t> ser = SerializedFile(142, nodes, rows, std::vector<uint8_t>(size_t(n), 0));
        const auto start = std::chrono::steady_clock::now();
        EXPECT_EQ(Open(ser), UNA_E_FORMAT);
        EXPECT_LT(Seconds(start), 1.0);
    }

    // 4. An LZ4 block of 8 MB that is 87381 empty serialized files, 8000 of them listed: every
    //    one costs unpacking the whole block again, twice (128 GB in all). An Open may unpack
    //    16 bytes per byte of the file (see UnpackBudget in UnityBundle.h), 3.5 MB here: not
    //    even the first 8 MB.
    {
        const std::vector<uint8_t> unit = SerializedFile(83, {}, {}, {});
        ASSERT_EQ(Open(Archive(unit)), UNA_OK);  // an empty serialized file is fine by itself
        const size_t total = (8u << 20) / unit.size() * unit.size();
        const std::vector<uint8_t> packed = Lz4Repeat(unit, total);
        std::vector<ArchiveNode> nodes;
        for (size_t i = 0; i < 8000; ++i) nodes.push_back({i * unit.size(), unit.size(), 4, "f" + std::to_string(i)});
        // An honest version of the same thing: 2000 files listed in a block of 1 MB. The block
        // is unpacked once for all of them, which is all a file this small may spend twice.
        {
            const size_t oneMb = (1u << 20) / unit.size() * unit.size();
            const std::vector<uint8_t> honest = ArchiveOf(Lz4Repeat(unit, oneMb), uint32_t(oneMb), 3,
                                                          std::vector<ArchiveNode>(nodes.begin(), nodes.begin() + 2000));
            int rc = 0;
            const auto b = una::UnityBundle::Open(una::OpenMemorySource(honest.data(), honest.size(), false), rc);
            ASSERT_TRUE(b) << rc;
            EXPECT_EQ(b->UnpackBudget(), 2u << 20);
            EXPECT_EQ(b->OpenCost(), oneMb);
        }
        const std::vector<uint8_t> bytes = ArchiveOf(packed, uint32_t(total), 3, nodes);
        EXPECT_LT(bytes.size(), 300u << 10);
        const auto start = std::chrono::steady_clock::now();
        EXPECT_EQ(Open(bytes), UNA_E_FORMAT);
        EXPECT_LT(Seconds(start), 1.0);
    }

    // 5. LZMA, built by Native~/Tools/gen_hostile_bundle_fixtures.py. 480 KB that really hold
    //    3.4 GB: the clip object is 1.5 GB into the block, its data is 1.9 GB. Getting to the
    //    object alone is over the budget, so the archive is refused before anything is decoded
    //    for it.
    {
        const std::vector<uint8_t> bytes = ReadFixture("bundles/hostile_lzma_bomb_3gb.bin");
        ASSERT_EQ(bytes.size(), 479962u);
        const auto start = std::chrono::steady_clock::now();
        EXPECT_EQ(Open(bytes), UNA_E_FORMAT);
        EXPECT_LT(Seconds(start), 0.3);
    }
    //    15 KB whose clip really is 100 MB of zeros: the table opens, the clip is refused (a
    //    file this small may unpack 2 MB per call), and the caller's buffer holds nothing
    //    afterwards.
    {
        int rc = 0;
        const std::vector<uint8_t> bytes = ReadFixture("bundles/hostile_lzma_clip_100mb.bin");
        ASSERT_FALSE(bytes.empty());
        const auto b = una::UnityBundle::Open(una::OpenMemorySource(bytes.data(), bytes.size(), false), rc);
        ASSERT_TRUE(b) << rc;
        ASSERT_EQ(b->Clips().size(), 1u);
        EXPECT_EQ(b->Clips()[0].size, 100000000u);
        std::vector<uint8_t> bank(123);
        const auto start = std::chrono::steady_clock::now();
        EXPECT_EQ(b->ReadClip(0, bank), UNA_E_FORMAT);
        EXPECT_LT(Seconds(start), 0.1);
        EXPECT_EQ(bank.capacity(), 0u);
    }
    //    400 serialized files 37.5 KB apart in one 15 MB block, listed last file first. Read
    //    in that order, one range at a time, each file needs a pass over all that is stored
    //    before it (3 GB of decoding for one pass per file, 9 GB for the three ranges each
    //    file is read in). Open reads them in the order they lie in the block, with a decoder
    //    that goes on from where the last range ended, so the whole thing is one pass.
    {
        std::vector<uint8_t> bytes = ReadFixture("bundles/lzma_many_files.bin");
        ASSERT_FALSE(bytes.empty());
        // 14 KB that unpack to 15 MB: as it is, even the one pass is over what a call may unpack.
        auto start = std::chrono::steady_clock::now();
        EXPECT_EQ(Open(bytes), UNA_E_FORMAT);
        EXPECT_LT(Seconds(start), 1.0);
        // Inside a file of 1 MB the budget is 16 MB: one pass fits, a second would not.
        bytes.resize(1u << 20, 0);
        int rc = 0;
        start = std::chrono::steady_clock::now();
        const auto b = una::UnityBundle::Open(una::OpenMemorySource(bytes.data(), bytes.size(), false), rc);
        EXPECT_LT(Seconds(start), 3.0);
        ASSERT_TRUE(b) << rc;
        ASSERT_EQ(b->Clips().size(), 400u);
        EXPECT_GT(b->OpenCost(), 14u << 20);
        EXPECT_LT(b->OpenCost(), 15u << 20);
        // The clips are listed in the order of the directory, not the order they were read in.
        EXPECT_EQ(b->Clips()[0].name, "clip399");
        EXPECT_EQ(b->Clips()[399].name, "clip000");
        std::vector<uint8_t> bank;
        ASSERT_EQ(b->ReadClip(7, bank), UNA_OK);
        EXPECT_EQ(bank.size(), 16u);
        EXPECT_EQ(std::memcmp(bank.data(), "FSB5", 4), 0);
    }
}

// LZMA archives built by Native~/Tools/gen_hostile_bundle_fixtures.py.
TEST(Bundle, LzmaArchivesAreReadInOnePassAndGrowWithTheData) {
    // 270 bytes: a valid archive whose clip claims 1.9 GB the stream does not hold. The table
    // opens; reading the clip fails without the buffer ever being sized from the claim.
    {
        int rc = 0;
        const std::vector<uint8_t> bytes = ReadFixture("bundles/hostile_lzma_clip_2gb.bin");
        ASSERT_FALSE(bytes.empty());
        const auto b = una::UnityBundle::Open(una::OpenMemorySource(bytes.data(), bytes.size(), false), rc);
        ASSERT_TRUE(b) << rc;
        ASSERT_EQ(b->Clips().size(), 1u);
        EXPECT_EQ(b->Clips()[0].size, 1900000000u);
        std::vector<uint8_t> bank(123);
        const auto start = std::chrono::steady_clock::now();
        EXPECT_NE(b->ReadClip(0, bank), UNA_OK);
        EXPECT_LT(hostile::Seconds(start), 0.3);  // filling 1.9 GB alone takes longer
        EXPECT_TRUE(bank.empty());
        EXPECT_EQ(bank.capacity(), 0u);
    }
    // 200 clips 70 KB apart in a 14 MB serialized file: 200 separate reads of a block that
    // can only be decoded from its start. One pass serves them all.
    {
        int rc = 0;
        std::vector<uint8_t> bytes = ReadFixture("bundles/lzma_spread_clips.bin");
        ASSERT_FALSE(bytes.empty());
        // 4 KB that unpack to 14 MB: as it is, the file is over what a call may unpack.
        EXPECT_EQ(hostile::Open(bytes), UNA_E_FORMAT);
        // Inside a file of 1 MB (the bytes after the archive are not read) the budget is
        // 16 MB: enough for one pass over the block, far too little for one pass per read.
        bytes.resize(1u << 20, 0);
        const auto start = std::chrono::steady_clock::now();
        const auto b = una::UnityBundle::Open(una::OpenMemorySource(bytes.data(), bytes.size(), false), rc);
        const double seconds = hostile::Seconds(start);
        ASSERT_TRUE(b) << rc;
        EXPECT_LT(seconds, 2.0) << "an LZMA block decoded once per run takes tens of seconds here";
        ASSERT_EQ(b->Clips().size(), 200u);
        EXPECT_EQ(b->UnpackBudget(), 16u << 20);
        EXPECT_GT(b->OpenCost(), 13u << 20);  // the whole serialized file (14.3 MB), once
        EXPECT_LT(b->OpenCost(), 15u << 20);
        for (int i : {0, 1, 57, 199}) {
            EXPECT_EQ(b->Clips()[static_cast<size_t>(i)].name, "clip" + std::string(i < 10 ? "00" : i < 100 ? "0" : "") + std::to_string(i));
            std::vector<uint8_t> bank;
            ASSERT_EQ(b->ReadClip(i, bank), UNA_OK);
            ASSERT_EQ(bank.size(), 16u);
            EXPECT_EQ(bank[0] | (bank[1] << 8), i);  // each clip's 16 bytes start with its index
        }
    }
}

// An LZMA stream may declare a huge dictionary and output; memory follows what it produces.
TEST(Compression, LzmaMemoryFollowsTheOutputNotTheHeader) {
    uint8_t out[16];
    const uint8_t stream[] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    const uint8_t hugeDict[5] = {0x5D, 0xFF, 0xFF, 0xFF, 0xFF};   // 4 GB dictionary: refused
    EXPECT_FALSE(una::LzmaDecode(hugeDict, stream, sizeof(stream), uint64_t{1} << 40, 0, out, sizeof(out)));
    const uint8_t bigDict[5] = {0x5D, 0x00, 0x00, 0x00, 0x08};    // 128 MB dictionary, 1 TB declared
    const auto start = std::chrono::steady_clock::now();
    EXPECT_FALSE(una::LzmaDecode(bigDict, stream, sizeof(stream), uint64_t{1} << 40, 0, out, sizeof(out)));
    EXPECT_LT(std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count(), 0.5);
}

TEST(Fsb, DamagedBanksNeverCrash) {
    const auto desktop = OpenFixture("bundles/linux_lz4.bundle");
    const auto mobile = OpenFixture("bundles/android_lz4.bundle");
    ASSERT_TRUE(desktop);
    ASSERT_TRUE(mobile);
    uint32_t seed = 999;
    auto next = [&seed] {
        seed = seed * 1664525u + 1013904223u;
        return seed >> 8;
    };
    std::vector<std::vector<uint8_t>> banks;
    for (const char* n : {"m44s_vorbis", "m44s_adpcm", "x6_adpcm", "m22m_pcm", "x6_vorbis"}) banks.push_back(Bank(*desktop, n));
    banks.push_back(Bank(*mobile, "m44s_mp3"));
    for (const std::vector<uint8_t>& good : banks) {
        ASSERT_FALSE(good.empty());
        for (int round = 0; round < 300; ++round) {
            std::vector<uint8_t> bad = good;
            if (round % 3 == 0) bad.resize(next() % bad.size());
            const size_t span = round % 2 ? std::min<size_t>(128, bad.size()) : bad.size();
            const int hits = static_cast<int>(next() % 4);
            for (int h = 0; h < hits && span > 0; ++h) bad[next() % span] = static_cast<uint8_t>(next());
            auto dec = una::CreateSourceDecoder(bad.data(), bad.size());
            if (!dec) continue;
            DecodeInterleaved(*dec, 20000);
            dec->Seek(dec->Format().totalFrames / 2);
            DecodeInterleaved(*dec, 2000);
        }
    }
}

// The operating system's decoder (AudioToolbox, MediaCodec) has to produce the clip the
// built-in decoder produces: same length, same position in time. Sample values differ by
// each decoder's rounding, and by the silence standing in for an MP3 decoder's first 529
// frames. Nothing to run where the platform has no decoder (Linux, Windows).
TEST(PlatformDecoder, KeepsTheBuiltInTimeline) {
    const auto mobile = OpenFixture("bundles/android_lz4.bundle");
    const auto desktop = OpenFixture("bundles/linux_lz4.bundle");
    ASSERT_TRUE(mobile);
    ASSERT_TRUE(desktop);
    struct Case { std::string name; std::vector<uint8_t> stream; };
    std::vector<Case> cases;
    for (const char* f : {"mp3_44k_stereo_cbr.mp3", "mp3_44k_stereo_vbr.mp3", "mp3_44k_noxing.mp3", "mp3_22k_mono.mp3",
                          "mp3_48k_id3.mp3", "tone_48k_stereo_3s.ogg", "tone_44k_mono_2s.ogg"})
        cases.push_back({f, ReadFixture(f)});
    for (const char* clip : {"m44s_mp3", "m22m_mp3", "m44s_vorbis", "m22m_vorbis", "x6_vorbis"}) {
        const std::vector<uint8_t> bank = Bank(std::strstr(clip, "mp3") ? *mobile : *desktop, clip);
        std::vector<uint8_t> standard;
        ASSERT_EQ(una::ConvertFsb5(bank.data(), bank.size(), standard), 1) << clip;
        cases.push_back({std::string("bundle:") + clip, standard});
    }
    int ran = 0;
    for (const Case& c : cases) {
        SCOPED_TRACE(c.name);
        ASSERT_FALSE(c.stream.empty());
        if (!una::PlatformDecoderName(una::DetectSourceKind(c.stream.data(), c.stream.size()))) continue;
        auto platform = una::CreatePlatformDecoder(c.stream.data(), c.stream.size());
        if (!platform) continue;  // a stream the platform decoder declines goes to the built-in one
        auto builtIn = una::CreateSourceDecoder(c.stream.data(), c.stream.size());
        ASSERT_TRUE(builtIn);
        ++ran;
        const int ch = builtIn->Format().channels;
        EXPECT_EQ(platform->Format().channels, ch);
        EXPECT_EQ(platform->Format().sampleRate, builtIn->Format().sampleRate);
        EXPECT_EQ(platform->Format().totalFrames, builtIn->Format().totalFrames);
        const std::vector<float> a = DecodeInterleaved(*platform);
        const std::vector<float> b = DecodeInterleaved(*builtIn);
        ASSERT_EQ(a.size(), b.size());
        EXPECT_EQ(BestLag(a, b, ch, 48), 0);
        double sq = 0.0;
        for (size_t i = 0; i < a.size(); ++i) sq += (static_cast<double>(a[i]) - b[i]) * (static_cast<double>(a[i]) - b[i]);
        EXPECT_LT(std::sqrt(sq / static_cast<double>(a.size())), 2e-3);

        // Seeking is forward decoding from a restart: still lands on the frame.
        const int64_t at = builtIn->Format().totalFrames / 2 + 7;
        ASSERT_TRUE(platform->Seek(at));
        const std::vector<float> part = DecodeInterleaved(*platform, 64);
        ASSERT_EQ(part.size(), static_cast<size_t>(64 * ch));
        double worst = 0.0;
        for (size_t i = 0; i < part.size(); ++i)
            worst = std::max(worst, std::fabs(static_cast<double>(part[i]) - a[static_cast<size_t>(at * ch) + i]));
        EXPECT_LT(worst, 2e-3);
    }
#if defined(__APPLE__) || defined(__ANDROID__)
    EXPECT_GT(ran, 0);
#else
    EXPECT_EQ(ran, 0);
#endif
}

// The engine takes the platform decoder only when asked (UNA_DECODER_PLATFORM), and only for
// whole-clip decodes; either way the clip has the same length.
TEST(PlatformDecoder, EngineOptionLoadsTheSameClip) {
    int64_t frames[2] = {0, 0};
    for (int mode = 0; mode < 2; ++mode) {
        una_config cfg{};
        cfg.struct_size = sizeof(cfg);
        cfg.device_type = UNA_DEVICE_MANUAL;
        cfg.sample_rate = 44100;
        cfg.buffer_frames = 256;
        cfg.decoder = mode == 0 ? UNA_DECODER_SOFTWARE : UNA_DECODER_PLATFORM;
        ASSERT_EQ(una_init(&cfg), UNA_OK);
        una_bundle bundle = 0;
        ASSERT_EQ(una_bundle_open_file(FixturePath("bundles/android_lz4.bundle").c_str(), 0, 0, &bundle), UNA_OK);
        for (const char* name : {"m44s_mp3", "m44s_vorbis"}) {
            una_clip clip = 0;
            ASSERT_EQ(una_clip_load_bundle(bundle, una_bundle_find_clip(bundle, name), nullptr, &clip), UNA_OK);
            ASSERT_EQ(WaitClip(clip, UNA_CLIP_LOADED), UNA_CLIP_LOADED) << name;
            una_clip_info info{};
            ASSERT_EQ(una_clip_get_info(clip, &info), UNA_OK);
            frames[mode] += info.total_frames;
        }
        una_shutdown();
    }
    EXPECT_EQ(frames[0], frames[1]);
    EXPECT_GT(frames[0], 0);
    una_config bad{};
    bad.struct_size = sizeof(bad);
    bad.device_type = UNA_DEVICE_MANUAL;
    bad.decoder = 7;
    EXPECT_EQ(una_init(&bad), UNA_E_INVALID_ARG);
}

// Seeks to many targets in a damaged stream, each with a fresh decoder, as a new stream voice
// would. A seek may fail; it may not corrupt. A failed seek leaves the decoder at the start
// of the stream: what it reads next is what a fresh decoder reads. Returns how many failed.
int SeekEverywhere(const std::vector<uint8_t>& bytes, int64_t denseUntil, int64_t step) {
    int64_t total = 0;
    std::vector<float> fromStart;
    {
        auto dec = una::CreateSourceDecoder(bytes.data(), bytes.size());
        if (!dec) {
            ADD_FAILURE() << "the stream does not open";
            return 0;
        }
        total = dec->Format().totalFrames;
        fromStart = DecodeInterleaved(*dec, 4 * 2048);
    }
    int failed = 0;
    for (int64_t at = 0; at <= total; at += (at < denseUntil ? 1 : step)) {
        auto dec = una::CreateSourceDecoder(bytes.data(), bytes.size());
        if (!dec) {
            ADD_FAILURE() << "the stream does not open";
            return failed;
        }
        const bool ok = dec->Seek(at);
        const std::vector<float> after = DecodeInterleaved(*dec, 4 * 2048);
        if (!ok) {
            ++failed;
            EXPECT_EQ(after, fromStart) << "after a failed seek to " << at;
            EXPECT_TRUE(dec->Seek(0));
        }
    }
    return failed;
}

// stb_vorbis guarded its state after a seek with asserts only, which a Release build drops.
// A damaged Vorbis bank found by fuzzing (and the Ogg stream it converts to): seeking to frame
// 129 left the buffer cursor past the end, and the next Read copied a negative count.
TEST(Fsb, SeekingInADamagedVorbisStreamNeverReadsOutOfBounds) {
    for (const char* file : {"bundles/damaged_vorbis_seek.fsb", "bundles/damaged_vorbis_seek.ogg"}) {
        SCOPED_TRACE(file);
        const std::vector<uint8_t> bytes = ReadFixture(file);
        ASSERT_FALSE(bytes.empty());
        EXPECT_GT(SeekEverywhere(bytes, 2048, 61), 0) << "frame 129 of this stream cannot be reached";
    }
}

// The comment header of a plain Ogg Vorbis file (a bundled clip's is written by UNAudio, so
// this is about .ogg files from disk or a download). Its lengths come straight from the file:
// stb_vorbis allocated whatever they said, and when that failed part way it later freed
// pointers it had never set (SIGSEGV or abort in vorbis_deinit, in Release too), or filled
// two gigabytes one byte at a time before giving up. Found by fuzzing during review.
TEST(Vorbis, DamagedCommentHeaderFailsToOpen) {
    // Three inputs kept from the fuzzing: a comment count with no list behind it, a comment
    // whose allocation fails after others succeeded, a negative comment length.
    for (const char* file : {"damaged_ogg_comment_count.ogg", "damaged_ogg_comment_partial.ogg", "damaged_ogg_comment_negative.ogg"}) {
        SCOPED_TRACE(file);
        const std::vector<uint8_t> bytes = ReadFixture(file);
        ASSERT_FALSE(bytes.empty());
        EXPECT_FALSE(una::CreateSourceDecoder(bytes.data(), bytes.size()));
    }

}

// The setup header: a codebook that declares millions of entries (kept from fuzzing; 7 KB that
// took 1.1 s and 177 MB to refuse). Real codebooks are thousands of times smaller.
TEST(Vorbis, OversizedCodebookIsRefusedAtOnce) {
    const std::vector<uint8_t> bytes = ReadFixture("damaged_ogg_codebook_entries.ogg");
    ASSERT_FALSE(bytes.empty());
    const auto start = std::chrono::steady_clock::now();
    EXPECT_FALSE(una::CreateSourceDecoder(bytes.data(), bytes.size()));
    EXPECT_LT(hostile::Seconds(start), 0.2);
}

// The same header fields, set to every kind of lie in a file that is otherwise good (it has a
// vendor string and one comment).
TEST(Vorbis, CommentHeaderLengthsAreBoundedByTheInput) {
    const std::vector<uint8_t> good = ReadFixture("tone_44k_mono_2s.ogg");
    ASSERT_FALSE(good.empty());
    ASSERT_TRUE(una::CreateSourceDecoder(good.data(), good.size()));
    // The comment packet starts the second page: "\x03vorbis", vendor length, vendor, count.
    size_t at = 0;
    for (int page = 0; page < 1; ++page) at += 27 + good[at + 26] + [&] { size_t n = 0; for (size_t i = 0; i < good[at + 26]; ++i) n += good[at + 27 + i]; return n; }();
    ASSERT_EQ(std::memcmp(good.data() + at, "OggS", 4), 0);
    const size_t packet = at + 27 + good[at + 26];
    ASSERT_EQ(std::memcmp(good.data() + packet, "\x03vorbis", 7), 0);
    const size_t vendorLen = packet + 7;
    uint32_t vendorBytes = 0;
    std::memcpy(&vendorBytes, good.data() + vendorLen, 4);
    const size_t count = vendorLen + 4 + vendorBytes;
    ASSERT_LT(count + 8, good.size());
    const uint32_t lies[] = {0xFFFFFFFFu, 0x80000000u, 0x7FFFFFFFu, 0x7FFFFFF0u, 0x20000000u, 0x00FFFFFFu, uint32_t(good.size())};
    for (size_t field : {vendorLen, count, count + 4}) {  // vendor length, comment count, first comment's length
        for (uint32_t lie : lies) {
            SCOPED_TRACE(testing::Message() << "field at " << field - packet << " = " << lie);
            std::vector<uint8_t> bytes = good;
            std::memcpy(bytes.data() + field, &lie, 4);
            const auto start = std::chrono::steady_clock::now();
            // Most of these cannot be a valid file; none may crash or take long to refuse.
            auto dec = una::CreateSourceDecoder(bytes.data(), bytes.size());
            if (dec) DecodeInterleaved(*dec, 2048);
            EXPECT_LT(hostile::Seconds(start), 0.5);
        }
    }
}

// The rest of the setup header. Its tables are sized by products of fields of the file, and
// stb_vorbis allocated and filled whatever came out (found by review, and the residue by
// reading on from there). Each of these files is a little over 200 bytes, written by
// Native~/Tools/gen_ogg_setup_fixtures.py; what they cost before is in
// Native~/Measurements/logs/linux/ogg_headers.txt.
void ExpectRefusedAtOnce(const char* file) {
    const std::vector<uint8_t> bytes = ReadFixture(file);
    ASSERT_FALSE(bytes.empty());
    const auto start = std::chrono::steady_clock::now();
    EXPECT_FALSE(una::CreateSourceDecoder(bytes.data(), bytes.size()));
    EXPECT_LT(hostile::Seconds(start), 0.5);
}

// A codebook of 65536 entries and 16385 dimensions with lookup type 1: the byte count of its
// expanded table (4 GB) wrapped to 256 KB in the int the allocator takes. Where the
// float-to-int conversion in lookup1_values saturates (arm64) the whole table was then
// written into those 256 KB. On x86 the same conversion gave another value, which happened
// to end the open early: there the code before the fix refuses this file and the next one
// too, and what these two tests catch is a sanitizer build of lookup1_values as it was
// (logs/linux/vorbis_setup_mutations.txt) or the table check gone.
TEST(Vorbis, LookupTableWhoseSizeOverflowsIsRefused) {
    ExpectRefusedAtOnce("damaged_ogg_lookup1_overflow.ogg");
}

// The same with 8191 dimensions: 2 GB, a size that fits the int, allocated and filled on
// arm64 (logs/macos_m1/ogg_headers.txt).
TEST(Vorbis, LookupTableOfTwoGigabytesIsRefused) {
    ExpectRefusedAtOnce("damaged_ogg_lookup1_table.ogg");
}

// The same as lookup type 2, which reads one value per float: 3.2 GB and two seconds for
// values the file does not contain.
TEST(Vorbis, LookupValuesByTheGigabyteAreRefused) {
    ExpectRefusedAtOnce("damaged_ogg_lookup2_values.ogg");
}

// A residue whose class book has 65536 entries of 65535 dimensions: one table per entry,
// 4.2 GB and 16 seconds in all, after which the file opened.
TEST(Vorbis, ResidueClassTablesByTheGigabyteAreRefused) {
    ExpectRefusedAtOnce("damaged_ogg_residue_classdata.ogg");
}

// Everything the setup header allocates comes out of one budget (8 MB; the streams measured
// need under half a megabyte). Two complete, decodable streams: one has a codebook whose
// expanded lookup table takes 6.3 MB and opens; the other has two of them, each within the
// budget, and is refused.
TEST(Vorbis, SetupHeaderAllocatesOutOfOneBudget) {
    const std::vector<uint8_t> within = ReadFixture("ogg_setup_within_budget.ogg");
    const std::vector<uint8_t> over = ReadFixture("ogg_setup_over_budget.ogg");
    ASSERT_FALSE(within.empty());
    ASSERT_FALSE(over.empty());
    auto dec = una::CreateSourceDecoder(within.data(), within.size());
    ASSERT_TRUE(dec);
    EXPECT_EQ(DecodeInterleaved(*dec, 2048).size(), 384u);
    EXPECT_FALSE(una::CreateSourceDecoder(over.data(), over.size()));
}

// A mapping may have 16 submaps; stb_vorbis kept 15 floor and 15 residue numbers, so the
// 16th floor number was written over the first residue number, where it had only been checked
// against the number of floors. In this stream that made the decoder read a residue that
// does not exist. With room for 16 it decodes: 384 frames of silence.
TEST(Vorbis, MappingWithSixteenSubmapsDecodes) {
    const std::vector<uint8_t> bytes = ReadFixture("ogg_sixteen_submaps.ogg");
    ASSERT_FALSE(bytes.empty());
    auto dec = una::CreateSourceDecoder(bytes.data(), bytes.size());
    ASSERT_TRUE(dec);
    EXPECT_EQ(dec->Format().channels, 1);
    EXPECT_EQ(dec->Format().totalFrames, 384);
    const std::vector<float> pcm = DecodeInterleaved(*dec, 2048);
    ASSERT_EQ(pcm.size(), 384u);
    for (float s : pcm) ASSERT_EQ(s, 0.0f);
}

// What a residue asks of the decoder while it decodes: stb_vorbis took a block from the stack
// (alloca) on every packet, sized by the residue's begin, end and partition size. For a type 2
// residue of an 8-channel stream with partitions of one value that is 2 MB, and UNAudio
// decodes on threads that have 512 KB on Apple platforms. Found by review. The stream is
// decoded here on a thread with that much stack and 4 MB of inaccessible memory below it: a
// block that large does not stop at a guard page, it lands wherever the stack pointer was
// moved to, and without the inaccessible range that was other mapped memory and no crash.
// (Decoded on the calling thread on Windows.)
TEST(Vorbis, ResidueScratchMemoryIsNotTakenFromTheStack) {
    struct Job {
        std::vector<uint8_t> bytes;
        bool opened = false, silent = true;
        int channels = 0;
        size_t samples = 0;
    } job;
    job.bytes = ReadFixture("ogg_residue_partitions.ogg");
    ASSERT_FALSE(job.bytes.empty());
    auto run = [](void* p) -> void* {
        Job& j = *static_cast<Job*>(p);
        auto dec = una::CreateSourceDecoder(j.bytes.data(), j.bytes.size());  // decodes the first packet already
        if (!dec) return nullptr;
        j.opened = true;
        j.channels = dec->Format().channels;
        const std::vector<float> pcm = DecodeInterleaved(*dec);
        j.samples = pcm.size();
        for (float s : pcm) j.silent = j.silent && s == 0.0f;
        return nullptr;
    };
#if defined(_WIN32)
    run(&job);
#else
    const size_t below = size_t(4) << 20, stack = size_t(512) << 10;
    void* const region = mmap(nullptr, below + stack, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    ASSERT_NE(region, MAP_FAILED);
    ASSERT_EQ(mprotect(static_cast<char*>(region) + below, stack, PROT_READ | PROT_WRITE), 0);
    pthread_attr_t attr;
    ASSERT_EQ(pthread_attr_init(&attr), 0);
    ASSERT_EQ(pthread_attr_setstack(&attr, static_cast<char*>(region) + below, stack), 0);
    pthread_t thread;
    ASSERT_EQ(pthread_create(&thread, &attr, run, &job), 0);
    pthread_join(thread, nullptr);
    pthread_attr_destroy(&attr);
    munmap(region, below + stack);
#endif
    EXPECT_TRUE(job.opened);
    EXPECT_EQ(job.channels, 8);
    EXPECT_EQ(job.samples, size_t(3 * 4096 * 8));  // four long blocks of 8192
    EXPECT_TRUE(job.silent);
}

// Two streams the generator of Native~/Measurements/scripts/fuzz_mutate.cpp (its setup mode)
// made, kept as it wrote them. Both get through the setup header and fail while decoding.
void DecodeWhatOpens(const char* file) {
    const std::vector<uint8_t> bytes = ReadFixture(file);
    ASSERT_FALSE(bytes.empty());
    auto dec = una::CreateSourceDecoder(bytes.data(), bytes.size());  // decodes the first packet already
    if (dec) DecodeInterleaved(*dec, 1 << 16);
}

// A sparse codebook none of whose entries is in use, named by a floor: stb_vorbis had no
// table for such a book and read at address -4 when asked to decode from it (a crash on
// every platform, in the open).
TEST(Vorbis, DecodingFromACodebookWithNoEntriesInUseEnds) {
    DecodeWhatOpens("damaged_ogg_empty_codebook.ogg");
}

// A residue of type 2 whose partitions are not a multiple of its codebook's dimensions: at
// the end of a block stb_vorbis computed how much was left with a sign wrong, and read past
// the codebook entry it was copying from (a sanitizer build is what sees it).
TEST(Vorbis, ResidueAtTheEndOfABlockStaysInsideItsCodebookEntry) {
    DecodeWhatOpens("damaged_ogg_residue_overrun.ogg");
}

// Ogg page checksum (polynomial 0x04C11DB7, not reflected), computed with the field zeroed.
void SetOggChecksum(uint8_t* page, size_t size) {
    std::memset(page + 22, 0, 4);
    uint32_t crc = 0;
    for (size_t i = 0; i < size; ++i) {
        crc ^= uint32_t(page[i]) << 24;
        for (int k = 0; k < 8; ++k) crc = (crc & 0x80000000u) ? (crc << 1) ^ 0x04C11DB7u : crc << 1;
    }
    for (int i = 0; i < 4; ++i) page[22 + i] = uint8_t(crc >> (8 * i));
}

// Every audio page claims the position 0x1FFFFFFFF, whose low half is the value stb_vorbis
// uses for "no position". The search for a page that has one then ran off the end of the data,
// where two unchecked reads left it looking at the previous page for ever (seen at -O0, -O1
// and -Os; at -O3 the stale bytes happened to end the loop). Found by review.
TEST(Fsb, SeekingWhereNoOggPageHasAPositionEnds) {
    std::vector<uint8_t> bytes = ReadFixture("tone_48k_stereo_3s.ogg");
    ASSERT_FALSE(bytes.empty());
    int page = 0;
    for (size_t at = 0; at + 27 <= bytes.size(); ++page) {
        ASSERT_EQ(std::memcmp(bytes.data() + at, "OggS", 4), 0);
        const size_t segments = bytes[at + 26];
        size_t size = 27 + segments;
        for (size_t i = 0; i < segments; ++i) size += bytes[at + 27 + i];
        if (page >= 2) {  // after the two header pages
            const uint8_t position[8] = {0xFF, 0xFF, 0xFF, 0xFF, 1, 0, 0, 0};
            std::memcpy(bytes.data() + at + 6, position, 8);
            SetOggChecksum(bytes.data() + at, size);
        }
        at += size;
    }
    auto dec = una::CreateSourceDecoder(bytes.data(), bytes.size());
    ASSERT_TRUE(dec);
    for (int64_t at : {int64_t{1000}, int64_t{100000}, dec->Format().totalFrames}) {
        EXPECT_FALSE(dec->Seek(at));
        EXPECT_FALSE(DecodeInterleaved(*dec, 2048).empty());  // back at the start, still decoding
    }
}

// The same for the page search: an Ogg page that carries a position but ends no packet (it
// has no segments at all) made the seek index its segment table with -2. Built here from a
// good file by inserting such a page after page `after`; found by review, seen under UBSan.
TEST(Fsb, SeekingPastAnOggPageThatEndsNoPacketIsSafe) {
    const std::vector<uint8_t> good = ReadFixture("tone_48k_stereo_3s.ogg");
    ASSERT_FALSE(good.empty());
    std::vector<size_t> pages;  // offsets
    for (size_t at = 0; at + 27 <= good.size();) {
        ASSERT_EQ(std::memcmp(good.data() + at, "OggS", 4), 0);
        pages.push_back(at);
        const size_t segments = good[at + 26];
        size_t body = 0;
        for (size_t i = 0; i < segments; ++i) body += good[at + 27 + i];
        at += 27 + segments + body;
    }
    ASSERT_GE(pages.size(), 5u);  // two header pages, then audio
    EXPECT_EQ(SeekEverywhere(good, 0, 997), 0);  // the good file seeks everywhere
    for (size_t after : {size_t{2}, size_t{3}}) {
        SCOPED_TRACE(after);
        uint64_t granule = 0;
        std::memcpy(&granule, good.data() + pages[after] + 6, 8);
        ++granule;
        std::vector<uint8_t> empty = {'O', 'g', 'g', 'S', 0, 0};
        for (int i = 0; i < 8; ++i) empty.push_back(uint8_t(granule >> (8 * i)));
        empty.insert(empty.end(), good.begin() + std::ptrdiff_t(pages[after] + 14), good.begin() + std::ptrdiff_t(pages[after] + 18));  // serial
        empty.insert(empty.end(), {0x0F, 0x27, 0, 0, 0, 0, 0, 0, 0});  // sequence, checksum (not checked here), no segments
        std::vector<uint8_t> bytes(good.begin(), good.begin() + std::ptrdiff_t(pages[after + 1]));
        bytes.insert(bytes.end(), empty.begin(), empty.end());
        bytes.insert(bytes.end(), good.begin() + std::ptrdiff_t(pages[after + 1]), good.end());
        SeekEverywhere(bytes, 0, 997);
    }
}

TEST(Compression, RejectsGarbage) {
    uint8_t out[64];
    const uint8_t lz4Bad[] = {0xF0, 0xFF, 0xFF};           // literal run longer than the input
    EXPECT_FALSE(una::Lz4Decode(lz4Bad, sizeof(lz4Bad), out, sizeof(out)));
    const uint8_t lz4Offset[] = {0x10, 'a', 0x05, 0x00};   // match before the start of the output
    EXPECT_FALSE(una::Lz4Decode(lz4Offset, sizeof(lz4Offset), out, sizeof(out)));
    const uint8_t lz4Good[] = {0x14, 'a', 0x01, 0x00, 0x10, 'b'};  // "a", copy 8 x 'a', "b"
    ASSERT_TRUE(una::Lz4Decode(lz4Good, sizeof(lz4Good), out, 10));
    EXPECT_EQ(std::memcmp(out, "aaaaaaaaab", 10), 0);
    EXPECT_FALSE(una::Lz4Decode(lz4Good, sizeof(lz4Good), out, 11));  // wrong declared size

    const uint8_t props[5] = {0x5D, 0x00, 0x00, 0x10, 0x00};
    const uint8_t lzmaBad[] = {0x01, 0x02, 0x03, 0x04, 0x05, 0x06};  // first byte must be 0
    EXPECT_FALSE(una::LzmaDecode(props, lzmaBad, sizeof(lzmaBad), 64, 0, out, 64));
    const uint8_t lzmaShort[] = {0x00, 0x00, 0x00};
    EXPECT_FALSE(una::LzmaDecode(props, lzmaShort, sizeof(lzmaShort), 64, 0, out, 64));
    const uint8_t badProps[5] = {0xFF, 0, 0, 0, 0};
    EXPECT_FALSE(una::LzmaDecode(badProps, lzmaShort, sizeof(lzmaShort), 64, 0, out, 64));
}
