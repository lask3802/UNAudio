// UnityFS archive and serialized file reader, limited to what AudioClips need.
// Format references: UnityPy (files/BundleFile.py, files/SerializedFile.py) and AssetStudio.
// Every size and offset in these files is untrusted: all reads are bounds-checked.

#include "UnityBundle.h"

#include "../Core/Compression.h"
#include "../Core/Platform.h"
#include "unaudio.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <exception>
#include <mutex>
#include <new>
#include <unordered_map>
#include <unordered_set>

#if !defined(_WIN32)
#  include <fcntl.h>
#  include <sys/stat.h>
#  include <unistd.h>
#endif

// 64-bit file offsets also where off_t is 32 bits (armeabi-v7a).
#if defined(__ANDROID__) || defined(__linux__)
#  define UNA_PREAD ::pread64
#  define UNA_FSTAT ::fstat64
using UnaOff = off64_t;
using UnaStat = struct stat64;
#elif !defined(_WIN32)
#  define UNA_PREAD ::pread
#  define UNA_FSTAT ::fstat
using UnaOff = off_t;
using UnaStat = struct stat;
#endif

namespace una {

// ── Byte sources ───────────────────────────────────────────────────

namespace {

#if defined(_WIN32)
class FileSource final : public ByteSource {
public:
    FileSource(FILE* f, uint64_t base, uint64_t size) : f_(f), base_(base), size_(size) {}
    ~FileSource() override { std::fclose(f_); }
    uint64_t Size() const override { return size_; }
    bool Read(uint64_t offset, void* dst, size_t size) override {
        if (offset > size_ || size > size_ - offset) return false;
        std::lock_guard<std::mutex> lock(mutex_);
        if (_fseeki64(f_, static_cast<__int64>(base_ + offset), SEEK_SET) != 0) return false;
        return std::fread(dst, 1, size, f_) == size;
    }

private:
    FILE* f_;
    uint64_t base_, size_;
    std::mutex mutex_;
};
#else
class FileSource final : public ByteSource {
public:
    FileSource(int fd, uint64_t base, uint64_t size) : fd_(fd), base_(base), size_(size) {}
    ~FileSource() override { ::close(fd_); }
    uint64_t Size() const override { return size_; }
    bool Read(uint64_t offset, void* dst, size_t size) override {
        if (offset > size_ || size > size_ - offset) return false;
        auto* p = static_cast<uint8_t*>(dst);
        uint64_t at = base_ + offset;
        while (size > 0) {  // pread carries its own offset: no lock, no shared file position
            const ssize_t n = UNA_PREAD(fd_, p, size, static_cast<UnaOff>(at));
            if (n <= 0) return false;
            p += n;
            at += static_cast<uint64_t>(n);
            size -= static_cast<size_t>(n);
        }
        return true;
    }

private:
    int fd_;
    uint64_t base_, size_;
};
#endif

class MemorySource final : public ByteSource {
public:
    MemorySource(const uint8_t* data, size_t size) : data_(data), size_(size) {}
    explicit MemorySource(std::vector<uint8_t> owned) : owned_(std::move(owned)), data_(owned_.data()), size_(owned_.size()) {}
    uint64_t Size() const override { return size_; }
    bool Read(uint64_t offset, void* dst, size_t size) override {
        if (offset > size_ || size > size_ - offset) return false;
        std::memcpy(dst, data_ + offset, size);
        return true;
    }

private:
    std::vector<uint8_t> owned_;
    const uint8_t* data_;
    size_t size_;
};

} // namespace

namespace {

uint32_t ZipU16(const uint8_t* p) { return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8); }
uint32_t ZipU32(const uint8_t* p) { return ZipU16(p) | (ZipU16(p + 2) << 16); }

// Where a stored (uncompressed) entry's bytes are inside a zip file: that is how an Android
// build keeps StreamingAssets in the APK, so a bundle there can be read in place.
bool FindStoredZipEntry(ByteSource& zip, const std::string& entry, uint64_t& offset, uint64_t& length) {
    const uint64_t size = zip.Size();
    if (size < 22) return false;
    // End of central directory: 22 bytes plus a comment of up to 65535, at the end of the file.
    const size_t tailSize = static_cast<size_t>(std::min<uint64_t>(size, 22 + 65535));
    std::vector<uint8_t> tail(tailSize);
    if (!zip.Read(size - tailSize, tail.data(), tailSize)) return false;
    size_t eocd = tailSize - 22;
    for (;; --eocd) {
        if (ZipU32(tail.data() + eocd) == 0x06054b50u) break;
        if (eocd == 0) return false;
    }
    const uint32_t entries = ZipU16(tail.data() + eocd + 10);
    const uint64_t dirSize = ZipU32(tail.data() + eocd + 12);
    const uint64_t dirOffset = ZipU32(tail.data() + eocd + 16);
    // 0xFFFFFFFF marks a zip64 archive (over 4 GB), which an APK is not.
    if (dirOffset == 0xFFFFFFFFu || dirOffset > size || dirSize > size - dirOffset || dirSize > (256u << 20)) return false;
    std::vector<uint8_t> dir(static_cast<size_t>(dirSize));
    if (!zip.Read(dirOffset, dir.data(), dir.size())) return false;
    size_t p = 0;
    for (uint32_t i = 0; i < entries; ++i) {
        if (dir.size() - p < 46 || ZipU32(dir.data() + p) != 0x02014b50u) return false;
        const uint32_t method = ZipU16(dir.data() + p + 10);
        const uint64_t packed = ZipU32(dir.data() + p + 20);
        const size_t nameLen = ZipU16(dir.data() + p + 28);
        const size_t skip = nameLen + ZipU16(dir.data() + p + 30) + ZipU16(dir.data() + p + 32);
        const uint64_t local = ZipU32(dir.data() + p + 42);
        if (dir.size() - p - 46 < skip) return false;
        if (nameLen == entry.size() && std::memcmp(dir.data() + p + 46, entry.data(), nameLen) == 0) {
            uint8_t header[30];
            if (method != 0 || !zip.Read(local, header, sizeof(header)) || ZipU32(header) != 0x04034b50u) return false;
            offset = local + 30 + ZipU16(header + 26) + ZipU16(header + 28);
            length = packed;
            return length > 0 && offset <= size && length <= size - offset;
        }
        p += 46 + skip;
    }
    return false;
}

} // namespace

