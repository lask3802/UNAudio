#pragma once
// FSB5 (FMOD Sample Bank): the container Unity writes every imported AudioClip into,
// whatever the import settings. One clip = one bank with one sample.

#include <cstddef>
#include <cstdint>
#include <vector>

namespace una {

/// FMOD_SOUND_FORMAT values found in Unity builds. Other codecs (console ADPCM, AT9, XMA,
/// Opus...) are recognised by ParseFsb5 but have no decoder here.
enum class FsbCodec : int {
    Pcm16 = 2,      // Unity "PCM"
    ImaAdpcm = 7,   // Unity "ADPCM"
    Mpeg = 11,      // Unity "MP3" (mobile targets only)
    Vorbis = 15,    // Unity "Vorbis"
};

struct FsbInfo {
    int codec = 0;              // raw FMOD_SOUND_FORMAT
    int channels = 0;
    int sampleRate = 0;
    int64_t frames = 0;         // length the bank declares
    const uint8_t* data = nullptr;   // sample data of the first sample
    size_t dataSize = 0;
    uint32_t vorbisSetupId = 0; // CRC-32 of the Vorbis setup header FMOD left out
    bool hasVorbisSetup = false;
    bool bigEndian = false;
};

bool IsFsb5(const uint8_t* data, size_t size);
/// Parses the bank header and its first sample. Never reads outside [data, data + size).
bool ParseFsb5(const uint8_t* data, size_t size, FsbInfo& out);
/// True when this build can decode the codec.
bool FsbCodecSupported(int codec);

/// Rewrites a bank whose codec needs a standard container to be decoded:
///   Vorbis -> Ogg Vorbis (setup header restored from the embedded FMOD table, granule
///             positions rebuilt so length and seeking are exact),
///   MPEG   -> a plain MPEG audio stream (FMOD's per-frame padding removed).
/// Returns 1 and fills `out`; 0 when the bank decodes in place (PCM, ADPCM) and `out` is
/// untouched; a negative una_result on failure.
int ConvertFsb5(const uint8_t* data, size_t size, std::vector<uint8_t>& out);

/// FSB5 Vorbis setup header (starts with "\x05vorbis") for a setup id, or false if FMOD's
/// table has no such entry. Thread-safe; the table is unpacked on first use.
bool FsbVorbisSetup(uint32_t setupId, std::vector<uint8_t>& out);

/// Vendor string of the Ogg streams ConvertFsb5 writes; the Vorbis decoder uses it to tell
/// FMOD's channel order (WAVE) from the Vorbis one.
constexpr char kFsbVorbisVendor[] = "UNAudio FSB5";

// Implemented next to the decoders they share code with.
/// Block flag of every mode in a Vorbis setup, read from a header-only Ogg stream.
bool VorbisReadModes(const uint8_t* oggHeaders, size_t size, int& modeCount, uint8_t blockFlags[64],
                     int& blockSize0, int& blockSize1);
/// Copies the MPEG audio frames of an FSB5 sample without the zero padding between them.
bool StripMpegFramePadding(const uint8_t* data, size_t size, std::vector<uint8_t>& out);

} // namespace una
