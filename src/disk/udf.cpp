// 只读 UDF 解析实现（见 udf.h）。
#include "udf.h"

#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <cwctype>
#include <limits>
#include <utility>

namespace seedrecover {
namespace {

constexpr uint32_t kBlock = 2048;
constexpr uint64_t kMaxDirectoryBytes = 64ull * 1024 * 1024;
constexpr size_t kMaxExtents = 65536;
constexpr unsigned kMaxAdDepth = 4;

uint16_t Le16(const unsigned char* p) {
    return static_cast<uint16_t>(p[0] | (static_cast<uint16_t>(p[1]) << 8));
}
uint32_t Le32(const unsigned char* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}
uint64_t Le64(const unsigned char* p) {
    return static_cast<uint64_t>(Le32(p)) |
           (static_cast<uint64_t>(Le32(p + 4)) << 32);
}

std::string OffsetDetail(const char* what, unsigned long long off) {
    char buf[96];
    std::snprintf(buf, sizeof(buf), "%s at offset 0x%llx", what, off);
    return buf;
}

void SetErr(IsoErrorInfo* err, IsoError code, std::string detail) {
    if (!err) return;
    err->code = code;
    err->detail = std::move(detail);
}

bool NameEquals(const std::wstring& a, const std::wstring& b) {
    return _wcsicmp(a.c_str(), b.c_str()) == 0;
}

std::vector<std::wstring> SplitPath(const std::wstring& path) {
    std::vector<std::wstring> parts;
    std::wstring cur;
    for (wchar_t c : path) {
        if (c == L'\\') c = L'/';
        if (c == L'/') {
            if (!cur.empty()) parts.push_back(cur);
            cur.clear();
        } else {
            cur.push_back(c);
        }
    }
    if (!cur.empty()) parts.push_back(cur);
    return parts;
}

}  // namespace

UdfReader::UdfReader() = default;
UdfReader::~UdfReader() { Close(); }

void UdfReader::Close() {
    if (file_ != nullptr) {
        CloseHandle(static_cast<HANDLE>(file_));
        file_ = nullptr;
    }
    fileSize_ = 0;
    hasUdf_ = false;
    partitions_.clear();
    partitionMapRefs_.clear();
    root_ = IsoEntry{};
}

bool UdfReader::ReadAt(unsigned long long offset, void* buffer, size_t bytes,
                       IsoErrorInfo* err) const {
    if (bytes == 0) return true;
    if (offset > fileSize_ || bytes > fileSize_ - offset) {
        SetErr(err, IsoError::ExtentOutOfRange, OffsetDetail("UDF read", offset));
        return false;
    }
    LARGE_INTEGER li{};
    li.QuadPart = static_cast<LONGLONG>(offset);
    if (!SetFilePointerEx(static_cast<HANDLE>(file_), li, nullptr, FILE_BEGIN)) {
        SetErr(err, IsoError::ReadFailed,
               "SetFilePointerEx error=" + std::to_string(GetLastError()));
        return false;
    }
    auto* p = static_cast<unsigned char*>(buffer);
    size_t done = 0;
    while (done < bytes) {
        const DWORD want = static_cast<DWORD>(
            std::min<size_t>(bytes - done, 1024 * 1024));
        DWORD got = 0;
        if (!ReadFile(static_cast<HANDLE>(file_), p + done, want, &got, nullptr) ||
            got == 0) {
            SetErr(err, IsoError::ReadFailed,
                   "ReadFile error=" + std::to_string(GetLastError()));
            return false;
        }
        done += got;
    }
    return true;
}

bool UdfReader::ReadBlock(uint32_t block, std::vector<unsigned char>& out,
                          IsoErrorInfo* err) const {
    out.assign(kBlock, 0);
    return ReadAt(static_cast<unsigned long long>(block) * kBlock, out.data(),
                  out.size(), err);
}

bool UdfReader::PartitionStart(uint16_t partRef, uint32_t& start) const {
    if (partRef >= partitionMapRefs_.size()) return false;
    const uint16_t pdNumber = partitionMapRefs_[partRef];
    const auto it = partitions_.find(pdNumber);
    if (it == partitions_.end()) return false;
    start = it->second.start;
    return true;
}

UdfOpenStatus UdfReader::Open(const std::wstring& path, IsoErrorInfo* err) {
    if (err) err->clear();
    Close();
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE |
                               FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN,
                           nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        SetErr(err, IsoError::OpenFailed,
               "CreateFileW error=" + std::to_string(GetLastError()));
        return UdfOpenStatus::OpenFailed;
    }
    file_ = h;
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(h, &size) || size.QuadPart < 0) {
        SetErr(err, IsoError::OpenFailed,
               "GetFileSizeEx error=" + std::to_string(GetLastError()));
        Close();
        return UdfOpenStatus::OpenFailed;
    }
    fileSize_ = static_cast<unsigned long long>(size.QuadPart);
    if (fileSize_ < static_cast<unsigned long long>(257) * kBlock) {
        Close();
        SetErr(err, IsoError::NotIso, "file too small for UDF anchor");
        return UdfOpenStatus::NotUdf;
    }

    // Volume Recognition Sequence：NSR02/NSR03。BEA01/TEA01 只是辅助。
    bool haveNsr = false;
    for (uint32_t block = 16; block < 32; ++block) {
        if (static_cast<unsigned long long>(block + 1) * kBlock > fileSize_)
            break;
        std::vector<unsigned char> b;
        IsoErrorInfo readErr;
        if (!ReadBlock(block, b, &readErr)) {
            SetErr(err, readErr.code, readErr.detail);
            Close();
            return UdfOpenStatus::Corrupt;
        }
        if (b[0] == 0 && (std::memcmp(b.data() + 1, "NSR02", 5) == 0 ||
                          std::memcmp(b.data() + 1, "NSR03", 5) == 0)) {
            haveNsr = true;
            break;
        }
    }
    hasUdf_ = haveNsr;
    if (!haveNsr) {
        Close();
        SetErr(err, IsoError::NotIso, "no UDF NSR02/NSR03 identifier");
        return UdfOpenStatus::NotUdf;
    }

    auto fail = [&](UdfOpenStatus st, IsoError code, std::string detail) {
        Close();
        hasUdf_ = true;
        SetErr(err, code, std::move(detail));
        return st;
    };

    // Anchor Volume Descriptor Pointer 固定在 256 块；也尝试最后一块。
    std::vector<unsigned char> avdp;
    IsoErrorInfo readErr;
    bool haveAvdp = ReadBlock(256, avdp, &readErr) && Le16(avdp.data()) == 2;
    if (!haveAvdp) {
        const uint32_t last =
            fileSize_ >= kBlock ? static_cast<uint32_t>(fileSize_ / kBlock - 1)
                                : 0;
        if (last != 256 && ReadBlock(last, avdp, &readErr) &&
            Le16(avdp.data()) == 2)
            haveAvdp = true;
    }
    if (!haveAvdp)
        return fail(UdfOpenStatus::Corrupt, IsoError::Corrupt,
                    "UDF anchor volume descriptor not found");

    uint32_t vdsLen = Le32(avdp.data() + 16);
    uint32_t vdsLoc = Le32(avdp.data() + 20);
    if (vdsLen < kBlock ||
        static_cast<unsigned long long>(vdsLoc) * kBlock + vdsLen >
            fileSize_) {
        vdsLen = Le32(avdp.data() + 24);
        vdsLoc = Le32(avdp.data() + 28);
    }
    if (vdsLen < kBlock ||
        static_cast<unsigned long long>(vdsLoc) * kBlock + vdsLen >
            fileSize_) {
        return fail(UdfOpenStatus::Corrupt, IsoError::Corrupt,
                    "UDF volume descriptor sequence out of range");
    }
    if (vdsLen > 16ull * 1024 * 1024)
        return fail(UdfOpenStatus::Unsupported, IsoError::Unsupported,
                    "UDF volume descriptor sequence too large");

    std::vector<unsigned char> lvd;
    bool haveLvd = false;
    for (uint64_t off = 0; off + 16 <= vdsLen; off += kBlock) {
        const uint32_t block =
            static_cast<uint32_t>(vdsLoc + off / kBlock);
        if (static_cast<unsigned long long>(block + 1) * kBlock > fileSize_)
            break;
        std::vector<unsigned char> b;
        if (!ReadBlock(block, b, &readErr)) {
            SetErr(err, readErr.code, readErr.detail);
            Close();
            hasUdf_ = true;
            return UdfOpenStatus::Corrupt;
        }
        const uint16_t id = Le16(b.data());
        if (id == 8) break;  // terminating descriptor
        if (id == 5) {
            if (b.size() < 512)
                return fail(UdfOpenStatus::Corrupt, IsoError::Corrupt,
                            "short UDF partition descriptor");
            const uint16_t number = Le16(b.data() + 22);
            const uint32_t start = Le32(b.data() + 188);
            const uint32_t length = Le32(b.data() + 192);
            const uint64_t blocks = fileSize_ / kBlock;
            if (length == 0 ||
                static_cast<uint64_t>(start) + length > blocks) {
                return fail(UdfOpenStatus::Corrupt, IsoError::Corrupt,
                            "UDF partition outside image");
            }
            partitions_[number] = Partition{number, start, length};
        } else if (id == 6) {
            if (b.size() < 440)
                return fail(UdfOpenStatus::Corrupt, IsoError::Corrupt,
                            "short UDF logical volume descriptor");
            lvd = std::move(b);
            haveLvd = true;
        }
    }
    if (!haveLvd || partitions_.empty())
        return fail(UdfOpenStatus::Corrupt, IsoError::Corrupt,
                    "UDF logical volume/partition descriptor missing");
    if (Le32(lvd.data() + 212) != kBlock)
        return fail(UdfOpenStatus::Unsupported, IsoError::Unsupported,
                    "UDF logical block size is not 2048");
    const uint32_t fsdLen = Le32(lvd.data() + 248);
    const uint32_t fsdLb = Le32(lvd.data() + 252);
    const uint16_t fsdPart = Le16(lvd.data() + 256);
    const uint32_t mapLen = Le32(lvd.data() + 264);
    const uint32_t mapCount = Le32(lvd.data() + 268);
    if (mapLen == 0 || mapCount == 0 || 440ull + mapLen > lvd.size())
        return fail(UdfOpenStatus::Corrupt, IsoError::Corrupt,
                    "UDF partition map table invalid");
    size_t mapOff = 440;
    for (uint32_t i = 0; i < mapCount; ++i) {
        if (mapOff + 2 > 440 + mapLen)
            return fail(UdfOpenStatus::Corrupt, IsoError::Corrupt,
                        "UDF partition map table truncated");
        const unsigned char type = lvd[mapOff];
        const unsigned char len = lvd[mapOff + 1];
        if (len < 2 || mapOff + len > 440 + mapLen)
            return fail(UdfOpenStatus::Corrupt, IsoError::Corrupt,
                        "UDF partition map length invalid");
        if (type == 1) {
            if (len < 6)
                return fail(UdfOpenStatus::Corrupt, IsoError::Corrupt,
                            "UDF type 1 partition map too short");
            partitionMapRefs_.push_back(Le16(lvd.data() + mapOff + 4));
        } else {
            return fail(UdfOpenStatus::Unsupported, IsoError::Unsupported,
                        "UDF partition map type 2 (metadata/VAT/sparing)");
        }
        mapOff += len;
    }
    if (partitionMapRefs_.empty())
        return fail(UdfOpenStatus::Corrupt, IsoError::Corrupt,
                    "UDF partition map has no type 1 entry");
    for (uint16_t ref : partitionMapRefs_)
        if (partitions_.find(ref) == partitions_.end())
            return fail(UdfOpenStatus::Corrupt, IsoError::Corrupt,
                        "UDF partition map references missing partition");

    uint32_t partStart = 0;
    if (!PartitionStart(fsdPart, partStart))
        return fail(UdfOpenStatus::Corrupt, IsoError::Corrupt,
                    "UDF file set partition reference invalid");
    const uint64_t fsdAbs =
        static_cast<uint64_t>(partStart + fsdLb) * kBlock;
    if (fsdAbs + 512 > fileSize_)
        return fail(UdfOpenStatus::Corrupt, IsoError::Corrupt,
                    "UDF file set descriptor out of range");
    const uint32_t readLen =
        std::max<uint32_t>(512, std::min<uint32_t>(fsdLen, 4096));
    std::vector<unsigned char> fsd(readLen, 0);
    if (!ReadAt(fsdAbs, fsd.data(), fsd.size(), &readErr))
        return fail(UdfOpenStatus::Corrupt, readErr.code, readErr.detail);
    if (Le16(fsd.data()) != 256)
        return fail(UdfOpenStatus::Corrupt, IsoError::Corrupt,
                    "UDF file set descriptor tag mismatch");
    Icb rootIcb;
    rootIcb.length = Le32(fsd.data() + 400);
    rootIcb.lb = Le32(fsd.data() + 404);
    rootIcb.partRef = Le16(fsd.data() + 408);
    if (rootIcb.length == 0) rootIcb.length = kBlock;
    IsoEntry root;
    if (!ReadIcbFile(rootIcb, root, &readErr)) {
        if (readErr.code == IsoError::Unsupported)
            return fail(UdfOpenStatus::Unsupported, readErr.code,
                        readErr.detail);
        return fail(UdfOpenStatus::Corrupt, readErr.code, readErr.detail);
    }
    if (!root.isDirectory)
        return fail(UdfOpenStatus::Corrupt, IsoError::Corrupt,
                    "UDF root ICB is not a directory");
    root.name.clear();
    root.path.clear();
    root_ = std::move(root);
    return UdfOpenStatus::Ok;
}

