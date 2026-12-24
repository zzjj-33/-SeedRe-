// ISO9660 只读解析实现（见 iso9660.h 的边界说明）。
#include "iso9660.h"

#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <cwctype>
#include <limits>
#include <vector>

namespace seedrecover {
namespace {

constexpr uint32_t kSector = 2048;
constexpr uint64_t kMaxDirectoryBytes = 64ull * 1024 * 1024;

uint16_t Le16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0] | (static_cast<uint16_t>(p[1]) << 8));
}
uint32_t Le32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}
uint16_t Be16(const uint8_t* p) {
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

std::string OffsetDetail(const char* what, unsigned long long off) {
    char buf[96];
    std::snprintf(buf, sizeof(buf), "%s at offset 0x%llx", what, off);
    return buf;
}

bool ReadAt(HANDLE h, unsigned long long offset, void* buffer, size_t bytes,
            IsoErrorInfo* err) {
    if (bytes == 0) return true;
    LARGE_INTEGER li{};
    li.QuadPart = static_cast<LONGLONG>(offset);
    if (!SetFilePointerEx(h, li, nullptr, FILE_BEGIN)) {
        if (err) {
            err->code = IsoError::ReadFailed;
            err->detail = "SetFilePointerEx error=" +
                          std::to_string(GetLastError());
        }
        return false;
    }
    auto* p = static_cast<uint8_t*>(buffer);
    size_t done = 0;
    while (done < bytes) {
        const DWORD want = static_cast<DWORD>(
            std::min<size_t>(bytes - done, 1024 * 1024));
        DWORD got = 0;
        if (!ReadFile(h, p + done, want, &got, nullptr) || got == 0) {
            if (err) {
                err->code = IsoError::ReadFailed;
                err->detail = "ReadFile error=" +
                              std::to_string(GetLastError());
            }
            return false;
        }
        done += got;
    }
    return true;
}

bool NameEquals(const std::wstring& a, const std::wstring& b) {
    return _wcsicmp(a.c_str(), b.c_str()) == 0;
}

// ISO9660 名称（ASCII 或 Joliet UCS-2BE），去掉版本号 ;1 与尾部空格/点。
std::wstring DecodeName(const uint8_t* p, int len, bool joliet) {
    std::wstring s;
    if (joliet) {
        for (int i = 0; i + 1 < len; i += 2) {
            const wchar_t c = static_cast<wchar_t>(Be16(p + i));
            if (c != 0) s.push_back(c);
        }
    } else {
        for (int i = 0; i < len; ++i) {
            if (p[i] != 0) s.push_back(static_cast<wchar_t>(p[i]));
        }
    }
    while (!s.empty() && (s.back() == L' ' || s.back() == L'.')) s.pop_back();
    const size_t semi = s.find_last_of(L';');
    if (semi != std::wstring::npos && semi + 1 < s.size()) {
        bool digits = true;
        for (size_t i = semi + 1; i < s.size(); ++i) {
            if (!iswdigit(s[i])) {
                digits = false;
                break;
            }
        }
        if (digits) s.resize(semi);
    }
    return s;
}

std::wstring NormalizeIsoPath(const std::wstring& path) {
    std::wstring out;
    for (wchar_t c : path) {
        if (c == L'\\') c = L'/';
        if (c == L'/') {
            if (!out.empty() && out.back() != L'/') out.push_back(L'/');
        } else {
            out.push_back(c);
        }
    }
    while (!out.empty() && out.front() == L'/') out.erase(out.begin());
    while (!out.empty() && out.back() == L'/') out.pop_back();
    return out;
}

std::vector<std::wstring> SplitPath(const std::wstring& path) {
    std::vector<std::wstring> parts;
    std::wstring cur;
    for (wchar_t c : NormalizeIsoPath(path)) {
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

bool IsPowerOfTwo(uint32_t v) { return v != 0 && (v & (v - 1)) == 0; }

}  // namespace

Iso9660Reader::Iso9660Reader() = default;
Iso9660Reader::~Iso9660Reader() { Close(); }

void Iso9660Reader::Close() {
    if (file_ != nullptr) {
        CloseHandle(static_cast<HANDLE>(file_));
        file_ = nullptr;
    }
    fileSize_ = 0;
    blockSize_ = 2048;
    hasUdf_ = false;
    joliet_ = false;
    root_ = IsoEntry{};
}

bool Iso9660Reader::IsOpen() const { return file_ != nullptr; }

IsoOpenStatus Iso9660Reader::Open(const std::wstring& path, IsoErrorInfo* err) {
    if (err) err->clear();
    Close();
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE |
                               FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN,
                           nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        if (err) {
            err->code = IsoError::OpenFailed;
            err->detail = "CreateFileW error=" + std::to_string(GetLastError());
        }
        return IsoOpenStatus::OpenFailed;
    }
    file_ = h;
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(h, &size) || size.QuadPart < 0) {
        if (err) {
            err->code = IsoError::OpenFailed;
            err->detail = "GetFileSizeEx error=" + std::to_string(GetLastError());
        }
        Close();
        return IsoOpenStatus::OpenFailed;
    }
    fileSize_ = static_cast<unsigned long long>(size.QuadPart);
    if (fileSize_ < static_cast<unsigned long long>(16) * kSector + kSector) {
        if (err) {
            err->code = IsoError::NotIso;
            err->detail = "file smaller than volume descriptor area";
        }
        Close();
        return IsoOpenStatus::NotIso;
    }

    std::vector<uint8_t> pvd(kSector);
    std::vector<uint8_t> svd(kSector);
    bool havePvd = false;
    bool haveJoliet = false;
    bool haveUdf = false;
    // 注意：ISO9660 的终止符（255）之后还可能有 UDF 的 VRS
    // （BEA01/NSR02/NSR03）—— 实测 WinPE/Windows 混合盘就在
    // 16=PVD, 17=Boot, 18=Terminator, 19=BEA01, 20=NSR02。
    // 因此这里不能一看到终止符就 break；继续扫有限个扇区，只认
    // CD001 / UDF 标识，避免把后面的文件数据当成卷描述符。
    for (int i = 0; i < 64; ++i) {
        const uint64_t off =
            (static_cast<uint64_t>(16) + static_cast<uint64_t>(i)) * kSector;
        if (off + kSector > fileSize_) break;
        std::vector<uint8_t> desc(kSector);
        if (!ReadAt(h, off, desc.data(), desc.size(), err)) {
            Close();
            return IsoOpenStatus::Corrupt;
        }
        const uint8_t type = desc[0];
        const char* id = reinterpret_cast<const char*>(desc.data() + 1);
        if (std::memcmp(id, "CD001", 5) == 0) {
            // 主卷/Joliet 只可能出现在卷描述符区前部；后面的扇区是文件数据，
            // 即使偶然出现 "CD001" 也不能当成卷描述符。
            if (i < 8 && type == 1 && !havePvd) {
                pvd = desc;
                havePvd = true;
            } else if (i < 8 && type == 2 && !haveJoliet && desc[88] == '%' &&
                       desc[89] == '/') {
                svd = desc;  // Joliet SVD
                haveJoliet = true;
            }
        } else if (type == 0 &&
                   (std::memcmp(id, "NSR02", 5) == 0 ||
                    std::memcmp(id, "NSR03", 5) == 0 ||
                    std::memcmp(id, "BEA01", 5) == 0)) {
            haveUdf = true;
        }
    }
    hasUdf_ = haveUdf;
    if (!havePvd && !haveJoliet) {
        Close();
        hasUdf_ = haveUdf;  // Close 重置了它；UDF 提示要用
        if (err) {
            err->code = haveUdf ? IsoError::UdfOnly : IsoError::NotIso;
            err->detail = haveUdf ? "UDF volume descriptor found"
                                  : "no ISO9660 primary volume descriptor";
        }
        return haveUdf ? IsoOpenStatus::UdfOnly : IsoOpenStatus::NotIso;
    }

    const bool useJoliet = !havePvd && haveJoliet;
    const std::vector<uint8_t>& vd = useJoliet ? svd : pvd;
    joliet_ = useJoliet;
    const uint32_t logical = Le16(vd.data() + 128);
    blockSize_ = (logical >= 512 && logical <= 65536 && IsPowerOfTwo(logical))
                     ? logical
                     : kSector;

    const size_t rootOff = 156;
    if (rootOff + 34 > vd.size() || vd[rootOff] < 34) {
        if (err) {
            err->code = IsoError::Corrupt;
            err->detail = "root directory record too short";
        }
        Close();
        return IsoOpenStatus::Corrupt;
    }
    const uint8_t extAttr = vd[rootOff + 1];
    const uint32_t lba = Le32(vd.data() + rootOff + 2);
    const uint32_t bytes = Le32(vd.data() + rootOff + 10);
    const uint8_t flags = vd[rootOff + 25];
    if ((flags & 0x02) == 0) {
        if (err) {
            err->code = IsoError::Corrupt;
            err->detail = "root directory record is not a directory";
        }
        Close();
        return IsoOpenStatus::Corrupt;
    }
    root_ = IsoEntry{};
    root_.isDirectory = true;
    root_.size = bytes;
    if (bytes > 0) {
        const uint64_t start =
            (static_cast<uint64_t>(lba) + extAttr) * blockSize_;
        if (start > fileSize_ || bytes > fileSize_ - start) {
            if (err) {
                err->code = IsoError::ExtentOutOfRange;
                err->detail = OffsetDetail("root directory", start);
            }
            Close();
            return IsoOpenStatus::Corrupt;
        }
        root_.extents.push_back(
            IsoExtent{static_cast<uint32_t>(lba + extAttr), bytes});
    }
    return IsoOpenStatus::Ok;
}

