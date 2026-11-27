// FSB5 decoding: Unity AudioClips as they are stored in asset bundles and player data.
//
//   PCM16      read in place.
//   IMA ADPCM  FMOD's 36-byte-per-channel blocks (64 frames), decoded in place.
//   Vorbis     FMOD strips the three Vorbis headers and the Ogg framing: every packet is
//              prefixed with a 16-bit size and the setup header is identified by its CRC-32
//              only. The headers are restored (setup from the embedded FMOD table) and the
//              packets are re-framed as Ogg with rebuilt granule positions, so the regular
//              Vorbis decoder gives an exact length and sample-accurate seeking.
//   MPEG       frames padded to 4 bytes; the padding is dropped and the regular MP3 decoder
//              takes over.
//
// Layout references: vgmstream (meta/fsb5.c, coding/ima_decoder.c) and python-fsb5.

#include "Fsb.h"
#include "SourceDecoder.h"

#include "../Core/Compression.h"
#include "unaudio.h"

#include <algorithm>
#include <cstring>
#include <exception>
#include <mutex>
#include <new>

#include "../../ThirdParty/fsb_vorbis_setups.inc"

namespace una {

std::unique_ptr<SourceDecoder> CreateVorbisSource();
std::unique_ptr<SourceDecoder> CreateMp3Source();

namespace {

uint16_t U16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }
uint32_t U32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}
uint64_t U64(const uint8_t* p) { return static_cast<uint64_t>(U32(p)) | (static_cast<uint64_t>(U32(p + 4)) << 32); }

void Put32(std::vector<uint8_t>& v, uint32_t x) {
    for (int i = 0; i < 4; ++i) v.push_back(static_cast<uint8_t>(x >> (8 * i)));
}

} // namespace

bool IsFsb5(const uint8_t* data, size_t size) {
    return data && size >= 60 && std::memcmp(data, "FSB5", 4) == 0;
}

bool FsbCodecSupported(int codec) {
    switch (static_cast<FsbCodec>(codec)) {
        case FsbCodec::Pcm16:
        case FsbCodec::ImaAdpcm:
        case FsbCodec::Mpeg:
        case FsbCodec::Vorbis:
            return true;
    }
    return false;
}