std::unique_ptr<ByteSource> OpenFileSource(const char* utf8Path, uint64_t offset, uint64_t length) {
    if (!utf8Path || !*utf8Path) return nullptr;
    // "jar:file:///data/app/.../base.apk!/assets/bundle": Application.streamingAssetsPath on Android.
    static const char kJar[] = "jar:file://";
    if (std::strncmp(utf8Path, kJar, sizeof(kJar) - 1) == 0) {
        const std::string rest(utf8Path + sizeof(kJar) - 1);
        const size_t bang = rest.find("!/");
        if (bang == std::string::npos) return nullptr;
        const std::string zipPath = rest.substr(0, bang);
        const std::string entry = rest.substr(bang + 2);
        uint64_t at = 0, size = 0;
        {
            const std::unique_ptr<ByteSource> zip = OpenFileSource(zipPath.c_str(), 0, 0);
            if (!zip || !FindStoredZipEntry(*zip, entry, at, size)) return nullptr;
        }
        if (offset >= size || length > size - offset) return nullptr;
        return OpenFileSource(zipPath.c_str(), at + offset, length ? length : size - offset);
    }
#if defined(_WIN32)
    FILE* f = OpenFileUtf8(utf8Path);
    if (!f) return nullptr;
    uint64_t fileSize = 0;
    if (_fseeki64(f, 0, SEEK_END) == 0) {
        const __int64 n = _ftelli64(f);
        if (n > 0) fileSize = static_cast<uint64_t>(n);
    }
    if (offset > fileSize || length > fileSize - offset) {
        std::fclose(f);
        return nullptr;
    }
    return std::unique_ptr<ByteSource>(new (std::nothrow) FileSource(f, offset, length ? length : fileSize - offset));
#else
    const int fd = ::open(utf8Path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return nullptr;
    UnaStat st {};
    const uint64_t fileSize = UNA_FSTAT(fd, &st) == 0 && st.st_size > 0 ? static_cast<uint64_t>(st.st_size) : 0;
    if (offset > fileSize || length > fileSize - offset) {
        ::close(fd);
        return nullptr;
    }
    auto* s = new (std::nothrow) FileSource(fd, offset, length ? length : fileSize - offset);
    if (!s) ::close(fd);
    return std::unique_ptr<ByteSource>(s);
#endif
}

std::unique_ptr<ByteSource> OpenMemorySource(const uint8_t* data, size_t size, bool copy) {
    if (!data || size == 0) return nullptr;
    try {
        if (copy) return std::make_unique<MemorySource>(std::vector<uint8_t>(data, data + size));
        return std::make_unique<MemorySource>(data, size);
    } catch (const std::exception&) {  // bad_alloc, or length_error on a 32-bit target
        return nullptr;
    }
}

// ── Readers ────────────────────────────────────────────────────────

namespace {

// Limits on what a file may claim, and on what one call may spend on it.
//
// Sizes in an archive are promises about data that is still compressed, and compressed data
// can be made to expand enormously (a run of zeros packs about 7000:1 in LZMA). So besides
// the per-field limits below, every Open and every ReadClip has an unpack budget (see
// UnpackBudget): the bytes it may run through a decompressor, counted over all the passes
// of that call. An LZMA block has no random access, so the bytes decoded only to reach the
// wanted range count too.
//
// The budget follows the size of the file, which makes the time and memory of a call
// proportional to the bytes that were really given to it. It does not make them small for a
// large file, and it is per call: reading N clips costs N calls. Measured figures are in
// Native~/Measurements (logs/linux/unpack_budget.txt).
//
// Within one call nothing is unpacked twice when the ranges it reads ascend, which Open
// arranges: an LZ4 block stays unpacked until another one is needed, and an LZMA block is
// decoded by a stream that goes on from where the last range ended (UnpackLz4, ReadLzma).
constexpr uint64_t kMaxDirectoryBytes = 16u << 20;    // block table + node list
constexpr uint64_t kMaxMetadataBytes = 64u << 20;     // type trees + object table of one serialized file
constexpr uint64_t kMaxClipObjectBytes = 64u << 10;   // one serialized AudioClip
constexpr uint64_t kMaxBundleObjectBytes = 64u << 20; // the AssetBundle object: its asset table
constexpr uint64_t kMaxClipBytes = 512u << 20;        // one clip's bank: 46 minutes of 48 kHz stereo PCM16
constexpr uint32_t kMaxLz4BlockBytes = 64u << 20;     // one LZ4 block (the bundles tested use 128 KB blocks)
constexpr uint64_t kMaxLz4Ratio = 255;                // what the LZ4 format can reach
constexpr uint64_t kMaxLzmaRatio = 16384;             // directory only; it is also capped at kMaxDirectoryBytes
constexpr size_t kMaxNameBytes = 4096;                // clip names, asset paths, resource paths
constexpr size_t kReadChunkBytes = 4u << 20;          // buffers grow by this much as data really arrives
constexpr uint64_t kUnpackFloorBytes = 2u << 20;      // any file may unpack this much per call
constexpr uint64_t kUnpackPerFileByte = 16;           // beyond that: this many bytes per byte of file
constexpr uint64_t kUnpackCeilingBytes = 4ull << 30;  // and never more than this per call
constexpr uint64_t kLzmaStartBytes = 64u << 10;       // charged for starting an LZMA stream: its tables are set up

bool Charge(uint64_t& budget, uint64_t bytes) {
    if (bytes > budget) return false;
    budget -= bytes;
    return true;
}

// What walking the type trees of one serialized file may cost, for all of its objects
// together. Real AudioClip and AssetBundle objects visit a fraction of a node per byte; this
// is far above that. It is one budget per file and not one per object: a tree of N empty
// fields costs N visits for an object of a single byte, and a file can hold many of those.
int64_t WalkBudget(uint64_t objectBytes, uint64_t treeNodes) {
    return static_cast<int64_t>(16 * objectBytes + 64 * treeNodes + 4096);
}

// Bounds-checked cursor; a failed read returns zeros and sets fail.
struct Cursor {
    const uint8_t* p = nullptr;
    size_t size = 0;
    size_t pos = 0;
    bool big = false;
    bool fail = false;
    int64_t budget = INT64_MAX;  // type tree nodes a walk may still visit

    bool Need(size_t n) {
        if (fail || n > size - pos) {
            fail = true;
            return false;
        }
        return true;
    }
    uint8_t U8() { return Need(1) ? p[pos++] : 0; }
    uint16_t U16() {
        if (!Need(2)) return 0;
        const uint8_t* b = p + pos;
        pos += 2;
        return big ? static_cast<uint16_t>((b[0] << 8) | b[1]) : static_cast<uint16_t>(b[0] | (b[1] << 8));
    }
    uint32_t U32() {
        if (!Need(4)) return 0;
        const uint8_t* b = p + pos;
        pos += 4;
        return big ? (static_cast<uint32_t>(b[0]) << 24) | (static_cast<uint32_t>(b[1]) << 16) |
                         (static_cast<uint32_t>(b[2]) << 8) | b[3]
                   : static_cast<uint32_t>(b[0]) | (static_cast<uint32_t>(b[1]) << 8) |
                         (static_cast<uint32_t>(b[2]) << 16) | (static_cast<uint32_t>(b[3]) << 24);
    }
    uint64_t U64() {
        const uint64_t a = U32(), b = U32();
        return big ? (a << 32) | b : (b << 32) | a;
    }
    void Skip(size_t n) {
        if (Need(n)) pos += n;
    }
    void Align(size_t a) {
        const size_t r = pos % a;
        if (r) Skip(a - r);
    }
    /// NUL-terminated string.
    std::string CStr() {
        if (fail) return {};
        const void* z = std::memchr(p + pos, 0, size - pos);
        if (!z) {
            fail = true;
            return {};
        }
        const size_t n = static_cast<size_t>(static_cast<const uint8_t*>(z) - (p + pos));
        std::string s(reinterpret_cast<const char*>(p + pos), n);
        pos += n + 1;
        return s;
    }
    /// Unity string: length, bytes, padding to 4. Longer than `limit` is a failure.
    std::string Str(size_t limit) {
        const uint32_t n = U32();
        if (n > limit) fail = true;
        if (!Need(n)) return {};
        std::string s(reinterpret_cast<const char*>(p + pos), n);
        pos += n;
        Align(4);
        return s;
    }
};

std::string Lower(std::string s) {
    for (char& c : s)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return s;
}

std::string BaseName(const std::string& path) {
    const size_t slash = path.find_last_of('/');
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

// Type names and field names Unity does not repeat in every file: a type tree string offset
// with the top bit set indexes this table (Unity's "common strings", identical since 5.x;
// later versions only append).
const char kCommonStrings[] =
    "AABB\000AnimationClip\000AnimationCurve\000AnimationState\000Array\000Base\000BitField\000bitset\000bool\000char\000"
    "ColorRGBA\000Component\000data\000deque\000double\000dynamic_array\000FastPropertyName\000first\000float\000Font\000"
    "GameObject\000Generic Mono\000GradientNEW\000GUID\000GUIStyle\000int\000list\000long long\000map\000Matrix4x4f\000"
    "MdFour\000MonoBehaviour\000MonoScript\000m_ByteSize\000m_Curve\000m_EditorClassIdentifier\000"
    "m_EditorHideFlags\000m_Enabled\000m_ExtensionPtr\000m_GameObject\000m_Index\000m_IsArray\000m_IsStatic\000"
    "m_MetaFlag\000m_Name\000m_ObjectHideFlags\000m_PrefabInternal\000m_PrefabParentObject\000m_Script\000"
    "m_StaticEditorFlags\000m_Type\000m_Version\000Object\000pair\000PPtr<Component>\000PPtr<GameObject>\000"
    "PPtr<Material>\000PPtr<MonoBehaviour>\000PPtr<MonoScript>\000PPtr<Object>\000PPtr<Prefab>\000"
    "PPtr<Sprite>\000PPtr<TextAsset>\000PPtr<Texture>\000PPtr<Texture2D>\000PPtr<Transform>\000Prefab\000"
    "Quaternionf\000Rectf\000RectInt\000RectOffset\000second\000set\000short\000size\000SInt16\000SInt32\000SInt64\000"
    "SInt8\000staticvector\000string\000TextAsset\000TextMesh\000Texture\000Texture2D\000Transform\000TypelessData\000"
    "UInt16\000UInt32\000UInt64\000UInt8\000unsigned int\000unsigned long long\000unsigned short\000vector\000"
    "Vector2f\000Vector3f\000Vector4f\000m_ScriptingClassIdentifier\000Gradient\000Type*\000int2_storage\000"
    "int3_storage\000BoundsInt\000m_CorrespondingSourceObject\000m_PrefabInstance\000m_PrefabAsset\000"
    "FileSize\000Hash128\000RenderingLayerMask\000fixed_array\000EntityId\000LoadableObjectId\000"
    "LoadableSceneId\000";

// ── Type trees ─────────────────────────────────────────────────────

constexpr int kTypeNodeBytes = 32;       // serialized file format 19+
constexpr uint32_t kAlignBytes = 0x4000; // node meta flag: pad to 4 after the value
constexpr int kClassAudioClip = 83;
constexpr int kClassAssetBundle = 142;

struct TypeTree {
    const uint8_t* nodes = nullptr;
    int count = 0;
    const char* strings = nullptr;
    size_t stringsSize = 0;

    int Level(int i) const { return nodes[static_cast<size_t>(i) * kTypeNodeBytes + 2]; }
    bool IsArray(int i) const { return (nodes[static_cast<size_t>(i) * kTypeNodeBytes + 3] & 1) != 0; }
    uint32_t Field(int i, int at) const {
        const uint8_t* b = nodes + static_cast<size_t>(i) * kTypeNodeBytes + at;
        return static_cast<uint32_t>(b[0]) | (static_cast<uint32_t>(b[1]) << 8) |
               (static_cast<uint32_t>(b[2]) << 16) | (static_cast<uint32_t>(b[3]) << 24);
    }
    int32_t ByteSize(int i) const { return static_cast<int32_t>(Field(i, 12)); }
    uint32_t Meta(int i) const { return Field(i, 20); }
    const char* Name(int i) const {
        const uint32_t off = Field(i, 8);
        if (off & 0x80000000u) {
            const uint32_t at = off & 0x7FFFFFFFu;
            return at < sizeof(kCommonStrings) ? kCommonStrings + at : "";
        }
        // The buffer was checked to end with a NUL when the tree was read.
        return off < stringsSize ? strings + off : "";
    }
    int End(int i) const {
        const int level = Level(i);
        int j = i + 1;
        while (j < count && Level(j) > level) ++j;
        return j;
    }
};

// What a node of interest means to the object being read.
enum Role : uint8_t {
    kNone = 0,
    kClipName, kClipLoadType, kClipChannels, kClipFrequency, kClipBits, kClipLength, kClipFormat,
    kClipSource, kClipOffset, kClipSize,
    kBundleKey, kBundleFileId, kBundlePathId,
};

struct Visitor {
    virtual ~Visitor() = default;
    virtual void Value(Role role, const uint8_t* p, size_t n) = 0;
};

// Consumes the value node `i` describes. Returns the index after its subtree.
int Walk(const TypeTree& t, const std::vector<Role>& roles, int i, Cursor& c, Visitor& v, int depth) {
    const int end = t.End(i);
    // Every visit is paid for, subtree included: a tree can hang thousands of empty fields
    // under an array element, and the walk would cost elements times fields.
    c.budget -= end - i;
    if (c.fail || depth > 32 || c.budget < 0) {
        c.fail = true;
        return end;
    }
    if (t.IsArray(i)) {
        // Children: the count, then one element.
        const int elem = i + 2;
        if (elem >= end) {
            c.fail = true;
            return end;
        }
        const uint32_t count = c.U32();
        if (elem + 1 == end) {  // plain values (bytes of a string, a vector of ints...)
            const int32_t each = t.ByteSize(elem);
            if (each <= 0 || count > (c.size - c.pos) / static_cast<size_t>(each)) {
                c.fail = true;
                return end;
            }
            const size_t bytes = static_cast<size_t>(count) * static_cast<size_t>(each);
            if (roles[static_cast<size_t>(i)] != kNone) v.Value(roles[static_cast<size_t>(i)], c.p + c.pos, bytes);
            c.Skip(bytes);
        } else {
            if (count > c.size - c.pos) {  // every element takes at least a byte
                c.fail = true;
                return end;
            }
            for (uint32_t k = 0; k < count && !c.fail; ++k) {
                // An element that consumes nothing would let a count of millions loop for free,
                // and nested ones multiply.
                const size_t before = c.pos;
                Walk(t, roles, elem, c, v, depth + 1);
                if (c.pos == before) c.fail = true;
            }
        }
    } else if (i + 1 == end) {
        const int32_t n = t.ByteSize(i);
        if (n < 0 || !c.Need(static_cast<size_t>(n))) {
            c.fail = true;
            return end;
        }
        if (roles[static_cast<size_t>(i)] != kNone) v.Value(roles[static_cast<size_t>(i)], c.p + c.pos, static_cast<size_t>(n));
        c.pos += static_cast<size_t>(n);
    } else {
        for (int k = i + 1; k < end && !c.fail;) k = Walk(t, roles, k, c, v, depth + 1);
    }
    if (t.Meta(i) & kAlignBytes) c.Align(4);
    return end;
}

uint32_t LE32(const uint8_t* b) {
    return static_cast<uint32_t>(b[0]) | (static_cast<uint32_t>(b[1]) << 8) | (static_cast<uint32_t>(b[2]) << 16) |
           (static_cast<uint32_t>(b[3]) << 24);
}
uint64_t LE64(const uint8_t* b) { return static_cast<uint64_t>(LE32(b)) | (static_cast<uint64_t>(LE32(b + 4)) << 32); }

// A string node's bytes arrive through its Array child, the node right after it.
void MarkString(std::vector<Role>& roles, const TypeTree& t, int i, Role role) {
    if (i + 1 < t.count && t.IsArray(i + 1)) roles[static_cast<size_t>(i) + 1] = role;
}

std::vector<Role> ClipRoles(const TypeTree& t) {
    std::vector<Role> roles(static_cast<size_t>(t.count), kNone);
    for (int i = 1; i < t.count; ++i) {
        const char* n = t.Name(i);
        const int level = t.Level(i);
        if (level == 1) {
            if (!std::strcmp(n, "m_Name")) MarkString(roles, t, i, kClipName);
            else if (!std::strcmp(n, "m_LoadType")) roles[static_cast<size_t>(i)] = kClipLoadType;
            else if (!std::strcmp(n, "m_Channels")) roles[static_cast<size_t>(i)] = kClipChannels;
            else if (!std::strcmp(n, "m_Frequency")) roles[static_cast<size_t>(i)] = kClipFrequency;
            else if (!std::strcmp(n, "m_BitsPerSample")) roles[static_cast<size_t>(i)] = kClipBits;
            else if (!std::strcmp(n, "m_Length")) roles[static_cast<size_t>(i)] = kClipLength;
            else if (!std::strcmp(n, "m_CompressionFormat")) roles[static_cast<size_t>(i)] = kClipFormat;
        } else if (level == 2) {  // members of m_Resource
            if (!std::strcmp(n, "m_Source")) MarkString(roles, t, i, kClipSource);
            else if (!std::strcmp(n, "m_Offset")) roles[static_cast<size_t>(i)] = kClipOffset;
            else if (!std::strcmp(n, "m_Size")) roles[static_cast<size_t>(i)] = kClipSize;
        }
    }
    return roles;
}

std::vector<Role> BundleRoles(const TypeTree& t) {
    std::vector<Role> roles(static_cast<size_t>(t.count), kNone);
    for (int i = 1; i < t.count; ++i) {
        if (t.Level(i) != 1 || std::strcmp(t.Name(i), "m_Container")) continue;
        const int end = t.End(i);
        for (int k = i + 1; k < end; ++k) {
            const char* n = t.Name(k);
            if (!std::strcmp(n, "first")) MarkString(roles, t, k, kBundleKey);
            else if (!std::strcmp(n, "m_FileID")) roles[static_cast<size_t>(k)] = kBundleFileId;
            else if (!std::strcmp(n, "m_PathID")) roles[static_cast<size_t>(k)] = kBundlePathId;
        }
        break;
    }
    return roles;
}

struct ClipFields : Visitor {
    BundleClip clip;
    std::string source;
    unsigned seen = 0;
    bool tooLong = false;
    void Value(Role role, const uint8_t* p, size_t n) override {
        seen |= 1u << role;
        if ((role == kClipName || role == kClipSource) && n > kMaxNameBytes) {
            tooLong = true;
            return;
        }
        switch (role) {
            case kClipName: clip.name.assign(reinterpret_cast<const char*>(p), n); break;
            case kClipSource: source.assign(reinterpret_cast<const char*>(p), n); break;
            case kClipLoadType: if (n == 4) clip.loadType = static_cast<int>(LE32(p)); break;
            case kClipChannels: if (n == 4) clip.channels = static_cast<int>(LE32(p)); break;
            case kClipFrequency: if (n == 4) clip.frequency = static_cast<int>(LE32(p)); break;
            case kClipBits: if (n == 4) clip.bitsPerSample = static_cast<int>(LE32(p)); break;
            case kClipFormat: if (n == 4) clip.compressionFormat = static_cast<int>(LE32(p)); break;
            case kClipLength: if (n == 4) std::memcpy(&clip.lengthSeconds, p, 4); break;
            case kClipOffset: if (n == 8) clip.offset = LE64(p); break;
            case kClipSize: if (n == 8) clip.size = LE64(p); break;
            default: break;
        }
    }
    bool Complete() const {
        const unsigned need = (1u << kClipName) | (1u << kClipSource) | (1u << kClipOffset) | (1u << kClipSize);
        return (seen & need) == need && !tooLong;
    }
};

struct ContainerEntry {
    std::string path;
    int64_t pathId = 0;
};

struct ContainerFields : Visitor {
    std::vector<ContainerEntry> entries;
    std::string key;
    uint32_t fileId = 0;
    bool tooLong = false;
    void Value(Role role, const uint8_t* p, size_t n) override {
        if (role == kBundleKey && n > kMaxNameBytes) tooLong = true;
        else if (role == kBundleKey) key.assign(reinterpret_cast<const char*>(p), n);
        else if (role == kBundleFileId && n == 4) fileId = LE32(p);
        else if (role == kBundlePathId && n == 8 && fileId == 0)  // 0 = an object of this file
            entries.push_back({key, static_cast<int64_t>(LE64(p))});
    }
};

// Layouts used when the bundle was built with DisableWriteTypeTree. They have not changed
// between Unity 5.0 and 6000.x; a mismatch shows as a read past the object and fails.
bool ReadClipFixed(Cursor c, ClipFields& out) {
    out.clip.name = c.Str(kMaxNameBytes);
    out.clip.loadType = static_cast<int>(c.U32());
    out.clip.channels = static_cast<int>(c.U32());
    out.clip.frequency = static_cast<int>(c.U32());
    out.clip.bitsPerSample = static_cast<int>(c.U32());
    const uint32_t len = c.U32();
    std::memcpy(&out.clip.lengthSeconds, &len, 4);
    c.Skip(2);   // m_IsTrackerFormat, m_Ambisonic
    c.Align(4);
    c.Skip(4);   // m_SubsoundIndex
    c.Skip(3);   // m_PreloadAudioData, m_LoadInBackground, m_Legacy3D
    c.Align(4);
    out.source = c.Str(kMaxNameBytes);
    out.clip.offset = c.U64();
    out.clip.size = c.U64();
    out.clip.compressionFormat = static_cast<int>(c.U32());
    return !c.fail && c.pos == c.size;
}

bool ReadContainerFixed(Cursor c, ContainerFields& out) {
    c.Str(kMaxNameBytes);  // m_Name
    const uint32_t preload = c.U32();
    if (preload > (c.size - c.pos) / 12) return false;
    c.Skip(static_cast<size_t>(preload) * 12);
    const uint32_t count = c.U32();
    if (count > (c.size - c.pos) / 24) return false;  // 4 (empty string) + 20
    for (uint32_t i = 0; i < count && !c.fail; ++i) {
        std::string key = c.Str(kMaxNameBytes);
        c.Skip(8);  // preloadIndex, preloadSize
        const uint32_t fileId = c.U32();
        const int64_t pathId = static_cast<int64_t>(c.U64());
        if (!c.fail && fileId == 0) out.entries.push_back({std::move(key), pathId});
    }
    return !c.fail;
}

struct LzmaFileInput {  // the layout of UnityBundle::ReadState::LzmaInput
    ByteSource* source;
    uint64_t pos, end;
};
size_t ReadLzmaInput(void* user, uint8_t* dst, size_t cap) {
    auto* in = static_cast<LzmaFileInput*>(user);
    const size_t n = static_cast<size_t>(std::min<uint64_t>(cap, in->end - in->pos));
    if (n == 0 || !in->source->Read(in->pos, dst, n)) return 0;
    in->pos += n;
    return n;
}

struct FixedSink {
    uint8_t* out;
};
bool FixedWrite(void* user, size_t, const uint8_t* data, size_t size) {
    auto* s = static_cast<FixedSink*>(user);
    std::memcpy(s->out, data, size);
    s->out += size;
    return true;
}

} // namespace

// ── Archive ────────────────────────────────────────────────────────

std::shared_ptr<UnityBundle> UnityBundle::Open(std::unique_ptr<ByteSource> source, int& error) {
    if (!source) {
        error = UNA_E_IO;
        return nullptr;
    }
    std::shared_ptr<UnityBundle> b;
    try {
        b = std::shared_ptr<UnityBundle>(new UnityBundle());
        b->source_ = std::move(source);
        error = b->OpenArchive();
    } catch (const std::exception&) {  // bad_alloc, or length_error on a 32-bit target
        error = UNA_E_OUT_OF_MEMORY;
    }
    return error == UNA_OK ? b : nullptr;
}

int UnityBundle::OpenArchive() {
    const uint64_t fileSize = source_->Size();
    uint8_t head[512];
    const size_t headSize = static_cast<size_t>(std::min<uint64_t>(sizeof(head), fileSize));
    if (headSize < 48 || !source_->Read(0, head, headSize)) return UNA_E_IO;

    if (std::memcmp(head, "UnityFS", 8) != 0) {
        // Not an archive: accept a bare serialized file (the object table of a bundle whose
        // resource data is read some other way). Its clips report no data.
        bare_ = true;
        unpackedTotal_ = fileSize;
        ReadState st;
        st.budget = UnpackBudget();
        return ParseSerializedFile(0, fileSize, st);
    }

    Cursor c;
    c.p = head;
    c.size = headSize;
    c.big = true;
    c.pos = 8;
    const uint32_t version = c.U32();
    c.CStr();  // player version ("5.x.x")
    c.CStr();  // engine version; "0.0.0" when the bundle was built with AssetBundleStripUnityVersion
    c.U64();   // total size
    const uint32_t packedInfo = c.U32();
    const uint32_t unpackedInfo = c.U32();
    const uint32_t flags = c.U32();
    if (c.fail || version < 6 || version > 8) return UNA_E_FORMAT;
    if (flags & 0x1400u) return UNA_E_FORMAT;  // encrypted archive (Unity China builds)
    uint64_t pos = c.pos;
    if (version >= 7) pos = (pos + 15) & ~static_cast<uint64_t>(15);

    const uint32_t infoPacking = flags & 0x3Fu;
    if (packedInfo == 0 || unpackedInfo < 20 || packedInfo > fileSize || unpackedInfo > kMaxDirectoryBytes ||
        packedInfo > kMaxDirectoryBytes)
        return UNA_E_FORMAT;
    if ((infoPacking == 2 || infoPacking == 3) && unpackedInfo > static_cast<uint64_t>(packedInfo) * kMaxLz4Ratio + 64)
        return UNA_E_FORMAT;
    if (infoPacking == 1 && unpackedInfo > static_cast<uint64_t>(packedInfo) * kMaxLzmaRatio) return UNA_E_FORMAT;
    uint64_t infoAt = pos;
    if (flags & 0x80u) infoAt = fileSize - packedInfo;  // directory at the end of the file
    else pos += packedInfo;
    if (flags & 0x200u) pos = (pos + 15) & ~static_cast<uint64_t>(15);
    const uint64_t dataStart = pos;
    if (dataStart > fileSize) return UNA_E_FORMAT;

    ReadState st;
    st.budget = UnpackBudget();
    struct Spent {  // what this Open unpacked, whichever way it ends
        const uint64_t& left;
        const uint64_t start;
        uint64_t& out;
        ~Spent() { out = start - left; }
    } spent{st.budget, st.budget, openCost_};
    if (infoPacking != 0 && !Charge(st.budget, unpackedInfo)) return UNA_E_FORMAT;
    std::vector<uint8_t> packed(packedInfo), info;
    if (!source_->Read(infoAt, packed.data(), packed.size())) return UNA_E_IO;
    switch (infoPacking) {
        case 0:
            if (packedInfo != unpackedInfo) return UNA_E_FORMAT;
            info.swap(packed);
            break;
        case 1:
            info.resize(unpackedInfo);
            if (packedInfo < 5 || !LzmaDecode(packed.data(), packed.data() + 5, packed.size() - 5, info.size(), 0,
                                              info.data(), info.size()))
                return UNA_E_FORMAT;
            break;
        case 2:
        case 3:
            info.resize(unpackedInfo);
            if (!Lz4Decode(packed.data(), packed.size(), info.data(), info.size())) return UNA_E_FORMAT;
            break;
        default: return UNA_E_FORMAT;
    }

    Cursor d;
    d.p = info.data();
    d.size = info.size();
    d.big = true;
    d.Skip(16);  // hash of the unpacked data
    const uint32_t blockCount = d.U32();
    if (d.fail || blockCount > (d.size - d.pos) / 10) return UNA_E_FORMAT;
    blocks_.reserve(blockCount);
    uint64_t unpackedAt = 0, packedAt = dataStart;
    for (uint32_t i = 0; i < blockCount; ++i) {
        Block b;
        b.unpackedSize = d.U32();
        b.packedSize = d.U32();
        b.flags = d.U16();
        b.unpackedOffset = unpackedAt;
        b.packedOffset = packedAt;
        unpackedAt += b.unpackedSize;
        packedAt += b.packedSize;
        if (d.fail || packedAt > fileSize) return UNA_E_FORMAT;
        if (b.flags & 0x100u) return UNA_E_FORMAT;  // encrypted block
        switch (b.flags & 0x3Fu) {
            case 0:
                if (b.packedSize != b.unpackedSize) return UNA_E_FORMAT;
                break;
            case 1: break;  // LZMA: decoded through a window; what a call decodes is charged to its budget
            case 2:
            case 3:  // LZ4 blocks are unpacked whole: bound them by what the format can expand to
                if (b.unpackedSize > kMaxLz4BlockBytes ||
                    b.unpackedSize > static_cast<uint64_t>(b.packedSize) * kMaxLz4Ratio + 64)
                    return UNA_E_FORMAT;
                break;
            default: return UNA_E_FORMAT;
        }
        blocks_.push_back(b);
    }
    unpackedTotal_ = unpackedAt;
    const uint32_t nodeCount = d.U32();
    if (d.fail || nodeCount > (d.size - d.pos) / 21) return UNA_E_FORMAT;
    nodes_.reserve(nodeCount);
    for (uint32_t i = 0; i < nodeCount; ++i) {
        Node n;
        n.offset = d.U64();
        n.size = d.U64();
        n.flags = d.U32();
        n.path = d.CStr();
        if (d.fail || n.offset > unpackedTotal_ || n.size > unpackedTotal_ - n.offset || n.path.size() > kMaxNameBytes)
            return UNA_E_FORMAT;
        nodes_.push_back(std::move(n));
    }

    // Nodes are files laid end to end: they never share bytes. Refusing overlap keeps what is
    // parsed below within the size of the archive, however many nodes the directory lists
    // (thousands of nodes over one serialized file would list its clips thousands of times).
    {
        std::vector<uint32_t> order;
        order.reserve(nodes_.size());
        for (size_t i = 0; i < nodes_.size(); ++i)
            if (nodes_[i].size > 0) order.push_back(static_cast<uint32_t>(i));
        std::sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) { return nodes_[a].offset < nodes_[b].offset; });
        for (size_t i = 1; i < order.size(); ++i)
            if (nodes_[order[i]].offset < nodes_[order[i - 1]].offset + nodes_[order[i - 1]].size) return UNA_E_FORMAT;
    }
    // A clip names the node its data is in. Sorted once and searched, the cost is
    // (clips + nodes) x log nodes whatever the names are; of two nodes with one name the
    // first in the directory is found.
    nodesByPath_.resize(nodes_.size());
    for (size_t i = 0; i < nodes_.size(); ++i) nodesByPath_[i] = static_cast<uint32_t>(i);
    std::sort(nodesByPath_.begin(), nodesByPath_.end(), [&](uint32_t a, uint32_t b) {
        const int c = nodes_[a].path.compare(nodes_[b].path);
        return c != 0 ? c < 0 : a < b;
    });

    // Node flag 4 marks a serialized file; resource nodes (.resource, .resS) carry raw data.
    // They are read in the order they lie in the archive, so the reads of this call only
    // move forward; the clips are listed in the order of the directory.
    std::vector<uint32_t> files;
    for (size_t i = 0; i < nodes_.size(); ++i)
        if (nodes_[i].flags & 4u) files.push_back(static_cast<uint32_t>(i));
    if (files.empty()) return UNA_E_FORMAT;
    std::vector<uint32_t> byOffset = files;
    std::sort(byOffset.begin(), byOffset.end(), [&](uint32_t a, uint32_t b) {
        return nodes_[a].offset != nodes_[b].offset ? nodes_[a].offset < nodes_[b].offset : a < b;
    });
    std::vector<std::vector<BundleClip>> clipsOf(nodes_.size());
    for (uint32_t i : byOffset) {
        const int parsed = ParseSerializedFile(nodes_[i].offset, nodes_[i].size, st);
        if (parsed != UNA_OK) return parsed;
        clipsOf[i].swap(clips_);
    }
    for (uint32_t i : files) {
        clips_.insert(clips_.end(), std::make_move_iterator(clipsOf[i].begin()), std::make_move_iterator(clipsOf[i].end()));
        std::vector<BundleClip>().swap(clipsOf[i]);
    }
    return UNA_OK;
}

