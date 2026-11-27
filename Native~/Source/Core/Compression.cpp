// LZ4 block and LZMA1 decoders. The LZMA decoder follows the public-domain LZMA
// specification (Igor Pavlov, "LZMA specification", reference decoder LzmaSpec.cpp).

#include "Compression.h"

#include <algorithm>
#include <cstring>
#include <exception>
#include <memory>
#include <new>
#include <vector>

namespace una {

uint32_t Crc32(const uint8_t* data, size_t size) {
    static uint32_t table[256];
    static const bool init = [] {
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = (c & 1u) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            table[i] = c;
        }
        return true;
    }();
    (void)init;
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < size; ++i) crc = table[(crc ^ data[i]) & 0xFFu] ^ (crc >> 8);
    return crc ^ 0xFFFFFFFFu;
}

bool Lz4Decode(const uint8_t* src, size_t srcSize, uint8_t* dst, size_t dstSize) {
    const uint8_t* ip = src;
    const uint8_t* const iend = src + srcSize;
    uint8_t* op = dst;
    uint8_t* const oend = dst + dstSize;
    while (ip < iend) {
        const unsigned token = *ip++;
        size_t lit = token >> 4;
        if (lit == 15) {
            uint8_t b;
            do {
                if (ip >= iend) return false;
                b = *ip++;
                lit += b;
            } while (b == 255);
        }
        if (lit > static_cast<size_t>(iend - ip) || lit > static_cast<size_t>(oend - op)) return false;
        std::memcpy(op, ip, lit);
        op += lit;
        ip += lit;
        if (ip >= iend) break;  // the last sequence is literals only
        if (iend - ip < 2) return false;
        const size_t offset = static_cast<size_t>(ip[0]) | (static_cast<size_t>(ip[1]) << 8);
        ip += 2;
        if (offset == 0 || offset > static_cast<size_t>(op - dst)) return false;
        size_t len = token & 15u;
        if (len == 15) {
            uint8_t b;
            do {
                if (ip >= iend) return false;
                b = *ip++;
                len += b;
            } while (b == 255);
        }
        len += 4;
        if (len > static_cast<size_t>(oend - op)) return false;
        const uint8_t* m = op - offset;
        for (size_t i = 0; i < len; ++i) op[i] = m[i];  // may overlap: byte order matters
        op += len;
    }
    return op == oend;
}

namespace {

constexpr int kNumStates = 12;
constexpr int kNumPosBitsMax = 4;
constexpr int kNumLenToPosStates = 4;
constexpr int kEndPosModelIndex = 14;
constexpr int kNumFullDistances = 1 << (kEndPosModelIndex >> 1);
constexpr int kNumAlignBits = 4;
constexpr uint16_t kProbInit = 1024;  // half of 1 << 11
constexpr int kMoveBits = 5;

struct Input {
    LzmaReadFn read;
    void* user;
    uint8_t buf[1 << 15];
    size_t pos = 0, len = 0;
    bool ended = false;
    bool overrun = false;  // the decoder asked for bytes past the end

    uint8_t Byte() {
        if (pos == len) {
            if (!ended) {
                len = read(user, buf, sizeof(buf));
                pos = 0;
                if (len == 0) ended = true;
            }
            if (ended) {
                overrun = true;
                return 0;
            }
        }
        return buf[pos++];
    }
};

struct RangeDecoder {
    Input& in;
    uint32_t range = 0xFFFFFFFFu;
    uint32_t code = 0;
    bool corrupted = false;

    explicit RangeDecoder(Input& i) : in(i) {}