bool Iso9660Reader::Resolve(const std::wstring& path, IsoEntry& out,
                            IsoErrorInfo* err) {
    if (err) err->clear();
    if (!IsOpen()) {
        if (err) err->code = IsoError::ReadFailed;
        return false;
    }
    IsoEntry cur = root_;
    for (const auto& comp : SplitPath(path)) {
        if (comp == L".") continue;
        if (comp == L"..") {
            if (err) {
                err->code = IsoError::NotFound;
                err->detail = "parent path component is not accepted";
            }
            return false;
        }
        if (!cur.isDirectory) {
            if (err) {
                err->code = IsoError::NotDirectory;
                err->detail = "path component is not a directory";
            }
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
            if (err) {
                err->code = IsoError::NotFound;
                err->detail = "path not found";
            }
            return false;
        }
    }
    out = cur;
    return true;
}

bool Iso9660Reader::ReadDirectory(const IsoEntry& dir,
                                  std::vector<IsoEntry>& out,
                                  IsoErrorInfo* err) {
    out.clear();
    if (!dir.isDirectory) {
        if (err) {
            err->code = IsoError::NotDirectory;
            err->detail = "entry is not a directory";
        }
        return false;
    }
    if (dir.size == 0) return true;
    if (dir.size > kMaxDirectoryBytes) {
        if (err) {
            err->code = IsoError::Corrupt;
            err->detail = "directory larger than safety cap";
        }
        return false;
    }
    std::vector<uint8_t> data(static_cast<size_t>(dir.size));
    size_t got = 0;
    if (!ReadEntry(dir, 0, data.data(), data.size(), got, err)) return false;
    if (got != data.size()) {
        if (err) {
            err->code = IsoError::ReadFailed;
            err->detail = "short directory read";
        }
        return false;
    }

    IsoEntry pending;
    bool hasPending = false;
    bool pendingMulti = false;
    auto flush = [&] {
        if (hasPending) {
            out.push_back(pending);
            hasPending = false;
            pendingMulti = false;
        }
    };

    size_t pos = 0;
    while (pos < data.size()) {
        if (data[pos] == 0) {
            const size_t next =
                (pos / blockSize_ + 1) * static_cast<size_t>(blockSize_);
            if (next <= pos) break;
            pos = next;
            continue;
        }
        if (pos + 34 > data.size()) {
            if (err) {
                err->code = IsoError::Corrupt;
                err->detail = OffsetDetail("truncated directory record", pos);
            }
            return false;
        }
        const uint8_t len = data[pos];
        if (len < 34 || pos + len > data.size()) {
            if (err) {
                err->code = IsoError::Corrupt;
                err->detail = OffsetDetail("bad directory record length", pos);
            }
            return false;
        }
        const uint8_t nameLen = data[pos + 32];
        if (nameLen == 0 || 33u + nameLen > len) {
            if (err) {
                err->code = IsoError::Corrupt;
                err->detail = OffsetDetail("bad directory name length", pos);
            }
            return false;
        }
        const uint8_t* name = data.data() + pos + 33;
        if (nameLen == 1 && (name[0] == 0x00 || name[0] == 0x01)) {
            pos += len;  // "." / ".."
            continue;
        }
        const uint8_t extAttr = data[pos + 1];
        const uint32_t lba = Le32(data.data() + pos + 2);
        const uint32_t bytes = Le32(data.data() + pos + 10);
        const uint8_t flags = data[pos + 25];
        IsoEntry e;
        e.isDirectory = (flags & 0x02) != 0;
        e.name = DecodeName(name, nameLen, joliet_);
        if (e.name.empty()) {
            pos += len;
            continue;
        }
        e.path = dir.path.empty() ? e.name : dir.path + L"/" + e.name;
        if (bytes > 0) {
            const uint64_t start =
                (static_cast<uint64_t>(lba) + extAttr) * blockSize_;
            if (start > fileSize_ || bytes > fileSize_ - start) {
                if (err) {
                    err->code = IsoError::ExtentOutOfRange;
                    err->detail = OffsetDetail("directory entry data", start);
                }
                return false;
            }
            e.extents.push_back(
                IsoExtent{static_cast<uint32_t>(lba + extAttr), bytes});
            e.size = bytes;
        }
        const bool multi = (flags & 0x80) != 0;

        if (hasPending && pendingMulti && pending.isDirectory == e.isDirectory &&
            NameEquals(pending.name, e.name)) {
            pending.extents.insert(pending.extents.end(), e.extents.begin(),
                                   e.extents.end());
            pending.size += e.size;
            pendingMulti = multi;
            if (!multi) {
                out.push_back(pending);
                hasPending = false;
            }
        } else {
            flush();
            pending = std::move(e);
            hasPending = true;
            pendingMulti = multi;
            if (!multi) {
                out.push_back(pending);
                hasPending = false;
            }
        }
        pos += len;
    }
    flush();
    return true;
}

