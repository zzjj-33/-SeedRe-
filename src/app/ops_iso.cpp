// 「从 ISO 中提取 ESD/WIM」的 app 编排实现（见 ops_iso.h）。
#include "ops_iso.h"

#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cwctype>
#include <limits>
#include <map>
#include <memory>
#include <utility>

#include "common/i18n.h"
#include "common/logger.h"
#include "disk/udf.h"

namespace seedrecover {
namespace {

constexpr unsigned long long kMarginMin = 256ull * 1024 * 1024;

std::wstring JoinPath(const std::wstring& dir, const std::wstring& name) {
    if (dir.empty()) return name;
    if (dir.back() == L'\\' || dir.back() == L'/') return dir + name;
    return dir + L"\\" + name;
}

std::wstring DirectoryOf(const std::wstring& path) {
    const size_t slash = path.find_last_of(L"\\/");
    if (slash == std::wstring::npos) return std::wstring();
    std::wstring dir = path.substr(0, slash);
    if (dir.size() == 2 && dir[1] == L':') dir += L"\\";  // E: 变成 E:\（末尾斜杠）
    return dir;
}

// 盘符根 C:\x → C:\；UNC \\server\share\x → \\server\share\（末尾斜杠）。
std::wstring RootOf(const std::wstring& path) {
    if (path.size() >= 2 && iswalpha(path[0]) && path[1] == L':') {
        return path.substr(0, 2) + L"\\";
    }
    if (path.rfind(L"\\\\", 0) == 0) {
        size_t p = path.find(L'\\', 2);
        if (p == std::wstring::npos) return path;
        p = path.find(L'\\', p + 1);
        if (p == std::wstring::npos) return path + L"\\";
        return path.substr(0, p + 1);
    }
    return std::wstring();
}

bool QueryFreeBytes(const std::wstring& dir, unsigned long long* freeBytes) {
    if (freeBytes) *freeBytes = 0;
    ULARGE_INTEGER freeAvail{}, total{}, totalFree{};
    if (!GetDiskFreeSpaceExW(dir.c_str(), &freeAvail, &total, &totalFree))
        return false;
    if (freeBytes) *freeBytes = freeAvail.QuadPart;
    return true;
}

bool IsReadOnlyVolume(const std::wstring& root) {
    if (root.empty()) return false;
    wchar_t name[128] = {};
    wchar_t fs[32] = {};
    DWORD flags = 0;
    if (!GetVolumeInformationW(root.c_str(), name, 128, nullptr, nullptr,
                               &flags, fs, 32))
        return false;
    return (flags & FILE_READ_ONLY_VOLUME) != 0;
}

bool Exists(const std::wstring& path) {
    return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
}

bool WriteAll(HANDLE h, const void* data, size_t bytes, DWORD* error) {
    const auto* p = static_cast<const unsigned char*>(data);
    size_t done = 0;
    while (done < bytes) {
        const DWORD want = static_cast<DWORD>(
            std::min<size_t>(bytes - done, 1024 * 1024));
        DWORD wrote = 0;
        if (!WriteFile(h, p + done, want, &wrote, nullptr) || wrote == 0) {
            if (error) *error = GetLastError();
            return false;
        }
        done += wrote;
    }
    return true;
}

bool RemoveQuietly(const std::wstring& path, const char* what) {
    if (!Exists(path)) return true;
    SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_NORMAL);
    if (DeleteFileW(path.c_str())) {
        LogInfo(std::string(what) + " removed: " + W2U(path));
        return true;
    }
    LogWarn(std::string(what) + " remove failed err=" +
            std::to_string(GetLastError()) + " path=" + W2U(path));
    return false;
}

class FsSource {
public:
    virtual ~FsSource() = default;
    virtual bool Open(const std::wstring& path, IsoErrorInfo* err) = 0;
    virtual bool ListDirectory(const std::wstring& path,
                               std::vector<IsoEntry>& out,
                               IsoErrorInfo* err) = 0;
    virtual bool FindEntry(const std::wstring& path, IsoEntry& out,
                           IsoErrorInfo* err) = 0;
    virtual bool ReadEntry(const IsoEntry& entry, unsigned long long offset,
                           void* buffer, size_t bytes, size_t& read,
                           IsoErrorInfo* err) = 0;
    virtual bool HasUdf() const = 0;
};

class IsoFsSource final : public FsSource {
public:
    bool Open(const std::wstring& path, IsoErrorInfo* err) override {
        return reader_.Open(path, err) == IsoOpenStatus::Ok;
    }
    bool ListDirectory(const std::wstring& path, std::vector<IsoEntry>& out,
                       IsoErrorInfo* err) override {
        return reader_.ListDirectory(path, out, err);
    }
    bool FindEntry(const std::wstring& path, IsoEntry& out,
                   IsoErrorInfo* err) override {
        return reader_.FindEntry(path, out, err);
    }
    bool ReadEntry(const IsoEntry& entry, unsigned long long offset,
                   void* buffer, size_t bytes, size_t& read,
                   IsoErrorInfo* err) override {
        return reader_.ReadEntry(entry, offset, buffer, bytes, read, err);
    }
    bool HasUdf() const override { return reader_.HasUdf(); }

private:
    Iso9660Reader reader_;
};

class UdfFsSource final : public FsSource {
public:
    bool Open(const std::wstring& path, IsoErrorInfo* err) override {
        return reader_.Open(path, err) == UdfOpenStatus::Ok;
    }
    bool ListDirectory(const std::wstring& path, std::vector<IsoEntry>& out,
                       IsoErrorInfo* err) override {
        return reader_.ListDirectory(path, out, err);
    }
    bool FindEntry(const std::wstring& path, IsoEntry& out,
                   IsoErrorInfo* err) override {
        return reader_.FindEntry(path, out, err);
    }
    bool ReadEntry(const IsoEntry& entry, unsigned long long offset,
                   void* buffer, size_t bytes, size_t& read,
                   IsoErrorInfo* err) override {
        return reader_.ReadEntry(entry, offset, buffer, bytes, read, err);
    }
    bool HasUdf() const override { return reader_.HasUdf(); }

private:
    UdfReader reader_;
};

std::unique_ptr<FsSource> MakeFsSource(IsoFsFormat format) {
    if (format == IsoFsFormat::Udf)
        return std::unique_ptr<FsSource>(new UdfFsSource());
    return std::unique_ptr<FsSource>(new IsoFsSource());
}

std::string FsOpenFailure(const std::wstring& isoPath,
                          const IsoErrorInfo& info) {
    std::string msg;
    switch (info.code) {
        case IsoError::OpenFailed:
            msg = Tr("无法打开 ISO 文件：");
            break;
        case IsoError::NotIso:
            msg = Tr("这个文件不是可识别的 ISO9660/UDF 光盘镜像（可能已损坏或格式不受支持）。");
            break;
        case IsoError::UdfOnly:
            msg = Tr("这个 ISO 的 UDF 布局无法读取；请挂载后复制 sources\\install.*，或换用其它工具。");
            break;
        case IsoError::Unsupported:
            msg = Tr("这个 UDF 镜像的布局暂不支持（可能是 UDF 2.50 元数据分区/VAT/sparing）。请挂载后复制 sources\\install.*，或换用其它工具。");
            break;
        case IsoError::Corrupt:
            msg = Tr("ISO/UDF 的目录结构损坏，没有写出任何文件。");
            break;
        default:
            msg = Tr("无法读取 ISO/UDF 镜像。");
            break;
    }
    msg += Tr("（文件：");
    msg += W2U(isoPath);
    if (!info.detail.empty()) {
        msg += Tr("；原因：");
        msg += info.detail;
    }
    msg += Tr("）");
    return msg;
}

IsoFindStatus StatusForError(IsoError code) {
    switch (code) {
        case IsoError::OpenFailed: return IsoFindStatus::OpenFailed;
        case IsoError::NotIso: return IsoFindStatus::NotIso;
        case IsoError::UdfOnly: return IsoFindStatus::UdfOnly;
        case IsoError::Unsupported: return IsoFindStatus::UdfUnsupported;
        case IsoError::Corrupt:
        case IsoError::ReadFailed:
        case IsoError::ExtentOutOfRange:
            return IsoFindStatus::Corrupt;
        case IsoError::NotFound: return IsoFindStatus::NoInstallImage;
        default: return IsoFindStatus::Corrupt;
    }
}

bool BuildInstallCandidates(const std::vector<IsoEntry>& entries,
                            IsoFsFormat format, IsoScanResult& r) {
    r.candidates.clear();
    r.sawBootWim = false;
    IsoImageCandidate esd;
    IsoImageCandidate wim;
    std::map<int, IsoEntry> swm;
    for (const auto& entry : entries) {
        if (entry.isDirectory) continue;
        std::wstring lower = entry.name;
        for (auto& c : lower) c = static_cast<wchar_t>(towlower(c));
        if (lower == L"boot.wim") r.sawBootWim = true;
        int partNo = 0;
        const IsoInstallKind kind = ClassifyIsoInstallName(entry.name, &partNo);
        if (kind == IsoInstallKind::None) continue;
        if (entry.extents.empty() && entry.embedded.empty()) {
            r.detail = "install entry has no data";
            continue;
        }
        // UDF bridge 的 ISO9660 侧常见 0/0xFFFFFFFF 占位；跳过，交给 UDF。
        if (format == IsoFsFormat::Iso9660 && entry.extents.size() <= 1 &&
            (entry.size == 0 || entry.size >= 0xFFFFFFFFull)) {
            r.detail = "ISO9660 install entry is a UDF placeholder";
            continue;
        }
        if (kind == IsoInstallKind::Esd) {
            esd.displayName = entry.name;
            esd.firstEntryPath = entry.path;
            esd.parts.push_back(IsoImagePart{entry.path, entry.size, 1});
            esd.totalBytes = entry.size;
            esd.partCount = 1;
            esd.format = format;
        } else if (kind == IsoInstallKind::Wim) {
            wim.displayName = entry.name;
            wim.firstEntryPath = entry.path;
            wim.parts.push_back(IsoImagePart{entry.path, entry.size, 1});
            wim.totalBytes = entry.size;
            wim.partCount = 1;
            wim.format = format;
        } else if (kind == IsoInstallKind::Swm) {
            swm[partNo] = entry;
        }
    }
    if (!esd.parts.empty()) r.candidates.push_back(std::move(esd));
    if (!wim.parts.empty()) r.candidates.push_back(std::move(wim));
    if (!swm.empty() && swm.count(1) != 0) {
        IsoImageCandidate split;
        split.displayName = swm[1].name;
        split.firstEntryPath = swm[1].path;
        split.partCount = static_cast<int>(swm.size());
        split.format = format;
        for (const auto& kv : swm) {
            split.parts.push_back(
                IsoImagePart{kv.second.path, kv.second.size, kv.first});
            split.totalBytes += kv.second.size;
        }
        r.candidates.push_back(std::move(split));
    }
    return !r.candidates.empty();
}

struct SourceScan {
    bool opened = false;
    IsoScanResult result;
};

SourceScan ScanOneSource(FsSource& source, IsoFsFormat format,
                         const std::wstring& isoPath) {
    SourceScan scan;
    IsoErrorInfo info;
    scan.opened = source.Open(isoPath, &info);
    scan.result.format = format;
    scan.result.hasUdf = source.HasUdf();
    if (!scan.opened) {
        scan.result.status = StatusForError(info.code);
        scan.result.detail = info.detail;
        if (scan.result.status == IsoFindStatus::NoInstallImage)
            scan.result.status = IsoFindStatus::Corrupt;
        return scan;
    }
    std::vector<IsoEntry> entries;
    if (!source.ListDirectory(L"sources", entries, &info)) {
        if (info.code == IsoError::NotFound) {
            scan.result.status = IsoFindStatus::NoInstallImage;
            scan.result.detail = "sources directory not found";
        } else {
            scan.result.status = IsoFindStatus::Corrupt;
            scan.result.detail = info.detail;
        }
        return scan;
    }
    if (BuildInstallCandidates(entries, format, scan.result)) {
        scan.result.status = IsoFindStatus::Ok;
    } else {
        scan.result.status = IsoFindStatus::NoInstallImage;
        if (scan.result.detail.empty())
            scan.result.detail = "sources/install.esd|wim|swm not found";
    }
    return scan;
}

}  // namespace

