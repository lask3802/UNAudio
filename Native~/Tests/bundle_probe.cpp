// Developer tool for the Unity bundle / FSB5 path.
//
//   una_bundle_probe list <bundle>                  AudioClips of an AssetBundle
//   una_bundle_probe extract <bundle> <dir> <prefix> write every clip's FSB5 bank to <dir>/<prefix>__<name>.fsb
//   una_bundle_probe fsb <file.fsb> [out.f32]       decode one FSB5 bank (interleaved float32)
//   una_bundle_probe file <audio file> [out.f32|-] [software|platform] [repeat]   decode an .mp3/.ogg/.wav/.flac
//   una_bundle_probe engine <bundle> <clip> <decode16|decode32|stream|auto> [software|platform] [repeat]
//       (auto: UNA_LOAD_AUTO with 16-bit PCM; `became` is what the engine chose)
//                                                   the whole path through the C API on the Null device:
//                                                   open bundle, load, ready, first mixed frame, loaded, memory
//   una_bundle_probe decode <bundle> <clip> [out.f32] [software|platform] [repeat]
//                                                   read + convert + decode one clip, with timings
//   una_bundle_probe cost <bundle>                  what the file costs: time of Open and of reading every
//                                                   clip, the unpack budget and how much of it Open used
//   una_bundle_probe sweep <bundle>...              open, read and decode every clip of every file; one
//                                                   line per file, no clip names

#include "BinderPool.h"
#include "Bundle/UnityBundle.h"
#include "Decode/Fsb.h"
#include "Decode/SourceDecoder.h"
#include "unaudio.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

namespace {

bool ReadFile(const std::string& path, std::vector<uint8_t>& out) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    std::fseek(f, 0, SEEK_END);
    const long n = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    out.resize(n > 0 ? static_cast<size_t>(n) : 0);
    const bool ok = out.empty() || std::fread(out.data(), 1, out.size(), f) == out.size();
    std::fclose(f);
    return ok;
}

double NowMs() {
    using namespace std::chrono;
    return duration<double, std::milli>(steady_clock::now().time_since_epoch()).count();
}

// Decodes everything a decoder has; returns frames, optionally interleaved samples.
int64_t DecodeAll(una::SourceDecoder& dec, std::vector<float>* interleaved) {
    const una::SourceFormat fmt = dec.Format();
    constexpr int kChunk = 4096;
    std::vector<std::vector<float>> planar(static_cast<size_t>(fmt.channels), std::vector<float>(kChunk));
    std::vector<float*> ptr;
    for (auto& p : planar) ptr.push_back(p.data());
    int64_t total = 0;
    for (;;) {
        const int n = dec.Read(ptr.data(), kChunk);
        if (n <= 0) break;
        if (interleaved)
            for (int i = 0; i < n; ++i)
                for (int c = 0; c < fmt.channels; ++c) interleaved->push_back(planar[static_cast<size_t>(c)][static_cast<size_t>(i)]);
        total += n;
    }
    return total;
}

int CmdFsb(int argc, char** argv) {
    if (argc < 3) return 2;
    std::vector<uint8_t> bytes;
    if (!ReadFile(argv[2], bytes)) { std::fprintf(stderr, "cannot read %s\n", argv[2]); return 1; }
    una::FsbInfo info;
    if (!una::ParseFsb5(bytes.data(), bytes.size(), info)) { std::fprintf(stderr, "not FSB5\n"); return 1; }
    const double t0 = NowMs();
    auto dec = una::CreateSourceDecoder(bytes.data(), bytes.size());
    if (!dec) { std::fprintf(stderr, "open failed (codec %d)\n", info.codec); return 1; }
    const double t1 = NowMs();
    std::vector<float> pcm;
    const int64_t frames = DecodeAll(*dec, &pcm);
    const double t2 = NowMs();
    const una::SourceFormat fmt = dec->Format();
    std::printf("codec=%d rate=%d ch=%d fsb_frames=%lld fmt_frames=%lld decoded=%lld open_ms=%.3f decode_ms=%.3f\n",
                info.codec, fmt.sampleRate, fmt.channels, static_cast<long long>(info.frames),
                static_cast<long long>(fmt.totalFrames), static_cast<long long>(frames), t1 - t0, t2 - t1);
    if (argc >= 4) {
        FILE* f = std::fopen(argv[3], "wb");
        if (!f) return 1;
        std::fwrite(pcm.data(), sizeof(float), pcm.size(), f);
        std::fclose(f);
    }
    return 0;
}

