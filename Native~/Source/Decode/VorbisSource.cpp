// Ogg Vorbis via stb_vorbis (pull API, in-memory). Sample-accurate seek.

#include "SourceDecoder.h"
#include "Fsb.h"

#include <climits>
#include <cstring>
#include <mutex>

#define STB_VORBIS_NO_STDIO
#define UNA_STB_CRC_INIT_ONCE  // see Open()
#define STB_VORBIS_MAX_CHANNELS 8
#if defined(_MSC_VER)
#  pragma warning(push)
#  pragma warning(disable : 4244 4245 4456 4457 4701 4100 4189 4996)
#elif defined(__GNUC__)
#  pragma GCC diagnostic push
#  pragma GCC diagnostic ignored "-Wunused-value"
#  pragma GCC diagnostic ignored "-Wunused-parameter"
#  pragma GCC diagnostic ignored "-Wsign-compare"
#  pragma GCC diagnostic ignored "-Wmisleading-indentation"
#  if !defined(__clang__)
#    pragma GCC diagnostic ignored "-Wmaybe-uninitialized"
#  endif
#endif
#include "../../ThirdParty/stb_vorbis.c"
#if defined(_MSC_VER)
#  pragma warning(pop)
#elif defined(__GNUC__)
#  pragma GCC diagnostic pop
#endif

namespace una {

namespace {
// stb_vorbis' CRC table is global; build it once, before any decoder reads it.
void InitStbCrcOnce() {
    static std::once_flag once;
    std::call_once(once, crc32_init);
}
} // namespace

class VorbisSource final : public SourceDecoder {
public:
    ~VorbisSource() override {
        if (v_) stb_vorbis_close(v_);
    }

    bool Open(const uint8_t* data, size_t size) override {
        if (!data || size < 4 || size > static_cast<size_t>(INT_MAX)) return false;
        InitStbCrcOnce();
        int err = 0;
        v_ = stb_vorbis_open_memory(data, static_cast<int>(size), &err, nullptr);
        if (!v_) return false;
        stb_vorbis_info info = stb_vorbis_get_info(v_);
        if (info.channels < 1 || info.channels > kMaxSourceChannels || info.sample_rate == 0) return false;
        fmt_.sampleRate = static_cast<int>(info.sample_rate);
        fmt_.channels = info.channels;
        const unsigned int len = stb_vorbis_stream_length_in_samples(v_);
        if (len == 0 || len == 0xffffffffu) return false;
        fmt_.totalFrames = static_cast<int64_t>(len);
        // Streams rebuilt from an FSB5 bank keep FMOD's channel order, which is the WAVE one.
        vorbisOrder_ = !(v_->vendor && std::strcmp(v_->vendor, kFsbVorbisVendor) == 0);
        return true;
    }

    bool VorbisChannelOrder() const override { return vorbisOrder_; }

    SourceFormat Format() const override { return fmt_; }

    int Read(float* const* planar, int frames) override {
        if (!v_ || frames <= 0) return 0;
        // stb wants float** (non-const); our pointers are writable.
        return stb_vorbis_get_samples_float(v_, fmt_.channels, const_cast<float**>(planar), frames);
    }

    bool Seek(int64_t frame) override {
        if (!v_) return false;
        if (frame <= 0) return stb_vorbis_seek_start(v_) != 0;
        if (frame >= fmt_.totalFrames) frame = fmt_.totalFrames;
        if (stb_vorbis_seek(v_, static_cast<unsigned int>(frame)) != 0) return true;
        // A damaged stream can make a seek fail part way. Leave the decoder at the start, in a
        // state every later Read and Seek can rely on, and report the failure.
        stb_vorbis_seek_start(v_);
        return false;
    }

private:
    stb_vorbis* v_ = nullptr;
    SourceFormat fmt_{};
    bool vorbisOrder_ = true;
};

std::unique_ptr<SourceDecoder> CreateVorbisSource() { return std::make_unique<VorbisSource>(); }

bool VorbisReadModes(const uint8_t* oggHeaders, size_t size, int& modeCount, uint8_t blockFlags[64],
                     int& blockSize0, int& blockSize1) {
    if (!oggHeaders || size < 4 || size > static_cast<size_t>(INT_MAX)) return false;
    InitStbCrcOnce();
    int err = 0;
    // A stream with the three header packets and no audio opens fine: only the first
    // frame pump fails, which stb_vorbis_open_memory ignores.
    stb_vorbis* v = stb_vorbis_open_memory(oggHeaders, static_cast<int>(size), &err, nullptr);
    if (!v) return false;
    modeCount = v->mode_count;
    const bool ok = modeCount >= 1 && modeCount <= 64;
    if (ok) {
        for (int i = 0; i < modeCount; ++i) blockFlags[i] = v->mode_config[i].blockflag;
        blockSize0 = v->blocksize_0;
        blockSize1 = v->blocksize_1;
    }
    stb_vorbis_close(v);
    return ok;
}

} // namespace una