bool ParseFsb5(const uint8_t* data, size_t size, FsbInfo& out) {
    if (!IsFsb5(data, size)) return false;
    const uint32_t version = U32(data + 4);
    if (version > 1) return false;
    const size_t base = version == 1 ? 60 : 64;
    if (size < base + 8) return false;
    const uint32_t samples = U32(data + 8);
    const uint64_t headerSize = U32(data + 12);
    const uint64_t nameSize = U32(data + 16);
    const uint64_t dataSize = U32(data + 20);
    if (samples < 1) return false;
    const uint64_t dataStart = base + headerSize + nameSize;
    if (headerSize < 8 || dataStart > size) return false;

    out = FsbInfo{};
    out.codec = static_cast<int>(U32(data + 24));
    if (version == 1) out.bigEndian = (U32(data + 32) & 1u) != 0;

    // Sample header: 1 bit "has chunks", 4 bits rate index, 2 bits channel code, 27 bits data
    // offset (units of 32 bytes), 30 bits frame count.
    const uint64_t mode = U64(data + base);
    static const int kRates[11] = {4000, 8000, 11000, 11025, 16000, 22050, 24000, 32000, 44100, 48000, 96000};
    static const int kChannels[4] = {1, 2, 6, 8};
    const unsigned rateIndex = static_cast<unsigned>((mode >> 1) & 0xF);
    if (rateIndex > 10) return false;
    out.sampleRate = kRates[rateIndex];
    out.channels = kChannels[(mode >> 5) & 0x3];
    const uint64_t dataOffset = ((mode >> 7) & 0x07FFFFFFu) << 5;
    out.frames = static_cast<int64_t>((mode >> 34) & 0x3FFFFFFFu);

    size_t p = base + 8;
    const size_t headerEnd = static_cast<size_t>(base + headerSize);
    bool more = (mode & 1u) != 0;
    while (more) {
        if (p + 4 > headerEnd) return false;
        const uint32_t chunk = U32(data + p);
        p += 4;
        more = (chunk & 1u) != 0;
        const size_t chunkSize = (chunk >> 1) & 0xFFFFFFu;
        const unsigned type = (chunk >> 25) & 0x7Fu;
        if (chunkSize > headerEnd - p) return false;
        const uint8_t* c = data + p;
        switch (type) {
            case 1: if (chunkSize >= 1) out.channels = c[0]; break;
            case 2: if (chunkSize >= 4) out.sampleRate = static_cast<int>(U32(c)); break;
            case 11:  // Vorbis: setup id, then a seek table we do not need
                if (chunkSize >= 4) {
                    out.vorbisSetupId = U32(c);
                    out.hasVorbisSetup = true;
                }
                break;
            case 14:  // Vorbis layers of a multichannel bank: one stream with channels * layers
                if (chunkSize >= 4 && U32(c) >= 1 && U32(c) <= 8) out.channels *= static_cast<int>(U32(c));
                break;
            default: break;  // loop points, peak volume, codec data of other formats
        }
        p += chunkSize;
    }

    if (dataOffset > dataSize) return false;
    // With a single sample the data runs to the end of the bank; with several, to the next
    // sample's offset.
    uint64_t end = dataSize;
    if (samples > 1 && p + 8 <= headerEnd) {
        const uint64_t next = ((U64(data + p) >> 7) & 0x07FFFFFFu) << 5;
        if (next > dataOffset && next <= dataSize) end = next;
    }
    const uint64_t start = dataStart + dataOffset;
    if (start >= size) return false;
    out.data = data + start;
    out.dataSize = static_cast<size_t>(std::min<uint64_t>(end - dataOffset, size - start));
    if (out.channels < 1 || out.channels > kMaxSourceChannels || out.sampleRate <= 0 || out.frames <= 0 ||
        out.dataSize == 0)
        return false;
    return true;
}

// ── Vorbis setup table ─────────────────────────────────────────────

