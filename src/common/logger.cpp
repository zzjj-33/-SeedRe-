// 日志实现：追加写 + 原子性不作保证（单进程写为主）。
#include "logger.h"
#include "redact.h"

#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cwchar>
#include <string>
#include <utility>
#include <vector>

namespace seedrecover {
namespace {

std::wstring g_logFile;
CRITICAL_SECTION g_cs;
bool g_csInit = false;

// 临界区的 RAII 守卫：任何提前 return / 异常都不会把锁留在持有状态。
struct CsGuard {
    explicit CsGuard(CRITICAL_SECTION& cs) : cs_(cs) {
        EnterCriticalSection(&cs_);
    }
    ~CsGuard() { LeaveCriticalSection(&cs_); }
    CsGuard(const CsGuard&) = delete;
    CsGuard& operator=(const CsGuard&) = delete;

    CRITICAL_SECTION& cs_;
};

// 总量上限（用户 2026-11-14 第 4 条；早期 2026-10-04 为 64MB）：
//   · logs 目录（含 crash/、collected/、screens/，深度≤3）超 **32MB** 才启动清理；
//   · 超限后按最旧优先删到 **24MB 以内**（留一点余量，避免每次启动都删）。
// 文本日志一次运行仅数百 KB；大头只有屏幕 BMP（单张几 MB）与 crash dump。
// 当前活动日志永不删。
struct LogFileItem {
    ULARGE_INTEGER mtime{};
    unsigned long long size = 0;
    std::wstring path;
};

void CollectLogFiles(const std::wstring& dir, int depth,
                     std::vector<LogFileItem>& out) {
    if (depth < 0)
        return;
    WIN32_FIND_DATAW fd = {};
    HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE)
        return;
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L".."))
            continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)
            continue;  // Don't follow a redirected logs subtree when pruning.
        std::wstring full = dir + L"\\" + fd.cFileName;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            CollectLogFiles(full, depth - 1, out);
        } else {
            LogFileItem it = {};
            it.mtime.LowPart = fd.ftLastWriteTime.dwLowDateTime;
            it.mtime.HighPart = fd.ftLastWriteTime.dwHighDateTime;
            LARGE_INTEGER li = {};
            li.LowPart = fd.nFileSizeLow;
            li.HighPart = fd.nFileSizeHigh;
            it.size = (unsigned long long)li.QuadPart;
            it.path = full;
            out.push_back(it);
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

void PruneBySize(const std::wstring& logDir) {
    // 用户 2026-11-14 第 4 条：日志总量 **32MB（含 crash）**，超限按最旧清理。
    // 一次清到 24MB 以内，避免每次启动都反复删。
    PruneLogDirToBudget(logDir, 32ull << 20, 24ull << 20);
}

}  // namespace

int PruneLogDirToBudget(const std::wstring& logDir, unsigned long long capBytes,
                        unsigned long long targetBytes) {
    if (logDir.empty() || capBytes == 0)
        return 0;
    if (targetBytes > capBytes)
        targetBytes = capBytes;
    std::vector<LogFileItem> files;
    CollectLogFiles(logDir, 3, files);
    unsigned long long total = 0;
    for (const auto& f : files)
        total += f.size;
    if (total <= capBytes)
        return 0;
    int removed = 0;
    std::sort(files.begin(), files.end(),
              [](const LogFileItem& a, const LogFileItem& b) {
                  return a.mtime.QuadPart < b.mtime.QuadPart;
              });
    for (auto& f : files) {
        if (total <= targetBytes)
            break;
        if (!g_logFile.empty() && _wcsicmp(f.path.c_str(), g_logFile.c_str()) == 0)
            continue;  // 当前活动日志永不删
        SetFileAttributesW(f.path.c_str(), FILE_ATTRIBUTE_NORMAL);
        if (DeleteFileW(f.path.c_str())) {
            total -= f.size;
            ++removed;
        }
    }
    return removed;
}

