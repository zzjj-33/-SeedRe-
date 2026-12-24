#include "imgsearch.h"

#include <windows.h>
#include <tlhelp32.h>

#include <algorithm>
#include <cwctype>

#include "../boot/grub.h"  // seedrecover::ExeDir()
#include "../common/logger.h"
#include "../common/pathutil.h"
#include "../common/relocate.h"  // seedrecover::LogBaseDir()

namespace {

struct Hit {
    std::wstring path;
    unsigned long long mtime = 0;  // ftLastWriteTime 转 64 位后比较用
};

constexpr size_t kCap = 500;
const int kDirCap = 20000;  // 单次搜索最多看这么多个目录（防卡死）  // 结果上限（列表过长没有意义，防误扫）

unsigned long long ToUll(const FILETIME& ft) {
    return (static_cast<unsigned long long>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
}

bool IsImageFile(const std::wstring& p) {
    size_t dot = p.find_last_of(L'.');
    if (dot == std::wstring::npos) return false;
    return _wcsicmp(p.c_str() + dot, L".esd") == 0 ||
           _wcsicmp(p.c_str() + dot, L".wim") == 0 ||
           _wcsicmp(p.c_str() + dot, L".zje") == 0;
}

// 去尾 '\'; 取父目录；已在盘根（如 D:\ ）返回空（没有"上一级"可扫）。
std::wstring ParentDirOf(std::wstring p) {
    while (!p.empty() && (p.back() == L'\\' || p.back() == L'/')) p.pop_back();
    size_t pos = p.find_last_of(L'\\');
    if (pos == std::wstring::npos) return L"";          // 形如 "D:"（盘根本身）
    std::wstring parent = p.substr(0, pos);
    if (parent.size() == 2 && parent[1] == L':') parent += L'\\';  // "C:" → "C:\"
    return parent;
}

thread_local bool g_cancelled = false;

bool TickProgress(const imgsearch::ProgressFn& progress, int* visited,
                  const std::wstring& dir) {
    if (g_cancelled) return false;
    if (visited) ++(*visited);
    if (progress && !progress(visited ? *visited : 0, dir)) {
        g_cancelled = true;
        return false;
    }
    return true;
}

// 扫 dir 一层（不递归），收集 .esd/.wim（排除隐藏/系统项）。
void AppendDir(const std::wstring& dirIn, std::vector<Hit>& out,
               const imgsearch::ProgressFn& progress, int* visited) {
    if (g_cancelled || out.size() >= kCap || dirIn.empty()) return;
    if (!TickProgress(progress, visited, dirIn)) return;
    std::wstring dir = dirIn;
    if (dir.back() != L'\\') dir += L'\\';
    WIN32_FIND_DATAW fd;
    HANDLE h = ::FindFirstFileW((dir + L'*').c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (g_cancelled || out.size() >= kCap) break;
        // 2026-12-06：备份目录 D:\SeedRecover 被程序隐藏，镜像文件本身通常
        // 不是隐藏属性；只跳过系统文件，不跳过隐藏文件，避免备份镜像消失。
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_SYSTEM) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        std::wstring full = dir + fd.cFileName;
        if (!IsImageFile(full)) continue;
        out.push_back({std::move(full), ToUll(fd.ftLastWriteTime)});
    } while (::FindNextFileW(h, &fd));
    ::FindClose(h);
}

// 父进程 exe 的完整路径；取不到（系统进程/权限）返回空。
std::wstring ParentProcessExePath() {
    DWORD myPid = ::GetCurrentProcessId();
    DWORD ppid = 0;
    HANDLE snap = ::CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap != INVALID_HANDLE_VALUE) {
        PROCESSENTRY32W pe{};
        pe.dwSize = sizeof(pe);
        if (::Process32FirstW(snap, &pe)) {
            do {
                if (pe.th32ProcessID == myPid) {
                    ppid = pe.th32ParentProcessID;
                    break;
                }
            } while (::Process32NextW(snap, &pe));
        }
        ::CloseHandle(snap);
    }
    if (!ppid) return L"";
    HANDLE hp = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, ppid);
    if (!hp) return L"";
    wchar_t buf[MAX_PATH * 2] = {};
    DWORD n = _countof(buf);
    BOOL ok = ::QueryFullProcessImageNameW(hp, 0, buf, &n);
    ::CloseHandle(hp);
    return ok ? std::wstring(buf, n) : L"";
}