namespace {

// Unpacks the embedded table (about 620 KB). It is only needed the first time a setup id
// is seen, so callers copy their entry out and let it go again.
bool UnpackSetupTable(std::vector<uint8_t>& blob, uint32_t& count) {
    const uint8_t* p = kFsbVorbisSetupsLzma;
    const size_t n = sizeof(kFsbVorbisSetupsLzma);
    if (n < 9) return false;
    const uint32_t unpacked = U32(p + 5);
    try {
        blob.resize(unpacked);
    } catch (const std::exception&) {
        return false;
    }
    if (blob.size() < 4 || !LzmaDecode(p, p + 9, n - 9, unpacked, 0, blob.data(), blob.size()) ||
        Crc32(blob.data(), blob.size()) != kFsbVorbisSetupsUnpackedCrc)
        return false;
    count = U32(blob.data());
    return static_cast<uint64_t>(count) * 12 + 4 <= blob.size();
}

// One parsed setup: the header bytes plus the block flag of each mode, which is what the
// granule positions are computed from. Clips of one project share a handful of setups, so
// the parsed ones are kept (a few KB each) and the table itself is not.
struct SetupModes {
    uint32_t id = 0;
    int channels = 0;  // the setup's mappings name channels: flags read for one count are not reused for another
    std::vector<uint8_t> header;
    int modeCount = 0;
    uint8_t blockFlags[64] = {};
    int blockSize0 = 0, blockSize1 = 0;
};

// ── Ogg framing ────────────────────────────────────────────────────

// Ogg's CRC-32 (polynomial 0x04C11DB7, not reflected), eight bytes at a time: the whole
// stream goes through it once, and that is most of what rewriting a bank costs.
uint32_t OggCrc(const uint8_t* p, size_t n) {
    static uint32_t table[8][256];
    static const bool init = [] {
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t r = i << 24;
            for (int k = 0; k < 8; ++k) r = (r & 0x80000000u) ? (r << 1) ^ 0x04C11DB7u : r << 1;
            table[0][i] = r;
        }
        for (uint32_t i = 0; i < 256; ++i)
            for (int t = 1; t < 8; ++t) table[t][i] = (table[t - 1][i] << 8) ^ table[0][table[t - 1][i] >> 24];
        return true;
    }();
    (void)init;
    uint32_t crc = 0;
    while (n >= 8) {
        const uint32_t hi = crc ^ ((static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
                                   (static_cast<uint32_t>(p[2]) << 8) | p[3]);
        crc = table[7][hi >> 24] ^ table[6][(hi >> 16) & 0xFFu] ^ table[5][(hi >> 8) & 0xFFu] ^ table[4][hi & 0xFFu] ^
              table[3][p[4]] ^ table[2][p[5]] ^ table[1][p[6]] ^ table[0][p[7]];
        p += 8;
        n -= 8;
    }
    for (; n > 0; --n, ++p) crc = (crc << 8) ^ table[0][((crc >> 24) ^ *p) & 0xFFu];
    return crc;
}

struct Pkt {
    const uint8_t* p;
    size_t n;
};

constexpr size_t kMaxPagePacket = 255 * 255 - 1;  // a packet has to fit one page's 255 segments

size_t Segments(size_t packetBytes) { return packetBytes / 255 + 1; }

// Appends one page holding whole packets. `granule`: stream position after the last of them.
void WriteOggPage(std::vector<uint8_t>& out, const Pkt* packets, size_t count, int64_t granule, uint32_t sequence,
                  uint8_t flags) {
    size_t segments = 0, body = 0;
    for (size_t i = 0; i < count; ++i) {
        segments += Segments(packets[i].n);
        body += packets[i].n;
    }
    const size_t at = out.size();
    const size_t total = 27 + segments + body;
    out.resize(at + total);
    uint8_t* h = out.data() + at;
    std::memcpy(h, "OggS", 4);
    h[4] = 0;
    h[5] = flags;
    const uint64_t g = static_cast<uint64_t>(granule);
    for (int i = 0; i < 8; ++i) h[6 + i] = static_cast<uint8_t>(g >> (8 * i));
    const uint32_t serial = 0x554E4131u;
    for (int i = 0; i < 4; ++i) {
        h[14 + i] = static_cast<uint8_t>(serial >> (8 * i));
        h[18 + i] = static_cast<uint8_t>(sequence >> (8 * i));
        h[22 + i] = 0;  // CRC, computed over the page with this field zero
    }
    h[26] = static_cast<uint8_t>(segments);
    uint8_t* lace = h + 27;
    uint8_t* b = lace + segments;
    for (size_t i = 0; i < count; ++i) {
        size_t n = packets[i].n;
        for (; n >= 255; n -= 255) *lace++ = 255;
        *lace++ = static_cast<uint8_t>(n);  // below 255 ends the packet (0 after a multiple of 255)
        std::memcpy(b, packets[i].p, packets[i].n);
        b += packets[i].n;
    }
    const uint32_t crc = OggCrc(h, total);
    for (int i = 0; i < 4; ++i) h[22 + i] = static_cast<uint8_t>(crc >> (8 * i));
}

// The three Vorbis headers as an Ogg stream: identification alone on the first page, then
// comment and setup. Returns the next page sequence number.
uint32_t WriteOggHeaders(std::vector<uint8_t>& out, const std::vector<uint8_t>& id, const std::vector<uint8_t>& comment,
                         const std::vector<uint8_t>& setup, bool endOfStream) {
    const Pkt first = {id.data(), id.size()};
    WriteOggPage(out, &first, 1, 0, 0, 0x02);
    const Pkt rest[2] = {{comment.data(), comment.size()}, {setup.data(), setup.size()}};
    WriteOggPage(out, rest, 2, 0, 1, endOfStream ? 0x04 : 0x00);
    return 2;
}

void VorbisIdHeader(const FsbInfo& info, std::vector<uint8_t>& h) {
    static const uint8_t magic[7] = {1, 'v', 'o', 'r', 'b', 'i', 's'};
    h.assign(magic, magic + 7);
    Put32(h, 0);                                        // version
    h.push_back(static_cast<uint8_t>(info.channels));
    Put32(h, static_cast<uint32_t>(info.sampleRate));
    Put32(h, 0);                                        // bitrates: unknown
    Put32(h, 0);
    Put32(h, 0);
    h.push_back(0xB8);                                  // block sizes 2^8 and 2^11, as FMOD encodes
    h.push_back(1);                                     // framing
}

void VorbisCommentHeader(std::vector<uint8_t>& h) {
    static const uint8_t magic[7] = {3, 'v', 'o', 'r', 'b', 'i', 's'};
    h.assign(magic, magic + 7);
    Put32(h, sizeof(kFsbVorbisVendor) - 1);
    h.insert(h.end(), kFsbVorbisVendor, kFsbVorbisVendor + sizeof(kFsbVorbisVendor) - 1);
    Put32(h, 0);                                        // no comments
    h.push_back(1);
}

bool LoadSetupModes(const FsbInfo& info, SetupModes& m) {
    static std::mutex cacheMutex;
    static std::vector<SetupModes> cache;
    {
        std::lock_guard<std::mutex> lock(cacheMutex);
        for (const SetupModes& c : cache)
            if (c.id == info.vorbisSetupId && c.channels == info.channels) {
                m = c;
                return true;
            }
    }
    m = SetupModes{};
    m.id = info.vorbisSetupId;
    m.channels = info.channels;
    if (!FsbVorbisSetup(info.vorbisSetupId, m.header)) return false;

    // The mode table sits at the end of the setup header behind every codebook, floor and
    // residue; rather than parse all that twice, let the Vorbis decoder read a header-only
    // stream and report the modes.
    if (m.header.size() > kMaxPagePacket - 256) return false;
    std::vector<uint8_t> ogg, id, comment;
    VorbisIdHeader(info, id);
    VorbisCommentHeader(comment);
    WriteOggHeaders(ogg, id, comment, m.header, true);
    if (!VorbisReadModes(ogg.data(), ogg.size(), m.modeCount, m.blockFlags, m.blockSize0, m.blockSize1))
        return false;

    std::lock_guard<std::mutex> lock(cacheMutex);
    if (cache.size() >= 32) cache.erase(cache.begin());
    cache.push_back(m);
    return true;
}

int BuildOggVorbis(const FsbInfo& info, std::vector<uint8_t>& out) {
    if (!info.hasVorbisSetup) return UNA_E_FORMAT;
    SetupModes modes;
    if (!LoadSetupModes(info, modes)) return UNA_E_FORMAT;
    int modeBits = 0;
    for (int v = modes.modeCount - 1; v > 0; v >>= 1) ++modeBits;

    // Packets: [u16 size][bytes]...; a zero or 0xFFFF size ends the stream.
    try {
        std::vector<Pkt> packets;
        packets.reserve(info.dataSize / 96 + 16);
        size_t pos = 0, bytes = 0, segments = 0;
        while (info.dataSize - pos >= 2) {
            const size_t n = U16(info.data + pos);
            pos += 2;
            if (n == 0 || n == 0xFFFF || n > info.dataSize - pos) break;
            if (n > kMaxPagePacket) return UNA_E_FORMAT;  // no Vorbis packet of these block sizes is that large
            packets.push_back({info.data + pos, n});
            bytes += n;
            segments += Segments(n);
            pos += n;
        }
        if (packets.empty()) return UNA_E_FORMAT;

        out.clear();
        // Exact up to the page headers: about one 27-byte header per 4 KB of packets.
        out.reserve(bytes + segments + modes.header.size() + (bytes / 4096 + packets.size() / 200 + 4) * 27 + 256);
        std::vector<uint8_t> id, comment;
        VorbisIdHeader(info, id);
        VorbisCommentHeader(comment);
        uint32_t sequence = WriteOggHeaders(out, id, comment, modes.header, false);

        // Each packet after the first completes (previous + current block size) / 4 frames.
        // Pages take whole packets up to about 4 KB; the bank's frame count is the clip
        // length, so the last page carries it and the decoder trims the encoder's padding.
        int64_t granule = 0;
        int prevBlock = 0;
        size_t first = 0, pageBytes = 0, pageSegments = 0;
        for (size_t i = 0; i < packets.size(); ++i) {
            const Pkt& k = packets[i];
            if (pageSegments + Segments(k.n) > 255) {  // this packet starts the next page
                WriteOggPage(out, &packets[first], i - first, std::min(granule, info.frames), sequence++, 0);
                first = i;
                pageBytes = pageSegments = 0;
            }
            if ((k.p[0] & 1u) == 0) {  // audio packet
                const unsigned mode = (static_cast<unsigned>(k.p[0]) >> 1) & ((1u << modeBits) - 1u);
                if (mode >= static_cast<unsigned>(modes.modeCount)) return UNA_E_FORMAT;
                const int block = modes.blockFlags[mode] ? modes.blockSize1 : modes.blockSize0;
                if (prevBlock) granule += (prevBlock + block) / 4;
                prevBlock = block;
            }
            pageBytes += k.n;
            pageSegments += Segments(k.n);
            const bool last = i + 1 == packets.size();
            if (last || pageBytes >= 4096) {
                WriteOggPage(out, &packets[first], i + 1 - first, std::min(granule, info.frames), sequence++,
                             last ? 0x04 : 0x00);
                first = i + 1;
                pageBytes = pageSegments = 0;
            }
        }
        if (granule <= 0) return UNA_E_FORMAT;
    } catch (const std::exception&) {
        return UNA_E_OUT_OF_MEMORY;
    }
    return 1;
}

// ── PCM16 ──────────────────────────────────────────────────────────

class FsbPcm16 final : public SourceDecoder {
public:
    explicit FsbPcm16(const FsbInfo& info) : info_(info) {}
    bool Open(const uint8_t*, size_t) override {
        const int64_t have = static_cast<int64_t>(info_.dataSize / (static_cast<size_t>(info_.channels) * 2));
        fmt_.sampleRate = info_.sampleRate;
        fmt_.channels = info_.channels;
        fmt_.totalFrames = std::min(info_.frames, have);
        return fmt_.totalFrames > 0 && !info_.bigEndian;
    }
    SourceFormat Format() const override { return fmt_; }
    int Read(float* const* planar, int frames) override {
        const int n = static_cast<int>(std::min<int64_t>(frames, fmt_.totalFrames - pos_));
        if (n <= 0) return 0;
        const int ch = fmt_.channels;
        const uint8_t* p = info_.data + static_cast<size_t>(pos_) * ch * 2;
        for (int i = 0; i < n; ++i)
            for (int c = 0; c < ch; ++c, p += 2)
                planar[c][i] = static_cast<float>(static_cast<int16_t>(U16(p))) * (1.0f / 32768.0f);
        pos_ += n;
        return n;
    }
    bool Seek(int64_t frame) override {
        pos_ = std::max<int64_t>(0, std::min(frame, fmt_.totalFrames));
        return true;
    }

private:
    FsbInfo info_;
    SourceFormat fmt_{};
    int64_t pos_ = 0;
};

// ── IMA ADPCM ──────────────────────────────────────────────────────

constexpr int kImaBlockFrames = 64;   // header sample + 63 nibbles (the 64th nibble is unused)
constexpr int kImaBlockBytes = 36;    // per channel

class FsbIma final : public SourceDecoder {
public:
    explicit FsbIma(const FsbInfo& info) : info_(info) {}
    bool Open(const uint8_t*, size_t) override {
        const size_t blockBytes = static_cast<size_t>(kImaBlockBytes) * info_.channels;
        blocks_ = static_cast<int64_t>(info_.dataSize / blockBytes);
        fmt_.sampleRate = info_.sampleRate;
        fmt_.channels = info_.channels;
        fmt_.totalFrames = std::min(info_.frames, blocks_ * kImaBlockFrames);
        return fmt_.totalFrames > 0;
    }
    SourceFormat Format() const override { return fmt_; }
    int Read(float* const* planar, int frames) override {
        int done = 0;
        const int ch = fmt_.channels;
        while (done < frames && pos_ < fmt_.totalFrames) {
            const int64_t block = pos_ / kImaBlockFrames;
            if (block != decoded_) {
                DecodeBlock(block);
                decoded_ = block;
            }
            const int at = static_cast<int>(pos_ % kImaBlockFrames);
            const int n = static_cast<int>(std::min<int64_t>(
                std::min(kImaBlockFrames - at, frames - done), fmt_.totalFrames - pos_));
            for (int c = 0; c < ch; ++c)
                for (int i = 0; i < n; ++i)
                    planar[c][done + i] = static_cast<float>(pcm_[c][at + i]) * (1.0f / 32768.0f);
            done += n;
            pos_ += n;
        }
        return done;
    }
    bool Seek(int64_t frame) override {
        pos_ = std::max<int64_t>(0, std::min(frame, fmt_.totalFrames));
        return true;  // every block restarts the predictor, so any block decodes on its own
    }

private:
    void DecodeBlock(int64_t block) {
        static const int16_t kStep[89] = {
            7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73,
            80, 88, 97, 107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494,
            544, 598, 658, 724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499,
            2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487,
            12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767};
        static const int8_t kIndex[16] = {-1, -1, -1, -1, 2, 4, 6, 8, -1, -1, -1, -1, 2, 4, 6, 8};
        const int ch = fmt_.channels;
        const uint8_t* b = info_.data + static_cast<size_t>(block) * kImaBlockBytes * ch;
        for (int c = 0; c < ch; ++c) {
            // Mono and stereo: a 4-byte header per channel, then 4-byte groups per channel.
            // More channels: all predictors, all step indices, then 2-byte groups per channel.
            const bool wide = ch > 2;
            int hist = static_cast<int16_t>(U16(wide ? b + 2 * c : b + 4 * c));
            int index = static_cast<int8_t>(wide ? b[2 * ch + 2 * c] : b[4 * c + 2]);
            index = std::max(0, std::min(88, index));
            pcm_[c][0] = static_cast<int16_t>(hist);
            for (int i = 1; i < kImaBlockFrames; ++i) {
                const int k = i - 1;
                const size_t at = wide ? static_cast<size_t>(4 * ch + 2 * c + (k / 4) * 2 * ch + (k % 4) / 2)
                                       : static_cast<size_t>(4 * ch + 4 * c + (k / 8) * 4 * ch + (k % 8) / 2);
                const int nibble = (b[at] >> ((k & 1) ? 4 : 0)) & 0xF;
                const int step = kStep[index];
                int delta = step >> 3;
                if (nibble & 1) delta += step >> 2;
                if (nibble & 2) delta += step >> 1;
                if (nibble & 4) delta += step;
                hist += (nibble & 8) ? -delta : delta;
                hist = std::max(-32768, std::min(32767, hist));
                index = std::max(0, std::min(88, index + kIndex[nibble]));
                pcm_[c][i] = static_cast<int16_t>(hist);
            }
        }
    }