bool UdfReader::ReadIcbFile(const Icb& icb, IsoEntry& out,
                            IsoErrorInfo* err) {
    uint32_t partStart = 0;
    if (!PartitionStart(icb.partRef, partStart)) {
        SetErr(err, IsoError::Corrupt, "UDF ICB partition reference invalid");
        return false;
    }
    const uint64_t abs =
        static_cast<uint64_t>(partStart + icb.lb) * kBlock;
    uint32_t len = icb.length ? icb.length : kBlock;
    if (len < 512 || len > 64 * kBlock) {
        SetErr(err, IsoError::Corrupt, "UDF ICB length invalid");
        return false;
    }
    if (static_cast<unsigned long long>(abs) + len > fileSize_) {
        SetErr(err, IsoError::ExtentOutOfRange,
               OffsetDetail("UDF ICB", abs));
        return false;
    }
    std::vector<unsigned char> fe(len, 0);
    if (!ReadAt(abs, fe.data(), fe.size(), err)) return false;
    return ParseFileEntry(fe, icb, out, err);
}

bool UdfReader::ParseFileEntry(const std::vector<unsigned char>& fe,
                               const Icb& icb, IsoEntry& out,
                               IsoErrorInfo* err) {
    if (fe.size() < 176) {
        SetErr(err, IsoError::Corrupt, "UDF file entry too short");
        return false;
    }
    const uint16_t tag = Le16(fe.data());
    if (tag != 261 && tag != 266) {
        SetErr(err, IsoError::Corrupt, "UDF file entry tag mismatch");
        return false;
    }
    const size_t header = tag == 261 ? 176 : 216;
    if (fe.size() < header) {
        SetErr(err, IsoError::Corrupt, "UDF file entry header truncated");
        return false;
    }
    const uint8_t fileType = fe[27];
    if (fileType == 3) {
        SetErr(err, IsoError::Unsupported, "UDF indirect entry");
        return false;
    }
    const uint64_t infoLen = Le64(fe.data() + 56);
    const uint32_t lEa = Le32(fe.data() + (tag == 261 ? 168 : 208));
    const uint32_t lAd = Le32(fe.data() + (tag == 261 ? 172 : 212));
    if (lEa > fe.size() - header || lAd > fe.size() - header - lEa) {
        SetErr(err, IsoError::Corrupt, "UDF file entry EA/AD length invalid");
        return false;
    }
    const unsigned adType = Le16(fe.data() + 34) & 0x7;
    out = IsoEntry{};
    out.isDirectory = fileType == 4;
    out.size = infoLen;
    const size_t adOff = header + lEa;
    if (lAd == 0) {
        if (infoLen != 0) {
            IsoExtent zero{};
            zero.bytes = static_cast<uint32_t>(
                std::min<uint64_t>(infoLen, std::numeric_limits<uint32_t>::max()));
            zero.zero = true;
            out.extents.push_back(zero);
        }
        return true;
    }
    if (adType == 3) {
        if (infoLen > fe.size() - adOff) {
            SetErr(err, IsoError::Corrupt, "UDF embedded data truncated");
            return false;
        }
        out.embedded.assign(fe.begin() + adOff,
                            fe.begin() + adOff + static_cast<size_t>(infoLen));
        return true;
    }
    if (adType != 0 && adType != 1) {
        SetErr(err, IsoError::Unsupported,
               adType == 2 ? "UDF extended_ad" : "UDF allocation descriptor type");
        return false;
    }
    if (!ParseExtents(fe, adOff, lAd, adType, icb.partRef, infoLen,
                      out.extents, 0, err))
        return false;
    uint64_t covered = 0;
    for (const auto& e : out.extents) covered += e.bytes;
    if (covered < infoLen) {
        IsoExtent zero{};
        const uint64_t remain = infoLen - covered;
        zero.bytes = static_cast<uint32_t>(
            std::min<uint64_t>(remain, std::numeric_limits<uint32_t>::max()));
        zero.zero = true;
        out.extents.push_back(zero);
    }
    return true;
}