std::shared_ptr<una::UnityBundle> OpenBundle(const char* path) {
    int error = 0;
    const double t0 = NowMs();
    auto b = una::UnityBundle::Open(una::OpenFileSource(path, 0, 0), error);
    if (!b) std::fprintf(stderr, "cannot open bundle %s (una_result %d)\n", path, error);
    else std::fprintf(stderr, "opened %s in %.3f ms, %zu clips\n", path, NowMs() - t0, b->Clips().size());
    return b;
}

int CmdList(int argc, char** argv) {
    if (argc < 3) return 2;
    const auto b = OpenBundle(argv[2]);
    if (!b) return 1;
    for (size_t i = 0; i < b->Clips().size(); ++i) {
        const una::BundleClip& c = b->Clips()[i];
        std::printf("%zu\t%s\t%s\tformat=%d\tload=%d\t%dHz\tch=%d\t%.4fs\tbytes=%llu\tavailable=%d\tresource=%s\n", i,
                    c.name.c_str(), c.path.c_str(), c.compressionFormat, c.loadType, c.frequency, c.channels,
                    static_cast<double>(c.lengthSeconds), static_cast<unsigned long long>(c.size), c.node >= 0 ? 1 : 0,
                    c.resource.c_str());
    }
    return 0;
}

// Peak resident set size in KiB (Linux and Android), 0 elsewhere.
long PeakRssKb() {
    long peak = 0;
    if (FILE* f = std::fopen("/proc/self/status", "r")) {
        char line[256];
        while (std::fgets(line, sizeof line, f))
            if (std::sscanf(line, "VmHWM: %ld", &peak) == 1) break;
        std::fclose(f);
    }
    return peak;
}

long long FileBytes(const char* path) {
    long long n = -1;
    if (FILE* f = std::fopen(path, "rb")) {
        if (std::fseek(f, 0, SEEK_END) == 0) n = static_cast<long long>(std::ftell(f));
        std::fclose(f);
    }
    return n;
}

int64_t DecodeAll(una::SourceDecoder& dec, std::vector<float>* keep);

int CmdCost(int argc, char** argv) {
    if (argc < 3) return 2;
    int rc = 0;
    const double t0 = NowMs();
    const auto b = una::UnityBundle::Open(una::OpenFileSource(argv[2], 0, 0), rc);
    const double openMs = NowMs() - t0;
    size_t ok = 0, maxBytes = 0;
    double readMs = 0.0, maxReadMs = 0.0;
    if (b) {
        for (size_t i = 0; i < b->Clips().size(); ++i) {
            std::vector<uint8_t> bank;
            const double t1 = NowMs();
            const int r = b->ReadClip(static_cast<int>(i), bank);
            const double ms = NowMs() - t1;
            readMs += ms;
            maxReadMs = std::max(maxReadMs, ms);
            maxBytes = std::max(maxBytes, bank.size());
            if (r == 0) ++ok;
        }
    }
    std::printf("file=%s file_bytes=%lld open_rc=%d open_ms=%.1f budget_bytes=%llu open_cost_bytes=%llu clips=%zu read_ok=%zu "
                "read_total_ms=%.1f read_max_ms=%.1f max_bank_bytes=%zu peak_rss_kb=%ld\n",
                argv[2], FileBytes(argv[2]), rc, openMs, static_cast<unsigned long long>(b ? b->UnpackBudget() : 0),
                static_cast<unsigned long long>(b ? b->OpenCost() : 0), b ? b->Clips().size() : 0, ok, readMs, maxReadMs,
                maxBytes, PeakRssKb());
    return 0;
}

