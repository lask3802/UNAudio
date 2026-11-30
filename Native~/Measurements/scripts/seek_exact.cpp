// What decoding ahead of the decode in order rests on (Services.cpp): a second pipeline that
// seeks to a frame and reads gives, bit for bit, the samples of one that read up to there, and
// a seek costs about the same wherever it goes.
//   seek_exact <bundle or audio file>...
// For every clip (every AudioClip of a bundle, taken the way the engine takes it), without
// and with a conversion of the sample rate: the whole clip decoded in order, then one more
// pipeline sent to five places (2, 25, 50, 90 and 99.5 % of the clip, rounded down to 2048
// frames) reading 6144 frames at each. Per place: the time of the seek and of the read, how
// many samples differ from the decode in order (mismatches, 0 is the claim) and by how much.
// The last line counts the places and the mismatches; exit status 1 when there is one, or a
// seek fails.
#include "Bundle/UnityBundle.h"
#include "Decode/DecodePipeline.h"
#include "Decode/Fsb.h"
#include "Decode/SourceDecoder.h"
#include "unaudio.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>
using Clock = std::chrono::steady_clock;
static double Us(Clock::time_point a) { return std::chrono::duration<double, std::micro>(Clock::now() - a).count(); }
static const char* KindName(una::SourceKind k) {
    switch (k) { case una::SourceKind::Vorbis: return "vorbis"; case una::SourceKind::Wav: return "wav"; case una::SourceKind::Flac: return "flac";
                 case una::SourceKind::Mp3: return "mp3"; case una::SourceKind::Fsb: return "fsb"; default: return "unknown"; }
}
static long long g_places = 0, g_bad = 0;
static void Probe(const char* name, const std::vector<uint8_t>& data, int targetRate) {
    una::DecodePipeline lin;
    auto t0 = Clock::now();
    if (lin.Open(data.data(), data.size(), targetRate) != 0) { std::printf("clip=%s open failed\n", name); return; }
    const double openUs = Us(t0);
    const int ch = lin.StoredChannels();
    const int64_t total = lin.TotalFrames();
    std::vector<float> ref[2];
    for (int c = 0; c < ch; ++c) ref[c].resize(static_cast<size_t>(total));
    t0 = Clock::now();
    int64_t done = 0;
    while (done < total) {
        float* pl[2] = {ref[0].data() + done, ch > 1 ? ref[1].data() + done : nullptr};
        const int n = lin.Read(pl, static_cast<int>(std::min<int64_t>(2048, total - done)));
        if (n <= 0) break;
        done += n;
    }
    const double linMs = Us(t0) / 1000.0;
    std::printf("clip=%s kind=%s src_rate=%d stored_rate=%d ch=%d total=%lld read=%lld open_us=%.0f linear_ms=%.1f\n", name,
                KindName(una::DetectSourceKind(data.data(), data.size())), lin.SourceRate(), lin.StoredRate(), ch,
                static_cast<long long>(total), static_cast<long long>(done), openUs, linMs);
    const double fracs[] = {0.02, 0.25, 0.5, 0.9, 0.995};
    una::DecodePipeline p;
    t0 = Clock::now();
    if (p.Open(data.data(), data.size(), targetRate, lin.SourceFrames()) != 0) { std::printf("  second open failed\n"); return; }
    const double open2 = Us(t0);
    for (double f : fracs) {
        const int64_t target = (static_cast<int64_t>(total * f) / 2048) * 2048;
        t0 = Clock::now();
        const bool ok = p.Seek(target);
        const double seekUs = Us(t0);
        ++g_places;
        if (!ok) { ++g_bad; std::printf("  target=%lld seek FAILED\n", static_cast<long long>(target)); continue; }
        const int64_t want = std::min<int64_t>(3 * 2048, total - target);
        std::vector<float> got[2];
        for (int c = 0; c < ch; ++c) got[c].resize(static_cast<size_t>(want));
        t0 = Clock::now();
        int64_t r = 0;
        while (r < want) {
            float* pl[2] = {got[0].data() + r, ch > 1 ? got[1].data() + r : nullptr};
            const int n = p.Read(pl, static_cast<int>(std::min<int64_t>(2048, want - r)));
            if (n <= 0) break;
            r += n;
        }
        const double readUs = Us(t0);
        long long mism = 0; double maxd = 0; long long first = -1;
        for (int c = 0; c < ch; ++c)
            for (int64_t i = 0; i < r; ++i) {
                const float a = got[c][static_cast<size_t>(i)], b = ref[c][static_cast<size_t>(target + i)];
                if (std::memcmp(&a, &b, 4) != 0) { ++mism; maxd = std::max(maxd, static_cast<double>(std::fabs(a - b))); if (first < 0) first = i; }
            }
        if (mism != 0 || r != want) ++g_bad;
        std::printf("  target=%lld (%.3f) open2_us=%.0f seek_us=%.0f read_us=%.0f frames=%lld mismatches=%lld first_mismatch=%lld max_abs_diff=%.3g\n",
                    static_cast<long long>(target), f, open2, seekUs, readUs, static_cast<long long>(r), mism, first, maxd);
    }
}
int main(int argc, char** argv) {
    for (int a = 1; a < argc; ++a) {
        int rc = 0;
        std::vector<std::pair<std::string, std::vector<uint8_t>>> items;
        const auto b = una::UnityBundle::Open(una::OpenFileSource(argv[a], 0, 0), rc);
        if (b) {
            for (size_t i = 0; i < b->Clips().size(); ++i) {
                std::vector<uint8_t> bank;
                if (b->ReadClip(static_cast<int>(i), bank) != 0) continue;
                if (una::IsFsb5(bank.data(), bank.size())) {
                    std::vector<uint8_t> standard;
                    const int r = una::ConvertFsb5(bank.data(), bank.size(), standard);
                    if (r < 0) continue;
                    if (r > 0) bank.swap(standard);
                }
                items.emplace_back(b->Clips()[i].name, std::move(bank));
            }
        } else {
            FILE* f = std::fopen(argv[a], "rb");
            if (!f) continue;
            std::vector<uint8_t> d; uint8_t buf[65536]; size_t n;
            while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) d.insert(d.end(), buf, buf + n);
            std::fclose(f);
            const char* base = std::strrchr(argv[a], '/');
            items.emplace_back(base ? base + 1 : argv[a], std::move(d));
        }
        const char* base = std::strrchr(argv[a], '/');
        std::printf("# input=%s clips=%zu\n", base ? base + 1 : argv[a], items.size());
        for (auto& it : items) {
            Probe(it.first.c_str(), it.second, 0);
            una::DecodePipeline q;
            if (q.Open(it.second.data(), it.second.size(), 0) == 0) Probe(it.first.c_str(), it.second, q.SourceRate() == 48000 ? 44100 : 48000);
        }
    }
    std::printf("seek_exact=%s places=%lld not_identical=%lld\n", g_bad == 0 ? "pass" : "FAIL", g_places, g_bad);
    return g_bad == 0 ? 0 : 1;
}