// exe 是否位于 %TEMP% 下（单EXE 解压运行的特征）。
bool ExeUnderTemp(const std::wstring& exeDir) {
    wchar_t temp[MAX_PATH + 1] = {};
    if (::GetTempPathW(MAX_PATH, temp) == 0) return false;
    std::wstring t(temp);
    for (auto& c : t)
        if (c == L'/') c = L'\\';
    if (t.empty()) return false;
    return _wcsnicmp(exeDir.c_str(), t.c_str(), t.size()) == 0;
}

// exe 是否装在 Program Files / Program Files (x86) 体系下（任一盘符）。
bool ExeUnderProgramFiles(std::wstring dir) {
    while (!dir.empty() && (dir.back() == L'\\' || dir.back() == L'/')) dir.pop_back();
    for (auto& c : dir) c = static_cast<wchar_t>(towlower(c));
    auto has = [&dir](const std::wstring& key) {
        size_t pos = dir.find(key);
        while (pos != std::wstring::npos) {
            size_t end = pos + key.size();
            if (end == dir.size() || dir[end] == L'\\') return true;
            pos = dir.find(key, end);
        }
        return false;
    };
    return has(L"\\program files (x86)") || has(L"\\program files");
}

// 规则 2：所有非系统分区，盘根 + 二级子目录（用户 2026-12-07：三级太慢，改回二级）。
// 目录遍历有上限（kDirCap），避免半个盘的目录树把界面卡住。
void AppendSubdirs(const std::wstring& dir, int depth, std::vector<Hit>& out,
                   int* visited, const imgsearch::ProgressFn& progress) {
    if (g_cancelled || depth <= 0 || out.size() >= kCap ||
        *visited >= kDirCap) return;
    if (!TickProgress(progress, visited, dir)) return;
    WIN32_FIND_DATAW fd;
    HANDLE h = ::FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (g_cancelled || out.size() >= kCap || *visited >= kDirCap) break;
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_SYSTEM) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN) {
            // 程序自己隐藏的备份/日志家仍要能搜到（2026-12-06 现场：
            // D:\SeedRecover\*.esd 被隐藏，搜索永远看不到）。只放行这两个
            // 自有目录名，不遍历任意隐藏系统目录。
            if (_wcsicmp(fd.cFileName, L"SeedRecover") != 0 &&
                _wcsicmp(fd.cFileName, L"SeedRecover-logs") != 0)
                continue;
        }
        if (wcscmp(fd.cFileName, L".") == 0 ||
            wcscmp(fd.cFileName, L"..") == 0)
            continue;
        ++(*visited);
        const std::wstring sub = seedrecover::JoinPath(dir, fd.cFileName);
        AppendDir(sub, out, progress, visited);
        AppendSubdirs(sub, depth - 1, out, visited, progress);
    } while (::FindNextFileW(h, &fd));
    ::FindClose(h);
}

// 盘根下是否有一套 Windows 安装。正常系统里靠 GetWindowsDirectoryW 就能跳过
// 当前系统盘；但 PE 里它返回 X:\Windows，真正的离线系统盘（通常是 C:）会被
// 当成普通数据盘整盘扫描 —— 又慢又不可能放镜像。这里按内容判断，不写死盘符：
// 有 SYSTEM 蜂巢/引导加载器/内核任一即可认定是系统盘。
bool DriveHasWindows(const std::wstring& root) {
    const wchar_t* probes[] = {
        L"Windows\\System32\\config\\SYSTEM",
        L"Windows\\System32\\winload.exe",
        L"Windows\\System32\\winload.efi",
        L"Windows\\System32\\ntoskrnl.exe",
    };
    for (const wchar_t* rel : probes) {
        const DWORD a = ::GetFileAttributesW((root + rel).c_str());
        if (a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY))
            return true;
    }
    return false;
}

