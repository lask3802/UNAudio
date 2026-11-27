#pragma once
// Compressed / container decoders. Output is planar float at the source
// rate and source channel count. Decoders run on worker threads only.

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace una {

constexpr int kMaxSourceChannels = 8;

struct SourceFormat {
    int sampleRate = 0;
    int channels = 0;
    int64_t totalFrames = 0;
};

class SourceDecoder {
public:
    virtual ~SourceDecoder() = default;

    /// Parses headers. `data` must outlive the decoder.
    virtual bool Open(const uint8_t* data, size_t size) = 0;
    virtual SourceFormat Format() const = 0;

    /// Decodes up to `frames` frames into `planar[ch][0..frames)`.
    /// Returns frames written; 0 means end of stream.
    virtual int Read(float* const* planar, int frames) = 0;

    /// Sample-accurate seek. The next Read starts at `frame`.
    virtual bool Seek(int64_t frame) = 0;

    /// True when multichannel output is in Vorbis channel order (FL FC FR ...) instead of
    /// the WAVE order every other format uses.
    virtual bool VorbisChannelOrder() const { return false; }

    /// Length already counted by an earlier open of the same bytes, so a decoder whose
    /// container omits it (FLAC without a STREAMINFO total) need not count again. Before Open.
    void SetLengthHint(int64_t frames) { lengthHint_ = frames; }

protected:
    int64_t lengthHint_ = 0;
};

enum class SourceKind { Unknown, Vorbis, Wav, Flac, Mp3, Fsb };

/// Which implementation decodes a compressed stream.
enum class DecoderChoice {
    Software,       // the built-in decoders: identical output on every platform, sample-accurate seek
    PlatformFirst,  // the operating system's decoder when it has one for the format, else built-in
};

/// What UNA_DECODER_AUTO means on this platform. The figures behind each value are the
/// decoder=platform and decoder=built-in rows of Native~/Measurements (native_bench.txt of
/// macos_m1 and waydroid); PlatformCompatibility.md quotes them.
#if defined(__APPLE__)
// AudioToolbox decoded a long MP3 several times slower than the built-in decoder on an M1,
// and a decode-mode clip would no longer be sample-identical to the same clip streamed.
constexpr bool kAutoDecoderIsPlatform = false;
#elif defined(__ANDROID__)
// MediaCodec in Waydroid (Android 13, x86_64) decoded long Vorbis and MP3 clips several
// times slower than the built-in decoders and adds a cost per clip, whatever its length,
// that dwarfs the decode of a short effect. Not measured on a phone.
constexpr bool kAutoDecoderIsPlatform = false;
#else
constexpr bool kAutoDecoderIsPlatform = false;  // no platform decoder
#endif

/// Identifies the container from its content (never the file name).
SourceKind DetectSourceKind(const uint8_t* data, size_t size);
std::unique_ptr<SourceDecoder> CreateSourceDecoder(const uint8_t* data, size_t size, int64_t lengthHint = 0,
                                                   DecoderChoice choice = DecoderChoice::Software);

/// How the built-in decoder lays out an MPEG audio stream: where each frame is, and which
/// part of the raw decode is the clip (gapless trimming from a LAME/Lavf tag). A platform
/// decoder fed frame by frame uses it to produce the same timeline.
struct Mp3Layout {
    int sampleRate = 0;
    int channels = 0;
    int samplesPerFrame = 0;
    int64_t delay = 0;          // raw frames dropped from the start
    int64_t totalFrames = 0;    // clip length after trimming
    std::vector<uint32_t> offsets;  // byte offset of every audio frame
    std::vector<uint32_t> sizes;
};
bool Mp3ReadLayout(const uint8_t* data, size_t size, Mp3Layout& out);

/// The operating system's decoder for this data, opened: AudioToolbox (MP3) on Apple
/// platforms, MediaCodec (Vorbis, MP3) on Android. Null when the platform has none for the
/// format or it refused the stream. Meant for decoding a clip from start to end: seeking
/// restarts the decoder and is only exact to the frame the platform makes it.
std::unique_ptr<SourceDecoder> CreatePlatformDecoder(const uint8_t* data, size_t size);
/// Name of the platform decoder that would take this data ("AudioToolbox", "MediaCodec"), or null.
const char* PlatformDecoderName(SourceKind kind);

/// Offset of the first byte after any leading ID3v2 tags (FLAC and MP3 may carry them);
/// `size` when a tag runs past the end.
size_t SkipId3v2(const uint8_t* data, size_t size);
/// MPEG audio Layer III: a valid frame header right after the ID3v2 tags, followed by
/// a consistent second header (or the end of the data).
bool IsMp3Stream(const uint8_t* data, size_t size);

} // namespace una
