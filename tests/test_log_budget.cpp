// 用户 2026-11-14 第 4 条回归：日志总量上限 32MB（含 crash），超限按最旧清理。
// 直接跑生产函数 PruneLogDirToBudget，用隔离临时目录造真实文件与时间戳。
#include "tiny_test.h"
#include "common/logger.h"

#include <windows.h>

namespace {

std::wstring MakeTempDir(const wchar_t* tag) {
    wchar_t base[MAX_PATH] = {};
    GetTempPathW(MAX_PATH, base);
    std::wstring dir = std::wstring(base) + L"zjr-logbudget-" + tag + L"-" +
                       std::to_wstring(GetCurrentProcessId()) + L"-" +
                       std::to_wstring(GetTickCount64());
    CreateDirectoryW(dir.c_str(), nullptr);
    return dir;
}

void WriteSized(const std::wstring& path, unsigned long long bytes) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return;
    std::string block(1024, 'x');
    unsigned long long left = bytes;
    DWORD w = 0;
    while (left) {
        const DWORD chunk = (DWORD)(left > block.size() ? block.size() : left);
        WriteFile(h, block.data(), chunk, &w, nullptr);
        left -= chunk;
    }
    CloseHandle(h);
}

// 时间戳越早 = 越旧；用 1 秒间隔保证排序稳定。
void SetAge(const std::wstring& path, int secondsOld) {
    HANDLE h = CreateFileW(path.c_str(), FILE_WRITE_ATTRIBUTES, 0, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return;
    FILETIME now = {};
    GetSystemTimeAsFileTime(&now);
    ULARGE_INTEGER t;
    t.LowPart = now.dwLowDateTime;
    t.HighPart = now.dwHighDateTime;
    t.QuadPart -= (unsigned long long)secondsOld * 10000000ull;
    FILETIME ft;
    ft.dwLowDateTime = t.LowPart;
    ft.dwHighDateTime = t.HighPart;
    SetFileTime(h, nullptr, nullptr, &ft);
    CloseHandle(h);
}

void RemoveTree(const std::wstring& dir) {
    WIN32_FIND_DATAW fd = {};
    HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (wcscmp(fd.cFileName, L".") && wcscmp(fd.cFileName, L"..")) {
                const std::wstring p = dir + L"\\" + fd.cFileName;
                SetFileAttributesW(p.c_str(), FILE_ATTRIBUTE_NORMAL);
                DeleteFileW(p.c_str());
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryW(dir.c_str());
}

bool Exists(const std::wstring& p) {
    return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES;
}

}  // namespace

TEST(log_budget_prunes_oldest_down_to_target) {
    using namespace seedrecover;
    const std::wstring dir = MakeTempDir(L"trim");
    CHECK(!dir.empty());
    const unsigned long long mb = 1024ull * 1024ull;
    const std::wstring a = dir + L"\\SeedRecover-20260101.log";
    const std::wstring b = dir + L"\\SeedRecover-20260102.log";
    const std::wstring c = dir + L"\\crash\\crash-20260103.dmp";
    CreateDirectoryW((dir + L"\\crash").c_str(), nullptr);
    WriteSized(a, mb);
    WriteSized(b, mb);
    WriteSized(c, mb);
    SetAge(a, 300);
    SetAge(b, 200);
    SetAge(c, 100);
    // 3MB 总量、上限 2MB、目标 1MB：先删最旧的 a，再删 b → 剩 1MB(c)。
    const int removed = PruneLogDirToBudget(dir, 2 * mb, 1 * mb);
    CHECK(removed >= 2);
    CHECK(!Exists(a));
    CHECK(!Exists(b));
    CHECK(Exists(c));
    RemoveTree(dir + L"\\crash");
    RemoveTree(dir);
}

TEST(log_budget_below_cap_keeps_everything) {
    using namespace seedrecover;
    const std::wstring dir = MakeTempDir(L"keep");
    CHECK(!dir.empty());
    const unsigned long long mb = 1024ull * 1024ull;
    const std::wstring a = dir + L"\\SeedRecover-20260101.log";
    const std::wstring b = dir + L"\\crash.dmp";
    WriteSized(a, mb);
    WriteSized(b, mb);
    SetAge(a, 100);
    SetAge(b, 50);
    CHECK_EQ(PruneLogDirToBudget(dir, 32 * mb, 24 * mb), 0);
    CHECK(Exists(a));
    CHECK(Exists(b));
    // 上限 0 = 删除所有可删文件（「删除日志」入口用；当前会话由 g_logFile 保护）。
    CHECK(PruneLogDirToBudget(dir, 1, 0) >= 2);
    CHECK(!Exists(a));
    CHECK(!Exists(b));
    RemoveTree(dir);
}