    bool Init() {
        const uint8_t first = in.Byte();
        for (int i = 0; i < 4; ++i) code = (code << 8) | in.Byte();
        return first == 0 && code != range;
    }
    void Normalize() {
        if (range < (1u << 24)) {
            range <<= 8;
            code = (code << 8) | in.Byte();
        }
    }
    unsigned Bit(uint16_t* prob) {
        unsigned v = *prob;
        const uint32_t bound = (range >> 11) * v;
        unsigned bit;
        if (code < bound) {
            v += ((1u << 11) - v) >> kMoveBits;
            range = bound;
            bit = 0;
        } else {
            v -= v >> kMoveBits;
            code -= bound;
            range -= bound;
            bit = 1;
        }
        *prob = static_cast<uint16_t>(v);
        Normalize();
        return bit;
    }
    uint32_t DirectBits(int n) {
        uint32_t res = 0;
        do {
            range >>= 1;
            code -= range;
            const uint32_t t = 0u - (code >> 31);
            code += range & t;
            if (code == range) corrupted = true;
            Normalize();
            res = (res << 1) + t + 1;
        } while (--n);
        return res;
    }
    unsigned Tree(uint16_t* probs, int bits) {
        unsigned m = 1;
        for (int i = 0; i < bits; ++i) m = (m << 1) + Bit(&probs[m]);
        return m - (1u << bits);
    }
    unsigned ReverseTree(uint16_t* probs, int bits) {
        unsigned m = 1, sym = 0;
        for (int i = 0; i < bits; ++i) {
            const unsigned bit = Bit(&probs[m]);
            m = (m << 1) + bit;
            sym |= bit << i;
        }
        return sym;
    }
};

void InitProbs(uint16_t* p, size_t n) {
    for (size_t i = 0; i < n; ++i) p[i] = kProbInit;
}

struct LenDecoder {
    uint16_t choice = kProbInit, choice2 = kProbInit;
    uint16_t low[1 << kNumPosBitsMax][8];
    uint16_t mid[1 << kNumPosBitsMax][8];
    uint16_t high[256];

    LenDecoder() {
        InitProbs(&low[0][0], sizeof(low) / sizeof(uint16_t));
        InitProbs(&mid[0][0], sizeof(mid) / sizeof(uint16_t));
        InitProbs(high, 256);
    }
    unsigned Decode(RangeDecoder& rc, unsigned posState) {
        if (rc.Bit(&choice) == 0) return rc.Tree(low[posState], 3);
        if (rc.Bit(&choice2) == 0) return 8 + rc.Tree(mid[posState], 3);
        return 16 + rc.Tree(high, 8);
    }
};

struct Decoder {
    uint16_t isMatch[kNumStates << kNumPosBitsMax];
    uint16_t isRep[kNumStates], isRepG0[kNumStates], isRepG1[kNumStates], isRepG2[kNumStates];
    uint16_t isRep0Long[kNumStates << kNumPosBitsMax];
    uint16_t posSlot[kNumLenToPosStates][64];
    uint16_t posDecoders[1 + kNumFullDistances - kEndPosModelIndex];
    uint16_t align[1 << kNumAlignBits];
    LenDecoder len, repLen;

    Decoder() {
        InitProbs(isMatch, sizeof(isMatch) / sizeof(uint16_t));
        InitProbs(isRep, kNumStates);
        InitProbs(isRepG0, kNumStates);
        InitProbs(isRepG1, kNumStates);
        InitProbs(isRepG2, kNumStates);
        InitProbs(isRep0Long, sizeof(isRep0Long) / sizeof(uint16_t));
        InitProbs(&posSlot[0][0], sizeof(posSlot) / sizeof(uint16_t));
        InitProbs(posDecoders, sizeof(posDecoders) / sizeof(uint16_t));
        InitProbs(align, sizeof(align) / sizeof(uint16_t));
    }
};

} // namespace

// Everything a stream carries from one Read to the next.
struct LzmaStream::State {
    std::vector<uint8_t> win;
    std::vector<uint16_t> lit;
    Decoder dec;
    Input in;
    RangeDecoder rc{in};
    uint64_t unpackedSize = 0;
    uint64_t total = 0;      // bytes decoded so far
    size_t winSize = 0;      // the dictionary: the last winSize bytes can be read back
    size_t winCap = 0;       // how much of it is allocated; it grows with the output
    size_t wpos = 0;
    uint32_t rep0 = 0, rep1 = 0, rep2 = 0, rep3 = 0;
    unsigned state = 0, lc = 0, posMask = 0, lpMask = 0;
    bool failed = false;