IsoMediaKind ClassifyIsoMedia(const std::wstring& isoPath) {
    const std::wstring root = RootOf(isoPath);
    if (root.empty()) return IsoMediaKind::Unknown;
    switch (GetDriveTypeW(root.c_str())) {
        case DRIVE_FIXED: return IsoMediaKind::Fixed;
        case DRIVE_CDROM: return IsoMediaKind::Cdrom;
        case DRIVE_REMOVABLE: return IsoMediaKind::Removable;
        case DRIVE_REMOTE: return IsoMediaKind::Remote;
        case DRIVE_RAMDISK: return IsoMediaKind::RamDisk;
        default: return IsoMediaKind::Unknown;
    }
}

const wchar_t* IsoMediaLabel(IsoMediaKind kind) {
    switch (kind) {
        case IsoMediaKind::Fixed: return Tr(L"固定硬盘");
        case IsoMediaKind::Cdrom: return Tr(L"光驱（只读）");
        case IsoMediaKind::Removable: return Tr(L"U 盘 / 可移动盘");
        case IsoMediaKind::Remote: return Tr(L"网络位置");
        case IsoMediaKind::RamDisk: return Tr(L"内存盘");
        default: return Tr(L"未知介质");
    }
}

unsigned long long IsoExtractRequiredBytes(unsigned long long imageBytes) {
    const unsigned long long margin =
        std::max(kMarginMin, imageBytes / 50);
    if (imageBytes > std::numeric_limits<unsigned long long>::max() - margin)
        return std::numeric_limits<unsigned long long>::max();
    return imageBytes + margin;
}

