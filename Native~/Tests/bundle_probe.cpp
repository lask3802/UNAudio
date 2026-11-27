// Developer tool for the Unity bundle / FSB5 path.
//
//   una_bundle_probe list <bundle>                  AudioClips of an AssetBundle
//   una_bundle_probe extract <bundle> <dir> <prefix> write every clip's FSB5 bank to <dir>/<prefix>__<name>.fsb
//   una_bundle_probe fsb <file.fsb> [out.f32]       decode one FSB5 bank (interleaved float32)

#include "Bundle/UnityBundle.h"
#include "Decode/Fsb.h"
#include "Decode/SourceDecoder.h"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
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
        std::printf("%zu\t%s\t%s\tformat=%d\tload=%d\t%dHz\tch=%d\t%.4fs\tbytes=%llu\tavailable=%d\n", i,
                    c.name.c_str(), c.path.c_str(), c.compressionFormat, c.loadType, c.frequency, c.channels,
                    static_cast<double>(c.lengthSeconds), static_cast<unsigned long long>(c.size), c.node >= 0 ? 1 : 0);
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

} // namespace

int main(int argc, char** argv) {
    if (argc >= 2 && std::strcmp(argv[1], "fsb") == 0) return CmdFsb(argc, argv);
    if (argc >= 2 && std::strcmp(argv[1], "list") == 0) return CmdList(argc, argv);
    if (argc >= 2 && std::strcmp(argv[1], "extract") == 0) return CmdExtract(argc, argv);
    std::fprintf(stderr, "usage: una_bundle_probe list <bundle> | extract <bundle> <dir> <prefix> | fsb <file.fsb> [out.f32]\n");
    return 2;
}