uint64_t UnityBundle::UnpackBudget() const {
    const uint64_t fileSize = source_->Size();
    const uint64_t byFile = fileSize > kUnpackCeilingBytes / kUnpackPerFileByte ? kUnpackCeilingBytes
                                                                              : fileSize * kUnpackPerFileByte;
    return std::min(kUnpackCeilingBytes, std::max(kUnpackFloorBytes, byFile));
}

// Makes `st.block` the unpacked LZ4 block `b`. The block stays there for the next range read
// from it: a serialized file's header, metadata and objects usually share blocks, and each
// would otherwise unpack them again.
int UnityBundle::UnpackLz4(const Block& b, ReadState& st) const {
    if (st.held == &b) return UNA_OK;
    st.held = nullptr;
    if (!Charge(st.budget, b.unpackedSize)) return UNA_E_FORMAT;
    st.packed.resize(b.packedSize);
    if (!source_->Read(b.packedOffset, st.packed.data(), st.packed.size())) return UNA_E_IO;
    st.block.resize(b.unpackedSize);
    if (!Lz4Decode(st.packed.data(), st.packed.size(), st.block.data(), st.block.size())) return UNA_E_FORMAT;
    st.held = &b;
    return UNA_OK;
}

// Hands [inBlock, inBlock + n) of the LZMA block `b` to `write`. LZMA can only be decoded from
// the start of a block, so the stream in `st` is kept: a range ahead of where it stopped (or
// still inside its window) continues that pass, and only a range behind it starts over. What
// is charged is what is decoded.
int UnityBundle::ReadLzma(const Block& b, uint64_t inBlock, uint64_t n, LzmaWriteFn write, void* user, ReadState& st) const {
    if (st.lzmaBlock != &b || !st.lzma.Holds(inBlock)) {
        st.lzmaBlock = nullptr;
        uint8_t props[5];
        // Starting a stream costs time whatever it holds; an archive cut into a million tiny
        // LZMA blocks would otherwise start a million of them for the price of their bytes.
        if (!Charge(st.budget, kLzmaStartBytes)) return UNA_E_FORMAT;
        if (b.packedSize < 5 || !source_->Read(b.packedOffset, props, 5)) return UNA_E_IO;
        st.lzmaIn = {source_.get(), b.packedOffset + 5, b.packedOffset + b.packedSize};
        if (!st.lzma.Open(props, ReadLzmaInput, &st.lzmaIn, b.unpackedSize)) return UNA_E_FORMAT;
        st.lzmaBlock = &b;
    }
    const uint64_t end = inBlock + n, at = st.lzma.Position();
    if (end > at && !Charge(st.budget, end - at)) return UNA_E_FORMAT;
    if (!st.lzma.Read(inBlock, n, write, user)) {
        st.lzmaBlock = nullptr;
        return UNA_E_FORMAT;
    }
    return UNA_OK;
}

