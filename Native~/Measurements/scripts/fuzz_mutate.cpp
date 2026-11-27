// Mutation fuzzer for the UNAudio bundle reader and FSB5 decoders (GCC + ASan/UBSan, no
// libFuzzer; not coverage-guided). Written for the review of this code and kept so its runs
// can be repeated.
//
//   cmake -S Native~ -B build-asan -DCMAKE_BUILD_TYPE=RelWithDebInfo -DUNAUDIO_BUILD_TESTS=ON \
//         -DCMAKE_CXX_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined"
//   cmake --build build-asan
//   g++ -std=gnu++17 -O2 -g -DNDEBUG -fsanitize=address,undefined -fno-omit-frame-pointer \
//       -fno-sanitize-recover=undefined -INative~/Source -INative~/Include \
//       Native~/Measurements/scripts/fuzz_mutate.cpp build-asan/libunaudio_core.a -lasound -ldl -lpthread -o fuzz
//   ./fuzz bundle <seconds> <out dir> <seed bundles...>      Open, then read and decode up to 64 clips
//   ./fuzz fsb    <seconds> <out dir> <seed .fsb banks...>   decode, seek to the middle, convert,
//                                                            then 12 random seeks with fresh decoders
//
// Each input gets 10 seconds (the process exits 77 and leaves timeout.bin); a sanitizer report
// leaves crash.bin. Prints the number of inputs tried and the slowest one.
#include "Bundle/UnityBundle.h"
#include "Decode/DecodePipeline.h"
#include "Decode/Fsb.h"
#include "Core/Compression.h"
#include "unaudio.h"
#include <sanitizer/common_interface_defs.h>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include <unistd.h>

static std::vector<uint8_t> g_cur;
static std::string g_dir;
static void Dump(const char* tag) {
    std::string p = g_dir + "/" + tag + ".bin";
    FILE* f = std::fopen(p.c_str(), "wb");
    if (f) { std::fwrite(g_cur.data(), 1, g_cur.size(), f); std::fclose(f); }
}
static void OnDeath() { Dump("crash"); }
static void OnAlarm(int) { Dump("timeout"); const char m[] = "TIMEOUT\n"; write(2, m, sizeof m - 1); _exit(77); }

static std::vector<uint8_t> ReadFile(const char* p) {
    std::vector<uint8_t> v; FILE* f = std::fopen(p, "rb"); if (!f) return v;
    std::fseek(f, 0, SEEK_END); long n = std::ftell(f); std::fseek(f, 0, SEEK_SET);
    v.resize(size_t(n)); if (n > 0 && std::fread(v.data(), 1, v.size(), f) != v.size()) v.clear(); std::fclose(f); return v;
}
static uint64_t s = 88172645463325252ull;
static uint64_t R() { s ^= s << 13; s ^= s >> 7; s ^= s << 17; return s; }

static void Decode(const uint8_t* d, size_t n) {
    una::DecodePipeline p;
    if (p.Open(d, n, 0) != UNA_OK) return;
    float a[una::DecodePipeline::kChunk], b[una::DecodePipeline::kChunk];
    float* pl[2] = {a, b};
    int64_t got = 0;
    for (int i = 0; i < 64; ++i) { int k = p.Read(pl, una::DecodePipeline::kChunk); if (k <= 0) break; got += k; }
    p.Seek(p.TotalFrames() / 2);
    p.Read(pl, 256);
    std::vector<uint8_t> conv; una::ConvertFsb5(d, n, conv);
    const int64_t total = p.TotalFrames();
    for (int i = 0; i < 12 && total > 0; ++i) {
        una::DecodePipeline q;
        if (q.Open(d, n, 0) != UNA_OK) break;
        q.Seek(int64_t(R() % uint64_t(total + 1)));
        for (int k = 0; k < 3; ++k) if (q.Read(pl, una::DecodePipeline::kChunk) <= 0) break;
        q.Seek(int64_t(R() % uint64_t(total + 1)));
        q.Read(pl, una::DecodePipeline::kChunk);
    }
}
static void Bundle(const std::vector<uint8_t>& in) {
    int rc = 0;
    auto b = una::UnityBundle::Open(una::OpenMemorySource(in.data(), in.size(), false), rc);
    if (!b) return;
    for (size_t i = 0; i < b->Clips().size() && i < 64; ++i) {
        b->Find(b->Clips()[i].name.c_str());
        std::vector<uint8_t> bank;
        if (b->ReadClip(int(i), bank) == UNA_OK) Decode(bank.data(), bank.size());
    }
}

