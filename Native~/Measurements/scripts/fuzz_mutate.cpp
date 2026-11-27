// Mutation fuzzer for the UNAudio bundle reader and FSB5 decoders (GCC + ASan/UBSan, no
// libFuzzer; not coverage-guided). Written for the review of this code and kept so its runs
// can be repeated.
//
//   cmake -S Native~ -B build-asan -DCMAKE_BUILD_TYPE=RelWithDebInfo -DUNAUDIO_BUILD_TESTS=ON \
//         -DCMAKE_CXX_FLAGS="-fsanitize=address,undefined,float-cast-overflow -fno-omit-frame-pointer -fno-sanitize-recover=undefined,float-cast-overflow"
//   cmake --build build-asan
//   g++ -std=gnu++17 -O2 -g -DNDEBUG -fsanitize=address,undefined,float-cast-overflow -fno-omit-frame-pointer \
//       -fno-sanitize-recover=undefined,float-cast-overflow -INative~/Source -INative~/Include \
//       Native~/Measurements/scripts/fuzz_mutate.cpp build-asan/libunaudio_core.a -lasound -ldl -lpthread -o fuzz
//   ./fuzz bundle <seconds> <out dir> <seed bundles...>      Open, then read and decode up to 64 clips
//   ./fuzz fsb    <seconds> <out dir> <seed .fsb banks...>   decode, seek to the middle, convert,
//                                                            then 12 random seeks with fresh decoders
//   ./fuzz ogg    <seconds> <out dir> <seed .ogg files...>   every mutation inside the Vorbis headers
//                                                            (the pages before the first one with
//                                                            a position); open, four reads, a seek
//   ./fuzz setup  <seconds> <out dir>                        no seeds: writes whole Ogg Vorbis
//                                                            streams field by field, with setup
//                                                            headers that are mostly well formed
//                                                            and take sizes from the edges of
//                                                            each field; open, four reads, a seek
//
// The setup mode exists because the others do not get far into a setup header: its fields are
// bit-packed one after another, so a flipped bit turns everything behind it into noise, and
// the faults found there by review each needed two or three fields set together.
//
// Each input gets 10 seconds (the process exits 77 and leaves timeout.bin); a sanitizer report
// or a crash leaves crash.bin (exit 78 without a sanitizer). Prints the number of inputs tried, the slowest one and how many took over
// 250 ms (the slowest of those is kept as slow.bin). Built without a sanitizer (the same command
// without the -fsanitize options, against a Release build) it also watches the peak memory of
// each input (the peak is started over before every one) and keeps an input that took it
// more than 256 MB (64 MB in the ogg and setup modes) above where the process started as
// big.bin; a sanitizer
// build prints peak_rss_mb=0. With UNA_FUZZ_LEAKS=1 a sanitizer build asks LeakSanitizer after
// every input and stops (exit 76, leak.bin) on the first leak (Linux only; several times
// slower). The ogg and setup modes also print how many inputs opened and how many of those
// gave audio; the seed printed repeats a run when given back as UNA_FUZZ_SEED.
#include "Bundle/UnityBundle.h"
#include "Decode/DecodePipeline.h"
#include "Decode/Fsb.h"
#include "Core/Compression.h"
#include "unaudio.h"
#if defined(__SANITIZE_ADDRESS__)
#  define UNA_FUZZ_ASAN 1
#elif defined(__has_feature)
#  if __has_feature(address_sanitizer)
#    define UNA_FUZZ_ASAN 1
#  endif
#endif
#if defined(UNA_FUZZ_ASAN)
#  include <sanitizer/common_interface_defs.h>
#  if defined(__linux__)
#    include <sanitizer/lsan_interface.h>
#  endif
#endif
#include <algorithm>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <fcntl.h>
#include <unistd.h>