    FsbInfo info_;
    SourceFormat fmt_{};
    int64_t blocks_ = 0;
    int64_t pos_ = 0;
    int64_t decoded_ = -1;
    int16_t pcm_[kMaxSourceChannels][kImaBlockFrames] = {};
};

// ── Any bank ───────────────────────────────────────────────────────

class FsbSource final : public SourceDecoder {
public:
    bool Open(const uint8_t* data, size_t size) override {
        FsbInfo info;
        if (!ParseFsb5(data, size, info)) return false;
        switch (static_cast<FsbCodec>(info.codec)) {
            case FsbCodec::Pcm16: inner_ = std::make_unique<FsbPcm16>(info); return inner_->Open(nullptr, 0);
            case FsbCodec::ImaAdpcm: inner_ = std::make_unique<FsbIma>(info); return inner_->Open(nullptr, 0);
            case FsbCodec::Vorbis:
                if (ConvertFsb5(data, size, converted_) != 1) return false;
                inner_ = CreateVorbisSource();
                break;
            case FsbCodec::Mpeg:
                if (ConvertFsb5(data, size, converted_) != 1) return false;
                inner_ = CreateMp3Source();
                break;
            default: return false;
        }
        inner_->SetLengthHint(lengthHint_);
        return inner_->Open(converted_.data(), converted_.size());
    }
    SourceFormat Format() const override { return inner_ ? inner_->Format() : SourceFormat{}; }
    int Read(float* const* planar, int frames) override { return inner_ ? inner_->Read(planar, frames) : 0; }
    bool Seek(int64_t frame) override { return inner_ && inner_->Seek(frame); }
    bool VorbisChannelOrder() const override { return inner_ && inner_->VorbisChannelOrder(); }

private:
    std::vector<uint8_t> converted_;  // declared first: the inner decoder reads it
    std::unique_ptr<SourceDecoder> inner_;
};

} // namespace

