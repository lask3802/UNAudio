// MP3 through AudioToolbox (ExtAudioFile over the clip's memory): the system decoder of
// iOS and macOS. AudioToolbox has no Vorbis decoder, so Vorbis stays with the built-in one.
//
// Timeline: AudioToolbox removes the MP3 decoder's own 529-frame delay from the start of the
// stream; the built-in decoder and Unity's decoder do not (measured on macOS 26.3: -529 frames
// against both, same frame count). For a stream without a LAME/Lavf tag, which is what Unity's
// FSB5 banks hold, those frames are put back as silence so a clip lines up the same whichever
// decoder made it. A tagged stream is trimmed by its tag in both decoders and needs nothing.

#include "../../Decode/SourceDecoder.h"

#include <AudioToolbox/AudioToolbox.h>

#include <algorithm>
#include <cstring>
#include <vector>

namespace una {

namespace {

constexpr int64_t kAppleMp3Lead = 529;

class AudioToolboxSource final : public SourceDecoder {
public:
    ~AudioToolboxSource() override {
        if (ext_) ExtAudioFileDispose(ext_);
        if (file_) AudioFileClose(file_);
    }

    bool Open(const uint8_t* data, size_t size) override {
        data_ = data;
        size_ = size;
        if (AudioFileOpenWithCallbacks(this, &ReadProc, nullptr, &SizeProc, nullptr, kAudioFileMP3Type, &file_) != noErr)
            return false;
        if (ExtAudioFileWrapAudioFileID(file_, false, &ext_) != noErr) return false;

        AudioStreamBasicDescription in{};
        UInt32 n = sizeof(in);
        if (ExtAudioFileGetProperty(ext_, kExtAudioFileProperty_FileDataFormat, &n, &in) != noErr) return false;
        const int channels = static_cast<int>(in.mChannelsPerFrame);
        if (channels < 1 || channels > 2 || in.mSampleRate <= 0) return false;

        AudioStreamBasicDescription out{};
        out.mSampleRate = in.mSampleRate;  // no rate conversion here: the pipeline resamples
        out.mFormatID = kAudioFormatLinearPCM;
        out.mFormatFlags = kAudioFormatFlagsNativeFloatPacked;
        out.mBitsPerChannel = 32;
        out.mChannelsPerFrame = in.mChannelsPerFrame;
        out.mBytesPerFrame = 4 * in.mChannelsPerFrame;
        out.mFramesPerPacket = 1;
        out.mBytesPerPacket = out.mBytesPerFrame;
        if (ExtAudioFileSetProperty(ext_, kExtAudioFileProperty_ClientDataFormat, sizeof(out), &out) != noErr)
            return false;

        SInt64 frames = 0;
        n = sizeof(frames);
        if (ExtAudioFileGetProperty(ext_, kExtAudioFileProperty_FileLengthFrames, &n, &frames) != noErr || frames <= 0)
            return false;
        // Length and trimming as the built-in decoder has them, so both give the same clip.
        Mp3Layout layout;
        if (!Mp3ReadLayout(data, size, layout) || layout.channels != channels) return false;
        // A tagged MPEG-2/2.5 stream (576-frame packets) comes out 125 frames off the built-in
        // decoder's trimming (measured, 22.05 kHz mono LAME file): leave those to the built-in one.
        if (layout.delay != 0 && layout.samplesPerFrame != 1152) return false;
        lead_ = layout.delay == 0 ? kAppleMp3Lead : 0;
        fmt_.sampleRate = layout.sampleRate;
        fmt_.channels = channels;
        fmt_.totalFrames = std::min<int64_t>(layout.totalFrames, frames + lead_);
        return fmt_.totalFrames > 0;
    }

    SourceFormat Format() const override { return fmt_; }

    int Read(float* const* planar, int frames) override {
        const int ch = fmt_.channels;
        int done = 0;
        while (done < frames && pos_ < fmt_.totalFrames) {
            if (pos_ < lead_) {
                const int n = static_cast<int>(std::min<int64_t>(frames - done, lead_ - pos_));
                for (int c = 0; c < ch; ++c) std::fill(planar[c] + done, planar[c] + done + n, 0.0f);
                done += n;
                pos_ += n;
                continue;
            }
            const int want = static_cast<int>(std::min<int64_t>(frames - done, fmt_.totalFrames - pos_));
            buf_.resize(static_cast<size_t>(want) * ch);
            AudioBufferList list{};
            list.mNumberBuffers = 1;
            list.mBuffers[0].mNumberChannels = static_cast<UInt32>(ch);
            list.mBuffers[0].mDataByteSize = static_cast<UInt32>(buf_.size() * sizeof(float));
            list.mBuffers[0].mData = buf_.data();
            UInt32 got = static_cast<UInt32>(want);
            if (ExtAudioFileRead(ext_, &got, &list) != noErr || got == 0) break;
            const float* s = buf_.data();
            for (UInt32 i = 0; i < got; ++i)
                for (int c = 0; c < ch; ++c) planar[c][done + static_cast<int>(i)] = *s++;
            done += static_cast<int>(got);
            pos_ += got;
        }
        return done;
    }

    bool Seek(int64_t frame) override {
        frame = std::max<int64_t>(0, std::min(frame, fmt_.totalFrames));
        if (ExtAudioFileSeek(ext_, std::max<int64_t>(0, frame - lead_)) != noErr) return false;
        pos_ = frame;
        return true;
    }

private:
    static OSStatus ReadProc(void* user, SInt64 position, UInt32 request, void* buffer, UInt32* actual) {
        auto* self = static_cast<AudioToolboxSource*>(user);
        *actual = 0;
        if (position < 0 || static_cast<uint64_t>(position) >= self->size_) return noErr;  // end of data
        const size_t n = std::min<size_t>(request, self->size_ - static_cast<size_t>(position));
        std::memcpy(buffer, self->data_ + position, n);
        *actual = static_cast<UInt32>(n);
        return noErr;
    }
    static SInt64 SizeProc(void* user) { return static_cast<SInt64>(static_cast<AudioToolboxSource*>(user)->size_); }

    const uint8_t* data_ = nullptr;
    size_t size_ = 0;
    AudioFileID file_ = nullptr;
    ExtAudioFileRef ext_ = nullptr;
    SourceFormat fmt_{};
    int64_t pos_ = 0;
    int64_t lead_ = 0;  // silent frames standing in for the decoder delay AudioToolbox drops
    std::vector<float> buf_;
};

} // namespace

const char* PlatformDecoderName(SourceKind kind) { return kind == SourceKind::Mp3 ? "AudioToolbox" : nullptr; }

std::unique_ptr<SourceDecoder> CreatePlatformDecoder(const uint8_t* data, size_t size) {
    if (DetectSourceKind(data, size) != SourceKind::Mp3) return nullptr;
    auto dec = std::make_unique<AudioToolboxSource>();
    if (!dec->Open(data, size)) return nullptr;
    return dec;
}

} // namespace una
