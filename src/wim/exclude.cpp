// 捕获排除配置实现。wimlib_add_image 的 config_file 参数直接接受此格式。
#include "exclude.h"

#include <windows.h>

#include <algorithm>
#include <string>
#include <vector>

#include "common/i18n.h"
#include "common/relocate.h"

namespace seedrecover {
namespace {

bool DirExists(const std::wstring& p) {
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

}  // namespace

const char* DefaultExclusionConfig() {
    return
        "[ExclusionList]\n"
        "\\hiberfil.sys\n"
        "\\pagefile.sys\n"
        "\\swapfile.sys\n"
        "\\$ntfs.log\n"
        "\\System Volume Information\n"
        "\\$Recycle.Bin*\n"
        "\\Recycler\n"
        "\\.zj-rollback\n"
        "\\.zj-trash\n"
        "\\Windows\\CSC\n"
        "\\Windows\\Temp*\n"
        "\\Windows\\Logs*\n"
        "\\Windows\\Prefetch*\n"
        "\\Windows\\SoftwareDistribution\n"
        "\\Windows\\CbsTemp*\n"
        "\\Windows\\servicing\\Sessions\\Sessions.back.xml\n"
        "\\Users\\*\\AppData\\Local\\Temp*\n"
        "\\Users\\*\\AppData\\Local\\Microsoft\\OneDrive*\n"
        "\\ProgramData\\Alibaba\\AlibabaProtectDT\\Logs*\n"
        "\\Users\\*\\AppData\\Local\\Microsoft\\Windows\\INetCache*\n"
        "\\Users\\*\\AppData\\Local\\Microsoft\\Windows\\Explorer*\n"
        "\\Windows\\winsxs\\InstallTemp*\n"
        "\\Windows\\winsxs\\ManifestCache*\n"
        "\\*.et\n"
        "\\*.tmp\n";
    // 注意：**不要**排除注册表事务日志（`\\Windows\\System32\\config\\*.LOG1/2`、
    // `*.regtrans-ms`、`*.TM.blf`、`\\Users\\*\\NTUSER.DAT*.LOG*`）。
    // 热备（VSS）时若有 hive 处于"脏"状态（primary_seq != secondary_seq，运行中的
    // 系统很常见），Windows 开机必须靠这些日志把 hive 恢复一致；日志被排除 =
    // **还原后黑屏起不来**（PIT-056，实测 SYSTEM hive primary=130/secondary=129）。
    // 微软默认 WimScript.ini 也不排除它们。日志只有几 MB，随包捕获即可。
    // ↑ 单元测试 tests/unit_tests.cpp 有**回归守卫**，别手滑加回去。
}

std::vector<std::wstring> ParseWimlibErrorText(const std::wstring& source,
                                               const std::string& text) {
    auto toRelative = [&](const std::string& rawUtf8) {
        std::wstring p = U2W(rawUtf8);
        std::replace(p.begin(), p.end(), L'/', L'\\');
        if (p.rfind(L"\\\\?\\", 0) == 0) p = p.substr(4);
        const size_t shadow = p.find(L"HarddiskVolumeShadowCopy");
        if (shadow != std::wstring::npos) {
            const size_t slash = p.find(L'\\', shadow);
            if (slash != std::wstring::npos) p = p.substr(slash);
        }
        std::wstring root = source;
        while (!root.empty() && (root.back() == L'\\' || root.back() == L'/'))
            root.pop_back();
        if (!root.empty() && p.size() >= root.size() &&
            _wcsnicmp(p.c_str(), root.c_str(), root.size()) == 0)
            p = p.substr(root.size());
        if (p.empty()) return std::wstring();
        if (p[0] != L'\\') p = L"\\" + p;
        return p;
    };

    std::vector<std::wstring> out;
    size_t pos = 0;
    while ((pos = text.find('"', pos)) != std::string::npos) {
        const size_t end = text.find('"', pos + 1);
        if (end == std::string::npos) break;
        const std::string candidate = text.substr(pos + 1, end - pos - 1);
        pos = end + 1;
        if (candidate.find("GLOBALROOT") == std::string::npos &&
            candidate.find(":\\") == std::string::npos &&
            candidate.find("\\\\?\\") == std::string::npos)
            continue;
        const std::wstring rel = toRelative(candidate);
        if (rel.empty()) continue;
        if (std::find(out.begin(), out.end(), rel) == out.end())
            out.push_back(rel);
    }
    return out;
}

bool IsCloudPlaceholderReparseTag(unsigned long tag) {
    // 0x9000001A（IO_REPARSE_TAG_CLOUD）及 0x9000X01A 变体；
    // OneDrive 还会使用 IO_REPARSE_TAG_FILE_PLACEHOLDER。
    if (tag == static_cast<unsigned long>(IO_REPARSE_TAG_FILE_PLACEHOLDER))
        return true;
    const unsigned long kCloudMask = 0x0000F000ul;
    return (tag & ~kCloudMask) ==
           static_cast<unsigned long>(IO_REPARSE_TAG_CLOUD);
}

const std::vector<std::wstring>& CloudFolderNames() {
    static const std::vector<std::wstring> kFolders = {
        L"OneDrive",
        L"OneDrive - \u4e2a\u4eba",
        L"OneDrive - \u5de5\u4f5c",
        L"Google Drive",
        L"Dropbox",
        L"iCloudDrive",
        L"\u575a\u679c\u4e91",       // 坚果云
        L"\u767e\u5ea6\u7f51\u76d8",  // 百度网盘
        L"\u5fae\u4e91",              // 微云
        L"115\u7f51\u76d8",
        L"\u963f\u91cc\u4e91\u76d8",  // 阿里云盘
        L"\u5929\u7ffc\u4e91\u76d8",  // 天翼云盘
        L"\u548c\u5f69\u4e91",
        L"WPS Cloud",
        L"\u817e\u8baf\u5fae\u4e91",  // 腾讯微云
    };
    return kFolders;
}

std::string BuildExclusionContent(
    const std::vector<std::wstring>& presentCloudFolders) {
    std::string content = DefaultExclusionConfig();
    for (const std::wstring& folder : presentCloudFolders) {
        if (folder.empty())
            continue;
        // 转 UTF-8 后追加 "\\<folder>\*" 行
        int n = WideCharToMultiByte(CP_UTF8, 0, folder.c_str(), -1, nullptr, 0,
                                    nullptr, nullptr);
        if (n <= 1)
            continue;
        std::string u8(n - 1, 0);
        WideCharToMultiByte(CP_UTF8, 0, folder.c_str(), -1, u8.data(), n,
                            nullptr, nullptr);
        std::string line = "\\" + u8 + "\\*\n";
        if (content.find(line) == std::string::npos)
            content += line;
    }
    return content;
}

std::vector<std::wstring> FindPresentCloudFolders(
    const std::wstring& sourceRoot) {
    std::wstring root = sourceRoot;
    while (!root.empty() && (root.back() == L'\\' || root.back() == L'/'))
        root.pop_back();
    std::vector<std::wstring> present;
    auto add = [&](const std::wstring& rel) {
        if (rel.empty()) return;
        if (std::find(present.begin(), present.end(), rel) == present.end())
            present.push_back(rel);
    };

    // 源根（数据盘把 OneDrive 放在根目录的情况）。
    for (const std::wstring& folder : CloudFolderNames())
        if (DirExists(root + L"\\" + folder))
            add(folder);

    // 用户配置目录：C:\Users\<name>\OneDrive 是 OneDrive 的默认位置。
    // 只查源根会漏掉它；PIT-164 的“用户目录由 CloudFolderNames 按实际存在
    // 排除”在此才真正成立。用户目录名按实际枚举，不要求英文/固定路径。
    WIN32_FIND_DATAW fd = {};
    const std::wstring pattern = root + L"\\Users\\*";
    HANDLE h = FindFirstFileW(pattern.c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0)
                continue;
            if (wcscmp(fd.cFileName, L".") == 0 ||
                wcscmp(fd.cFileName, L"..") == 0)
                continue;
            const std::wstring userDir =
                root + L"\\Users\\" + fd.cFileName;
            for (const std::wstring& folder : CloudFolderNames()) {
                if (DirExists(userDir + L"\\" + folder))
                    add(L"Users\\" + std::wstring(fd.cFileName) + L"\\" +
                        folder);
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    return present;
}

std::wstring EnsureExclusionConfig(const std::wstring& sourceRoot,
                                   const std::vector<std::wstring>* extraRel) {
    std::wstring root = sourceRoot;
    while (!root.empty() && (root.back() == L'\\' || root.back() == L'/'))
        root.pop_back();
    const std::vector<std::wstring> present = FindPresentCloudFolders(root);
    std::string content = BuildExclusionContent(present);
    // 追加额外排除（PIT-135：非微软重解析点文件——Linux apply 无法设置，
    // 不排除会令整个还原 rc=58 中止；Windows 侧本可处理，但重启类还原必走
    // Linux，故两害相权排除并留日志）。
    if (extraRel) {
        for (const std::wstring& rel : *extraRel) {
            if (rel.empty()) continue;
            int n = WideCharToMultiByte(CP_UTF8, 0, rel.c_str(), -1, nullptr, 0,
                                        nullptr, nullptr);
            if (n <= 1) continue;
            std::string u8(n - 1, 0);
            WideCharToMultiByte(CP_UTF8, 0, rel.c_str(), -1, u8.data(), n,
                                nullptr, nullptr);
            std::string line = u8 + "\n";
            if (content.find(line) == std::string::npos) content += line;
        }
    }

    // 优先放日志家，避免 Dism++/磁盘清理删除 %TEMP% 时把正在使用的
    // 排除配置一起清掉；日志家不可用时才退回系统临时目录。
    std::wstring dir = seedrecover::LogBaseDir();
    if (!dir.empty()) {
        dir += L"\\logs";
        CreateDirectoryW(dir.c_str(), nullptr);
    } else {
        wchar_t tmpDir[MAX_PATH] = {};
        if (GetTempPathW(MAX_PATH, tmpDir) == 0)
            return L"";
        dir = tmpDir;
    }
    std::wstring path = dir + L"\\zjrestore-exclusion-dynamic.ini";
    HANDLE h =
        CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                    FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return L"";
    DWORD written = 0;
    BOOL ok = WriteFile(h, content.data(), (DWORD)content.size(), &written,
                        nullptr);
    CloseHandle(h);
    if (!ok || written != content.size())
        return L"";
    return path;
}

}  // namespace seedrecover