int CmdSweep(int argc, char** argv) {
    for (int a = 2; a < argc; ++a) {
        int rc = 0;
        const auto b = una::UnityBundle::Open(una::OpenFileSource(argv[a], 0, 0), rc);
        if (!b) {
            // Tell "not an archive at all" from "an archive that was refused".
            char magic[8] = {0};
            if (FILE* f = std::fopen(argv[a], "rb")) {
                if (std::fread(magic, 1, 7, f) != 7) magic[0] = 0;
                std::fclose(f);
            }
            std::printf("%s\topen=%d\tfile_bytes=%lld\tunityfs=%d\n", argv[a], rc, FileBytes(argv[a]),
                        std::strcmp(magic, "UnityFS") == 0 ? 1 : 0);
            continue;
        }
        size_t readOk = 0, decoded = 0, lengthOk = 0, outside = 0, cab = 0;
        size_t codec[4] = {0, 0, 0, 0};  // vorbis, pcm, adpcm, mpeg
        for (size_t i = 0; i < b->Clips().size(); ++i) {
            const una::BundleClip& c = b->Clips()[i];
            if (c.resource.find("/CAB-") != std::string::npos) ++cab;
            if (c.node < 0) { ++outside; continue; }
            std::vector<uint8_t> bank;
            if (b->ReadClip(static_cast<int>(i), bank) != 0) continue;
            ++readOk;
            una::FsbInfo info;
            if (una::ParseFsb5(bank.data(), bank.size(), info))
                ++codec[info.codec == 15 ? 0 : info.codec == 2 ? 1 : info.codec == 7 ? 2 : 3];
            auto dec = una::CreateSourceDecoder(bank.data(), bank.size(), 0, una::DecoderChoice::Software);
            if (!dec) continue;
            const int64_t frames = DecodeAll(*dec, nullptr);
            if (frames != dec->Format().totalFrames) continue;
            ++decoded;
            // AudioClip.length times the rate is the frame count Unity reports.
            const double expect = static_cast<double>(c.lengthSeconds) * c.frequency;
            if (std::abs(static_cast<double>(frames) - expect) <= 1.0) ++lengthOk;
        }
        std::printf("%s\topen=0\tfile_bytes=%lld\tbudget=%llu\topen_cost=%llu\tclips=%zu\toutside=%zu\tread_ok=%zu\t"
                    "decoded=%zu\tlength_ok=%zu\tcab_named=%zu\tvorbis=%zu\tpcm=%zu\tadpcm=%zu\tmpeg=%zu\n",
                    argv[a], FileBytes(argv[a]), static_cast<unsigned long long>(b->UnpackBudget()),
                    static_cast<unsigned long long>(b->OpenCost()), b->Clips().size(), outside, readOk, decoded, lengthOk, cab,
                    codec[0], codec[1], codec[2], codec[3]);
    }
    return 0;
}

int CmdExtract(int argc, char** argv) {
    if (argc < 5) return 2;
    const auto b = OpenBundle(argv[2]);
    if (!b) return 1;
    for (size_t i = 0; i < b->Clips().size(); ++i) {
        std::vector<uint8_t> bank;
        const int rc = b->ReadClip(static_cast<int>(i), bank);
        if (rc != 0) { std::fprintf(stderr, "read %s failed: %d\n", b->Clips()[i].name.c_str(), rc); return 1; }
        const std::string out = std::string(argv[3]) + "/" + argv[4] + "__" + b->Clips()[i].name + ".fsb";
        FILE* f = std::fopen(out.c_str(), "wb");
        if (!f) return 1;
        std::fwrite(bank.data(), 1, bank.size(), f);
        std::fclose(f);
    }
    return 0;
}