static std::vector<uint8_t> g_cur;
static std::string g_dir;
// Called from signal handlers too: the path is put together with no allocation, and the file
// is written with open and write.
static void Dump(const char* tag) {
    char path[1024];
    size_t n = 0;
    for (const char* s : {g_dir.c_str(), "/", tag, ".bin"})
        for (; *s && n + 1 < sizeof path; ++s) path[n++] = *s;
    path[n] = 0;
    const int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return;
    for (size_t done = 0; done < g_cur.size();) {
        const ssize_t w = write(fd, g_cur.data() + done, g_cur.size() - done);
        if (w <= 0) break;
        done += size_t(w);
    }
    close(fd);
}
static void OnDeath() { Dump("crash"); }
static void OnAlarm(int) { Dump("timeout"); const char m[] = "TIMEOUT\n"; write(2, m, sizeof m - 1); _exit(77); }
static void OnCrash(int) { Dump("crash"); const char m[] = "CRASH\n"; write(2, m, sizeof m - 1); _exit(78); }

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
// For the header modes: the open is what is being tested, so little is decoded after it.
static uint64_t g_opened = 0, g_decoded = 0;
static void OpenAndReadALittle(const uint8_t* d, size_t n) {
    una::DecodePipeline p;
    if (p.Open(d, n, 0) != UNA_OK) return;
    ++g_opened;
    float a[una::DecodePipeline::kChunk], b[una::DecodePipeline::kChunk];
    float* pl[2] = {a, b};
    int64_t got = 0;
    for (int i = 0; i < 4; ++i) { const int k = p.Read(pl, una::DecodePipeline::kChunk); if (k <= 0) break; got += k; }
    if (got > 0) ++g_decoded;
    p.Seek(p.TotalFrames() / 2);
    p.Read(pl, 256);
    p.Seek(int64_t(R() % uint64_t(p.TotalFrames() + 1)));
    p.Read(pl, 256);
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

// Where the Vorbis headers of an Ogg file end: the first page that has a position.
static size_t OggHeaderEnd(const std::vector<uint8_t>& v) {
    size_t at = 0;
    while (at + 27 <= v.size() && std::memcmp(&v[at], "OggS", 4) == 0) {
        uint64_t granule = 0;
        std::memcpy(&granule, &v[at + 6], 8);
        if (granule != 0) return at;
        size_t body = 0;
        const size_t segments = v[at + 26];
        if (at + 27 + segments > v.size()) break;
        for (size_t i = 0; i < segments; ++i) body += v[at + 27 + i];
        at += 27 + segments + body;
    }
    return std::min(at, v.size());
}

// Header fields are bit-packed, so most of these change a bit or a byte in place.
static void MutateHeader(std::vector<uint8_t>& v, size_t hot) {
    if (hot < 2) return;
    static const uint32_t interesting[] = {0, 1, 2, 0x7F, 0x80, 0xFF, 0x7FFF, 0x8000, 0xFFFF, 0x10000, 0x7FFFFFFF, 0x80000000u, 0xFFFFFFFFu, 16385, 65535, 15, 16, 31};
    const int n = 1 + int(R() % 6);
    for (int k = 0; k < n; ++k) {
        const size_t at = R() % hot;
        switch (R() % 6) {
            case 0: v[at] ^= uint8_t(1u << (R() % 8)); break;
            case 1: v[at] = uint8_t(R()); break;
            case 2: { const uint32_t x = interesting[R() % 18]; const int w = 1 + int(R() % 4); for (int i = 0; i < w && at + i < hot; ++i) v[at + i] = uint8_t(x >> (8 * i)); break; }
            case 3: { const size_t len = 1 + R() % 32, from = R() % hot; for (size_t i = 0; i < len && at + i < hot && from + i < hot; ++i) v[at + i] = v[from + i]; break; }
            case 4: { const uint64_t bits = R(); const int w = 1 + int(R() % 3); for (int i = 0; i < w && at + i < hot; ++i) v[at + i] ^= uint8_t(bits >> (8 * i)); break; }
            case 5: v[at] = uint8_t(v[at] + int(R() % 5) - 2); break;
        }
    }
}

// ── setup mode: a generator of Ogg Vorbis streams ──────────────────────────────────────────
struct BitWriter {
    std::vector<uint8_t> bytes;
    size_t count = 0;
    void W(uint32_t value, int bits) {
        for (int i = 0; i < bits; ++i, ++count) {
            if (count % 8 == 0) bytes.push_back(0);
            if ((value >> i) & 1) bytes.back() |= uint8_t(1u << (count % 8));
        }
    }
};
static int ILog(uint32_t n) { int r = 0; while (n) { ++r; n >>= 1; } return r; }
// A stream is well formed except in a few places: g_wrongLeft fields of it get a value out
// of the blue, wherever Mostly() happens to say so, and g_edgy lets its codebooks take sizes
// from the edges of their fields. With every field free to be wrong, hardly a stream got past
// its first codebooks.
static int g_wrongLeft = 0;
static bool g_edgy = false;
static bool Mostly() {
    if (g_wrongLeft > 0 && R() % 24 == 0) { --g_wrongLeft; return false; }
    return true;
}
template <size_t N> static uint32_t Pick(const uint32_t (&a)[N]) { return a[R() % N]; }
// The largest r with r^dims <= entries (what a lookup of type 1 holds), 0 when it has none.
static uint32_t Lookup1(uint32_t entries, uint32_t dims) {
    if (!dims) return 0;
    uint32_t r = 0;
    for (;;) {
        uint64_t p = 1;
        uint32_t i = 0;
        for (; i < dims && p <= entries; ++i) p *= r + 1;
        if (p > entries) return r;
        ++r;
    }
}

static void GenCodebook(BitWriter& w) {
    static const uint32_t kDims[] = {1, 1, 2, 2, 3, 4, 8, 16, 24, 0, 255, 4095, 8191, 16384, 16385, 32768, 65535};
    static const uint32_t kEntries[] = {1, 2, 4, 8, 64, 256, 625, 1024, 4096, 6561, 65535, 65536, 65536, 65537, 1u << 20, (1u << 24) - 1};
    static const uint32_t kPlainDims[] = {1, 1, 1, 2, 2, 2, 3, 4, 4, 8};
    static const uint32_t kPlainEntries[] = {1, 2, 2, 3, 4, 4, 8, 9, 16, 16, 27, 64, 81, 256, 625};
    const bool edge = g_edgy && R() % 3 == 0;
    const uint32_t dims = edge ? (R() % 8 ? Pick(kDims) : uint32_t(R() % 65536)) : Pick(kPlainDims);
    const uint32_t entries = edge ? (R() % 8 ? Pick(kEntries) : uint32_t(R() % 300)) : Pick(kPlainEntries);
    w.W(0x564342, 24);
    w.W(dims, 16);
    w.W(entries, 24);
    // a length that makes a prefix code of that many entries, most of the time
    const uint32_t length = Mostly() ? uint32_t(std::max(1, ILog(entries ? entries - 1 : 0))) : uint32_t(1 + R() % 32);
    if (entries > 4096 || R() % 2) {
        w.W(1, 1);  // ordered
        w.W(length - 1, 5);
        uint32_t left = entries;
        for (int run = 0; left && run < 40; ++run) {
            const uint32_t n = Mostly() ? left : uint32_t(R() % (left + 1));
            w.W(n, ILog(left));
            left -= n;
        }
    } else {
        w.W(0, 1);
        const bool sparse = R() % 3 == 0;
        w.W(sparse, 1);
        for (uint32_t i = 0; i < entries; ++i) {
            if (sparse) {
                const bool used = R() % 4 != 0;
                w.W(used, 1);
                if (!used) continue;
            }
            w.W((Mostly() ? length : uint32_t(1 + R() % 32)) - 1, 5);
        }
    }
    static const uint32_t kLookup[] = {0, 0, 1, 1, 2, 2};
    const uint32_t lookup = Mostly() ? Pick(kLookup) : uint32_t(R() % 16);
    w.W(lookup, 4);
    if (lookup) {
        w.W(Mostly() ? 0x60200000u + uint32_t(R() % 0x200000) : uint32_t(R()), 32);  // a small float
        w.W(Mostly() ? 0x60200000u + uint32_t(R() % 0x200000) : uint32_t(R()), 32);
        const uint32_t valueBits = 1 + uint32_t(R() % 16);
        w.W(valueBits - 1, 4);
        w.W(uint32_t(R() & 1), 1);
        // as many values as the book holds (as far as the file can afford), so that what
        // follows the book is read from the right bit
        const uint64_t wanted = lookup == 1 ? Lookup1(entries, dims) : uint64_t(entries) * dims;
        const uint32_t values = Mostly() ? uint32_t(std::min<uint64_t>(wanted, 8192)) : uint32_t(R() % 4096);
        for (uint32_t i = 0; i < values; ++i) w.W(uint32_t(R()), int(valueBits));
    }
}

static uint32_t Count(uint32_t most) {  // of floors, residues, mappings, modes: few, sometimes all
    const uint64_t r = R() % 10;
    return r < 6 ? 1 : r < 9 ? 1 + uint32_t(R() % 3) : 1 + uint32_t(R() % most);
}
static uint32_t Below(uint32_t n) { return Mostly() ? uint32_t(R() % n) : uint32_t(R() % 256); }  // an index that is usually valid

static std::vector<uint8_t> GenSetup(uint32_t channels) {
    BitWriter w;
    static const uint32_t kBooks[] = {1, 1, 2, 2, 3, 4, 5, 8, 16, 64, 255, 256};
    static const uint32_t kPlainBooks[] = {1, 2, 2, 3, 3, 4, 5, 8};
    const uint32_t books = g_edgy ? Pick(kBooks) : Pick(kPlainBooks);
    w.W(books - 1, 8);
    for (uint32_t i = 0; i < books && w.bytes.size() < 40000; ++i) GenCodebook(w);
    const uint32_t times = Mostly() ? 1 : 1 + uint32_t(R() % 64);
    w.W(times - 1, 6);
    for (uint32_t i = 0; i < times; ++i) w.W(Mostly() ? 0 : uint32_t(R()), 16);
    const uint32_t floors = Count(64);
    w.W(floors - 1, 6);
    for (uint32_t i = 0; i < floors; ++i) {
        w.W(Mostly() ? 1 : uint32_t(R() % 3), 16);
        const uint32_t partitions = R() % 3 ? uint32_t(R() % 4) : uint32_t(R() % 32);
        w.W(partitions, 5);
        uint32_t classes = 0, classDims[16] = {};
        std::vector<uint32_t> list(partitions);
        for (uint32_t& c : list) { c = R() % 3 ? uint32_t(R() % 2) : uint32_t(R() % 16); w.W(c, 4); classes = std::max(classes, c + 1); }
        for (uint32_t c = 0; c < classes; ++c) {
            classDims[c] = 1 + uint32_t(R() % 8);
            w.W(classDims[c] - 1, 3);
            const uint32_t sub = uint32_t(R() % 4);
            w.W(sub, 2);
            if (sub) w.W(Below(books), 8);
            for (uint32_t k = 0; k < (1u << sub); ++k) w.W(R() % 3 ? 0 : 1 + Below(books), 8);
        }
        w.W(uint32_t(R() % 4), 2);
        const uint32_t range = Mostly() ? 8 + uint32_t(R() % 8) : uint32_t(R() % 16);
        w.W(range, 4);
        uint32_t x = 1u << range;  // the two fixed points are 0 and 1 << range: stay clear of them
        for (uint32_t c : list)
            for (uint32_t k = 0; k < classDims[c]; ++k) {
                x = Mostly() && x > 1 ? x - 1 : uint32_t(R());
                w.W(x, int(range));
            }
    }
    static const uint32_t kBig[] = {0, 0, 0, 1, 2, 16, 255, 256, 4096, 0xFFFF, 0x10000, 0xFFFFFE, 0xFFFFFF};
    const uint32_t residues = Count(64);
    w.W(residues - 1, 6);
    for (uint32_t i = 0; i < residues; ++i) {
        w.W(Mostly() ? uint32_t(R() % 3) : uint32_t(R()), 16);
        static const uint32_t kPart[] = {0, 0, 1, 3, 7, 15, 31, 31, 63};  // partition size - 1
        uint32_t begin = g_edgy ? Pick(kBig) : 0, end = g_edgy ? Pick(kBig) : 1u << (5 + R() % 10);
        if (Mostly() && end < begin) std::swap(begin, end);
        w.W(begin, 24);
        w.W(end, 24);
        w.W(g_edgy ? Pick(kBig) : Pick(kPart), 24);
        const uint32_t classifications = R() % 3 ? 1 + uint32_t(R() % 4) : 1 + uint32_t(R() % 64);
        w.W(classifications - 1, 6);
        w.W(Below(books), 8);
        std::vector<uint32_t> cascade(classifications);
        for (uint32_t& c : cascade) {
            const uint32_t low = uint32_t(R() % 8), high = R() % 4 ? 0 : uint32_t(R() % 32);
            w.W(low, 3);
            w.W(high != 0, 1);
            if (high) w.W(high, 5);
            c = high * 8 + low;
        }
        for (uint32_t c : cascade)
            for (int k = 0; k < 8; ++k)
                if (c & (1u << k)) w.W(Below(books), 8);
    }
    const uint32_t mappings = Count(64);
    w.W(mappings - 1, 6);
    for (uint32_t i = 0; i < mappings; ++i) {
        w.W(Mostly() ? 0 : uint32_t(R()), 16);
        const uint32_t submaps = R() % 2 ? 1 : R() % 2 ? 16 : 1 + uint32_t(R() % 16);
        w.W(submaps > 1, 1);
        if (submaps > 1) w.W(submaps - 1, 4);
        const uint32_t steps = channels > 1 && R() % 2 ? 1 + uint32_t(R() % (Mostly() ? channels : 256)) : 0;
        w.W(steps != 0, 1);
        if (steps) {
            w.W(steps - 1, 8);
            const int bits = ILog(channels - 1);
            for (uint32_t k = 0; k < steps; ++k) {
                const uint32_t magnitude = uint32_t(R() % channels);
                w.W(magnitude, bits);
                w.W(Mostly() ? (magnitude + 1 + uint32_t(R() % (channels - 1))) % channels : uint32_t(R()), bits);
            }
        }
        w.W(Mostly() ? 0 : uint32_t(R()), 2);
        if (submaps > 1)
            for (uint32_t c = 0; c < channels; ++c) w.W(Mostly() ? uint32_t(R() % submaps) : uint32_t(R()), 4);
        for (uint32_t k = 0; k < submaps; ++k) {
            w.W(uint32_t(R()), 8);
            w.W(Below(floors), 8);
            w.W(Below(residues), 8);
        }
    }
    const uint32_t modes = Count(64);
    w.W(modes - 1, 6);
    for (uint32_t i = 0; i < modes; ++i) {
        w.W(uint32_t(R() & 1), 1);
        w.W(Mostly() ? 0 : uint32_t(R()), 16);
        w.W(Mostly() ? 0 : uint32_t(R()), 16);
        w.W(Below(mappings), 8);
    }
    w.W(1, 1);
    std::vector<uint8_t> packet = {5, 'v', 'o', 'r', 'b', 'i', 's'};
    packet.insert(packet.end(), w.bytes.begin(), w.bytes.end());
    if (packet.size() > 60000) packet.resize(60000);  // one page holds 255 segments
    return packet;
}

static void AppendPage(std::vector<uint8_t>& out, const std::vector<std::vector<uint8_t>>& packets, uint32_t sequence, uint8_t flags, uint64_t granule) {
    std::vector<uint8_t> page = {'O', 'g', 'g', 'S', 0, flags};
    for (int i = 0; i < 8; ++i) page.push_back(uint8_t(granule >> (8 * i)));
    for (uint32_t v : {1234u, sequence, 0u})
        for (int i = 0; i < 4; ++i) page.push_back(uint8_t(v >> (8 * i)));
    std::vector<uint8_t> lacing;
    for (const auto& p : packets) {
        size_t n = p.size();
        for (; n >= 255; n -= 255) lacing.push_back(255);
        lacing.push_back(uint8_t(n));
    }
    if (lacing.size() > 255) lacing.resize(255);
    page.push_back(uint8_t(lacing.size()));
    page.insert(page.end(), lacing.begin(), lacing.end());
    for (const auto& p : packets) page.insert(page.end(), p.begin(), p.end());
    static uint32_t table[256];
    if (!table[1])
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t r = i << 24;
            for (int k = 0; k < 8; ++k) r = (r & 0x80000000u) ? (r << 1) ^ 0x04C11DB7u : r << 1;
            table[i] = r;
        }
    uint32_t crc = 0;
    for (uint8_t b : page) crc = (crc << 8) ^ table[((crc >> 24) ^ b) & 0xFF];
    for (int i = 0; i < 4; ++i) page[22 + size_t(i)] = uint8_t(crc >> (8 * i));
    out.insert(out.end(), page.begin(), page.end());
}

