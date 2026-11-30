// Vorbis and MP3 through Android's MediaCodec (NDK AMediaCodec), fed packet by packet from
// the clip's memory. On current devices these are Google's software codecs running in the
// media codec service, not hardware: the data crosses to another process and back.
//
// Timeline: a Vorbis packet stream decodes to the frames the Ogg granule positions say; the
// MP3 codec drops its own 529-frame decoder delay from the start and pads the end with as
// many, where the built-in decoder and Unity's keep them, so those frames are put back as
// silence. Both were checked against the built-in decoders (see PlatformCompatibility.md).
// Seeking restarts the codec and decodes forward: this decoder is for whole-clip decodes.

#include "../../Decode/Fsb.h"
#include "../../Decode/SourceDecoder.h"

#include <media/NdkMediaCodec.h>
#include <media/NdkMediaFormat.h>

#include <algorithm>
#include <cstring>
#include <deque>
#include <vector>

namespace una {

namespace {

constexpr int64_t kMp3CodecLead = 529;
constexpr int64_t kDequeueTimeoutUs = 10000;
constexpr int kMaxIdlePolls = 300;  // 3 s without input accepted or output produced: give up

struct Packet {
    const uint8_t* data;
    size_t size;
};

uint32_t LE32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) | (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

// Packets of an Ogg stream in memory. A packet inside one page is used in place; one that
// spans pages is assembled in `spill`. `lastGranule`: stream length in frames.
bool ReadOggPackets(const uint8_t* d, size_t size, std::vector<Packet>& packets,
                    std::deque<std::vector<uint8_t>>& spill, int64_t& lastGranule) {
    size_t pos = 0;
    std::vector<uint8_t> open;  // packet continued from the previous page
    bool continuing = false;
    lastGranule = 0;
    while (size - pos >= 27 && std::memcmp(d + pos, "OggS", 4) == 0) {
        const uint8_t* page = d + pos;
        const int segments = page[26];
        if (size - pos < static_cast<size_t>(27 + segments)) return false;
        size_t body = 0;
        for (int i = 0; i < segments; ++i) body += page[27 + i];
        if (size - pos - 27 - segments < body) return false;
        const int64_t granule = static_cast<int64_t>(static_cast<uint64_t>(LE32(page + 6)) |
                                                     (static_cast<uint64_t>(LE32(page + 10)) << 32));
        if (granule > 0) lastGranule = granule;
        const uint8_t* p = page + 27 + segments;
        size_t start = 0, len = 0;
        for (int i = 0; i < segments; ++i) {
            const int lace = page[27 + i];
            len += static_cast<size_t>(lace);
            if (lace == 255) continue;  // the packet goes on
            if (continuing) {
                open.insert(open.end(), p + start, p + start + len);
                spill.push_back(std::move(open));
                open.clear();
                packets.push_back({spill.back().data(), spill.back().size()});
                continuing = false;
            } else {
                packets.push_back({p + start, len});
            }
            start += len;
            len = 0;
        }
        if (len > 0) {  // the last packet of the page continues on the next one
            open.insert(open.end(), p + start, p + start + len);
            continuing = true;
        }
        pos += 27 + static_cast<size_t>(segments) + body;
    }
    return packets.size() > 3;
}

class MediaCodecSource final : public SourceDecoder {
public:
    ~MediaCodecSource() override { Stop(); }

    bool Open(const uint8_t* data, size_t size) override {
        const SourceKind kind = DetectSourceKind(data, size);
        if (kind == SourceKind::Vorbis) {
            int64_t frames = 0;
            if (!ReadOggPackets(data, size, packets_, spill_, frames)) return false;
            const Packet& id = packets_[0];
            if (id.size < 30 || std::memcmp(id.data, "\x01vorbis", 7) != 0) return false;
            if (packets_[2].size < 7 || std::memcmp(packets_[2].data, "\x05vorbis", 7) != 0) return false;
            fmt_.channels = id.data[11];
            fmt_.sampleRate = static_cast<int>(LE32(id.data + 12));
            // The codec hands the channels over in stream order (checked against the built-in
            // decoder with a 6-channel clip): Vorbis order, unless the stream was rebuilt from an
            // FSB5 bank, which the vendor string of the comment header says.
            const Packet& comment = packets_[1];
            const size_t vendorBytes = sizeof(kFsbVorbisVendor) - 1;
            vorbisOrder_ = !(comment.size >= 11 + vendorBytes && LE32(comment.data + 7) == vendorBytes &&
                             std::memcmp(comment.data + 11, kFsbVorbisVendor, vendorBytes) == 0);
            fmt_.totalFrames = frames;
            mime_ = "audio/vorbis";
            firstAudio_ = 3;
            vorbis_ = true;
        } else if (kind == SourceKind::Mp3) {
            Mp3Layout layout;
            if (!Mp3ReadLayout(data, size, layout)) return false;
            for (size_t i = 0; i < layout.offsets.size(); ++i)
                packets_.push_back({data + layout.offsets[i], layout.sizes[i]});
            fmt_.channels = layout.channels;
            fmt_.sampleRate = layout.sampleRate;
            fmt_.totalFrames = layout.totalFrames;
            mime_ = "audio/mpeg";
            // Wanted frame i is raw frame i + delay; the codec's frame n is raw frame n + 529.
            leadSilence_ = std::max<int64_t>(0, kMp3CodecLead - layout.delay);
            skipCodec_ = std::max<int64_t>(0, layout.delay - kMp3CodecLead);
        } else {
            return false;
        }
        if (fmt_.channels < 1 || fmt_.channels > kMaxSourceChannels || fmt_.sampleRate <= 0 || fmt_.totalFrames <= 0)
            return false;
        return Start();
    }

    SourceFormat Format() const override { return fmt_; }
    bool VorbisChannelOrder() const override { return vorbisOrder_; }

    int Read(float* const* planar, int frames) override {
        const int ch = fmt_.channels;
        int done = 0;
        while (done < frames && pos_ < fmt_.totalFrames) {
            if (pos_ < leadSilence_) {
                const int n = static_cast<int>(std::min<int64_t>(frames - done, leadSilence_ - pos_));
                for (int c = 0; c < ch; ++c) std::fill(planar[c] + done, planar[c] + done + n, 0.0f);
                done += n;
                pos_ += n;
                continue;
            }
            const size_t have = (pcm_.size() - pcmRead_) / static_cast<size_t>(ch);
            if (have == 0) {
                if (!Pump()) break;
                continue;
            }
            const int n = static_cast<int>(std::min<int64_t>(
                std::min<int64_t>(frames - done, static_cast<int64_t>(have)), fmt_.totalFrames - pos_));
            const float* s = pcm_.data() + pcmRead_;
            for (int i = 0; i < n; ++i)
                for (int c = 0; c < ch; ++c) planar[c][done + i] = *s++;
            pcmRead_ += static_cast<size_t>(n) * ch;
            done += n;
            pos_ += n;
        }
        return done;
    }

    bool Seek(int64_t frame) override {
        frame = std::max<int64_t>(0, std::min(frame, fmt_.totalFrames));
        if (frame < pos_ || !codec_) {
            Stop();
            if (!Start()) return false;
        }
        // Decode forward to the frame, dropping what comes before it.
        std::vector<float> scratch(static_cast<size_t>(2048) * fmt_.channels);
        float* pl[kMaxSourceChannels];
        for (int c = 0; c < fmt_.channels; ++c) pl[c] = scratch.data() + static_cast<size_t>(c) * 2048;
        while (pos_ < frame) {
            const int n = Read(pl, static_cast<int>(std::min<int64_t>(2048, frame - pos_)));
            if (n <= 0) return false;
        }
        return true;
    }

private:
    bool Start() {
        codec_ = AMediaCodec_createDecoderByType(mime_);
        if (!codec_) return false;
        AMediaFormat* format = AMediaFormat_new();
        AMediaFormat_setString(format, AMEDIAFORMAT_KEY_MIME, mime_);
        AMediaFormat_setInt32(format, AMEDIAFORMAT_KEY_SAMPLE_RATE, fmt_.sampleRate);
        AMediaFormat_setInt32(format, AMEDIAFORMAT_KEY_CHANNEL_COUNT, fmt_.channels);
        if (vorbis_) {
            // Codec-specific data: the identification header and the setup header.
            AMediaFormat_setBuffer(format, "csd-0", packets_[0].data, packets_[0].size);
            AMediaFormat_setBuffer(format, "csd-1", packets_[2].data, packets_[2].size);
        }
        const media_status_t configured = AMediaCodec_configure(codec_, format, nullptr, nullptr, 0);
        AMediaFormat_delete(format);
        if (configured != AMEDIA_OK || AMediaCodec_start(codec_) != AMEDIA_OK) {
            Stop();
            return false;
        }
        next_ = firstAudio_;
        inputEnded_ = outputEnded_ = false;
        outChannels_ = fmt_.channels;
        outFloat_ = false;
        pcm_.clear();
        pcmRead_ = 0;
        skipLeft_ = skipCodec_;
        pos_ = 0;
        return true;
    }

    void Stop() {
        if (!codec_) return;
        AMediaCodec_stop(codec_);
        AMediaCodec_delete(codec_);
        codec_ = nullptr;
    }

    // Gives the codec the next packet if it will take one and collects decoded frames.
    // Returns false once the stream has ended or the codec stopped responding.
    bool Pump() {
        if (!codec_ || outputEnded_) return false;
        if (pcmRead_ > 0) {
            pcm_.erase(pcm_.begin(), pcm_.begin() + static_cast<std::ptrdiff_t>(pcmRead_));
            pcmRead_ = 0;
        }
        for (int idle = 0; idle < kMaxIdlePolls; ++idle) {
            bool progressed = false;
            if (!inputEnded_) {
                const ssize_t in = AMediaCodec_dequeueInputBuffer(codec_, 0);
                if (in >= 0) {
                    size_t capacity = 0;
                    uint8_t* buffer = AMediaCodec_getInputBuffer(codec_, static_cast<size_t>(in), &capacity);
                    if (next_ >= packets_.size()) {
                        AMediaCodec_queueInputBuffer(codec_, static_cast<size_t>(in), 0, 0, 0,
                                                     AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM);
                        inputEnded_ = true;
                    } else {
                        const Packet& k = packets_[next_];
                        // Android's Vorbis decoders expect what its Ogg extractor delivers: the
                        // packet followed by a 32-bit count of valid frames on the page, -1 = unknown.
                        const size_t extra = vorbis_ ? 4 : 0;
                        if (!buffer || k.size + extra > capacity) return false;
                        std::memcpy(buffer, k.data, k.size);
                        if (vorbis_) std::memset(buffer + k.size, 0xFF, 4);
                        const int64_t ptsUs = static_cast<int64_t>(next_) * 1000;
                        AMediaCodec_queueInputBuffer(codec_, static_cast<size_t>(in), 0, k.size + extra,
                                                     static_cast<uint64_t>(ptsUs), 0);
                        ++next_;
                    }
                    progressed = true;
                }
            }
            AMediaCodecBufferInfo info{};
            const ssize_t out = AMediaCodec_dequeueOutputBuffer(codec_, &info, progressed ? 0 : kDequeueTimeoutUs);
            if (out >= 0) {
                size_t capacity = 0;
                const uint8_t* buffer = AMediaCodec_getOutputBuffer(codec_, static_cast<size_t>(out), &capacity);
                if (buffer && info.size > 0) Append(buffer + info.offset, static_cast<size_t>(info.size));
                const bool eos = (info.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) != 0;
                AMediaCodec_releaseOutputBuffer(codec_, static_cast<size_t>(out), false);
                if (eos) outputEnded_ = true;
                if (!pcm_.empty() || eos) return !pcm_.empty();
                progressed = true;
            } else if (out == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED) {
                AMediaFormat* f = AMediaCodec_getOutputFormat(codec_);
                int32_t v = 0;
                if (AMediaFormat_getInt32(f, AMEDIAFORMAT_KEY_CHANNEL_COUNT, &v) && v > 0) outChannels_ = v;
                // 2 = 16-bit (the default), 4 = float.
                if (AMediaFormat_getInt32(f, "pcm-encoding", &v)) outFloat_ = v == 4;
                AMediaFormat_delete(f);
                if (outChannels_ != fmt_.channels) return false;
                progressed = true;
            } else if (out == AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED) {
                progressed = true;
            } else if (out != AMEDIACODEC_INFO_TRY_AGAIN_LATER) {
                return false;  // codec error
            }
            if (progressed) idle = 0;
        }
        return false;
    }

    void Append(const uint8_t* bytes, size_t size) {
        const size_t ch = static_cast<size_t>(fmt_.channels);
        const size_t sampleBytes = outFloat_ ? 4 : 2;
        size_t frames = size / (sampleBytes * ch);
        size_t at = 0;
        if (skipLeft_ > 0) {
            const size_t drop = static_cast<size_t>(std::min<int64_t>(skipLeft_, static_cast<int64_t>(frames)));
            skipLeft_ -= static_cast<int64_t>(drop);
            at = drop * ch;
            frames -= drop;
        }
        const size_t samples = frames * ch;
        const size_t base = pcm_.size();
        pcm_.resize(base + samples);
        if (outFloat_) {
            std::memcpy(pcm_.data() + base, bytes + at * 4, samples * 4);
        } else {
            for (size_t i = 0; i < samples; ++i) {
                const uint8_t* s = bytes + (at + i) * 2;
                pcm_[base + i] = static_cast<float>(static_cast<int16_t>(s[0] | (s[1] << 8))) * (1.0f / 32768.0f);
            }
        }
    }

    AMediaCodec* codec_ = nullptr;
    const char* mime_ = nullptr;
    bool vorbis_ = false;
    bool vorbisOrder_ = false;
    std::vector<Packet> packets_;
    std::deque<std::vector<uint8_t>> spill_;
    size_t firstAudio_ = 0;
    size_t next_ = 0;
    bool inputEnded_ = false, outputEnded_ = false;
    int outChannels_ = 0;
    bool outFloat_ = false;
    SourceFormat fmt_{};
    int64_t pos_ = 0;
    int64_t leadSilence_ = 0;   // frames of silence before the codec's first frame
    int64_t skipCodec_ = 0;     // codec frames dropped from the start
    int64_t skipLeft_ = 0;
    std::vector<float> pcm_;    // decoded, interleaved, not yet read
    size_t pcmRead_ = 0;
};

} // namespace

const char* PlatformDecoderName(SourceKind kind) {
    return kind == SourceKind::Vorbis || kind == SourceKind::Mp3 ? "MediaCodec" : nullptr;
}

std::unique_ptr<SourceDecoder> CreatePlatformDecoder(const uint8_t* data, size_t size) {
    if (!PlatformDecoderName(DetectSourceKind(data, size))) return nullptr;
    auto dec = std::make_unique<MediaCodecSource>();
    if (!dec->Open(data, size)) return nullptr;
    return dec;
}

} // namespace una