int CmdFile(int argc, char** argv) {
    if (argc < 3) return 2;
    std::vector<uint8_t> bytes;
    if (!ReadFile(argv[2], bytes)) { std::fprintf(stderr, "cannot read %s\n", argv[2]); return 1; }
    const char* outPath = argc >= 4 && std::strcmp(argv[3], "-") != 0 ? argv[3] : nullptr;
    const bool platform = argc >= 5 && std::strcmp(argv[4], "platform") == 0;
    const int repeat = argc >= 6 ? std::atoi(argv[5]) : 1;
    double openMs = 1e30, decodeMs = 1e30;
    una::SourceFormat fmt{};
    int64_t frames = 0;
    for (int r = 0; r < repeat; ++r) {
        const double t0 = NowMs();
        auto dec = una::CreateSourceDecoder(bytes.data(), bytes.size(), 0,
                                            platform ? una::DecoderChoice::PlatformFirst : una::DecoderChoice::Software);
        if (!dec) { std::fprintf(stderr, "open failed\n"); return 1; }
        const double t1 = NowMs();
        std::vector<float> pcm;
        frames = DecodeAll(*dec, r == 0 && outPath ? &pcm : nullptr);
        const double t2 = NowMs();
        fmt = dec->Format();
        openMs = std::min(openMs, t1 - t0);
        decodeMs = std::min(decodeMs, t2 - t1);
        if (r == 0 && outPath) {
            FILE* f = std::fopen(outPath, "wb");
            if (!f) return 1;
            std::fwrite(pcm.data(), sizeof(float), pcm.size(), f);
            std::fclose(f);
        }
    }
    const double seconds = static_cast<double>(frames) / fmt.sampleRate;
    std::printf("file=%s decoder=%s rate=%d ch=%d frames=%lld seconds=%.3f open_ms=%.3f decode_ms=%.3f realtime_x=%.1f\n", argv[2],
                platform ? "platform-first" : "built-in", fmt.sampleRate, fmt.channels, static_cast<long long>(frames), seconds,
                openMs, decodeMs, seconds * 1000.0 / decodeMs);
    return 0;
}

// Resident set size in KiB (Linux and Android), 0 elsewhere.
long RssKb() {
    long pages = 0, resident = 0;
    if (FILE* f = std::fopen("/proc/self/statm", "r")) {
        if (std::fscanf(f, "%ld %ld", &pages, &resident) != 2) resident = 0;
        std::fclose(f);
    }
    return resident * 4;
}

double Median(std::vector<double> v) {
    if (v.empty()) return 0.0;
    std::sort(v.begin(), v.end());
    return v[v.size() / 2];
}