namespace {

// 日志轮转（问题清单 A3/B5）：logs\ 与 logs\crash\ 原先只增不减。
//   · 按天日志 SeedRecover-*.log：保留最近 14 天；
//   · crash\ 只留最新 30 个 crash-*（文件名含时间戳 → 字典序即时间序）。
void PruneLogs(const std::wstring& logDir) {
    const ULONGLONG kDay100ns = 864000000000ULL;
    FILETIME nowFt = {};
    GetSystemTimeAsFileTime(&nowFt);
    ULARGE_INTEGER now;
    now.LowPart = nowFt.dwLowDateTime;
    now.HighPart = nowFt.dwHighDateTime;

    WIN32_FIND_DATAW fd = {};
    HANDLE h = FindFirstFileW((logDir + L"\\SeedRecover-*.log").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
                ULARGE_INTEGER w;
                w.LowPart = fd.ftLastWriteTime.dwLowDateTime;
                w.HighPart = fd.ftLastWriteTime.dwHighDateTime;
                if (now.QuadPart > w.QuadPart &&
                    now.QuadPart - w.QuadPart > 14ULL * kDay100ns)
                    DeleteFileW((logDir + L"\\" + fd.cFileName).c_str());
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }

    std::wstring cd = logDir + L"\\crash";
    std::vector<std::wstring> names;
    HANDLE h2 = FindFirstFileW((cd + L"\\crash-*").c_str(), &fd);
    if (h2 != INVALID_HANDLE_VALUE) {
        do {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
                names.push_back(fd.cFileName);
        } while (FindNextFileW(h2, &fd));
        FindClose(h2);
    }
    std::sort(names.begin(), names.end());
    for (size_t i = 0; i + 30 < names.size(); ++i)
        DeleteFileW((cd + L"\\" + names[i]).c_str());
}

void EnsureCs() {
    if (!g_csInit) {
        InitializeCriticalSection(&g_cs);
        g_csInit = true;
    }
}

std::string Timestamp() {
    SYSTEMTIME st = {};
    GetLocalTime(&st);
    char buf[32];
    snprintf(buf, sizeof(buf), "%04d-%02d-%02d %02d:%02d:%02d", st.wYear,
             st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    return buf;
}

void AppendLogFile(const std::string& line) {
    if (g_logFile.empty())
        return;
    EnsureCs();
    CsGuard guard(g_cs);
    HANDLE h =
        CreateFileW(g_logFile.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ,
                    nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        DWORD written = 0;
        WriteFile(h, line.data(), (DWORD)line.size(), &written, nullptr);
        CloseHandle(h);
    }
}

void Write(const char* level, const std::string& msg, FILE* con) {
    std::string line = Timestamp() + " [" + level + "] " +
                       RedactSensitiveCommandLine(msg) + "\n";
    fputs(line.c_str(), con);
    fflush(con);
    AppendLogFile(line);
}

void WriteFileOnly(const char* level, const std::string& msg) {
    AppendLogFile(Timestamp() + " [" + level + "] " +
                  RedactSensitiveCommandLine(msg) + "\n");
}

}  // namespace

void LogInit(const std::wstring& logDir) {
    CreateDirectoryW(logDir.c_str(), nullptr);
    SYSTEMTIME st = {};
    GetLocalTime(&st);
    wchar_t name[64] = {};
    swprintf_s(name, L"SeedRecover-%04d%02d%02d.log", st.wYear, st.wMonth,
               st.wDay);
    g_logFile = logDir + L"\\" + name;
    PruneLogs(logDir);
    PruneBySize(logDir);
}

// 日志一律走 stderr：stdout 留给命令结果（`list --json` 等机器可读输出）。
void LogInfo(const std::string& msg) { Write("INFO", msg, stderr); }
void LogWarn(const std::string& msg) { Write("WARN", msg, stderr); }
void LogError(const std::string& msg) { Write("ERROR", msg, stderr); }
void LogFileInfo(const std::string& msg) { WriteFileOnly("INFO", msg); }

void LogSehNote(const char* text, unsigned long len) {
    if (g_logFile.empty() || !text || !len)
        return;
    // 有意不用 EnterCriticalSection：SEH 里若主线程正持有该锁会死锁；
    // 偶发交错可接受（诊断行，非正式日志格式）。
    HANDLE h = CreateFileW(g_logFile.c_str(), FILE_APPEND_DATA,
                           FILE_SHARE_READ, nullptr, OPEN_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        DWORD written = 0;
        WriteFile(h, text, len, &written, nullptr);
        CloseHandle(h);
    }
}

}  // namespace seedrecover