std::wstring IsoDefaultOutputName(const std::wstring& isoPath,
                                  const std::wstring& entryName) {
    return IsoOutputFileName(isoPath, entryName, 1);
}

std::wstring IsoUniqueOutputFirst(const std::wstring& dir,
                                  const std::wstring& stem,
                                  const std::wstring& entryName,
                                  int partCount) {
    // 借 IsoOutputFileName 统一扩展名大小写（x.iso + INSTALL.ESD → x.esd）。
    const std::wstring sample = IsoOutputFileName(L"x.iso", entryName, 1);
    const std::wstring ext = sample.size() > 1 ? sample.substr(1) : std::wstring();
    const std::wstring base = stem.empty() ? L"image" : stem;
    if (partCount < 1) partCount = 1;
    for (int n = 0; n < 30000; ++n) {
        const std::wstring name =
            base + (n == 0 ? std::wstring()
                           : L"_" + std::to_wstring(n)) + ext;
        const std::wstring first = JoinPath(dir, name);
        bool taken = Exists(first) || Exists(first + L".part");
        for (int part = 2; !taken && part <= partCount; ++part) {
            const std::wstring path = IsoPartFileName(first, part);
            taken = Exists(path) || Exists(path + L".part");
        }
        if (!taken) return first;
    }
    return std::wstring();
}