bool Iso9660Reader::ListDirectory(const std::wstring& path,
                                  std::vector<IsoEntry>& out,
                                  IsoErrorInfo* err) {
    IsoEntry dir;
    if (!Resolve(path, dir, err)) return false;
    if (!dir.isDirectory) {
        if (err) {
            err->code = IsoError::NotDirectory;
            err->detail = "requested path is not a directory";
        }
        return false;
    }
    return ReadDirectory(dir, out, err);
}

bool Iso9660Reader::FindEntry(const std::wstring& path, IsoEntry& out,
                              IsoErrorInfo* err) {
    return Resolve(path, out, err);
}

bool Iso9660Reader::ReadEntry(const IsoEntry& entry,
                              unsigned long long offset, void* buffer,
                              size_t bytes, size_t& read, IsoErrorInfo* err) {
    read = 0;
    if (err) err->clear();
    if (!IsOpen()) {
        if (err) err->code = IsoError::ReadFailed;
        return false;
    }
    if (offset >= entry.size) return true;
    const unsigned long long available = entry.size - offset;
    if (bytes > available) bytes = static_cast<size_t>(available);
    if (bytes == 0) return true;

    unsigned long long skip = offset;
    auto* dst = static_cast<uint8_t*>(buffer);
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
            static_cast<unsigned long long>(ext.lba) * blockSize_ + skip;
        if (abs > fileSize_ || take > fileSize_ - abs) {
            if (err) {
                err->code = IsoError::ExtentOutOfRange;
                err->detail = OffsetDetail("read", abs);
            }
            return false;
        }
        if (!ReadAt(static_cast<HANDLE>(file_), abs, dst + read, take, err))
            return false;
        read += take;
        skip = 0;
        if (read == bytes) break;
    }
    return true;
}