    // Before the first wrap wpos equals total, and a distance never exceeds total, so the
    // wrapped index is only taken once the window has reached its full size.
    uint8_t ByteAt(uint64_t dist) const {  // dist is 1-based
        return win[wpos >= dist ? wpos - static_cast<size_t>(dist) : winSize - static_cast<size_t>(dist) + wpos];
    }
};

LzmaStream::LzmaStream() = default;
LzmaStream::~LzmaStream() = default;

bool LzmaStream::Open(const uint8_t props[5], LzmaReadFn read, void* user, uint64_t unpackedSize) {
    s_.reset();
    unsigned d = props[0];
    if (d >= 9 * 5 * 5) return false;
    const unsigned lc = d % 9;
    d /= 9;
    const unsigned pb = d / 5;
    const unsigned lp = d % 5;
    // xz and Unity never exceed lc + lp = 4; larger values only inflate the literal table.
    if (lc + lp > 4) return false;
    uint32_t dictSize = static_cast<uint32_t>(props[1]) | (static_cast<uint32_t>(props[2]) << 8) |
                        (static_cast<uint32_t>(props[3]) << 16) | (static_cast<uint32_t>(props[4]) << 24);
    if (dictSize < 4096) dictSize = 4096;
    // Unity and xz presets stay far below this; a larger claim is damage, not data.
    if (dictSize > (256u << 20)) return false;

    std::unique_ptr<State> s;
    try {
        s.reset(new State);  // not value-initialized: the 32 KB input buffer need not be cleared
        // The window never needs to be larger than the data itself, and it is only grown as
        // output is really produced: the sizes a stream declares cost nothing until its bytes
        // back them.
        s->winSize = static_cast<size_t>(std::min<uint64_t>(dictSize, unpackedSize));
        s->winCap = std::min<size_t>(s->winSize, size_t{1} << 16);
        s->win.resize(s->winCap);
        s->lit.assign(static_cast<size_t>(0x300) << (lc + lp), kProbInit);
    } catch (const std::exception&) {
        return false;
    }
    s->unpackedSize = unpackedSize;
    s->lc = lc;
    s->posMask = (1u << pb) - 1;
    s->lpMask = (1u << lp) - 1;
    s->in.read = read;
    s->in.user = user;
    if (unpackedSize > 0 && !s->rc.Init()) return false;
    s_ = std::move(s);
    return true;
}

uint64_t LzmaStream::Position() const { return s_ ? s_->total : 0; }

bool LzmaStream::Holds(uint64_t from) const {
    return s_ && !s_->failed && from + std::min<uint64_t>(s_->total, s_->winSize) >= s_->total;
}