bool CheckIsoDestination(const std::wstring& dir,
                         unsigned long long requiredBytes,
                         unsigned long long* freeBytes, std::string* detail) {
    if (freeBytes) *freeBytes = 0;
    const DWORD attr = GetFileAttributesW(dir.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_DIRECTORY) == 0) {
        if (detail) *detail = "directory not found";
        return false;
    }
    const std::wstring root = RootOf(dir);
    if (IsReadOnlyVolume(root)) {
        if (detail) *detail = "volume is read-only";
        return false;
    }
    unsigned long long free = 0;
    if (!QueryFreeBytes(dir, &free)) {
        if (detail) *detail = "cannot query free space error=" +
                             std::to_string(GetLastError());
        return false;
    }
    if (freeBytes) *freeBytes = free;
    if (requiredBytes != 0 && free < requiredBytes) {
        if (detail) *detail = "not enough free space";
        return false;
    }
    return true;
}

IsoDestination SuggestIsoDestination(const std::wstring& isoPath,
                                     unsigned long long requiredBytes,
                                     const PartitionInfo* restoreTarget) {
    IsoDestination out;
    out.media = ClassifyIsoMedia(isoPath);
    out.requiredBytes = requiredBytes;

    if (out.media == IsoMediaKind::Fixed) {
        const std::wstring dir = DirectoryOf(isoPath);
        unsigned long long free = 0;
        std::string detail;
        if (!dir.empty() &&
            CheckIsoDestination(dir, requiredBytes, &free, &detail)) {
            out.ok = true;
            out.dir = dir;
            out.sameAsSource = true;
            out.freeBytes = free;
            return out;
        }
        out.detail = detail;
    }

    struct Pick {
        std::wstring dir;
        bool target = false;
        bool system = false;
        unsigned long long free = 0;
    };
    std::vector<Pick> picks;
    unsigned long long bestFree = 0;
    for (const auto& disk : EnumerateDisks(false)) {
        for (const auto& part : disk.parts) {
            if (part.letter.empty() || part.isEsp || part.isMsr ||
                part.isRecovery)
                continue;
            const std::wstring root = part.letter + L":\\";
            unsigned long long free = 0;
            std::string detail;
            if (!CheckIsoDestination(root, requiredBytes, &free, &detail)) {
                if (part.freeBytes > bestFree) bestFree = part.freeBytes;
                continue;
            }
            const bool target =
                restoreTarget != nullptr &&
                restoreTarget->diskIndex == disk.index &&
                restoreTarget->partNumber == part.partNumber;
            picks.push_back(Pick{root, target, part.isSystem, free});
            if (free > bestFree) bestFree = free;
        }
    }
    if (picks.empty()) {
        out.freeBytes = bestFree;
        out.detail = "no writable fixed volume with enough space";
        return out;
    }
    std::sort(picks.begin(), picks.end(), [](const Pick& a, const Pick& b) {
        if (a.target != b.target) return !a.target;  // 优先非还原目标盘
        if (a.system != b.system) return !a.system;  // 再优先非系统盘
        return a.free > b.free;                      // 最后取空间最大
    });
    out.ok = true;
    out.dir = picks.front().dir;
    out.freeBytes = picks.front().free;
    out.excludedRestoreTarget = restoreTarget != nullptr && !picks.front().target;
    return out;
}

