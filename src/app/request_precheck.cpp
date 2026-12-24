// B9：从 src/gui/main_form.cpp 机械搬入，判定规则与注释原样保留（行为不变）。
#include "request_precheck.h"
#include "boot_repair.h"
#include "staged_identity.h"

#include <windows.h>

#include "disk/disk.h"
#include "common/i18n.h"

namespace seedrecover {
std::vector<PartitionInfo> BootRepairCandidates(const std::vector<DiskInfo>& disks,
    int disk, int part, const std::function<bool(const PartitionInfo&)>& hasWindows) {
    std::vector<PartitionInfo> out;
    for (const auto& d : disks) for (const auto& p : d.parts) {
        if ((disk >= 0 && d.index != static_cast<unsigned>(disk)) ||
            (part > 0 && p.partNumber != static_cast<unsigned>(part)) ||
            p.letter.size() != 1 || p.isEsp || p.isMsr || p.isRecovery || !hasWindows(p)) continue;
        auto candidate = p; candidate.diskIndex = d.index;
        out.push_back(candidate);
    }
    return out;
}
bool VerifyBootRepairTarget(const PartitionInfo& confirmed, const std::string& identity,
    const std::vector<DiskInfo>& disks, PartitionInfo& current, std::string& detail) {
    if (!FindUniqueStagedTarget(identity, disks, current, detail)) return false;
    if (current.diskIndex != confirmed.diskIndex || current.partNumber != confirmed.partNumber ||
        current.letter != confirmed.letter || current.volumeName != confirmed.volumeName ||
        current.isEsp || current.isMsr || current.isRecovery) {
        detail = "confirmed boot-repair target mapping changed"; return false;
    }
    return true;
}
std::wstring RestoreOperationSummary(const PartitionInfo& p,
                                     const std::wstring& image, int index) {
    auto name = image.substr(image.find_last_of(L"\\/") + 1);
    if (name.size() > 22) name = name.substr(0, 10) + L"\x2026" + name.substr(name.size()-11);
    const auto no = p.displayNo ? p.displayNo : (p.ordinal ? p.ordinal : p.partNumber);
    return Tr(L"目标：磁盘 ") + std::to_wstring(p.diskIndex) + Tr(L" / 分区 ") +
        std::to_wstring(no) + L" (" + (p.letter.empty() ? std::wstring(L"?") : p.letter) + L":)\n" +
        Tr(L"镜像：") + name + Tr(L"，索引 ") + std::to_wstring(index);
}

bool WimArchIs64(int arch) {
    return arch == 6 || arch == 9 || arch == 12;  // IA64 / x64 / ARM64
}

bool IsWin7X86Image(int osMajor, int osMinor, bool is64) {
    return osMajor == 6 && osMinor == 1 && !is64;
}

std::wstring BackupSourceRoot(const std::vector<PartitionInfo>& parts,
                              int selectedIndex) {
    if (selectedIndex < 0 ||
        static_cast<std::size_t>(selectedIndex) >= parts.size())
        return {};
    const std::wstring& letter =
        parts[static_cast<std::size_t>(selectedIndex)].letter;
    if (letter.size() != 1) return {};
    wchar_t drive = letter[0];
    if (drive >= L'a' && drive <= L'z') drive -= L'a' - L'A';
    if (drive < L'A' || drive > L'Z') return {};
    return std::wstring(1, drive) + L":/";
}

int BackupFormatForPath(const std::wstring& path, int currentFormat) {
    if (currentFormat < 0 || currentFormat > 2) currentFormat = 1;
    std::wstring p = path;
    while (!p.empty() &&
           (p.back() == L' ' || p.back() == L'"' || p.back() == L'\''))
        p.pop_back();
    const std::size_t slash = p.find_last_of(L"\\/");
    const std::wstring name =
        slash == std::wstring::npos ? p : p.substr(slash + 1);
    if (name.size() < 4) return currentFormat;
    std::wstring ext = name.substr(name.size() - 4);
    for (auto& c : ext)
        if (c >= L'A' && c <= L'Z') c += L'a' - L'A';
    if (ext == L".esd") return 0;
    if (ext == L".wim") return currentFormat == 2 ? 2 : 1;
    return currentFormat;
}

std::wstring ImagePasswordToCache(const std::wstring& password,
                                  int metadataResult, std::size_t imageCount) {
    return metadataResult == 0 && imageCount > 0 ? password : std::wstring();
}

bool LooksLikeImagePath(const std::wstring& p) {
    if (p.size() < 4) return false;
    size_t n = p.size();
    auto eq = [&](const wchar_t* ext) {
        for (int i = 0; i < 4; ++i) {
            wchar_t a = p[n - 4 + i];
            if (a >= L'A' && a <= L'Z') a = (wchar_t)(a - L'A' + L'a');
            if (a != ext[i]) return false;
        }
        return true;
    };
    return eq(L".wim") || eq(L".esd") || eq(L".swm") || eq(L".zje");
}

// ⚠️ 目录不是镜像：UNC 共享根（\\server\share\）在输入过程中会先变成合法目录，
// 若当成镜像去开，会同步阻塞并触发文本同步/光标跳动
//（2026-10-21 VM 实测：输入汉字跑到最前面）。
bool ImagePathReady(const std::wstring& p) {
    const DWORD a = ::GetFileAttributesW(p.c_str());
    if (a != INVALID_FILE_ATTRIBUTES)
        return (a & FILE_ATTRIBUTE_DIRECTORY) == 0;
    return LooksLikeImagePath(p);
}

}  // namespace seedrecover
