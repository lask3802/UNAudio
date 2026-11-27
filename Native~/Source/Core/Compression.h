#pragma once
// Block decompressors for Unity archives: LZ4 (chunk-based bundles, block tables) and
// LZMA1 (the default whole-bundle compression, and the embedded Vorbis setup table).
// Both validate every length against the buffers they were given; a corrupt stream
// returns false, it never reads or writes out of bounds.

#include <cstddef>
#include <cstdint>
#include <memory>

namespace una {

/// LZ4 block format. Succeeds only if exactly `dstSize` bytes were produced.
bool Lz4Decode(const uint8_t* src, size_t srcSize, uint8_t* dst, size_t dstSize);

/// Supplies compressed bytes: writes up to `cap` bytes to `dst`, returns the count (0 = end).
using LzmaReadFn = size_t (*)(void* user, uint8_t* dst, size_t cap);

/// Raw LZMA1 stream (no .lzma header): `props` is the 5-byte property block (lc/lp/pb byte,
/// little-endian dictionary size). Decodes a stream of `unpackedSize` bytes and copies the
/// range [keepFrom, keepFrom + keepSize) to `out`, stopping as soon as that range is complete,
/// so only the dictionary window is held in memory, not the whole output.
bool LzmaDecode(const uint8_t props[5], LzmaReadFn read, void* user, uint64_t unpackedSize,
                uint64_t keepFrom, uint8_t* out, size_t keepSize);

using LzmaWriteFn = bool (*)(void* user, size_t rangeIndex, const uint8_t* data, size_t size);

/// A raw LZMA1 stream decoded forwards, a range at a time. LZMA has no random access; this
/// keeps the decoder between reads, so ranges asked for in ascending order cost one pass over
/// the stream however many there are. Only the dictionary window is held, and it grows with
/// the output.
class LzmaStream {
public:
    LzmaStream();
    ~LzmaStream();
    LzmaStream(const LzmaStream&) = delete;
    LzmaStream& operator=(const LzmaStream&) = delete;

    /// Starts at the beginning of a stream of `unpackedSize` bytes. `read` and `user` must
    /// stay valid while the stream is read. False: unusable properties, or out of memory.
    bool Open(const uint8_t props[5], LzmaReadFn read, void* user, uint64_t unpackedSize);
    /// Bytes decoded so far.
    uint64_t Position() const;
    /// Whether a range starting at `from` can be read without starting over: it lies ahead,
    /// or still inside the window behind the position.
    bool Holds(uint64_t from) const;
    /// Hands [from, from + size) to `write`, a chunk at a time, decoding up to its end.
    /// False when the stream is damaged or ends early, `write` refuses, or !Holds(from);
    /// after a decoding failure the stream has to be opened again.
    bool Read(uint64_t from, uint64_t size, LzmaWriteFn write, void* writeUser, size_t rangeIndex = 0);

private:
    struct State;
    std::unique_ptr<State> s_;
};

/// One pass over a stream for several ranges of its output. `ranges` are ascending and do not
/// overlap. Their bytes are handed to `write` in order, a chunk at a time, so the caller's
/// buffers grow with data that really came out of the stream and never from a size the
/// stream merely declares. `write` returns false to stop (the decode then fails).
struct LzmaRange {
    uint64_t from;
    uint64_t size;
};
bool LzmaDecodeRanges(const uint8_t props[5], LzmaReadFn read, void* readUser, uint64_t unpackedSize,
                      const LzmaRange* ranges, size_t rangeCount, LzmaWriteFn write, void* writeUser);

/// Convenience for an in-memory stream.
bool LzmaDecode(const uint8_t props[5], const uint8_t* src, size_t srcSize, uint64_t unpackedSize,
                uint64_t keepFrom, uint8_t* out, size_t keepSize);

/// zlib/PNG CRC-32 (reflected 0xEDB88320).
uint32_t Crc32(const uint8_t* data, size_t size);

} // namespace una