int UnityBundle::ReadRange(uint64_t offset, uint64_t size, uint8_t* dst, ReadState& st) const {
    if (offset > unpackedTotal_ || size > unpackedTotal_ - offset) return UNA_E_FORMAT;
    if (size == 0) return UNA_OK;
    if (bare_) return source_->Read(offset, dst, static_cast<size_t>(size)) ? UNA_OK : UNA_E_IO;
    const uint64_t end = offset + size;
    // First block that ends after `offset`.
    auto it = std::upper_bound(blocks_.begin(), blocks_.end(), offset, [](uint64_t at, const Block& b) {
        return at < b.unpackedOffset + b.unpackedSize;
    });
    for (; it != blocks_.end() && it->unpackedOffset < end; ++it) {
        const Block& b = *it;
        const uint64_t from = std::max(offset, b.unpackedOffset);
        const uint64_t to = std::min<uint64_t>(end, b.unpackedOffset + b.unpackedSize);
        const size_t n = static_cast<size_t>(to - from);
        if (n == 0) continue;  // an empty block
        uint8_t* out = dst + (from - offset);
        const uint64_t inBlock = from - b.unpackedOffset;
        switch (b.flags & 0x3Fu) {
            case 0:
                if (!source_->Read(b.packedOffset + inBlock, out, n)) return UNA_E_IO;
                break;
            case 1: {
                FixedSink sink{out};
                const int rc = ReadLzma(b, inBlock, n, FixedWrite, &sink, st);
                if (rc != UNA_OK) return rc;
                break;
            }
            default: {  // LZ4 / LZ4HC, sizes bounded when the archive was opened
                const int rc = UnpackLz4(b, st);
                if (rc != UNA_OK) return rc;
                std::memcpy(out, st.block.data() + inBlock, n);
                break;
            }
        }
    }
    return UNA_OK;
}