IsoScanResult ScanIsoForInstallImages(const std::wstring& isoPath) {
    IsoFsSource iso;
    const SourceScan isoScan =
        ScanOneSource(iso, IsoFsFormat::Iso9660, isoPath);
    if (isoScan.result.status == IsoFindStatus::Ok)
        return isoScan.result;
    if (isoScan.result.status == IsoFindStatus::OpenFailed)
        return isoScan.result;

    // ISO9660 侧没有可用候选（或 UDF bridge 只有占位/README）时，
    // 用内置只读 UDF 解析器再读一次；不挂载、不依赖 Win8+ API。
    UdfFsSource udf;
    const SourceScan udfScan = ScanOneSource(udf, IsoFsFormat::Udf, isoPath);
    if (udfScan.opened) {
        // UDF 能打开就以它的结果为准：Ok / NoInstall / Corrupt 都比
        // “ISO9660 侧没有”更准确。
        return udfScan.result;
    }
    if (udfScan.result.status == IsoFindStatus::UdfUnsupported)
        return udfScan.result;

    IsoScanResult out = isoScan.result;
    out.hasUdf = out.hasUdf || udfScan.result.hasUdf;
    if (out.hasUdf) {
        // 识别到 UDF 但内置读取器无法使用（不支持/损坏）：保留 UDF 提示，
        // 不再误报“没有安装镜像”。
        out.status = IsoFindStatus::UdfOnly;
        if (!udfScan.result.detail.empty()) out.detail = udfScan.result.detail;
    }
    return out;
}