static void GenStream(std::vector<uint8_t>& out) {
    out.clear();
    // a quarter of the streams are well formed throughout; the rest are wrong in one to three fields
    g_wrongLeft = R() % 4 == 0 ? 0 : 1 + int(R() % 3);
    g_edgy = R() % 2 == 0;
    static const uint32_t kChannels[] = {1, 1, 2, 2, 2, 3, 6, 8};
    const uint32_t channels = Pick(kChannels);
    const uint32_t log0 = 6 + uint32_t(R() % 8), log1 = Mostly() ? log0 + uint32_t(R() % (14 - log0)) : 6 + uint32_t(R() % 8);
    std::vector<uint8_t> ident = {1, 'v', 'o', 'r', 'b', 'i', 's', 0, 0, 0, 0, uint8_t(channels), 0x44, 0xAC, 0, 0};
    ident.resize(28, 0);
    ident.push_back(uint8_t(log0 | (log1 << 4)));
    ident.push_back(1);
    const std::vector<uint8_t> comment = {3, 'v', 'o', 'r', 'b', 'i', 's', 0, 0, 0, 0, 0, 0, 0, 0, 1};
    AppendPage(out, {ident}, 0, 2, 0);
    uint32_t sequence = 1;
    const std::vector<uint8_t> setup = GenSetup(channels);
    if (R() % 2 && setup.size() < 60000) {  // comment and setup in one page, as libvorbis writes them
        AppendPage(out, {comment, setup}, sequence++, 0, 0);
    } else {
        AppendPage(out, {comment}, sequence++, 0, 0);
        AppendPage(out, {setup}, sequence++, 0, 0);
    }
    // One to three pages of audio packets: silent ones (a zero byte), or bytes that are zero
    // half of the time, or noise.
    const int pages = 1 + int(R() % 3), kind = int(R() % 3);
    uint64_t granule = 0;
    for (int page = 0; page < pages; ++page) {
        std::vector<std::vector<uint8_t>> audio(size_t(1 + R() % 6));
        for (auto& p : audio) {
            p.resize(kind == 0 ? 1 : size_t(1 + R() % (R() % 4 ? 16 : 200)));
            for (uint8_t& b : p) b = kind == 0 ? 0 : kind == 1 && R() % 2 ? 0 : uint8_t(R());
            if (Mostly()) p[0] &= 0xFE;  // an audio packet
        }
        granule += 64 + R() % 20000;
        AppendPage(out, audio, sequence++, page + 1 == pages ? 4 : 0, granule);
    }
}