static void Mutate(std::vector<uint8_t>& v, size_t hot) {
    int n = 1 + int(R() % 8);
    static const uint32_t interesting[] = {0, 1, 0x7F, 0x80, 0xFF, 0x7FFF, 0x8000, 0xFFFF, 0x7FFFFFFF, 0x80000000u, 0xFFFFFFFFu, 4096, 65536, 22, 83, 142};
    for (int k = 0; k < n && !v.empty(); ++k) {
        size_t span = (R() % 3 == 0 || hot == 0) ? v.size() : std::min(hot, v.size());
        size_t at = R() % span;
        switch (R() % 7) {
            case 0: v[at] ^= uint8_t(1u << (R() % 8)); break;
            case 1: v[at] = uint8_t(R()); break;
            case 2: { uint32_t x = interesting[R() % 16]; bool be = R() & 1; for (int i = 0; i < 4 && at + i < v.size(); ++i) v[at + i] = uint8_t(be ? x >> (24 - 8 * i) : x >> (8 * i)); break; }
            case 3: v.resize(at + 1); break;
            case 4: { size_t len = 1 + R() % 64, from = R() % v.size(); for (size_t i = 0; i < len && at + i < v.size() && from + i < v.size(); ++i) v[at + i] = v[from + i]; break; }
            case 5: { v.insert(v.begin() + std::ptrdiff_t(at), size_t(1 + R() % 16), uint8_t(R())); break; }
            case 6: { size_t len = std::min<size_t>(1 + R() % 16, v.size() - at); v.erase(v.begin() + std::ptrdiff_t(at), v.begin() + std::ptrdiff_t(at + len)); break; }
        }
    }
}

int main(int argc, char** argv) {
    if (argc < 5) { std::fprintf(stderr, "fuzz <bundle|fsb> <seconds> <outdir> <seed>...\n"); return 2; }
    const bool fsb = std::strcmp(argv[1], "fsb") == 0;
    const double secs = std::atof(argv[2]);
    g_dir = argv[3];
    s ^= uint64_t(getpid()) * 0x9E3779B97F4A7C15ull;
    __sanitizer_set_death_callback(OnDeath);
    std::signal(SIGALRM, OnAlarm);
    std::vector<std::vector<uint8_t>> seeds;
    for (int i = 4; i < argc; ++i) { auto v = ReadFile(argv[i]); if (!v.empty()) seeds.push_back(std::move(v)); }
    if (seeds.empty()) return 2;
    auto t0 = std::chrono::steady_clock::now();
    uint64_t iters = 0; double worst = 0;
    while (std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() < secs) {
        g_cur = seeds[R() % seeds.size()];
        Mutate(g_cur, fsb ? 256 : 4096);
        alarm(10);
        auto a = std::chrono::steady_clock::now();
        if (fsb) Decode(g_cur.data(), g_cur.size()); else Bundle(g_cur);
        double dt = std::chrono::duration<double>(std::chrono::steady_clock::now() - a).count();
        alarm(0);
        if (dt > worst) { worst = dt; if (dt > 1.0) Dump("slow"); }
        ++iters;
    }
    std::printf("mode=%s iters=%llu worst_ms=%.1f\n", argv[1], (unsigned long long)iters, worst * 1000);
    return 0;
}