bool LzmaStream::Read(uint64_t from, uint64_t size, LzmaWriteFn write, void* writeUser, size_t rangeIndex) {
    if (!s_ || s_->failed) return false;
    State& s = *s_;
    if (size > s.unpackedSize || from > s.unpackedSize - size || !Holds(from)) return false;
    if (size == 0) return true;
    const uint64_t end = from + size;
    uint8_t chunk[1 << 13];
    size_t chunkLen = 0;
    bool writeFailed = false;
    auto flush = [&] {
        if (chunkLen && !writeFailed && !write(writeUser, rangeIndex, chunk, chunkLen)) writeFailed = true;
        chunkLen = 0;
    };

    // What an earlier Read decoded past its own range is still in the window.
    for (uint64_t pos = from; pos < std::min(end, s.total); ++pos) {
        chunk[chunkLen++] = s.ByteAt(s.total - pos);
        if (chunkLen == sizeof(chunk)) flush();
    }

    bool outOfMemory = false;
    auto put = [&](uint8_t b) {
        s.win[s.wpos] = b;
        if (++s.wpos == s.winSize) {
            s.wpos = 0;
        } else if (s.wpos == s.winCap) {
            s.winCap = std::min(s.winSize, s.winCap * 2);
            try {
                s.win.resize(s.winCap);
            } catch (const std::exception&) {
                outOfMemory = true;
                s.winCap = s.wpos;
                s.wpos = 0;  // keeps every index valid; the loop stops on the flag
            }
        }
        if (s.total >= from && s.total < end) {
            chunk[chunkLen++] = b;
            if (chunkLen == sizeof(chunk)) flush();
        }
        ++s.total;
    };
    auto byteAt = [&](uint32_t dist) -> uint8_t {
        if (outOfMemory) return 0;  // the window stopped growing; the caller is about to fail
        return s.ByteAt(dist);
    };
    RangeDecoder& rc = s.rc;
    Decoder& p = s.dec;
    auto bad = [&] {
        s.failed = true;
        return false;
    };

    while (s.total < end) {
        if (s.in.overrun || rc.corrupted || outOfMemory || writeFailed) return bad();
        const unsigned posState = static_cast<unsigned>(s.total) & s.posMask;
        if (rc.Bit(&p.isMatch[(s.state << kNumPosBitsMax) + posState]) == 0) {
            const unsigned prev = s.total == 0 ? 0 : byteAt(1);
            const unsigned litState = ((static_cast<unsigned>(s.total) & s.lpMask) << s.lc) + (prev >> (8 - s.lc));
            uint16_t* probs = &s.lit[static_cast<size_t>(0x300) * litState];
            unsigned symbol = 1;
            if (s.state >= 7) {
                unsigned matchByte = byteAt(s.rep0 + 1);
                do {
                    const unsigned matchBit = (matchByte >> 7) & 1u;
                    matchByte <<= 1;
                    const unsigned bit = rc.Bit(&probs[((1 + matchBit) << 8) + symbol]);
                    symbol = (symbol << 1) | bit;
                    if (matchBit != bit) break;
                } while (symbol < 0x100);
            }
            while (symbol < 0x100) symbol = (symbol << 1) | rc.Bit(&probs[symbol]);
            put(static_cast<uint8_t>(symbol - 0x100));
            s.state = s.state < 4 ? 0 : (s.state < 10 ? s.state - 3 : s.state - 6);
            continue;
        }

        unsigned len;
        if (rc.Bit(&p.isRep[s.state]) != 0) {
            if (s.total == 0) return bad();
            if (rc.Bit(&p.isRepG0[s.state]) == 0) {
                if (rc.Bit(&p.isRep0Long[(s.state << kNumPosBitsMax) + posState]) == 0) {
                    // A short rep copies one byte at the last distance, which a damaged stream
                    // can leave pointing outside what has been decoded.
                    if (s.rep0 >= s.total || s.rep0 >= s.winSize) return bad();
                    s.state = s.state < 7 ? 9 : 11;
                    put(byteAt(s.rep0 + 1));
                    continue;
                }
            } else {
                uint32_t dist;
                if (rc.Bit(&p.isRepG1[s.state]) == 0) {
                    dist = s.rep1;
                } else {
                    if (rc.Bit(&p.isRepG2[s.state]) == 0) {
                        dist = s.rep2;
                    } else {
                        dist = s.rep3;
                        s.rep3 = s.rep2;
                    }
                    s.rep2 = s.rep1;
                }
                s.rep1 = s.rep0;
                s.rep0 = dist;
            }
            len = p.repLen.Decode(rc, posState);
            s.state = s.state < 7 ? 8 : 11;
        } else {
            s.rep3 = s.rep2;
            s.rep2 = s.rep1;
            s.rep1 = s.rep0;
            len = p.len.Decode(rc, posState);
            s.state = s.state < 7 ? 7 : 10;
            const unsigned lenState = len < kNumLenToPosStates - 1 ? len : kNumLenToPosStates - 1;
            const unsigned slot = rc.Tree(p.posSlot[lenState], 6);
            if (slot < 4) {
                s.rep0 = slot;
            } else {
                const int directBits = static_cast<int>((slot >> 1) - 1);
                uint32_t dist = (2u | (slot & 1u)) << directBits;
                if (slot < kEndPosModelIndex) {
                    dist += rc.ReverseTree(p.posDecoders + dist - slot, directBits);
                } else {
                    dist += rc.DirectBits(directBits - kNumAlignBits) << kNumAlignBits;
                    dist += rc.ReverseTree(p.align, kNumAlignBits);
                }
                s.rep0 = dist;
            }
            if (s.rep0 == 0xFFFFFFFFu) return bad();  // end marker before the range was complete
        }
        // The match must lie inside what has been decoded and inside the window.
        if (s.rep0 >= s.total || s.rep0 >= s.winSize) return bad();
        len += 2;
        if (len > s.unpackedSize - s.total) return bad();
        for (unsigned i = 0; i < len; ++i) put(byteAt(s.rep0 + 1));
    }
    flush();
    if (s.in.overrun || rc.corrupted || outOfMemory || writeFailed) return bad();
    return true;
}