namespace {

// Decoded LZMA output appended to a vector.
struct AppendSink {
    std::vector<uint8_t>* out;
    bool outOfMemory = false;
};
bool AppendWrite(void* user, size_t, const uint8_t* data, size_t size) {
    auto* s = static_cast<AppendSink*>(user);
    try {
        s->out->insert(s->out->end(), data, data + size);
    } catch (const std::exception&) {
        s->outOfMemory = true;
        return false;
    }
    return true;
}

} // namespace

const UnityBundle::Block* UnityBundle::BlockAt(uint64_t offset) const {
    auto it = std::upper_bound(blocks_.begin(), blocks_.end(), offset, [](uint64_t at, const Block& b) {
        return at < b.unpackedOffset + b.unpackedSize;
    });
    return it == blocks_.end() ? nullptr : &*it;
}

// The buffer follows the data: it is extended block by block (chunk by chunk inside a raw or
// LZMA block) as bytes are actually read or decoded, so what a file says about sizes costs
// nothing until its compressed bytes back it up.
int UnityBundle::ReadGrowing(uint64_t offset, uint64_t size, std::vector<uint8_t>& out, ReadState& st) const {
    if (offset > unpackedTotal_ || size > unpackedTotal_ - offset) return UNA_E_FORMAT;
    if (size > kMaxClipBytes) return UNA_E_OUT_OF_MEMORY;
    if (size == 0) return UNA_OK;  // also: at the very end of the archive there is no block to look at
    const size_t base = out.size();
    const uint64_t end = offset + size;
    auto fail = [&](int rc) {
        out.resize(base);
        return rc;
    };
    auto readChunks = [&](uint64_t fileAt, uint64_t n) {  // straight from the source
        for (uint64_t done = 0; done < n;) {
            const size_t step = static_cast<size_t>(std::min<uint64_t>(n - done, kReadChunkBytes));
            const size_t at = out.size();
            out.resize(at + step);
            if (!source_->Read(fileAt + done, out.data() + at, step)) return false;
            done += step;
        }
        return true;
    };
    if (bare_) return readChunks(offset, size) ? UNA_OK : fail(UNA_E_IO);

    for (const Block* b = BlockAt(offset); b && b != blocks_.data() + blocks_.size() && b->unpackedOffset < end; ++b) {
        const uint64_t from = std::max(offset, b->unpackedOffset);
        const uint64_t to = std::min<uint64_t>(end, b->unpackedOffset + b->unpackedSize);
        const size_t n = static_cast<size_t>(to - from);
        if (n == 0) continue;  // an empty block
        const uint64_t inBlock = from - b->unpackedOffset;
        switch (b->flags & 0x3Fu) {
            case 0:
                if (!readChunks(b->packedOffset + inBlock, n)) return fail(UNA_E_IO);
                break;
            case 1: {
                AppendSink sink{&out};
                const int rc = ReadLzma(*b, inBlock, n, AppendWrite, &sink, st);
                if (rc != UNA_OK) return fail(sink.outOfMemory ? UNA_E_OUT_OF_MEMORY : rc);
                break;
            }
            default: {  // LZ4 / LZ4HC, sizes bounded when the archive was opened
                if (n == b->unpackedSize && st.held != b) {  // the whole block is wanted: unpack it in place
                    if (!Charge(st.budget, b->unpackedSize)) return fail(UNA_E_FORMAT);
                    st.packed.resize(b->packedSize);
                    if (!source_->Read(b->packedOffset, st.packed.data(), st.packed.size())) return fail(UNA_E_IO);
                    const size_t at = out.size();
                    out.resize(at + n);
                    if (!Lz4Decode(st.packed.data(), st.packed.size(), out.data() + at, n)) return fail(UNA_E_FORMAT);
                    break;
                }
                const int rc = UnpackLz4(*b, st);
                if (rc != UNA_OK) return fail(rc);
                out.insert(out.end(), st.block.begin() + static_cast<std::ptrdiff_t>(inBlock),
                           st.block.begin() + static_cast<std::ptrdiff_t>(inBlock + n));
                break;
            }
        }
    }
    return out.size() - base == size ? UNA_OK : fail(UNA_E_FORMAT);
}