bool UdfReader::ParseExtents(const std::vector<unsigned char>& fe,
                             size_t adOff, size_t adLen, unsigned adType,
                             uint16_t partRef, unsigned long long infoLen,
                             std::vector<IsoExtent>& out, unsigned depth,
                             IsoErrorInfo* err) {
    if (depth > kMaxAdDepth) {
        SetErr(err, IsoError::Unsupported, "UDF allocation descriptor nesting");
        return false;
    }
    if (adOff > fe.size() || adLen > fe.size() - adOff) {
        SetErr(err, IsoError::Corrupt, "UDF allocation descriptor range invalid");
        return false;
    }
    size_t p = adOff;
    const size_t end = adOff + adLen;
    while (p < end) {
        uint32_t rawLen = 0;
        uint32_t length = 0;
        unsigned type = 0;
        uint32_t lb = 0;
        uint16_t ref = 0;
        if (adType == 0) {
            if (p + 8 > end) {
                SetErr(err, IsoError::Corrupt, "UDF short_ad truncated");
                return false;
            }
            rawLen = Le32(fe.data() + p);
            lb = Le32(fe.data() + p + 4);
            type = rawLen >> 30;
            length = rawLen & 0x3FFFFFFF;
            p += 8;
            ref = partRef;
        } else {
            if (p + 16 > end) {
                SetErr(err, IsoError::Corrupt, "UDF long_ad truncated");
                return false;
            }
            rawLen = Le32(fe.data() + p);
            lb = Le32(fe.data() + p + 4);
            ref = Le16(fe.data() + p + 8);
            type = rawLen >> 30;
            length = rawLen & 0x3FFFFFFF;
            p += 16;
        }
        if (length == 0 && lb == 0 && type == 0) break;
        if (length == 0) continue;
        if (type == 3) {
            SetErr(err, IsoError::Unsupported,
                   "UDF allocation extent descriptor (type 3)");
            return false;
        }
        if (type == 0) {
            uint32_t extentStart = 0;
            if (!PartitionStart(ref, extentStart)) {
                SetErr(err, IsoError::Corrupt,
                       "UDF extent partition reference invalid");
                return false;
            }
            const auto it = partitions_.find(partitionMapRefs_[ref]);
            if (it == partitions_.end()) {
                SetErr(err, IsoError::Corrupt, "UDF partition missing");
                return false;
            }
            const auto& part = it->second;
            if (lb > part.length ||
                static_cast<uint64_t>(lb) + (length + kBlock - 1) / kBlock >
                    part.length) {
                SetErr(err, IsoError::ExtentOutOfRange,
                       "UDF extent outside partition");
                return false;
            }
            if (out.size() >= kMaxExtents) {
                SetErr(err, IsoError::Corrupt, "too many UDF extents");
                return false;
            }
            out.push_back(IsoExtent{
                static_cast<uint32_t>(extentStart + lb), length, false});
        } else {
            if (out.size() >= kMaxExtents) {
                SetErr(err, IsoError::Corrupt, "too many UDF extents");
                return false;
            }
            out.push_back(IsoExtent{0, length, true});
        }
        (void)infoLen;
    }
    return true;
}