bool LzmaDecodeRanges(const uint8_t props[5], LzmaReadFn read, void* user, uint64_t unpackedSize,
                      const LzmaRange* ranges, size_t rangeCount, LzmaWriteFn write, void* writeUser) {
    // Ranges: ascending, not overlapping, inside the stream. Empty ones are skipped.
    uint64_t keepEnd = 0;
    bool any = false;
    for (size_t i = 0; i < rangeCount; ++i) {
        if (ranges[i].from < keepEnd || ranges[i].size > unpackedSize || ranges[i].from > unpackedSize - ranges[i].size)
            return false;
        if (ranges[i].size > 0) {
            keepEnd = ranges[i].from + ranges[i].size;
            any = true;
        }
    }
    if (!any) return true;  // nothing is wanted: the stream is not looked at
    LzmaStream stream;
    if (!stream.Open(props, read, user, unpackedSize)) return false;
    for (size_t i = 0; i < rangeCount; ++i)
        if (ranges[i].size > 0 && !stream.Read(ranges[i].from, ranges[i].size, write, writeUser, i)) return false;
    return true;
}

namespace {
struct FixedOut {
    uint8_t* out;
    size_t at;
};
bool WriteFixed(void* user, size_t, const uint8_t* data, size_t size) {
    auto* f = static_cast<FixedOut*>(user);
    std::memcpy(f->out + f->at, data, size);
    f->at += size;
    return true;
}
} // namespace

bool LzmaDecode(const uint8_t props[5], LzmaReadFn read, void* user, uint64_t unpackedSize,
                uint64_t keepFrom, uint8_t* out, size_t keepSize) {
    const LzmaRange range{keepFrom, keepSize};
    FixedOut fixed{out, 0};
    return LzmaDecodeRanges(props, read, user, unpackedSize, &range, 1, WriteFixed, &fixed);
}

namespace {
struct MemReader {
    const uint8_t* p;
    size_t left;
};
size_t ReadMem(void* user, uint8_t* dst, size_t cap) {
    auto* m = static_cast<MemReader*>(user);
    const size_t n = std::min(cap, m->left);
    std::memcpy(dst, m->p, n);
    m->p += n;
    m->left -= n;
    return n;
}
} // namespace

bool LzmaDecode(const uint8_t props[5], const uint8_t* src, size_t srcSize, uint64_t unpackedSize,
                uint64_t keepFrom, uint8_t* out, size_t keepSize) {
    MemReader m{src, srcSize};
    return LzmaDecode(props, ReadMem, &m, unpackedSize, keepFrom, out, keepSize);
}

} // namespace una