// Starts the peak over, so that it is the peak of the next input alone.
static void ResetPeak() {
    const int fd = open("/proc/self/clear_refs", O_WRONLY);
    if (fd < 0) return;
    if (write(fd, "5", 1) != 1) {}
    close(fd);
}
// Peak resident memory of this process in KB (0 when /proc is not there).
static long PeakKb() {
    long kb = 0;
    if (FILE* f = std::fopen("/proc/self/status", "r")) {
        char line[256];
        while (std::fgets(line, sizeof line, f))
            if (!std::strncmp(line, "VmHWM:", 6)) kb = std::atol(line + 6);
        std::fclose(f);
    }
    return kb;
}

int main(int argc, char** argv) {
    const bool setup = argc >= 4 && std::strcmp(argv[1], "setup") == 0;
    if (argc < 5 && !setup) { std::fprintf(stderr, "fuzz <bundle|fsb|ogg> <seconds> <outdir> <seed>... | fuzz setup <seconds> <outdir>\n"); return 2; }
    const bool ogg = setup || std::strcmp(argv[1], "ogg") == 0;
    const bool fsb = ogg || std::strcmp(argv[1], "fsb") == 0;
    const double secs = std::atof(argv[2]);
    g_dir = argv[3];
    // UNA_FUZZ_SEED=<number printed by an earlier run> repeats that run's inputs
    const char* fixedSeed = std::getenv("UNA_FUZZ_SEED");
    const uint64_t seed = fixedSeed ? std::strtoull(fixedSeed, nullptr, 0) : uint64_t(getpid()) * 0x9E3779B97F4A7C15ull ^ uint64_t(std::chrono::system_clock::now().time_since_epoch().count());
    s ^= seed;
    if (!s) s = 1;
    std::fprintf(stderr, "seed=%llu\n", (unsigned long long)seed);  // also when the run ends in a crash
    bool sanitized = false, leaks = false;
#if defined(UNA_FUZZ_ASAN)
    sanitized = true;
    __sanitizer_set_death_callback(OnDeath);
#  if defined(__linux__)
    leaks = std::getenv("UNA_FUZZ_LEAKS") != nullptr;
#  endif
#endif
    std::signal(SIGALRM, OnAlarm);
    if (!sanitized) {  // a sanitizer reports these itself
        static char altStack[1 << 16];  // so that a stack overflow can still be reported
        stack_t alt = {};
        alt.ss_sp = altStack;
        alt.ss_size = sizeof altStack;
        sigaltstack(&alt, nullptr);
        struct sigaction action = {};
        action.sa_handler = OnCrash;
        action.sa_flags = SA_ONSTACK;
        for (int sig : {SIGSEGV, SIGBUS, SIGABRT, SIGFPE}) sigaction(sig, &action, nullptr);
    }
    std::vector<std::vector<uint8_t>> seeds;
    for (int i = 4; i < argc; ++i) { auto v = ReadFile(argv[i]); if (!v.empty()) seeds.push_back(std::move(v)); }
    if (seeds.empty() && !setup) return 2;
    auto t0 = std::chrono::steady_clock::now();
    uint64_t iters = 0, slow = 0, big = 0; double worst = 0;
    long peak = sanitized ? 0 : PeakKb();
    const long peakAtStart = peak;
    const long bigKb = (ogg ? 64 : 256) * 1024;
    while (std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() < secs) {
        if (setup) GenStream(g_cur);
        else {
            g_cur = seeds[R() % seeds.size()];
            if (ogg) MutateHeader(g_cur, OggHeaderEnd(g_cur)); else Mutate(g_cur, fsb ? 256 : 4096);
        }
        if (!sanitized) ResetPeak();
        alarm(10);
        auto a = std::chrono::steady_clock::now();
        if (ogg) OpenAndReadALittle(g_cur.data(), g_cur.size()); else if (fsb) Decode(g_cur.data(), g_cur.size()); else Bundle(g_cur);
        double dt = std::chrono::duration<double>(std::chrono::steady_clock::now() - a).count();
        alarm(0);
        if (dt > 0.25) { ++slow; if (dt > worst) Dump("slow"); }  // slow.bin is the slowest
        if (dt > worst) worst = dt;
        if (!sanitized) {
            const long now = PeakKb();  // of this input alone: the peak was started over before it
            if (now > peakAtStart + bigKb) { ++big; if (now > peak) Dump("big"); }  // big.bin is the largest
            if (now > peak) peak = now;
        }
        ++iters;
#if defined(UNA_FUZZ_ASAN) && defined(__linux__)
        if (leaks && __lsan_do_recoverable_leak_check()) { Dump("leak"); _exit(76); }  // after every input, so leak.bin is the one
#endif
        (void)leaks;
    }
    std::printf("mode=%s seed=%llu iters=%llu opened=%llu decoded=%llu worst_ms=%.1f over_250ms=%llu peak_rss_mb=%ld peak_rss_at_start_mb=%ld over_%ld_mb_above_start=%llu\n", argv[1],
                (unsigned long long)seed, (unsigned long long)iters, (unsigned long long)g_opened, (unsigned long long)g_decoded, worst * 1000, (unsigned long long)slow,
                peak / 1024, peakAtStart / 1024, bigKb / 1024, (unsigned long long)big);
    return 0;
}