int CmdEngine(int argc, char** argv) {
    if (argc < 5) return 2;
    const char* path = argv[2];
    const char* clipName = argv[3];
    const std::string mode = argv[4];
    const bool platform = argc >= 6 && std::strcmp(argv[5], "platform") == 0;
    const int repeat = argc >= 7 ? std::atoi(argv[6]) : 5;
    std::vector<double> openMs, readyMs, firstMixMs, loadedMs;
    long long clipBytes = 0, peakBytes = 0, starved = 0, frames = 0;
    int storedRate = 0, channels = 0, became = -1;
    long rssBefore = 0, rssPeak = 0, rssAfter = 0;
    for (int r = 0; r < repeat; ++r) {
        una_config cfg{};
        cfg.struct_size = sizeof(cfg);
        cfg.device_type = UNA_DEVICE_NULL;  // real-time paced, no sound
        cfg.sample_rate = 48000;
        cfg.buffer_frames = 256;
        cfg.decoder = platform ? UNA_DECODER_PLATFORM : UNA_DECODER_SOFTWARE;
        if (una_init(&cfg) != UNA_OK) { std::fprintf(stderr, "init failed\n"); return 1; }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));  // let the device thread settle
        rssBefore = RssKb();
        const double t0 = NowMs();
        una_bundle bundle = 0;
        if (una_bundle_open_file(path, 0, 0, &bundle) != UNA_OK) { std::fprintf(stderr, "open failed\n"); return 1; }
        const double tOpen = NowMs();
        una_clip_params p{};
        p.struct_size = sizeof(p);
        p.mode = mode == "stream" ? UNA_LOAD_STREAM : mode == "auto" ? UNA_LOAD_AUTO : UNA_LOAD_DECODE;
        p.sample_format = mode == "decode32" ? UNA_SAMPLE_FLOAT32 : UNA_SAMPLE_INT16;
        una_clip clip = 0;
        const int index = una_bundle_find_clip(bundle, clipName);
        if (index < 0 || una_clip_load_bundle(bundle, index, &p, &clip) != UNA_OK) { std::fprintf(stderr, "load failed\n"); return 1; }
        double tReady = 0, tFirst = 0, tLoaded = 0;
        una_voice voice = 0;
        long long peak = 0;
        long rss = rssBefore;
        while (NowMs() - t0 < 60000.0 && (tLoaded == 0 || tFirst == 0)) {
            una_update();
            una_clip_info info{};
            una_clip_get_info(clip, &info);
            const double now = NowMs();
            if (info.state == UNA_CLIP_FAILED) { std::fprintf(stderr, "clip failed: %d\n", info.error); return 1; }
            if (tReady == 0 && info.state >= UNA_CLIP_READY) {
                tReady = now;
                una_play_params play{};
                play.struct_size = sizeof(play);
                play.volume = 1.0f;
                play.pitch = 1.0f;
                una_voice_play(clip, &play, &voice);  // as soon as it can be played
            }
            if (tLoaded == 0 && info.state == UNA_CLIP_LOADED) {
                tLoaded = now;
                clipBytes = info.memory_bytes;
                frames = info.total_frames;
                storedRate = info.stored_rate;
                channels = info.channels;
                became = info.mode;
            }
            una_event events[32];
            const int n = una_poll_events(events, 32);
            for (int i = 0; i < n; ++i)
                if (events[i].type == UNA_EVENT_VOICE_STARTED && tFirst == 0) tFirst = now;
            una_stats stats{};
            una_get_stats(&stats);
            peak = std::max<long long>(peak, stats.clip_memory_bytes);
            rss = std::max(rss, RssKb());
            std::this_thread::sleep_for(std::chrono::microseconds(50));
        }
        if (became == UNA_LOAD_STREAM) std::this_thread::sleep_for(std::chrono::milliseconds(500));  // let it play
        una_stats stats{};
        una_get_stats(&stats);
        starved += stats.starved_frames;
        peakBytes = std::max(peakBytes, peak);
        rssPeak = rss;
        rssAfter = RssKb();
        openMs.push_back(tOpen - t0);
        readyMs.push_back(tReady - t0);
        firstMixMs.push_back(tFirst - t0);
        loadedMs.push_back(tLoaded - t0);
        una_clip_release(clip);
        una_bundle_close(bundle);
        una_shutdown();
    }
    std::printf("clip=%s mode=%s became=%s decoder=%s runs=%d open_ms=%.3f ready_ms=%.3f first_mix_ms=%.3f loaded_ms=%.3f "
                "frames=%lld rate=%d ch=%d clip_bytes=%lld peak_clip_bytes=%lld starved=%lld rss_kb_before=%ld rss_kb_peak=%ld rss_kb_after=%ld\n",
                clipName, mode.c_str(), became == UNA_LOAD_STREAM ? "stream" : became == UNA_LOAD_DECODE ? "decode" : "?",
                platform ? "platform" : "software", repeat, Median(openMs), Median(readyMs),
                Median(firstMixMs), Median(loadedMs), frames, storedRate, channels, clipBytes, peakBytes, starved, rssBefore,
                rssPeak, rssAfter);
    return 0;
}