bool UdfReader::ReadFidName(const std::vector<unsigned char>& data, size_t off,
                            size_t len, std::wstring& name) const {
    name.clear();
    if (len == 0 || off + len > data.size()) return false;
    const unsigned char comp = data[off];
    if (comp == 8) {
        for (size_t i = 1; i < len; ++i) {
            const unsigned char c = data[off + i];
            if (c != 0) name.push_back(static_cast<wchar_t>(c));
        }
    } else if (comp == 16) {
        for (size_t i = 1; i + 1 < len; i += 2) {
            const wchar_t c = static_cast<wchar_t>(
                (static_cast<uint16_t>(data[off + i]) << 8) |
                data[off + i + 1]);
            if (c != 0) name.push_back(c);
        }
    } else {
        return false;
    }
    while (!name.empty() && name.back() == L' ') name.pop_back();
    return !name.empty();
}

bool UdfReader::ReadDirectory(const IsoEntry& dir,
                              std::vector<IsoEntry>& out,
                              IsoErrorInfo* err) {
    out.clear();
    if (!dir.isDirectory) {
        SetErr(err, IsoError::NotDirectory, "UDF entry is not a directory");
        return false;
    }
    if (dir.size == 0) return true;
    if (dir.size > kMaxDirectoryBytes) {
        SetErr(err, IsoError::Corrupt, "UDF directory too large");
        return false;
    }
    std::vector<unsigned char> data(static_cast<size_t>(dir.size));
    size_t got = 0;
    if (!ReadEntry(dir, 0, data.data(), data.size(), got, err)) return false;
    if (got != data.size()) {
        SetErr(err, IsoError::ReadFailed, "short UDF directory read");
        return false;
    }
    size_t p = 0;
    while (p + 38 <= data.size()) {
        const uint16_t tag = Le16(data.data() + p);
        if (tag == 0) {
            bool allZero = true;
            for (size_t i = p; i < data.size(); ++i)
                if (data[i] != 0) { allZero = false; break; }
            if (allZero) break;
            SetErr(err, IsoError::Corrupt, OffsetDetail("UDF FID tag", p));
            return false;
        }
        if (tag != 257) {
            SetErr(err, IsoError::Corrupt, OffsetDetail("UDF FID tag", p));
            return false;
        }
        const unsigned char characteristics = data[p + 18];
        const size_t nameLen = data[p + 19];
        const size_t implLen = Le16(data.data() + p + 36);
        const size_t total = 38 + implLen + nameLen;
        const size_t padded = (total + 3) & ~size_t(3);
        if (padded < 40 || p + padded > data.size()) {
            SetErr(err, IsoError::Corrupt,
                   OffsetDetail("UDF FID length", p));
            return false;
        }
        if (nameLen != 0) {
            std::wstring name;
            if (!ReadFidName(data, p + 38 + implLen, nameLen, name)) {
                SetErr(err, IsoError::Corrupt,
                       OffsetDetail("UDF FID name", p));
                return false;
            }
            if (name != L"." && name != L".." &&
                (characteristics & 0x08) == 0 &&
                (characteristics & 0x04) == 0) {
                Icb icb;
                icb.length = Le32(data.data() + p + 20);
                icb.lb = Le32(data.data() + p + 24);
                icb.partRef = Le16(data.data() + p + 28);
                if (icb.length == 0) icb.length = kBlock;
                IsoEntry child;
                if (!ReadIcbFile(icb, child, err)) return false;
                child.name = std::move(name);
                child.path = dir.path.empty() ? child.name
                                              : dir.path + L"/" + child.name;
                out.push_back(std::move(child));
            }
        }
        p += padded;
    }
    return true;
}