// ── 纯命名辅助 ──────────────────────────────────────────────────────

IsoInstallKind ClassifyIsoInstallName(const std::wstring& fileName,
                                      int* swmPart) {
    if (swmPart) *swmPart = 0;
    std::wstring name = fileName;
    const size_t slash = name.find_last_of(L"\\/");
    if (slash != std::wstring::npos) name = name.substr(slash + 1);
    std::wstring lower;
    lower.reserve(name.size());
    for (wchar_t c : name) lower.push_back(static_cast<wchar_t>(towlower(c)));

    if (lower == L"install.esd") {
        if (swmPart) *swmPart = 1;
        return IsoInstallKind::Esd;
    }
    if (lower == L"install.wim") {
        if (swmPart) *swmPart = 1;
        return IsoInstallKind::Wim;
    }
    const std::wstring prefix = L"install";
    const std::wstring suffix = L".swm";
    if (lower.size() >= prefix.size() + suffix.size() &&
        lower.compare(0, prefix.size(), prefix) == 0 &&
        lower.compare(lower.size() - suffix.size(), suffix.size(), suffix) ==
            0) {
        const std::wstring digits =
            lower.substr(prefix.size(), lower.size() - prefix.size() -
                                           suffix.size());
        int part = 1;
        if (!digits.empty()) {
            if (digits.size() > 4) return IsoInstallKind::None;
            for (wchar_t c : digits)
                if (!iswdigit(c)) return IsoInstallKind::None;
            part = _wtoi(digits.c_str());
            if (part <= 0) return IsoInstallKind::None;
        }
        if (swmPart) *swmPart = part;
        return IsoInstallKind::Swm;
    }
    return IsoInstallKind::None;
}