int ExtractIsoImage(const IsoExtractPlan& plan, IsoByteProgress progress,
                    IsoExtractResult* result, std::string& err) {
    err.clear();
    if (result) *result = IsoExtractResult{};
    if (plan.isoPath.empty() || plan.outputFirst.empty() || plan.parts.empty()) {
        err = Tr("提取参数不完整");
        return 1;
    }

    auto reader = MakeFsSource(plan.format);
    IsoErrorInfo info;
    if (!reader->Open(plan.isoPath, &info)) {
        err = FsOpenFailure(plan.isoPath, info);
        LogWarn("iso extract: open failed: " + info.detail);
        return 1;
    }

    unsigned long long total = 0;
    for (const auto& part : plan.parts) {
        if (part.size > std::numeric_limits<unsigned long long>::max() - total) {
            err = Tr("镜像大小异常，已停止提取");
            return 1;
        }
        total += part.size;
    }
    if (total == 0) total = plan.totalBytes;

    // 先把所有目标存在性检查一遍：不覆盖模式下不在用户已有文件旁边
    // 先拷几十 GB 再发现重名。
    std::vector<std::wstring> outputs;
    outputs.reserve(plan.parts.size());
    for (const auto& part : plan.parts) {
        const std::wstring output =
            IsoPartFileName(plan.outputFirst, part.partNumber);
        if (!plan.overwrite && Exists(output)) {
            err = Tr("目标文件已存在：") + W2U(output);
            return 3;
        }
        outputs.push_back(output);
    }

    std::vector<std::wstring> temps;
    temps.reserve(outputs.size());
    unsigned long long done = 0;
    std::vector<unsigned char> buffer(1024 * 1024);

    for (size_t i = 0; i < plan.parts.size(); ++i) {
        const auto& part = plan.parts[i];
        IsoEntry entry;
        if (!reader->FindEntry(part.entryPath, entry, &info)) {
            err = Tr("ISO 中找不到要提取的文件：") + W2U(part.entryPath);
            if (!info.detail.empty()) err += Tr("（") + info.detail + Tr("）");
            for (const auto& tmp : temps) RemoveQuietly(tmp, "iso .part");
            return 1;
        }
        if (entry.isDirectory) {
            err = Tr("ISO 中的目标不是文件：") + W2U(part.entryPath);
            for (const auto& tmp : temps) RemoveQuietly(tmp, "iso .part");
            return 1;
        }
        if (entry.size != part.size) {
            err = Tr("ISO 目录项在提取前发生了变化：") + W2U(part.entryPath);
            for (const auto& tmp : temps) RemoveQuietly(tmp, "iso .part");
            return 1;
        }

        const std::wstring temp = outputs[i] + L".part";
        if (Exists(temp)) {
            err = Tr("临时文件已存在，请先删除后重试：") + W2U(temp);
            for (const auto& tmp : temps) RemoveQuietly(tmp, "iso .part");
            return 1;
        }
        HANDLE out = CreateFileW(
            temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
            FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
        if (out == INVALID_HANDLE_VALUE) {
            err = Tr("无法创建输出文件：") + W2U(temp) + Tr("（错误码 ") +
                  std::to_string(GetLastError()) + Tr("）");
            for (const auto& tmp : temps) RemoveQuietly(tmp, "iso .part");
            return 1;
        }

        unsigned long long offset = 0;
        bool failed = false;
        bool cancelled = false;
        DWORD writeError = 0;
        while (offset < entry.size) {
            const size_t want = static_cast<size_t>(
                std::min<unsigned long long>(buffer.size(), entry.size - offset));
            size_t got = 0;
            if (!reader->ReadEntry(entry, offset, buffer.data(), want, got,
                                  &info) ||
                got == 0) {
                failed = true;
                break;
            }
            if (!WriteAll(out, buffer.data(), got, &writeError)) {
                failed = true;
                break;
            }
            offset += got;
            done += got;
            if (progress && progress(done, total)) {
                cancelled = true;
                break;
            }
        }
        if (!failed && !cancelled && !FlushFileBuffers(out)) {
            failed = true;
            writeError = GetLastError();
        }
        CloseHandle(out);

        if (cancelled) {
            bool clean = RemoveQuietly(temp, "iso .part");
            for (const auto& tmp : temps)
                clean = RemoveQuietly(tmp, "iso .part") && clean;
            if (!clean)
                err = Tr("请查看日志后手动清理。");
            LogInfo("iso extract: cancelled by user");
            return 2;
        }
        if (failed) {
            RemoveQuietly(temp, "iso .part");
            for (const auto& tmp : temps) RemoveQuietly(tmp, "iso .part");
            if (info.code != IsoError::None) {
                err = Tr("读取 ISO 失败：") + W2U(part.entryPath) +
                      Tr("（") + info.detail + Tr("）");
            } else {
                err = Tr("写入输出文件失败：") + W2U(temp) + Tr("（错误码 ") +
                      std::to_string(writeError) + Tr("）");
            }
            return 1;
        }
        temps.push_back(temp);
    }

    // 发布前再问一次取消：用户可能恰好在最后一块写完后点了取消。
    // 此时所有内容都还在 .part，删除它们即可，绝不留下“半个分卷”的正式名。
    if (progress && progress(done, total)) {
        bool clean = true;
        for (const auto& tmp : temps)
            clean = RemoveQuietly(tmp, "iso .part") && clean;
        if (!clean)
            err = Tr("请查看日志后手动清理。");
        LogInfo("iso extract: cancelled before publish");
        return 2;
    }

    // 全部内容写完并 Flush 后才发布最终文件名；发布期间不再接受取消，
    // 避免出现“用户已看到取消，但一半分卷已经叫正式名字”的中间态。
    std::vector<std::wstring> published;
    for (size_t i = 0; i < outputs.size(); ++i) {
        DWORD flags = MOVEFILE_WRITE_THROUGH;
        if (plan.overwrite) flags |= MOVEFILE_REPLACE_EXISTING;
        if (!MoveFileExW(temps[i].c_str(), outputs[i].c_str(), flags)) {
            const DWORD e = GetLastError();
            for (size_t j = i; j < temps.size(); ++j)
                RemoveQuietly(temps[j], "iso .part");
            err = Tr("无法把临时文件改名为最终文件：") + W2U(outputs[i]) +
                  Tr("（错误码 ") + std::to_string(e) + Tr("）");
            if (!published.empty())
                err += Tr("；已发布的分卷保留，未完成的临时文件已删除。");
            if (result) {
                result->firstPath = plan.outputFirst;
                result->outputs = published;
                result->bytes = done;
            }
            return 1;
        }
        published.push_back(outputs[i]);
    }

    if (result) {
        result->firstPath = plan.outputFirst;
        result->outputs = published;
        result->bytes = done;
    }
    LogInfo("iso extract: ok bytes=" + std::to_string(done) + " first=" +
            W2U(plan.outputFirst) + " parts=" +
            std::to_string(plan.parts.size()));
    return 0;
}

}  // namespace seedrecover