// Several ranges, ascending and not overlapping, one buffer each. The reads share `st`, so an
// LZMA block they lie in is decoded in a single pass and an LZ4 block is unpacked once.
// Decoding the block again for every range would make opening an LZMA bundle cost
// (ranges x everything stored before them).
int UnityBundle::ReadRuns(const std::vector<Run>& runs, std::vector<std::vector<uint8_t>>& outs, ReadState& st) const {
    outs.assign(runs.size(), {});
    for (size_t i = 0; i < runs.size(); ++i) {
        const int rc = ReadGrowing(runs[i].offset, runs[i].size, outs[i], st);
        if (rc != UNA_OK) return rc;
    }
    return UNA_OK;
}

// ── Serialized file ────────────────────────────────────────────────

// `base`: where the file starts in the unpacked archive. Only the metadata (type trees and
// the object table) and the AudioClip and AssetBundle objects are read, never the whole file.
int UnityBundle::ParseSerializedFile(uint64_t base, uint64_t size, ReadState& st) {
    uint8_t head[48];
    if (size < sizeof(head)) return UNA_E_FORMAT;
    const int headRc = ReadRange(base, sizeof(head), head, st);
    if (headRc != UNA_OK) return headRc;
    Cursor h;
    h.p = head;
    h.size = sizeof(head);
    h.big = true;
    h.Skip(8);
    const uint32_t version = h.U32();
    h.Skip(4);
    const uint8_t bigEndian = h.U8();
    h.Skip(3);
    // Format 22 (what Unity 6000.3 writes): 64-bit sizes and offsets follow.
    if (version != 22 || bigEndian != 0) return UNA_E_FORMAT;
    const uint32_t metadataSize = h.U32();
    h.U64();  // file size
    const uint64_t dataOffset = h.U64();
    // The object data follows the metadata. Holding a file to that keeps every read of an
    // Open ascending, so no block is unpacked twice.
    if (metadataSize == 0 || metadataSize > kMaxMetadataBytes || metadataSize > size - sizeof(head) || dataOffset > size ||
        dataOffset < sizeof(head) + metadataSize)
        return UNA_E_FORMAT;

    std::vector<uint8_t> meta;
    const int metaRc = ReadGrowing(base + sizeof(head), metadataSize, meta, st);
    if (metaRc != UNA_OK) return metaRc;
    // Offsets below are relative to the metadata; it starts at a multiple of 4, so alignment
    // inside it is the file's alignment.
    Cursor c;
    c.p = meta.data();
    c.size = meta.size();
    c.CStr();  // unity version
    c.U32();   // target platform
    const bool hasTypeTree = c.U8() != 0;

    struct Type {
        int classId = 0;
        TypeTree tree;
        std::vector<Role> roles;  // worked out the first time an object of the type is read
    };
    uint64_t treeNodes = 0;
    const uint32_t typeCount = c.U32();
    if (c.fail || typeCount > (c.size - c.pos) / 23) return UNA_E_FORMAT;
    std::vector<Type> types(typeCount);
    for (Type& t : types) {
        t.classId = static_cast<int>(c.U32());
        c.Skip(1);  // stripped
        c.Skip(2);  // script type index
        if (t.classId == 114) c.Skip(16);  // MonoBehaviour: script id
        c.Skip(16);                        // type hash
        if (hasTypeTree) {
            const uint32_t nodeCount = c.U32();
            const uint32_t stringBytes = c.U32();
            if (c.fail || nodeCount > (c.size - c.pos) / kTypeNodeBytes) return UNA_E_FORMAT;
            const size_t nodeBytes = static_cast<size_t>(nodeCount) * kTypeNodeBytes;
            // Checked one after the other: their sum can wrap a 32-bit size_t.
            if (stringBytes > c.size - c.pos - nodeBytes) return UNA_E_FORMAT;
            t.tree.nodes = c.p + c.pos;
            t.tree.count = static_cast<int>(nodeCount);
            treeNodes += nodeCount;
            t.tree.strings = reinterpret_cast<const char*>(c.p + c.pos + nodeBytes);
            t.tree.stringsSize = stringBytes;
            // Names are read as C strings: the buffer has to end with a terminator.
            if (stringBytes && t.tree.strings[stringBytes - 1] != 0) return UNA_E_FORMAT;
            c.pos += nodeBytes + stringBytes;
            const uint32_t deps = c.U32();
            if (c.fail || deps > (c.size - c.pos) / 4) return UNA_E_FORMAT;
            c.Skip(static_cast<size_t>(deps) * 4);
        }
    }

    const uint32_t objectCount = c.U32();
    if (c.fail || objectCount > (c.size - c.pos) / 24) return UNA_E_FORMAT;
    struct Object {
        int64_t pathId;
        uint64_t start;
        uint32_t size;
        Type* type;
    };
    std::vector<Object> wanted;
    uint64_t objectBytes = 0;
    for (uint32_t i = 0; i < objectCount; ++i) {
        c.Align(4);
        Object o{};
        o.pathId = static_cast<int64_t>(c.U64());
        const uint64_t start = c.U64();
        o.size = c.U32();
        const uint32_t typeIndex = c.U32();
        if (c.fail || typeIndex >= types.size()) return UNA_E_FORMAT;
        o.type = &types[typeIndex];
        const bool clip = o.type->classId == kClassAudioClip;
        if (!clip && o.type->classId != kClassAssetBundle) continue;
        if (start > size - dataOffset || o.size > size - dataOffset - start) return UNA_E_FORMAT;
        if (o.size == 0 || o.size > (clip ? kMaxClipObjectBytes : kMaxBundleObjectBytes)) return UNA_E_FORMAT;
        o.start = dataOffset + start;
        objectBytes += o.size;
        wanted.push_back(o);
    }
    // Objects never share bytes. Refusing overlap keeps everything parsed below within the
    // size of the file, however many rows the table has.
    std::sort(wanted.begin(), wanted.end(), [](const Object& a, const Object& b) { return a.start < b.start; });
    for (size_t i = 1; i < wanted.size(); ++i)
        if (wanted[i].start < wanted[i - 1].start + wanted[i - 1].size) return UNA_E_FORMAT;

    // Path ids are unique in a real file; duplicates would let one long asset path be copied
    // for every row that repeats its id.
    {
        std::unordered_set<int64_t> ids;
        ids.reserve(wanted.size());
        for (const Object& o : wanted)
            if (!ids.insert(o.pathId).second) return UNA_E_FORMAT;
    }

    // Neighbouring objects are read together, so a block of the archive is unpacked once; an
    // LZMA archive is one block, and all of its runs come out of a single pass.
    struct Span {
        size_t first, last;  // objects [first, last)
    };
    std::vector<Span> spans;
    std::vector<Run> runs;
    for (size_t i = 0; i < wanted.size();) {
        size_t j = i + 1;
        uint64_t runEnd = wanted[i].start + wanted[i].size;
        while (j < wanted.size() && wanted[j].start - runEnd <= (64u << 10) &&
               wanted[j].start + wanted[j].size - wanted[i].start <= (8u << 20)) {
            runEnd = wanted[j].start + wanted[j].size;
            ++j;
        }
        spans.push_back({i, j});
        runs.push_back({base + wanted[i].start, runEnd - wanted[i].start});
        i = j;
    }
    std::vector<std::vector<uint8_t>> data;
    const int runsRc = ReadRuns(runs, data, st);
    if (runsRc != UNA_OK) return runsRc;

    ContainerFields container;
    int64_t walkBudget = WalkBudget(objectBytes, treeNodes);
    const size_t firstClip = clips_.size();
    for (size_t s = 0; s < spans.size(); ++s) {
        const uint64_t runStart = wanted[spans[s].first].start;
        for (size_t k = spans[s].first; k < spans[s].last; ++k) {
            const Object& o = wanted[k];
            Cursor oc;
            oc.p = data[s].data() + (o.start - runStart);
            oc.size = o.size;
            oc.budget = walkBudget;
            if (o.type->classId == kClassAssetBundle) {
                // Asset paths: the AssetBundle object maps each one to the object it loads.
                if (o.type->tree.count > 0) {
                    if (o.type->roles.empty()) o.type->roles = BundleRoles(o.type->tree);
                    Walk(o.type->tree, o.type->roles, 0, oc, container, 0);
                    walkBudget = oc.budget;
                    if (oc.fail) return UNA_E_FORMAT;
                } else if (!ReadContainerFixed(oc, container)) {
                    return UNA_E_FORMAT;
                }
                if (container.tooLong) return UNA_E_FORMAT;
                continue;
            }
            ClipFields f;
            if (o.type->tree.count > 0) {
                if (o.type->roles.empty()) o.type->roles = ClipRoles(o.type->tree);
                Walk(o.type->tree, o.type->roles, 0, oc, f, 0);
                walkBudget = oc.budget;
                if (oc.fail || !f.Complete()) return UNA_E_FORMAT;
            } else if (!ReadClipFixed(oc, f)) {
                return UNA_E_FORMAT;
            }
            BundleClip clip = std::move(f.clip);
            clip.pathId = o.pathId;
            clip.resource = std::move(f.source);
            // m_Source is "archive:/CAB-<hash>/CAB-<hash>.resource": the node of that name.
            const std::string resource = BaseName(clip.resource);
            const auto node = std::lower_bound(nodesByPath_.begin(), nodesByPath_.end(), resource,
                                               [&](uint32_t i, const std::string& name) { return nodes_[i].path < name; });
            if (node != nodesByPath_.end() && nodes_[*node].path == resource) {
                const Node& n = nodes_[*node];
                if (clip.offset <= n.size && clip.size <= n.size - clip.offset && clip.size > 0) clip.node = static_cast<int>(*node);
            }
            clips_.push_back(std::move(clip));
        }
        std::vector<uint8_t>().swap(data[s]);  // parsed: let it go
    }

    // Asset path of every clip the container names.
    std::unordered_map<int64_t, const std::string*> paths;
    paths.reserve(container.entries.size());
    for (const ContainerEntry& e : container.entries) paths.emplace(e.pathId, &e.path);
    for (size_t i = firstClip; i < clips_.size(); ++i) {
        const auto found = paths.find(clips_[i].pathId);
        if (found != paths.end()) clips_[i].path = *found->second;
    }
    return UNA_OK;
}