// One clip, the way the engine's load worker does it: read the bank out of the archive,
// rewrite it to a standard stream if it needs one, decode everything.
int CmdDecode(int argc, char** argv) {
    if (argc < 4) return 2;
    const auto b = OpenBundle(argv[2]);
    if (!b) return 1;
    const int index = b->Find(argv[3]);
    if (index < 0) { std::fprintf(stderr, "no clip %s\n", argv[3]); return 1; }
    const char* outPath = argc >= 5 && std::strcmp(argv[4], "-") != 0 ? argv[4] : nullptr;
    const bool platform = argc >= 6 && std::strcmp(argv[5], "platform") == 0;
    const int repeat = argc >= 7 ? std::atoi(argv[6]) : 1;
    const una::DecoderChoice choice = platform ? una::DecoderChoice::PlatformFirst : una::DecoderChoice::Software;

    double readMs = 1e30, convertMs = 1e30, openMs = 1e30, decodeMs = 1e30;
    std::vector<float> pcm;
    una::SourceFormat fmt{};
    int64_t frames = 0;
    size_t bankBytes = 0, streamBytes = 0;
    const char* decoderName = "built-in";
    for (int r = 0; r < repeat; ++r) {
        std::vector<uint8_t> bank, standard;
        double t0 = NowMs();
        if (b->ReadClip(index, bank) != 0) { std::fprintf(stderr, "read failed\n"); return 1; }
        double t1 = NowMs();
        const int rc = una::ConvertFsb5(bank.data(), bank.size(), standard);
        if (rc < 0) { std::fprintf(stderr, "convert failed %d\n", rc); return 1; }
        const std::vector<uint8_t>& stream = rc > 0 ? standard : bank;
        double t2 = NowMs();
        auto dec = una::CreateSourceDecoder(stream.data(), stream.size(), 0, choice);
        if (!dec) { std::fprintf(stderr, "open failed\n"); return 1; }
        double t3 = NowMs();
        pcm.clear();
        frames = DecodeAll(*dec, r == 0 && outPath ? &pcm : nullptr);
        double t4 = NowMs();
        fmt = dec->Format();
        bankBytes = bank.size();
        streamBytes = stream.size();
        if (platform && una::PlatformDecoderName(una::DetectSourceKind(stream.data(), stream.size())) &&
            una::CreatePlatformDecoder(stream.data(), stream.size()))
            decoderName = una::PlatformDecoderName(una::DetectSourceKind(stream.data(), stream.size()));
        readMs = std::min(readMs, t1 - t0);
        convertMs = std::min(convertMs, t2 - t1);
        openMs = std::min(openMs, t3 - t2);
        decodeMs = std::min(decodeMs, t4 - t3);
        if (r == 0 && outPath) {
            FILE* f = std::fopen(outPath, "wb");
            if (!f) return 1;
            std::fwrite(pcm.data(), sizeof(float), pcm.size(), f);
            std::fclose(f);
        }
    }
    const double seconds = static_cast<double>(frames) / fmt.sampleRate;
    std::printf("clip=%s decoder=%s rate=%d ch=%d frames=%lld seconds=%.3f bank_bytes=%zu stream_bytes=%zu "
                "read_ms=%.3f convert_ms=%.3f open_ms=%.3f decode_ms=%.3f realtime_x=%.1f\n",
                argv[3], decoderName, fmt.sampleRate, fmt.channels, static_cast<long long>(frames), seconds, bankBytes,
                streamBytes, readMs, convertMs, openMs, decodeMs, seconds * 1000.0 / decodeMs);
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    test::StartBinderThreadPool();  // the platform decoder needs it on Android; see BinderPool.h
    if (argc >= 2 && std::strcmp(argv[1], "engine") == 0) return CmdEngine(argc, argv);
    if (argc >= 2 && std::strcmp(argv[1], "decode") == 0) return CmdDecode(argc, argv);
    if (argc >= 2 && std::strcmp(argv[1], "file") == 0) return CmdFile(argc, argv);
    if (argc >= 2 && std::strcmp(argv[1], "fsb") == 0) return CmdFsb(argc, argv);
    if (argc >= 2 && std::strcmp(argv[1], "list") == 0) return CmdList(argc, argv);
    if (argc >= 2 && std::strcmp(argv[1], "extract") == 0) return CmdExtract(argc, argv);
    if (argc >= 2 && std::strcmp(argv[1], "cost") == 0) return CmdCost(argc, argv);
    if (argc >= 2 && std::strcmp(argv[1], "sweep") == 0) return CmdSweep(argc, argv);
    std::fprintf(stderr, "usage: una_bundle_probe list <bundle> | extract <bundle> <dir> <prefix> | fsb <file.fsb> [out.f32] |\n"
                         "       decode <bundle> <clip> [out.f32|-] [software|platform] [repeat] | file <audio file> [out.f32|-] [software|platform] [repeat] |\n"
                         "       engine <bundle> <clip> <decode16|decode32|stream|auto> [software|platform] [repeat] |\n"
                         "       cost <bundle> | sweep <bundle>...\n");
    return 2;
}