std::wstring IsoOutputStem(const std::wstring& isoPath) {
    const size_t slash = isoPath.find_last_of(L"\\/");
    std::wstring name =
        slash == std::wstring::npos ? isoPath : isoPath.substr(slash + 1);
    const size_t dot = name.find_last_of(L'.');
    if (dot != std::wstring::npos && dot > 0 &&
        _wcsicmp(name.c_str() + dot, L".iso") == 0) {
        name.resize(dot);
    }
    if (name.empty()) name = L"image";
    return name;
}

namespace {
std::wstring EntryExtension(const std::wstring& entryName) {
    const size_t slash = entryName.find_last_of(L"\\/");
    const std::wstring name =
        slash == std::wstring::npos ? entryName : entryName.substr(slash + 1);
    const size_t dot = name.find_last_of(L'.');
    return dot == std::wstring::npos ? std::wstring() : name.substr(dot);
}
}  // namespace

std::wstring IsoOutputFileName(const std::wstring& isoPath,
                               const std::wstring& entryName, int partNumber) {
    const std::wstring stem = IsoOutputStem(isoPath);
    std::wstring ext = EntryExtension(entryName);
    // ISO9660 目录项通常是大写（INSTALL.ESD;1）；输出按用户规格用常见小写
    // 扩展名。Windows 大小写不敏感，但列表/提示里更符合习惯。
    if (_wcsicmp(ext.c_str(), L".esd") == 0) ext = L".esd";
    else if (_wcsicmp(ext.c_str(), L".wim") == 0) ext = L".wim";
    else if (_wcsicmp(ext.c_str(), L".swm") == 0) ext = L".swm";
    if (partNumber <= 1) return stem + ext;
    return stem + std::to_wstring(partNumber) + ext;
}

std::wstring IsoPartFileName(const std::wstring& firstPath, int partNumber) {
    if (partNumber <= 1) return firstPath;
    const size_t slash = firstPath.find_last_of(L"\\/");
    const size_t dot = firstPath.find_last_of(L'.');
    if (dot == std::wstring::npos ||
        (slash != std::wstring::npos && dot < slash)) {
        return firstPath + std::to_wstring(partNumber);
    }
    return firstPath.substr(0, dot) + std::to_wstring(partNumber) +
           firstPath.substr(dot);
}

}  // namespace seedrecover