int UnityBundle::Find(const char* name) const {
    if (!name || !*name) return -1;
    const std::string want = Lower(name);
    // Same precedence for every clip: full path, file name, file name without extension, clip name.
    for (int pass = 0; pass < 4; ++pass) {
        for (size_t i = 0; i < clips_.size(); ++i) {
            const BundleClip& c = clips_[i];
            std::string have;
            if (pass == 0) have = Lower(c.path);
            else if (pass == 1) have = Lower(BaseName(c.path));
            else if (pass == 2) {
                have = Lower(BaseName(c.path));
                const size_t dot = have.find_last_of('.');
                if (dot != std::string::npos) have.resize(dot);
            } else have = Lower(c.name);
            if (!have.empty() && have == want) return static_cast<int>(i);
        }
    }
    return -1;
}

int UnityBundle::ReadClip(int index, std::vector<uint8_t>& out) const {
    if (index < 0 || static_cast<size_t>(index) >= clips_.size()) return UNA_E_INVALID_ARG;
    const BundleClip& c = clips_[static_cast<size_t>(index)];
    if (c.node < 0) return UNA_E_IO;  // the data lives outside this archive
    int rc;
    try {
        out.clear();
        ReadState st;
        st.budget = UnpackBudget();
        rc = ReadGrowing(nodes_[static_cast<size_t>(c.node)].offset + c.offset, c.size, out, st);
    } catch (const std::exception&) {
        rc = UNA_E_OUT_OF_MEMORY;
    }
    if (rc != UNA_OK) std::vector<uint8_t>().swap(out);  // nothing half-read is left behind
    return rc;
}

