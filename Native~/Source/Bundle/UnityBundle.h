#pragma once
// Reads Unity AssetBundles (UnityFS archives) far enough to get at the AudioClips inside:
// the archive directory, the object table of the serialized file, and each clip's FSB5
// bank in the .resource node. Unity itself is not involved, so a clip can be loaded
// without the bundle being loaded by AssetBundle.LoadFromFile, and without Unity's audio.
//
// Supported: UnityFS format 6-8, blocks stored raw, LZ4/LZ4HC (ChunkBasedCompression) or
// LZMA (the BuildAssetBundleOptions.None default), serialized file format 22, with or
// without type trees. Read here: bundles built by Unity 6000.3.21f1 (the test fixtures) and
// by 6000.0.47f1 to 6000.0.60f1 (a production project's Android and iOS bundles; see
// Native~/Measurements). Any other serialized file format, or UnityFS format, is refused
// with UNA_E_FORMAT; which editors write which is not established here. Not supported:
// encrypted archives (Unity China), big-endian targets, UnityWeb/UnityRaw archives.
//
// A file is not trusted: see the limits at the top of UnityBundle.cpp and UnpackBudget below.

#include "Core/Compression.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace una {

/// Random-access bytes a bundle is read from. Read is thread-safe.
class ByteSource {
public:
    virtual ~ByteSource() = default;
    virtual uint64_t Size() const = 0;
    /// Reads exactly `size` bytes at `offset`, or returns false.
    virtual bool Read(uint64_t offset, void* dst, size_t size) = 0;
};

/// A file, or the `length` bytes at `offset` inside one (a bundle appended to or packed in
/// another file). length 0 = to the end of the file. A "jar:file://<zip>!/<entry>" path, as
/// Android gives for StreamingAssets, opens that entry in place if the zip stores it
/// uncompressed.
std::unique_ptr<ByteSource> OpenFileSource(const char* utf8Path, uint64_t offset, uint64_t length);
/// Memory: copied, or borrowed (it must then outlive every user of the source).
std::unique_ptr<ByteSource> OpenMemorySource(const uint8_t* data, size_t size, bool copy);

struct BundleClip {
    std::string name;            // AudioClip.name
    std::string path;            // asset path as the bundle stores it (lower case), may be empty
    std::string resource;        // Unity path of the file holding the data ("archive:/CAB-.../CAB-....resource")
    int64_t pathId = 0;
    int loadType = 0;            // Unity AudioClipLoadType
    int compressionFormat = 0;   // Unity AudioCompressionFormat
    int channels = 0;
    int frequency = 0;
    int bitsPerSample = 0;
    float lengthSeconds = 0.0f;
    uint64_t offset = 0;         // of the FSB5 bank inside the resource node
    uint64_t size = 0;
    int node = -1;               // archive node holding the bank; -1 when it is not in this archive
};

class UnityBundle {
public:
    /// Parses the archive directory and the object table. `error` receives a una_result.
    static std::shared_ptr<UnityBundle> Open(std::unique_ptr<ByteSource> source, int& error);

    const std::vector<BundleClip>& Clips() const { return clips_; }
    /// Index of a clip by asset path, file name (with or without extension) or clip name,
    /// case-insensitive like AssetBundle.LoadAsset; -1 when there is none.
    int Find(const char* name) const;
    /// Reads one clip's FSB5 bank, decompressing only the archive blocks it lies in.
    /// Thread-safe. Returns a una_result: UNA_E_FORMAT also when the clip lies in an LZMA
    /// block and reaching it takes more than UnpackBudget(), UNA_E_OUT_OF_MEMORY when the
    /// bank is larger than 512 MB. (Any clip over the budget is refused, LZ4 too.)
    int ReadClip(int index, std::vector<uint8_t>& out) const;

    /// What one call (Open, ReadClip) may run through the decompressors, in unpacked bytes:
    /// 2 MB, or 16 bytes per byte of the file when that is more, and at most 4 GB. Every
    /// LZ4 block unpacked and every LZMA byte decoded counts, including what an LZMA block
    /// holds before the range that is wanted. A call that would go over fails with
    /// UNA_E_FORMAT before unpacking what it cannot afford.
    uint64_t UnpackBudget() const;
    /// What Open spent of that budget on this archive.
    uint64_t OpenCost() const { return openCost_; }

private:
    struct Block {
        uint64_t unpackedOffset = 0;
        uint64_t packedOffset = 0;
        uint32_t unpackedSize = 0;
        uint32_t packedSize = 0;
        uint16_t flags = 0;
    };
    struct Node {
        uint64_t offset = 0;
        uint64_t size = 0;
        uint32_t flags = 0;
        std::string path;
    };

    int OpenArchive();
    /// What one call carries through its reads. The readers take what they are about to
    /// unpack out of `budget` first and fail with UNA_E_FORMAT when it does not cover it.
    struct ReadState {
        uint64_t budget = 0;
        const Block* held = nullptr;       // the LZ4 block `block` holds unpacked
        std::vector<uint8_t> block, packed;
        const Block* lzmaBlock = nullptr;  // the LZMA block `lzma` is part way through
        struct LzmaInput {
            ByteSource* source;
            uint64_t pos, end;
        } lzmaIn{};
        LzmaStream lzma;
    };
    int UnpackLz4(const Block& b, ReadState& st) const;
    int ReadLzma(const Block& b, uint64_t inBlock, uint64_t n, LzmaWriteFn write, void* user, ReadState& st) const;
    /// Copies [offset, offset + size) of the unpacked archive to `dst`.
    int ReadRange(uint64_t offset, uint64_t size, uint8_t* dst, ReadState& st) const;
    /// Appends that range to `out`, which grows only as data really arrives.
    int ReadGrowing(uint64_t offset, uint64_t size, std::vector<uint8_t>& out, ReadState& st) const;
    struct Run {
        uint64_t offset = 0;
        uint64_t size = 0;
    };
    /// Reads several ascending ranges, one buffer each.
    int ReadRuns(const std::vector<Run>& runs, std::vector<std::vector<uint8_t>>& outs, ReadState& st) const;
    const Block* BlockAt(uint64_t offset) const;
    int ParseSerializedFile(uint64_t base, uint64_t size, ReadState& st);

    std::unique_ptr<ByteSource> source_;
    bool bare_ = false;              // the source is a serialized file, not an archive
    std::vector<Block> blocks_;
    std::vector<Node> nodes_;
    std::vector<uint32_t> nodesByPath_;  // node indices, sorted by path
    uint64_t unpackedTotal_ = 0;
    uint64_t openCost_ = 0;
    std::vector<BundleClip> clips_;
};

/// Process-wide table behind the una_bundle handles of the C API.
uint32_t RegisterBundle(std::shared_ptr<UnityBundle> bundle);
std::shared_ptr<UnityBundle> LookupBundle(uint32_t handle);
bool UnregisterBundle(uint32_t handle);
void UnregisterAllBundles();

} // namespace una
