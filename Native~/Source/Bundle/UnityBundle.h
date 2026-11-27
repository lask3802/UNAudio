#pragma once
// Reads Unity AssetBundles (UnityFS archives) far enough to get at the AudioClips inside:
// the archive directory, the object table of the serialized file, and each clip's FSB5
// bank in the .resource node. Unity itself is not involved, so a clip can be loaded
// without the bundle being loaded by AssetBundle.LoadFromFile, and without Unity's audio.
//
// Supported: UnityFS format 6-8, blocks stored raw, LZ4/LZ4HC (ChunkBasedCompression) or
// LZMA (the BuildAssetBundleOptions.None default), serialized file format 22, with or
// without type trees. Tested with bundles built by Unity 6000.3.21f1 only: format 22 has
// been in use since Unity 2020, but older editors' bundles are unverified. Not supported: encrypted archives
// (Unity China), big-endian targets, UnityWeb/UnityRaw archives.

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
    /// Thread-safe. Returns a una_result.
    int ReadClip(int index, std::vector<uint8_t>& out) const;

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
    /// Copies [offset, offset + size) of the unpacked archive to `dst`.
    int ReadRange(uint64_t offset, uint64_t size, uint8_t* dst) const;
    /// Appends that range to `out`, which grows only as data really arrives.
    int ReadGrowing(uint64_t offset, uint64_t size, std::vector<uint8_t>& out) const;
    struct Run {
        uint64_t offset = 0;
        uint64_t size = 0;
    };
    /// Reads several ascending ranges, one buffer each; ranges in one LZMA block share a pass.
    int ReadRuns(const std::vector<Run>& runs, std::vector<std::vector<uint8_t>>& outs) const;
    const Block* BlockAt(uint64_t offset) const;
    int ParseSerializedFile(uint64_t base, uint64_t size);

    std::unique_ptr<ByteSource> source_;
    bool bare_ = false;              // the source is a serialized file, not an archive
    std::vector<Block> blocks_;
    std::vector<Node> nodes_;
    uint64_t unpackedTotal_ = 0;
    std::vector<BundleClip> clips_;
};

/// Process-wide table behind the una_bundle handles of the C API.
uint32_t RegisterBundle(std::shared_ptr<UnityBundle> bundle);
std::shared_ptr<UnityBundle> LookupBundle(uint32_t handle);
bool UnregisterBundle(uint32_t handle);
void UnregisterAllBundles();

} // namespace una