bool UdfReader::Resolve(const std::wstring& path, IsoEntry& out,
                        IsoErrorInfo* err) {
    if (err) err->clear();
    if (!IsOpen()) {
        SetErr(err, IsoError::ReadFailed, "UDF reader is not open");
        return false;
    }
    IsoEntry cur = root_;
    for (const auto& comp : SplitPath(path)) {
        if (comp == L".") continue;
        if (comp == L"..") {
            SetErr(err, IsoError::NotFound, "parent path not accepted");
            return false;
        }
        if (!cur.isDirectory) {
            SetErr(err, IsoError::NotDirectory, "UDF path component not dir");
            return false;
        }
        std::vector<IsoEntry> entries;
        if (!ReadDirectory(cur, entries, err)) return false;
        bool found = false;
        for (const auto& e : entries) {
            if (NameEquals(e.name, comp)) {
                cur = e;
                found = true;
                break;
            }
        }
        if (!found) {
            SetErr(err, IsoError::NotFound, "UDF path not found");
            return false;
        }
    }
    out = cur;
    return true;
}

bool UdfReader::ListDirectory(const std::wstring& path,
                              std::vector<IsoEntry>& out,
                              IsoErrorInfo* err) {
    IsoEntry dir;
    if (!Resolve(path, dir, err)) return false;
    if (!dir.isDirectory) {
        SetErr(err, IsoError::NotDirectory, "UDF requested path not dir");
        return false;
    }
    return ReadDirectory(dir, out, err);
}