bool FsbVorbisSetup(uint32_t setupId, std::vector<uint8_t>& out) {
    static std::mutex mutex;  // one unpack at a time
    std::lock_guard<std::mutex> lock(mutex);
    std::vector<uint8_t> blob;
    uint32_t count = 0;
    if (!UnpackSetupTable(blob, count)) return false;
    const uint8_t* b = blob.data();
    uint32_t lo = 0, hi = count;  // sorted by id
    while (lo < hi) {
        const uint32_t mid = lo + (hi - lo) / 2;
        const uint8_t* e = b + 4 + static_cast<size_t>(mid) * 12;
        const uint32_t id = U32(e);
        if (id == setupId) {
            const uint64_t off = 4 + static_cast<uint64_t>(count) * 12 + U32(e + 4);
            const uint64_t len = U32(e + 8);
            if (off + len > blob.size()) return false;
            try {
                out.assign(b + off, b + off + len);
            } catch (const std::exception&) {
                return false;
            }
            return true;
        }
        if (id < setupId) lo = mid + 1;
        else hi = mid;
    }
    return false;
}

int ConvertFsb5(const uint8_t* data, size_t size, std::vector<uint8_t>& out) {
    FsbInfo info;
    if (!ParseFsb5(data, size, info)) return UNA_E_FORMAT;
    // Runs on a decode worker: an allocation failure is a failed load, never an exception there.
    try {
        switch (static_cast<FsbCodec>(info.codec)) {
            case FsbCodec::Pcm16:
            case FsbCodec::ImaAdpcm:
                return 0;
            case FsbCodec::Vorbis:
                return BuildOggVorbis(info, out);
            case FsbCodec::Mpeg:
                // Multichannel MPEG banks interleave several stereo streams; Unity does not
                // write them for clips of one or two channels.
                if (info.channels > 2) return UNA_E_FORMAT;
                return StripMpegFramePadding(info.data, info.dataSize, out) ? 1 : UNA_E_FORMAT;
            default:
                return UNA_E_FORMAT;
        }
    } catch (const std::exception&) {
        return UNA_E_OUT_OF_MEMORY;
    }
}

std::unique_ptr<SourceDecoder> CreateFsbSource() { return std::make_unique<FsbSource>(); }

} // namespace una