// ── Handles ────────────────────────────────────────────────────────

namespace {

struct Registry {
    struct Slot {
        std::shared_ptr<UnityBundle> bundle;
        uint16_t gen = 0;
    };
    std::mutex mutex;
    std::vector<Slot> slots;
};

Registry& Bundles() {
    static Registry r;
    return r;
}

constexpr size_t kMaxBundles = 4096;

} // namespace

uint32_t RegisterBundle(std::shared_ptr<UnityBundle> bundle) {
    Registry& r = Bundles();
    std::lock_guard<std::mutex> lock(r.mutex);
    size_t slot = 0;
    while (slot < r.slots.size() && r.slots[slot].bundle) ++slot;
    if (slot == r.slots.size()) {
        if (slot >= kMaxBundles) return 0;
        r.slots.emplace_back();
    }
    Registry::Slot& s = r.slots[slot];
    s.gen = static_cast<uint16_t>(s.gen == 0xFFFF ? 1 : s.gen + 1);  // never 0: a handle is never 0
    s.bundle = std::move(bundle);
    return static_cast<uint32_t>(slot + 1) | (static_cast<uint32_t>(s.gen) << 16);
}

std::shared_ptr<UnityBundle> LookupBundle(uint32_t handle) {
    Registry& r = Bundles();
    std::lock_guard<std::mutex> lock(r.mutex);
    const uint32_t slot = handle & 0xFFFFu;
    if (slot == 0 || slot > r.slots.size()) return nullptr;
    const Registry::Slot& s = r.slots[slot - 1];
    return s.gen == (handle >> 16) ? s.bundle : nullptr;
}

bool UnregisterBundle(uint32_t handle) {
    Registry& r = Bundles();
    std::shared_ptr<UnityBundle> drop;  // destroyed after the lock is released: it closes a file
    std::lock_guard<std::mutex> lock(r.mutex);
    const uint32_t slot = handle & 0xFFFFu;
    if (slot == 0 || slot > r.slots.size()) return false;
    Registry::Slot& s = r.slots[slot - 1];
    if (s.gen != (handle >> 16) || !s.bundle) return false;
    drop = std::move(s.bundle);
    return true;
}

void UnregisterAllBundles() {
    Registry& r = Bundles();
    std::vector<std::shared_ptr<UnityBundle>> drop;
    std::lock_guard<std::mutex> lock(r.mutex);
    for (Registry::Slot& s : r.slots)
        if (s.bundle) drop.push_back(std::move(s.bundle));
}

} // namespace una