bool UdfReader::FindEntry(const std::wstring& path, IsoEntry& out,
                          IsoErrorInfo* err) {
    return Resolve(path, out, err);
}

bool UdfReader::ReadEntry(const IsoEntry& entry,
                          unsigned long long offset, void* buffer,
                          size_t bytes, size_t& read, IsoErrorInfo* err) {
    read = 0;
    if (err) err->clear();
    if (!IsOpen()) {
        SetErr(err, IsoError::ReadFailed, "UDF reader is not open");
        return false;
    }
    if (offset >= entry.size) return true;
    const unsigned long long available = entry.size - offset;
    if (bytes > available) bytes = static_cast<size_t>(available);
    if (bytes == 0) return true;
    auto* dst = static_cast<unsigned char*>(buffer);
    if (!entry.embedded.empty()) {
        if (offset >= entry.embedded.size()) return true;
        const size_t take = static_cast<size_t>(
            std::min<unsigned long long>(bytes,
                                         entry.embedded.size() - offset));
        std::memcpy(dst, entry.embedded.data() + static_cast<size_t>(offset),
                    take);
        read = take;
        return true;
    }
    unsigned long long skip = offset;
    for (const auto& ext : entry.extents) {
        if (skip >= ext.bytes) {
            skip -= ext.bytes;
            continue;
        }
        const size_t take = static_cast<size_t>(
            std::min<unsigned long long>(bytes - read, ext.bytes - skip));
        if (take == 0) break;
        if (ext.zero) {
            std::memset(dst + read, 0, take);
            read += take;
            skip = 0;
            if (read == bytes) break;
            continue;
        }
        const unsigned long long abs =
            static_cast<unsigned long long>(ext.lba) * kBlock + skip;
        if (abs > fileSize_ || take > fileSize_ - abs) {
            SetErr(err, IsoError::ExtentOutOfRange,
                   OffsetDetail("UDF read", abs));
            return false;
        }
        if (!ReadAt(abs, dst + read, take, err)) return false;
        read += take;
        skip = 0;
        if (read == bytes) break;
    }
    return true;
}

}  // namespace seedrecover