void AppendNonSystemDrives(std::vector<Hit>& out,
                           const imgsearch::ProgressFn& progress,
                           int* visited) {
    wchar_t win[MAX_PATH] = {};
    ::GetWindowsDirectoryW(win, MAX_PATH);
    const wchar_t sysLetter = win[0];
    const DWORD mask = ::GetLogicalDrives();
    for (wchar_t c = L'A'; c <= L'Z' && out.size() < kCap && !g_cancelled; ++c) {
        if (!(mask & (1u << (c - L'A')))) continue;
        if (c == sysLetter) continue;
        const std::wstring root = {c, L':', L'\\'};
        const UINT type = ::GetDriveTypeW(root.c_str());
        if (type != DRIVE_FIXED && type != DRIVE_REMOVABLE) continue;
        // 用户 2026-12-07：搜索不能扫系统盘（PE 下 C: 也是离线系统盘）。
        if (DriveHasWindows(root)) {
            seedrecover::LogInfo("imgsearch: skip Windows system volume " +
                                 std::string(1, (char)c) + ":\\");
            continue;
        }
        AppendDir(root, out, progress, visited);
        AppendSubdirs(root, 2, out, visited, progress);  // 盘根下二级
    }
}

}  // namespace

std::vector<std::wstring> imgsearch::Search(ProgressFn progress) {
    g_cancelled = false;
    std::vector<Hit> hits;
    int visited = 0;
    const std::wstring exeDir = seedrecover::ExeDir();

    // 2026-12-06：备份默认落在 LogBaseDir（D:\SeedRecover，目录带隐藏属性）。
    // 无论安装版还是单文件版，都先直接扫这个家；否则冷备份成功后用户点
    // 「搜索」永远看不到镜像。
    AppendDir(seedrecover::LogBaseDir(), hits, progress, &visited);
    AppendSubdirs(seedrecover::LogBaseDir(), 2, hits, &visited, progress);

    // PIT-201（2026-11-01 用户反馈"单文件版找不到镜像"）：单文件/便携版会把
    // 自身解压到 %TEMP%\xxxx 再运行，此时"exe 目录"和镜像所在位置毫无关系。
    // 打包器可以用 ZJ_ORIGIN_DIR 告诉我们"用户实际把单文件放在哪"，先扫那里
    // （及其上一级），最省事也最准。
    {
        wchar_t origin[MAX_PATH + 1] = {};
        if (::GetEnvironmentVariableW(L"ZJ_ORIGIN_DIR", origin, MAX_PATH) > 0 &&
            origin[0] != 0) {
            AppendDir(origin, hits, progress, &visited);
            const std::wstring up = ParentDirOf(origin);
            if (!up.empty()) AppendDir(up, hits, progress, &visited);
        }
    }

    if (ExeUnderTemp(exeDir)) {
        // 规则 1：单EXE —— 父进程所在目录 + 其上一级（各一层）
        std::wstring parentExe = ParentProcessExePath();
        if (!parentExe.empty()) {
            std::wstring pdir = ParentDirOf(parentExe);
            if (!pdir.empty()) {
                AppendDir(pdir, hits, progress, &visited);
                std::wstring up = ParentDirOf(pdir);
                if (!up.empty()) AppendDir(up, hits, progress, &visited);
            }
        }
        // 兜底（PIT-201）：单文件版多半是"从 U 盘/下载目录双击"跑的，
        // 父进程常是 explorer.exe（→ C:\Windows，什么也没有）。这时按
        // "程序装在 Program Files"同一套规则扫所有非系统盘，避免"一个镜像
        // 都找不到"。
        if (hits.empty())
            AppendNonSystemDrives(hits, progress, &visited);
    } else if (ExeUnderProgramFiles(exeDir)) {
        // 规则 2：程序装在 Program Files → 镜像可能在任何数据盘
        AppendNonSystemDrives(hits, progress, &visited);
    } else {
        // 规则 3：正常 —— exe 目录的上一级，仅一层
        std::wstring up = ParentDirOf(exeDir);
        if (!up.empty()) AppendDir(up, hits, progress, &visited);
    }

    // 按修改时间新 → 旧（"最新的一个" = 第 0 个）
    std::stable_sort(hits.begin(), hits.end(),
                     [](const Hit& a, const Hit& b) { return a.mtime > b.mtime; });

    std::vector<std::wstring> out;
    out.reserve(hits.size());
    // PIT-201：以上规则都没找到（单文件解压到 %LOCALAPPDATA%、便携版放在
    // 任意目录、父进程是 explorer 等）→ 兜底扫所有非系统固定盘（盘根 + 两级子目录）。
    // 这一步只在"一个都没找到"时执行，不会拖慢常规启动。
    if (hits.empty())
        AppendNonSystemDrives(hits, progress, &visited);
    for (auto& h : hits) {
        if (std::find(out.begin(), out.end(), h.path) == out.end())
            out.push_back(std::move(h.path));
    }
    return out;
}
