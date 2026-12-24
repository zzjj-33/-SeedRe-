// A 引擎残留检测与分流实现（0.7，用户 2026-10-09 规格；决策表 docs/23 §5）：
//   ~new： 过期(≥24h)→删；近期+有标记→Reuse（还原时比对 content 免重解压）；
//          近期+无标记→Redo（还原时自动删重解，启动期只记日志）
//   ~old： 根目录缺 Windows →AskUndo（任何账龄：~old 可能是仅存的旧系统，绝不自动删）；
//          同盘 ~new 仍在 →AskUndo（交换中途崩溃）；
//          其余（根完好且 ~new 已消费）→Delete（补做首启清理/过期垃圾）
// 注意：~old 的结构判据**优先于时间** —— "隔久直接删"只适用于"确定是垃圾"的场景。
#include "swapleft.h"

#include <windows.h>
#include <aclapi.h>
#include <sddl.h>
#include <shlobj.h>

#include <condition_variable>
#include <chrono>
#include <cstring>
#include <cstdlib>
#include <cwctype>
#include <mutex>
#include <set>
#include <thread>
#include <atomic>

#include "../common/logger.h"
#include "../common/rescue_decision.h"  // H2：回执精确判定（纯函数，可单测）
#include "../common/process.h"  // takeown/icacls/schtasks（权限兜底）
#include "../common/relocate.h"
#include "staged_identity.h"
#include "common/singleton.h"
#include "common/i18n.h"
#include "common/version.h"

namespace seedrecover {

namespace {

// W2U 没有头声明（各 TU 匿名命名空间自带副本，i18n.h 只有 Tr）→ 本文件自带
std::string ToUtf8(const std::wstring& w) {
    if (w.empty()) return std::string();
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0,
                                nullptr, nullptr);
    std::string s(n > 0 ? n - 1 : 0, 0);
    if (n > 0) WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, &s[0], n, nullptr,
                                   nullptr);
    return s;
}

// ops.cpp 的 DeleteTreeRec 在匿名命名空间（内链，外部链接不到）→ 本文件自带。
// 用户 2026-10-15 实测「删除旧系统」无效：~old 是完整旧系统树，含
//   ① READONLY/SYSTEM 属性文件（DeleteFileW 直接失败）
//   ② junction（Users\...\Application Data 等）—— 递归进去会删错目标或撞句柄
//   ③ 失败静默、无计数，调用方看不出删没删掉
//   ④ MAX_PATH=260：深层路径（WinSxS/AppData 等）超限时 FindFirstFileW 直接失败
// 修法：\\?\ 前缀 + 清属性 → 判 reparse point 只删链接本身 → 计数 + 失败路径日志。
struct DelStat {
    long ok = 0;
    long fail = 0;
    long taken = 0;  // 多少个是靠提权夺权后才删掉的
    long long lastLogMs = 0;  // 上次进度日志时刻（GetTickCount64）
    unsigned long long lastCbMs = 0;  // 上次进度回调时刻（500ms 节流）
    long forceLogged = 0;  // ForceDeleteItem 已留证次数（前 20 次逐条）
};

// \\?\ 扩展长度前缀：绕过 MAX_PATH=260 限制（WinSxS/AppData 深层路径必需）
// 已有前缀则原样返回；盘符路径 D:\xx → \\?\D:\xx；UNC 路径 \\server\share → \\?\UNC\server\share
std::wstring ExtPath(const std::wstring& p) {
    if (p.rfind(L"\\\\?\\", 0) == 0) return p;
    if (p.rfind(L"\\\\", 0) == 0) return L"\\\\?\\UNC" + p.substr(1);
    return L"\\\\?\\" + p;
}

// 启用指定特权（管理员默认持有但未启用）
bool EnablePriv(const wchar_t* name) {
    HANDLE tok = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(),
                          TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &tok))
        return false;
    TOKEN_PRIVILEGES tp = {};
    tp.PrivilegeCount = 1;
    bool ok = false;
    if (LookupPrivilegeValueW(nullptr, name, &tp.Privileges[0].Luid)) {
        tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
        SetLastError(0);
        ok = AdjustTokenPrivileges(tok, FALSE, &tp, sizeof(tp), nullptr, nullptr) &&
             GetLastError() != ERROR_NOT_ALL_ASSIGNED;
    }
    CloseHandle(tok);
    if (!ok) LogWarn("cleanup privilege not enabled: " + ToUtf8(name));
    return ok;
}

// 取得所有权 + 给 Administrators 完全控制（对齐 takeown /f /r + icacls /grant）。
// ~old 里有 TrustedInstaller 拥有的系统目录，普通管理员连删都删不了。
bool TakeOwnershipAndGrant(const std::wstring& path, bool inherit = true) {
    // 诊断（0.7.54）：前 10 次逐条 begin/done —— 根因不明时定位"死在哪次夺权"
    static std::atomic<long> attempts{0};
    const long attempt = ++attempts;
    const bool logStep = attempt <= 10;
    if (logStep) {
        LogInfo("swap leftover takeown begin #" + std::to_string(attempt) +
                ": " + ToUtf8(path));
    }
    std::wstring ep = ExtPath(path);  // \\?\ 前缀，绕过 MAX_PATH
    // 1) 把 owner 换成 Administrators
    BYTE adminSidBuf[SECURITY_MAX_SID_SIZE] = {};
    DWORD sidSize = sizeof(adminSidBuf);
    PSID adminSid = (PSID)adminSidBuf;
    if (!CreateWellKnownSid(WinBuiltinAdministratorsSid, nullptr, adminSid,
                            &sidSize))
        return false;
    // Open the object itself. Named security APIs can follow Users junctions.
    HANDLE h = CreateFileW(ep.c_str(), WRITE_OWNER | FILE_READ_ATTRIBUTES, FILE_SHARE_READ |
        FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        LogWarn("cleanup owner open failed: " + ToUtf8(path) + " err=" + std::to_string(GetLastError()));
        return false;
    }
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(h, &info) ||
        (!(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && info.nNumberOfLinks > 1)) {
        LogWarn("cleanup ACL repair skipped: unreadable identity or shared hard link " + ToUtf8(path));
        CloseHandle(h); return false;
    }
    DWORD rc = SetSecurityInfo(h, SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION,
                               adminSid, nullptr, nullptr, nullptr);
    CloseHandle(h);
    if (rc != ERROR_SUCCESS) {
        LogWarn("cleanup set owner failed: " + ToUtf8(path) + " err=" + std::to_string(rc));
        return false;
    }

    // 2) 对已批准删除的对象设置受保护的 Admin/SYSTEM DACL。
    EXPLICIT_ACCESSW ea = {};
    ea.grfAccessPermissions = GENERIC_ALL;
    ea.grfAccessMode = SET_ACCESS;
    ea.grfInheritance = inherit ? SUB_CONTAINERS_AND_OBJECTS_INHERIT : NO_INHERITANCE;
    ea.Trustee.TrusteeForm = TRUSTEE_IS_SID;
    ea.Trustee.TrusteeType = TRUSTEE_IS_WELL_KNOWN_GROUP;
    ea.Trustee.ptstrName = (LPWSTR)adminSid;

    h = CreateFileW(ep.c_str(), READ_CONTROL | WRITE_DAC, FILE_SHARE_READ |
        FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        LogWarn("cleanup ACL open failed: " + ToUtf8(path) + " err=" + std::to_string(GetLastError()));
        return false;
    }
    BYTE systemBuf[SECURITY_MAX_SID_SIZE] = {}; DWORD systemSize = sizeof(systemBuf);
    if (!CreateWellKnownSid(WinLocalSystemSid, nullptr, systemBuf, &systemSize)) {
        CloseHandle(h); return false;
    }
    EXPLICIT_ACCESSW entries[2] = {ea, ea};
    entries[1].Trustee.ptstrName = reinterpret_cast<LPWSTR>(systemBuf);
    PACL newDacl = nullptr;
    // Only objects already selected for deletion are normalized. No inherited
    // DENY ACE can keep vetoing the new grant; no Everyone/null DACL is used.
    rc = SetEntriesInAclW(2, entries, nullptr, &newDacl);
    if (newDacl) {
        rc = SetSecurityInfo(h, SE_FILE_OBJECT,
            DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
            nullptr, nullptr, newDacl, nullptr);
        LocalFree(newDacl);
    }
    CloseHandle(h);
    if (rc != ERROR_SUCCESS) LogWarn("cleanup set ACL failed: " + ToUtf8(path) +
                                    " err=" + std::to_string(rc));
    if (logStep && rc == ERROR_SUCCESS)
        LogInfo("swap leftover takeown verified #" + std::to_string(attempt) +
                ": " + ToUtf8(path));
    return rc == ERROR_SUCCESS;
}

// 删除失败时的三级降级：清属性 → 夺权+完全控制 → 再删。成功记 taken。
bool ForceDeleteItem(const std::wstring& p, bool isDir, DelStat& st) {
    // 诊断（0.7.54）：前 20 次逐条 —— 定位"死在哪个文件/哪种操作"
    if (st.forceLogged < 20) {
        ++st.forceLogged;
        LogInfo("swap leftover force-del #" + std::to_string(st.forceLogged) +
                ": " + ToUtf8(p) + (isDir ? " [dir]" : " [file]"));
    }
    std::wstring ep = ExtPath(p);  // \\?\ 前缀，绕过 MAX_PATH
    if (!isDir) {
        HANDLE file = CreateFileW(ep.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ |
            FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
            FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        BY_HANDLE_FILE_INFORMATION info{};
        const bool shared = file != INVALID_HANDLE_VALUE &&
            GetFileInformationByHandle(file, &info) && info.nNumberOfLinks > 1;
        if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
        // Attributes and ACL belong to the shared file, not just this name.
        if (shared) return DeleteFileW(ep.c_str()) != FALSE;
    }
    const bool link = (GetFileAttributesW(ep.c_str()) & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
    if (!link) SetFileAttributesW(ep.c_str(), FILE_ATTRIBUTE_NORMAL);
    BOOL ok = isDir ? RemoveDirectoryW(ep.c_str()) : DeleteFileW(ep.c_str());
    if (ok) return true;
    if (GetLastError() != ERROR_ACCESS_DENIED) return false;
    // 夺权 + 授完全控制（管理员场景下绝大多数 ACL 拒绝由此解除）
    if (!TakeOwnershipAndGrant(p)) return false;
    if (!link) SetFileAttributesW(ep.c_str(), FILE_ATTRIBUTE_NORMAL);
    ok = isDir ? RemoveDirectoryW(ep.c_str()) : DeleteFileW(ep.c_str());
    if (ok) {
        ++st.taken;
        // 夺权成功是"看起来卡死"的主因（每个 TI 目录都要 SetNamedSecurityInfo
        // 递归 + 再删），前 8 次留证 —— 有了它才能判断"慢但在动"还是"真卡死"
        if (st.taken <= 8)
            LogInfo("swap leftover takeown-then-delete ok: " + ToUtf8(p));
        return true;
    }
    return false;
}

void DeleteRec(const std::wstring& dir, DelStat& st,
               const DeleteProgressFn* progress, int depth) {
    // 诊断（0.7.54）：根与第一层子目录必留一条 —— 判断"进了哪个目录后死的"
    if (depth <= 1)
        LogInfo("swap leftover rec enter: " + ToUtf8(dir) +
                " depth=" + std::to_string(depth));
    // 深度安全网（0.7.55）：每帧栈占用 ≈ WIN32_FIND_DATAW(592B) + 两个
    // wstring + 编译器开销 ≈ 700B~1KB。真实 Windows 树极少超过 50 层
    // （junction 已在下方按 reparse 跳过，不会成环）；512 层给 8MB 线程栈
    // （main_win.cpp RunDeleteWithProgress）留 10 倍余量。病态超深树到顶后
    // 停止递归 —— 该子树留着不删（rmdir 报 DIR_NOT_EMPTY 记账留证），
    // 绝不把进程栈打穿（栈溢出 = 无 dump 秒退，正是 1016-5 现场症状）。
    if (depth >= 512) {
        ++st.fail;
        LogWarn("swap leftover depth cap: " + ToUtf8(dir) +
                " depth>=512, subtree left in place");
        return;
    }
    // 属性不为 0 的目录先归一，否则 RemoveDirectory 也可能被拒
    std::wstring edir = ExtPath(dir);
    HANDLE pin = CreateFileW(edir.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ |
        FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (pin == INVALID_HANDLE_VALUE && GetLastError() == ERROR_ACCESS_DENIED &&
        TakeOwnershipAndGrant(dir))
        pin = CreateFileW(edir.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ |
            FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
            FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    BY_HANDLE_FILE_INFORMATION pinned{};
    if (pin == INVALID_HANDLE_VALUE || !GetFileInformationByHandle(pin, &pinned) ||
        !(pinned.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
        (pinned.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
        if (pin != INVALID_HANDLE_VALUE) CloseHandle(pin);
        ++st.fail; LogWarn("cleanup directory could not be pinned without following links: " + ToUtf8(dir));
        return;
    }
    SetFileAttributesW(edir.c_str(), FILE_ATTRIBUTE_NORMAL);
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((edir + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE && GetLastError() == ERROR_ACCESS_DENIED &&
        TakeOwnershipAndGrant(dir))
        h = FindFirstFileW((edir + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) {
        DWORD err = GetLastError();
        // ERROR_FILE_NOT_FOUND / ERROR_PATH_NOT_FOUND = 目录已空/已删（正常）
        // 其余 = 真失败（权限/路径/句柄），必须留账
        if (err != ERROR_FILE_NOT_FOUND && err != ERROR_PATH_NOT_FOUND)
            LogWarn("swap leftover enum fail: " + ToUtf8(dir) +
                    " err=" + std::to_string(err) +
                    " depth=" + std::to_string(depth));
    } else {
        do {
            if (std::wcscmp(fd.cFileName, L".") == 0 ||
                std::wcscmp(fd.cFileName, L"..") == 0)
                continue;
            // 保留备返标记：删除失败时它是"这是用户选择删除的旧系统"的证据
            // （成功了会在 DeleteSwapLeftover 里补删，不影响结果）。
            if (depth == 0 && (std::wcscmp(fd.cFileName, L".zj-keepold") == 0 ||
                std::wstring(fd.cFileName).find(L".zj-cleanup-") == 0))
                continue;
            std::wstring p = dir + L"\\" + fd.cFileName;
            // junction/symlink：只删链接本身，绝不递归进目标
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
                if (ForceDeleteItem(p, true, st) ||
                    ForceDeleteItem(p, false, st))
                    ++st.ok;
                else
                    ++st.fail;
                continue;
            }
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                DeleteRec(p, st, progress, depth + 1);
                continue;
            }
            // 普通文件：清属性 → 夺权 → 再删
            if (ForceDeleteItem(p, false, st)) {
                ++st.ok;
            } else {
                ++st.fail;
                if (st.fail <= 8)
                    LogWarn("swap leftover del fail: " + ToUtf8(p) +
                            " err=" + std::to_string(GetLastError()));
            }
            // 进度回调（2026-10-30 用户规格）：**每 0.5 秒**一次（界面上的
            // 计数/秒数要持续动）；保留"每 200 个"作为快速删除时的下限，
            // 避免瞬间删完却一次都不回调。
            if (progress && *progress) {
                const unsigned long long nowCb = GetTickCount64();
                if (st.lastCbMs == 0 ||
                    nowCb - st.lastCbMs >= 500 ||
                    ((st.ok + st.fail) % 200) == 0) {
                    st.lastCbMs = nowCb;
                    (*progress)(st.ok, st.fail, st.taken);
                }
            }
            // 进度日志：**全局**计数每 500 条 或 距上次 ≥10s 心跳（任一满足即打）。
            // 不再按单目录 localCount —— Windows 树单目录极少超 2000，
            // 删完整棵树也可能全程零日志（0.7.52 之前的盲区，用户现场只见
            // "contracts backed up" 后无下文）。
            long globalN = st.ok + st.fail;
            unsigned long long nowMs = GetTickCount64();
            if (globalN > 0 &&
                (globalN % 500 == 0 ||
                 nowMs - (unsigned long long)st.lastLogMs >= 10000)) {
                st.lastLogMs = (long long)nowMs;
                LogInfo("swap leftover del progress: ok=" +
                        std::to_string(st.ok) +
                        " fail=" + std::to_string(st.fail) +
                        " taken=" + std::to_string(st.taken) +
                        " cur=" + ToUtf8(dir));
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    SetFileAttributesW(edir.c_str(), FILE_ATTRIBUTE_NORMAL);
    CloseHandle(pin);  // Permit removal only after enumeration and child work finish.
    if (!RemoveDirectoryW(edir.c_str())) {
        DWORD rerr = GetLastError();
        // ERROR_DIR_NOT_EMPTY = 还有子文件没删完（递归里失败过）
        // 其余 = 权限/句柄问题
        if (rerr == ERROR_ACCESS_DENIED) TakeOwnershipAndGrant(dir);
        SetFileAttributesW(edir.c_str(), FILE_ATTRIBUTE_NORMAL);
        if (!RemoveDirectoryW(edir.c_str())) {
            ++st.fail;
            LogWarn("swap leftover rmdir fail: " + ToUtf8(dir) +
                    " err=" + std::to_string(GetLastError()) +
                    " first_err=" + std::to_string(rerr) +
                    " depth=" + std::to_string(depth));
        } else {
            ++st.taken;
        }
    }
}

std::mutex g_busyMx;
std::condition_variable g_busyCv;
std::set<wchar_t> g_busy;  // 正在删除/撤销中的盘

std::wstring RootPath(wchar_t drive) {
    return std::wstring(1, drive) + L":\\";
}

std::string DriveStr(wchar_t drive) {
    std::string s(1, (char)drive);
    s += ":";
    return s;
}

bool IsDir(const std::wstring& p) {
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

bool FinishEmptyOldRoot(const std::wstring& dir) {
    const DWORD attributes = GetFileAttributesW(ExtPath(dir).c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES ||
        (attributes & FILE_ATTRIBUTE_REPARSE_POINT)) return false;
    ExistingPathIdentity identity;
    std::string identityError;
    if (!ReadExistingPathIdentity(dir, identity, identityError)) return false;
    const auto approved = L".zj-cleanup-" + OldCleanupJobId(identity.volumeSerial, identity.fileId);
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW((ExtPath(dir) + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return false;
    std::vector<std::wstring> controls;
    bool safe = true;
    do {
        const std::wstring name(fd.cFileName);
        if (name == L"." || name == L"..") continue;
        if ((fd.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) ||
            (name != L".zj-keepold" && name != approved)) {
            safe = false; break;
        }
        controls.push_back(dir + L"\\" + name);
    } while (FindNextFileW(h, &fd));
    const DWORD error = GetLastError(); CloseHandle(h);
    if (!safe || error != ERROR_NO_MORE_FILES) return false;
    for (const auto& path : controls) {
        SetFileAttributesW(ExtPath(path).c_str(), FILE_ATTRIBUTE_NORMAL);
        if (!DeleteFileW(ExtPath(path).c_str())) return false;
    }
    return RemoveDirectoryW(ExtPath(dir).c_str()) != FALSE;
}

bool WriteSmallText(const std::wstring& path, const char* text) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_HIDDEN, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    const DWORD want = static_cast<DWORD>(std::strlen(text));
    DWORD wrote = 0;
    const bool ok = WriteFile(h, text, want, &wrote, nullptr) != FALSE &&
                    wrote == want && FlushFileBuffers(h) != FALSE;
    CloseHandle(h);
    return ok;
}

std::string ReadSmallText(const std::wstring& path) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return {};
    char buf[64] = {};
    DWORD read = 0;
    const bool ok = ReadFile(h, buf, sizeof(buf) - 1, &read, nullptr) != FALSE;
    CloseHandle(h);
    return ok ? std::string(buf, read) : std::string();
}

long AgeHoursFrom(const FILETIME& ft) {
    FILETIME now;
    GetSystemTimeAsFileTime(&now);
    ULARGE_INTEGER a, b;
    a.LowPart = ft.dwLowDateTime;
    a.HighPart = ft.dwHighDateTime;
    b.LowPart = now.dwLowDateTime;
    b.HighPart = now.dwHighDateTime;
    if (b.QuadPart <= a.QuadPart) return 0;
    return (long)((b.QuadPart - a.QuadPart) / 10000000ULL / 3600ULL);
}

// ~new 的"最近活动"取 目录 mtime 与 .zj-done mtime 的较新者
long AgeHoursMax(const FILETIME& a, const FILETIME& b) {
    ULARGE_INTEGER x, y;
    x.LowPart = a.dwLowDateTime;
    x.HighPart = a.dwHighDateTime;
    y.LowPart = b.dwLowDateTime;
    y.HighPart = b.dwHighDateTime;
    return x.QuadPart >= y.QuadPart ? AgeHoursFrom(a) : AgeHoursFrom(b);
}

// 读 ~new\.zj-done：content= 字节 + 文件时间（格式由 ops.cpp 写入）
bool ReadMarker(const std::wstring& path, unsigned long long& content,
                FILETIME& ft) {
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fad))
        return false;
    ft = fad.ftLastWriteTime;
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    char buf[256] = {0};
    DWORD rd = 0;
    ReadFile(h, buf, sizeof(buf) - 1, &rd, nullptr);
    CloseHandle(h);
    content = 0;
    if (rd >= 8 && std::strncmp(buf, "content=", 8) == 0)
        content = std::strtoull(buf + 8, nullptr, 10);
    return true;
}

// 根下 SeedRecover-status.txt（救援黑匣子回执）：result 是否**严格等于 OK**。
// H2（1.0）：0.9.96 用 strstr("result=OK")，会把 result=OK_BOOT_UNFIXED（系统已
// 还原但引导未修好）误判成完全成功。这里按行精确匹配，降级回执一律返回 false。
bool ReadRescueOk(const std::wstring& root) {
    HANDLE h = CreateFileW((root + L"SeedRecover-status.txt").c_str(),
                           GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    char buf[1024] = {0};
    DWORD rd = 0;
    ReadFile(h, buf, sizeof(buf) - 1, &rd, nullptr);
    CloseHandle(h);
    // 判定逻辑抽到纯函数（common/rescue_decision.h）以便单测。
    return seedrecover::RescueStatusIsOk(std::string(buf, rd));
}

// 探测一块盘上的 ~new(wantNew=true) / ~old；无残留返回 false
bool ProbeDrive(wchar_t drive, bool wantNew, SwapLeftInfo& out) {
    std::wstring root = RootPath(drive);
    std::wstring dir = root + (wantNew ? L"~new" : L"~old");
    if (!IsDir(dir)) return false;
    out = SwapLeftInfo{};
    out.drive = drive;
    out.isNew = wantNew;
    if (wantNew) {
        WIN32_FILE_ATTRIBUTE_DATA fad{};
        FILETIME dirFt{};
        if (GetFileAttributesExW(dir.c_str(), GetFileExInfoStandard, &fad))
            dirFt = fad.ftLastWriteTime;
        FILETIME mkFt{};
        out.hasMarker = ReadMarker(dir + L"\\.zj-done", out.markerContent, mkFt);
        out.ageHours =
            out.hasMarker ? AgeHoursMax(dirFt, mkFt) : AgeHoursFrom(dirFt);
        // 交换成功后 ~new 删不掉 → 救援层留的删除请求（zjswap 四段降级第③段）
        out.newDeleteRequested =
            GetFileAttributesW((root + L".zj-new-del-request").c_str()) !=
            INVALID_FILE_ATTRIBUTES;
    } else {
        WIN32_FILE_ATTRIBUTE_DATA fad{};
        if (GetFileAttributesExW(dir.c_str(), GetFileExInfoStandard, &fad))
            out.ageHours = AgeHoursFrom(fad.ftLastWriteTime);
        out.rootIntact = IsDir(root + L"Windows");
        out.siblingNew = IsDir(root + L"~new");
        out.rescueOk = ReadRescueOk(root);
        // 备返标记：ops.cpp 暂存时写在目标根 → zjswap.sh 移入 ~old/
        out.keepOldMarker =
            GetFileAttributesW((dir + L"\\.zj-keepold").c_str()) !=
            INVALID_FILE_ATTRIBUTES;
        out.oldWindows = IsDir(dir + L"\\Windows");
        out.oldRecord = ReadOldSystemRecord(dir);
        ExistingPathIdentity oldIdentity;
        std::string oldError;
        if (ReadExistingPathIdentity(dir, oldIdentity, oldError)) {
            out.oldVolume = oldIdentity.volumeSerial;
            out.oldFile = oldIdentity.fileId;
        }
        // 救援层清理请求（zjswap.sh：~old 既删不掉也改不了名时留的标记）
        out.deleteRequested =
            GetFileAttributesW((root + L".zj-old-del-request").c_str()) !=
            INVALID_FILE_ATTRIBUTES;
        out.bootCleanupGuard =
            GetFileAttributesW((root + L".zj-old-boot-cleanup").c_str()) !=
            INVALID_FILE_ATTRIBUTES;
        const std::string cleanupState =
            ReadSmallText(root + L".zj-old-cleanup-state");
        out.bootCleanupScheduled =
            cleanupState.find("scheduled") != std::string::npos &&
            cleanupState.find("failed") == std::string::npos;
        out.bootCleanupScheduleFailed =
            cleanupState.find("schedule-failed") != std::string::npos;
        out.bootCleanupRunFailed = cleanupState.find("run-failed") != std::string::npos;
        if (out.bootCleanupScheduled) {
            std::string task = ReadSmallText(root + L".zj-old-cleanup-task");
            while (!task.empty() && (task.back() == '\r' || task.back() == '\n')) task.pop_back();
            ExistingPathIdentity identity;
            std::string identityError, approval;
            const bool currentGeneration = ReadExistingPathIdentity(dir, identity, identityError) &&
                task == ToUtf8(L"ZJSeedRecoverOldCleanup-" + OldCleanupJobId(identity.volumeSerial, identity.fileId)) &&
                ReadStagedTextFile(dir + L"\\.zj-cleanup-" + OldCleanupJobId(identity.volumeSerial, identity.fileId), approval, identityError) &&
                approval == "explicit-delete-this-generation\n";
            std::string output;
            out.bootCleanupScheduled = currentGeneration && RunProcess(SysToolPath(L"schtasks.exe"),
                L"/query /tn \"" + U2W(task) + L"\"", output) == 0;
            if (!out.bootCleanupScheduled) out.bootCleanupGuard = true;
        }
    }
    return true;
}

void BusyMark(wchar_t drive) {
    std::lock_guard<std::mutex> lk(g_busyMx);
    g_busy.insert(drive);
}
void BusyUnmark(wchar_t drive) {
    {
        std::lock_guard<std::mutex> lk(g_busyMx);
        g_busy.erase(drive);
    }
    g_busyCv.notify_all();
}

}  // namespace

// 删除收尾记账归一（beta.6，P3）：测试台实测 rmdir err=145 计入 fail=1、界面却
// 报成功（实际目录已消失）。根因是"中间那次 rmdir 失败（.zj-keepold 还在）→
// 补删标记后 rmdir 又成功"，计数没有跟着实际结果回落。判据只有磁盘事实：
//   · 目录已消失 = 子树确实删净 → 失败计数清零；
//   · 目录仍在   = 至少一项没删掉 → fail 至少 1（不能虚报 0）。
bool RepairOldSystemRecordAccess(const std::wstring& root, std::uint32_t volume,
    std::uint64_t file, std::string& detail) {
    struct Pin {
        HANDLE h;
        ~Pin() { if (h != INVALID_HANDLE_VALUE) CloseHandle(h); }
    } old{CreateFileW(ExtPath(root).c_str(), FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr)};
    BY_HANDLE_FILE_INFORMATION info{};
    if (!file || old.h == INVALID_HANDLE_VALUE || !GetFileInformationByHandle(old.h, &info) ||
        !(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
        (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) || info.dwVolumeSerialNumber != volume ||
        ((static_cast<std::uint64_t>(info.nFileIndexHigh) << 32) | info.nFileIndexLow) != file) {
        detail = "old record access repair refused: generation unavailable/changed/linked"; return false;
    }
    const auto winPath = root + L"\\Windows";
    Pin win{CreateFileW(ExtPath(winPath).c_str(), FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr)};
    const DWORD winError = GetLastError();
    BY_HANDLE_FILE_INFORMATION winInfo{};
    if (win.h != INVALID_HANDLE_VALUE) {
        if (!GetFileInformationByHandle(win.h, &winInfo) ||
            !(winInfo.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
            (winInfo.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
            detail = "old record access repair refused: Windows is linked/unreadable"; return false;
        }
    } else if (winError != ERROR_FILE_NOT_FOUND && winError != ERROR_PATH_NOT_FOUND) {
        detail = "old record access repair cannot pin Windows directory"; return false;
    }
    const auto record = root + (win.h != INVALID_HANDLE_VALUE ? L"\\Windows\\SeedRecover.txt" : L"\\SeedRecover.txt");
    bool recordExists = false;
    // Keep the record pinned until all permission work is done, not just during
    // the initial check. A replaced record must not inherit this authorization.
    Pin marker{CreateFileW(ExtPath(record).c_str(), FILE_READ_ATTRIBUTES,
            FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
            FILE_FLAG_OPEN_REPARSE_POINT, nullptr)};
    {
        const DWORD markerError = GetLastError();
        if (marker.h != INVALID_HANDLE_VALUE) {
            BY_HANDLE_FILE_INFORMATION data{};
            if (!GetFileInformationByHandle(marker.h, &data) ||
                (data.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) ||
                data.nNumberOfLinks != 1) {
                detail = "old record access repair refused: marker linked/shared/unreadable"; return false;
            }
            recordExists = true;
            if (data.dwFileAttributes & FILE_ATTRIBUTE_READONLY) {
                Pin writable{CreateFileW(ExtPath(record).c_str(), FILE_WRITE_ATTRIBUTES,
                    FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                    FILE_FLAG_OPEN_REPARSE_POINT, nullptr)};
                FILE_BASIC_INFO basic{};
                basic.FileAttributes = data.dwFileAttributes & ~FILE_ATTRIBUTE_READONLY;
                if (!basic.FileAttributes) basic.FileAttributes = FILE_ATTRIBUTE_NORMAL;
                if (writable.h != INVALID_HANDLE_VALUE &&
                    SetFileInformationByHandle(writable.h, FileBasicInfo, &basic, sizeof(basic))) return true;
            }
        } else if (markerError != ERROR_FILE_NOT_FOUND && markerError != ERROR_PATH_NOT_FOUND) {
            detail = "old record access repair cannot pin marker"; return false;
        }
    }
    EnablePriv(L"SeTakeOwnershipPrivilege"); EnablePriv(L"SeBackupPrivilege"); EnablePriv(L"SeRestorePrivilege");
    // Only the two pinned parent directories and an unshared marker are
    // authorized here. Never recurse into Users or the old system before the
    // deletion choice has been durably written and independently read back.
    if (!TakeOwnershipAndGrant(root, false) ||
        (win.h != INVALID_HANDLE_VALUE && !TakeOwnershipAndGrant(winPath, false)) ||
        (recordExists && !TakeOwnershipAndGrant(record, false))) {
        detail = "old record access repair failed; old system kept"; return false;
    }
    return true;
}

long NormalizeDeleteFail(long fail, bool dirStillThere) {
    if (!dirStillThere) return 0;
    return fail > 0 ? fail : 1;
}

bool CanAutoCleanTrash(bool isPe, wchar_t targetDrive, wchar_t runningDrive) {
    auto upper = [](wchar_t c) {
        return c >= L'a' && c <= L'z' ? static_cast<wchar_t>(c - L'a' + L'A') : c;
    };
    const wchar_t target = upper(targetDrive);
    const wchar_t running = upper(runningDrive);
    return !isPe && running >= L'A' && running <= L'Z' && target == running;
}

bool CanDeleteRecoveryTrashEntry(const RecoveryTrashEntry& entry) {
    if (!entry.isDirectory || entry.isReparsePoint || !entry.probeComplete ||
        entry.hasRecoveryData)
        return false;
    // 旧版本的 old-* 可能只有 Users 等半棵旧树，任何形态都不能自动删。
    // new-YYYYMMDD-HHMMSS 是交换完成后仅用于容纳清理残留的已知名字。
    const std::wstring& name = entry.name;
    if (name.size() != 19 || _wcsnicmp(name.c_str(), L"new-", 4) != 0 ||
        name[12] != L'-')
        return false;
    for (size_t i = 4; i < name.size(); ++i) {
        if (i != 12 && (name[i] < L'0' || name[i] > L'9'))
            return false;
    }
    return true;
}

SwapLeftVerdict DecideSwapLeftover(const SwapLeftInfo& i, long staleHours) {
    SwapLeftVerdict v;
    if (i.isNew) {
        if (i.newDeleteRequested) {
            // 救援层已明确登记删除请求：不按账龄/标记复用，直接删（删不净由
            // DeleteSwapLeftover 登记开机 SYSTEM 任务重试）。
            v.action = SwapLeftAction::Delete;
            v.reason =
                "~new: cleanup request (.zj-new-del-request) -> delete now; "
                "boot SYSTEM task retries until gone";
        } else if (i.hasMarker) {
            v.action = SwapLeftAction::Reuse;
            v.reason = "~new complete: keep for an explicit reuse/re-extract choice";
        } else if (i.ageHours >= 0 && i.ageHours >= staleHours) {
            v.action = SwapLeftAction::Delete;
            v.reason = "~new expired (age " + std::to_string(i.ageHours) +
                       "h >= " + std::to_string(staleHours) + "h)";
        } else {
            v.action = SwapLeftAction::Redo;
            v.reason =
                "~new incomplete (no .zj-done) -> auto-redo on next swap restore";
        }
        return v;
    }
    // PIT-282: missing records always need the explicit legacy choice; no silent deletion.
    const auto choice = i.oldRecord.choice == OldSystemChoice::Missing &&
        !i.oldWindows && i.bootCleanupScheduled ? OldSystemChoice::Delete : i.oldRecord.choice;
    if (choice == OldSystemChoice::Missing || choice == OldSystemChoice::Invalid ||
        choice == OldSystemChoice::Pending || choice == OldSystemChoice::Keep ||
        choice == OldSystemChoice::KeepSilent) {
        v.action = choice == OldSystemChoice::KeepSilent ? SwapLeftAction::Keep : SwapLeftAction::AskUndo;
        v.reason = "~old: recorded/legacy choice requires user control; keep-old state, system dir missing or sibling may need recovery";
        return v;
    }
    // ~old：结构判据优先（时间不作自动删除依据，见文件头注释）
    if (i.keepOldMarker && i.oldWindows && choice != OldSystemChoice::Delete && choice != OldSystemChoice::DeleteSelf) {
        // 备返模式（ops.cpp 暂存时写 .zj-keepold）：~old 是用户有意保留的，
        // 永不自动删除 —— 交给 AskUndo 对话框（用户可删/撤销/继续留着）。
        v.action = SwapLeftAction::AskUndo;
        v.reason = "~old: keep-old marker present (user chose to keep old system)";
    } else if (!i.oldWindows) {
        // 只剩 Users/空目录/权限残留时已经不具备“返回旧系统”的数据面。
        // 不能继续展示误导性的“返回旧系统”，也不直接猜测用户数据可丢弃：
        // 交给专门的清理对话框说明当前任务状态并提供立即/开机删除。
        v.action = SwapLeftAction::AskCleanup;
        v.reason =
            "~old: no Windows directory; non-bootable residue needs explicit "
            "cleanup choice";
    } else if (!i.rootIntact) {
        // 当前根系统已经不完整时，~old\Windows 可能是唯一可启动副本。
        // 即使较早的清理请求仍在，也不能让它覆盖这条恢复安全线。
        v.action = SwapLeftAction::AskUndo;
        v.reason =
            "~old: system dir missing at root (swap interrupted; ~old may hold "
            "the only copy of the old system)";
    } else if (i.deleteRequested || i.bootCleanupGuard) {
        v.action = SwapLeftAction::Delete;
        v.reason =
            "~old: cleanup request/guard present -> continue deletion; boot "
            "SYSTEM task retries if needed";
    } else if (i.siblingNew) {
        v.action = SwapLeftAction::AskUndo;
        v.reason = "~old: sibling ~new present (swap crashed mid-way)";
    } else {
        v.action = SwapLeftAction::Delete;
        v.reason = i.rescueOk
                       ? "~old: rescue receipt OK -> post-swap leftover"
                       : "~old: root intact and ~new consumed -> swap finished, "
                         "leftover old system";
    }
    return v;
}

std::vector<SwapLeftInfo> ScanSwapLeftovers() {
    std::vector<SwapLeftInfo> out;
    wchar_t buf[512] = {0};
    if (!GetLogicalDriveStringsW(511, buf)) return out;
    for (wchar_t* p = buf; *p; p += std::wcslen(p) + 1) {
        if (GetDriveTypeW(p) != DRIVE_FIXED) continue;
        wchar_t d = p[0];
        SwapLeftInfo i;
        if (ProbeDrive(d, true, i)) out.push_back(i);
        if (ProbeDrive(d, false, i)) out.push_back(i);
    }
    return out;
}

bool ProbeSwapNew(wchar_t drive, SwapLeftInfo& out) {
    return ProbeDrive(drive, true, out);
}

std::vector<std::wstring> RecoveryArchiveFoldersAtRoot(const std::wstring& root) {
    std::vector<std::wstring> out;
    if (root.empty()) return out;
    ExistingPathIdentity identity; std::string detail;
    if (!ReadExistingPathIdentity(root, identity, detail)) {
        // A drive root can be unreadable for attributes on some systems; do not
        // hide every archive on that drive just because the identity probe
        // failed.  The directory probes below are read-only and still safe.
        LogWarn("archive scan: cannot read root identity: " + W2U(root) +
                " (" + detail + ")");
    }
    const auto old = root + (root.back() == L'\\' ? L"" : L"\\") + L"~old";
    const DWORD oldAttr = GetFileAttributesW(ExtPath(old).c_str());
    if (oldAttr != INVALID_FILE_ATTRIBUTES && (oldAttr & FILE_ATTRIBUTE_DIRECTORY) &&
        !(oldAttr & FILE_ATTRIBUTE_REPARSE_POINT)) out.push_back(old);
    for (const wchar_t* name : {kRecoveryProtectionDir, L".zj-trash"}) {
        const std::wstring parent = root + (root.back() == L'\\' ? L"" : L"\\") + name;
        const DWORD pa = GetFileAttributesW(ExtPath(parent).c_str());
        if (pa == INVALID_FILE_ATTRIBUTES || !(pa & FILE_ATTRIBUTE_DIRECTORY) ||
            (pa & FILE_ATTRIBUTE_REPARSE_POINT)) continue;
        WIN32_FIND_DATAW fd{};
        HANDLE h = FindFirstFileW((ExtPath(parent) + L"\\*").c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) continue;
        do {
            const std::wstring leaf = fd.cFileName;
            if (leaf == L"." || leaf == L".." || !(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
                (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) continue;
            if (std::wcscmp(name, L".zj-trash") == 0 && _wcsnicmp(leaf.c_str(), L"old-", 4) != 0) continue;
            out.push_back(parent + L"\\" + leaf);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    return out;
}

std::vector<std::wstring> ScanRecoveryArchiveFolders() {
    std::vector<std::wstring> out;
    wchar_t drives[512]{};
    if (!GetLogicalDriveStringsW(511, drives)) return out;
    for (const wchar_t* p = drives; *p; p += std::wcslen(p) + 1) {
        if (GetDriveTypeW(p) != DRIVE_FIXED) continue;
        const auto found = RecoveryArchiveFoldersAtRoot(p);
        out.insert(out.end(), found.begin(), found.end());
    }
    return out;
}

// 克隆（备返）后首启判定：只查 <盘>:\~old\.zj-keepold 的属性 —— 该标记由
// ops.cpp 暂存时写在目标根、由 zjswap.sh 随旧系统树移进 ~old/，所以它存在
// 就等于「交换已完成 + 用户当初勾了备返」（暂存中还没换、交换中断时都没有）。
// 单次 GetFileAttributesW，主窗建窗期调用无感。
bool CloneFirstBootPending() {
    wchar_t buf[512] = {0};
    if (!GetLogicalDriveStringsW(511, buf)) return false;
    for (wchar_t* p = buf; *p; p += std::wcslen(p) + 1) {
        if (GetDriveTypeW(p) != DRIVE_FIXED) continue;
        const auto record = ReadOldSystemRecord(RootPath(p[0]) + L"~old");
        if (record.choice == OldSystemChoice::Pending) return true;
        std::wstring mk = RootPath(p[0]) + L"~old\\.zj-keepold";
        if (GetFileAttributesW(mk.c_str()) != INVALID_FILE_ATTRIBUTES)
            return true;
    }
    return false;
}

// 删除 ~old 前把根下的契约文件（_seedre*.log / restore-task.conf|json）备份到
// 软件 logs\ 目录 —— 契约记录了「上次还原到哪块盘/哪个分区/哪个镜像」，
// 删掉后现场无从查证；备份成本几乎为零（几 KB）。
void BackupContractsBeforeDelete(const std::wstring& oldRoot) {
    std::wstring logsDir = LogBaseDir() + L"\\logs";
    CreateDirectoryW(logsDir.c_str(), nullptr);
    int copied = 0;
    const wchar_t* pats[] = {L"_seedre*.log", L"restore-task.conf",
                             L"restore-task.json"};
    for (const wchar_t* pat : pats) {
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW((oldRoot + L"\\" + pat).c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) continue;
        do {
            std::wstring src = oldRoot + L"\\" + fd.cFileName;
            std::wstring dst = logsDir + L"\\" + fd.cFileName;
            SetFileAttributesW(dst.c_str(), FILE_ATTRIBUTE_NORMAL);
            if (CopyFileW(src.c_str(), dst.c_str(), FALSE)) ++copied;
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    if (copied)
        LogInfo("contracts backed up before ~old delete: " +
                std::to_string(copied) + " file(s) -> logs/");
}

// 批量夺权（2026-10-30）：逐文件 API 夺权在部分 TrustedInstaller ACL 上仍 err=5
// （用户实测：takeown 调了 10 次、taken=0）。改用系统自带 takeown/icacls 对
// **剩余** 的少量文件做一次批量处理，再重试删除。
void BatchTakeOwnAndGrant(const std::wstring& dir, std::string& log) {
    log += std::string("remaining-tree no-follow ACL repair: ") +
        (TakeOwnershipAndGrant(dir) ? "root verified\n" : "root repair failed\n");
}

// 最后兜底（2026-10-30）：仍删不掉 → 登记**下次开机**由 SYSTEM 计划任务删。
// 开机阶段没有用户进程占用、SYSTEM 对 TrustedInstaller 目录也有完全控制；
// 任务执行成功后会自删（cmd 删除自己 + schtasks /delete）。

// 通用实现：登记"开机删 dir"。guard = 根上的代次守卫标记（任务每次开机重跑；
// 期间若用户又做了一次交换，新目录不许被旧任务删掉 → 标记不在就取消）。
// extraDel = 删除成功后额外要删的标记文件（可为空）。
bool ScheduleRemoveAtBoot(const std::wstring& dir, const std::wstring& guard,
                          const std::wstring& extraDel,
                          const std::wstring& extraDel2, const wchar_t* taskName,
                          const std::wstring& cmdPath, const std::string& logTag) {
    const std::string d = ToUtf8(dir);
    const std::string g = ToUtf8(guard);
    const std::string t = ToUtf8(taskName);
    HANDLE gm = CreateFileW(guard.c_str(), GENERIC_WRITE, 0, nullptr,
                            CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (gm != INVALID_HANDLE_VALUE) CloseHandle(gm);
    std::string body;
    body += "@echo off\r\n";
    body += "if not exist \"" + g + "\" goto cancel\r\n";
    body += "takeown /f \"" + d + "\" /r /d y /a >nul 2>&1\r\n";
    body += "icacls \"" + d + "\" /grant *S-1-5-32-544:F /t /c /q >nul 2>&1\r\n";
    body += "rd /s /q \"" + d + "\"\r\n";
    body += "if exist \"" + d + "\" exit /b 1\r\n";
    body += "del \"" + g + "\" >nul 2>&1\r\n";
    if (!extraDel.empty())
        body += "del \"" + ToUtf8(extraDel) + "\" >nul 2>&1\r\n";
    if (!extraDel2.empty())
        body += "del \"" + ToUtf8(extraDel2) + "\" >nul 2>&1\r\n";
    body += "del \"%~f0\"\r\n";
    body += "schtasks /delete /tn " + t + " /f >nul 2>&1\r\n";
    body += "exit /b 0\r\n";
    body += ":cancel\r\n";
    body += "del \"%~f0\" >nul 2>&1\r\n";
    body += "schtasks /delete /tn " + t + " /f >nul 2>&1\r\n";
    body += "exit /b 0\r\n";
    HANDLE h = CreateFileW(cmdPath.c_str(), GENERIC_WRITE, 0, nullptr,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        LogWarn("boot cleanup: write cmd failed err=" +
                std::to_string(GetLastError()));
        return false;
    }
    DWORD wr = 0;
    WriteFile(h, body.data(), (DWORD)body.size(), &wr, nullptr);
    CloseHandle(h);
    std::string out;
    const int rc = RunProcess(
        SysToolPath(L"schtasks.exe"),
        L"/create /tn " + std::wstring(taskName) +
            L" /tr \"cmd.exe /d /c \"\"" + cmdPath +
            L"\"\"\" /sc onstart /ru SYSTEM /rl HIGHEST /f",
        out);
    LogInfo(logTag + ": rc=" + std::to_string(rc) + " " +
            out.substr(0, 200));
    return rc == 0;
}

// 开机清理脚本的落脚目录（评审 R8，2026-11-10）：以前写死 C:\Windows\Temp，
// 系统盘不是 C:、或从 PE 运行时该路径不存在 → schtasks 建任务失败、清理静默失效。
// 优先 GetTempPathW（跟随 %TEMP%/%TMP%），保底回落到 %SystemRoot%\Temp。
static std::wstring BootCleanupTempDir() {
    wchar_t buf[MAX_PATH + 2] = {};
    DWORD n = GetTempPathW(MAX_PATH, buf);
    std::wstring p = (n > 0 && n < MAX_PATH) ? std::wstring(buf) : std::wstring();
    if (p.empty()) {
        wchar_t sys[MAX_PATH] = {};
        UINT m = GetSystemDirectoryW(sys, MAX_PATH);
        if (m > 0 && m < MAX_PATH)
            p = std::wstring(sys) + L"\\Temp";
    }
    if (p.empty())
        p = L"C:\\Windows\\Temp";
    if (p.back() != L'\\')
        p += L'\\';
    return p;
}

// A SYSTEM task must not execute a worker from a user-writable download folder.
// Create a private Admin/SYSTEM directory atomically; copy only runtime binaries.
bool PrepareCleanupWorker(const std::wstring& id, std::wstring& worker,
                          std::wstring& jobs) {
    wchar_t appData[MAX_PATH]{};
    if (FAILED(SHGetFolderPathW(nullptr, CSIDL_COMMON_APPDATA, nullptr,
                               SHGFP_TYPE_CURRENT, appData))) return false;
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
        L"O:BAG:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)", SDDL_REVISION_1, &sd, nullptr)) return false;
    SECURITY_ATTRIBUTES sa{sizeof(sa), sd, FALSE};
    bool created = false;
    for (unsigned n = 0; n < 10 && !created; ++n) {
        jobs = std::wstring(appData) + L"\\ZJSeedRecoverCleanup-" + id + L"-" +
            std::to_wstring(GetTickCount64()) + L"-" + std::to_wstring(n);
        created = CreateDirectoryW(jobs.c_str(), &sa) != FALSE;
        if (!created && GetLastError() != ERROR_ALREADY_EXISTS) break;
    }
    LocalFree(sd);
    if (!created) return false;
    SetFileAttributesW(jobs.c_str(), FILE_ATTRIBUTE_HIDDEN);
    wchar_t exe[32768]{};
    if (!GetModuleFileNameW(nullptr, exe, 32768)) return false;
    const std::wstring current(exe);
    const auto slash = current.find_last_of(L"\\/");
    if (slash == std::wstring::npos) return false;
    const auto source = current.substr(0, slash + 1);
    worker = jobs + L"\\SeedRecover.exe";
    // The package root's SeedRecover.exe is a dispatcher. Copy the real x86
    // engine on 32-bit Windows, together with its adjacent x86 DLLs.
    const auto cli = sizeof(void*) == 4 &&
        GetFileAttributesW((source + L"SeedRecover_x86.exe").c_str()) != INVALID_FILE_ATTRIBUTES
        ? source + L"SeedRecover_x86.exe" : source + L"SeedRecover.exe";
    if (!CopyFileW(cli.c_str(), worker.c_str(), TRUE)) return false;
    WIN32_FIND_DATAW fd{};
    HANDLE find = FindFirstFileW((source + L"*.dll").c_str(), &fd);
    if (find == INVALID_HANDLE_VALUE) return false;
    bool ok = true;
    do {
        if (fd.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) {
            ok = false; break;
        }
        if (!CopyFileW((source + fd.cFileName).c_str(),
                       (jobs + L"\\" + fd.cFileName).c_str(), TRUE)) { ok = false; break; }
    } while (FindNextFileW(find, &fd));
    if (GetLastError() != ERROR_NO_MORE_FILES) ok = false;
    FindClose(find);
    if (ok) {
        std::string output;
        ok = RunProcess(worker, L"version", output) == 0 &&
             output.find(SEEDRECOVER_VERSION) != std::string::npos;
        if (!ok) LogWarn("protected cleanup worker version self-check failed: " + output);
    }
    return ok;
}

bool ScheduleBootCleanup(const std::wstring& dir) {
    HKEY pe = nullptr;
    const LONG peRc = RegOpenKeyExW(HKEY_LOCAL_MACHINE,
        L"SYSTEM\\CurrentControlSet\\Control\\MiniNT", 0, KEY_READ, &pe);
    if (peRc == ERROR_SUCCESS) RegCloseKey(pe);
    if (peRc != ERROR_FILE_NOT_FOUND && peRc != ERROR_PATH_NOT_FOUND) return false;
    // 代次守卫（用户 2026-11-09）：任务会在**每次开机**重跑，若期间用户又做了一次
    // 交换，盘上的 ~old 已是**新一代备份**，旧任务不能再删它。开机前先看根标记；
    // 标记不存在（被新交换搬进 ~old / 已随旧树删掉）→ 任务自注销，不碰当前 ~old。
    const std::wstring root = dir.substr(0, 3);
    const std::wstring request = root + L".zj-old-del-request";
    const std::wstring state = root + L".zj-old-cleanup-state";
    WriteSmallText(request, "delete-old\n");
    ExistingPathIdentity identity;
    std::string detail;
    const DWORD attr = GetFileAttributesW(ExtPath(dir).c_str());
    if (!ReadExistingPathIdentity(dir, identity, detail) ||
        !OldCleanupIdentityMatches(dir, identity.volumeSerial, identity.fileId,
            identity.volumeSerial, identity.fileId,
            attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_REPARSE_POINT))) {
        WriteSmallText(state, "schedule-failed\n"); return false;
    }
    // Retire the old whole-directory cmd task before introducing an identity job.
    std::string output;
    if (RunProcess(SysToolPath(L"schtasks.exe"), L"/query /tn ZJSeedRecoverOldCleanup", output) == 0) {
        const int endRc = RunProcess(SysToolPath(L"schtasks.exe"), L"/end /tn ZJSeedRecoverOldCleanup", output);
        if (RunProcess(SysToolPath(L"schtasks.exe"), L"/delete /tn ZJSeedRecoverOldCleanup /f", output) != 0) {
            WriteSmallText(state, "schedule-failed\n"); return false;
        }
        if (endRc != 0) {
            DeleteFileW((root + L".zj-old-boot-cleanup").c_str());
            WriteSmallText(state, "schedule-failed\n");
            LogWarn("legacy cleanup stop unconfirmed; registration skipped this run");
            return false;
        }
    }
    DeleteFileW((root + L".zj-old-boot-cleanup").c_str());
    const std::wstring id = OldCleanupJobId(identity.volumeSerial, identity.fileId);
    const std::wstring task = L"ZJSeedRecoverOldCleanup-" + id;
    const std::wstring guard = dir + L"\\.zj-cleanup-" + id;
    std::wstring worker, jobs;
    if (!PrepareCleanupWorker(id, worker, jobs)) {
        WriteSmallText(state, "schedule-failed\n");
        LogWarn("cannot create protected SYSTEM cleanup runtime"); return false;
    }
    const std::wstring job = jobs + L"\\" + id + L".conf";
    std::string conf = "job_version=1\ntarget=" + ToUtf8(dir) +
        "\nvolume_serial=" + std::to_string(identity.volumeSerial) +
        "\nfile_id=" + std::to_string(identity.fileId) + "\nguard=" + ToUtf8(guard) +
        "\nlog_dir=" + ToUtf8(LogBaseDir() + L"\\logs") + "\n";
    bool ok = GetFileAttributesW(worker.c_str()) != INVALID_FILE_ATTRIBUTES &&
        WriteStagedTextFile(job, conf, detail) && TakeOwnershipAndGrant(job) &&
        WriteSmallText(guard, "explicit-delete-this-generation\n") && TakeOwnershipAndGrant(guard);
    if (ok) {
        const auto action = CleanupQuoteArg(worker) + L" cleanup-old-job --job " + CleanupQuoteArg(job);
        const std::wstring args = L"/create /tn " + CleanupQuoteArg(task) + L" /tr " +
            CleanupQuoteArg(action) + L" /sc onstart /ru SYSTEM /rl HIGHEST /f";
        const int rc = RunProcess(SysToolPath(L"schtasks.exe"), args, output);
        ok = rc == 0 && RunProcess(SysToolPath(L"schtasks.exe"),
            L"/query /tn \"" + task + L"\"", output) == 0;
        LogInfo("identity cleanup task registration rc=" + std::to_string(rc) + " " + output);
    }
    WriteSmallText(root + L".zj-old-cleanup-task", ToUtf8(task).c_str());
    WriteSmallText(state, ok ? "scheduled\n" : "schedule-failed\n");
    return ok;
}

// ~new 删除委托（zjswap 四段降级第③段）：删目录 + 删根上的删除请求标记。
bool ScheduleBootCleanupNew(const std::wstring& dir) {
    const std::wstring root = dir.substr(0, 3);
    return ScheduleRemoveAtBoot(
        dir, root + L".zj-new-boot-cleanup", root + L".zj-new-del-request",
        std::wstring(),
        L"ZJSeedRecoverNewCleanup", BootCleanupTempDir() + L"zj-cleanup-new.cmd",
        "boot cleanup ~new task");
}

bool CancelSwapLeftoverDeletion(const SwapLeftInfo& i, std::string& detail) {
    detail.clear();
    if (i.isNew || !i.drive || !i.oldFile) { detail = "old generation unknown"; return false; }
    const std::wstring root = RootPath(i.drive);
    const std::wstring id = OldCleanupJobId(i.oldVolume, i.oldFile);
    struct Pin { HANDLE h; ~Pin() { if (h != INVALID_HANDLE_VALUE) CloseHandle(h); } } pin{
        CreateFileW((root + L"~old").c_str(), FILE_READ_ATTRIBUTES,
            FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
            FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr)};
    BY_HANDLE_FILE_INFORMATION oldInfo{};
    if (pin.h == INVALID_HANDLE_VALUE || !GetFileInformationByHandle(pin.h, &oldInfo) ||
        !OldCleanupIdentityMatches(root + L"~old", i.oldVolume, i.oldFile, oldInfo.dwVolumeSerialNumber,
            (static_cast<std::uint64_t>(oldInfo.nFileIndexHigh) << 32) | oldInfo.nFileIndexLow,
            (oldInfo.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0)) {
        detail = "old generation changed before cancelling cleanup"; return false;
    }
    std::vector<std::wstring> tasks{L"ZJSeedRecoverOldCleanup-" + id};
    wchar_t windows[32768]{};
    if (GetWindowsDirectoryW(windows, 32768) && towupper(windows[0]) == towupper(i.drive))
        tasks.push_back(L"ZJSeedRecoverOldCleanup");
    for (const auto& name : tasks) {
        const auto key = L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Schedule\\TaskCache\\Tree\\" + name;
        HKEY task = nullptr;
        const LONG rc = RegOpenKeyExW(HKEY_LOCAL_MACHINE, key.c_str(), 0, KEY_READ | KEY_WOW64_64KEY, &task);
        if (rc == ERROR_FILE_NOT_FOUND || rc == ERROR_PATH_NOT_FOUND) continue;
        if (rc != ERROR_SUCCESS) { detail = "cleanup task existence unreadable"; return false; }
        RegCloseKey(task);
        std::string output;
        if (RunProcess(SysToolPath(L"schtasks.exe"), L"/end /tn \"" + name + L"\"", output) != 0 ||
            RunProcess(SysToolPath(L"schtasks.exe"), L"/delete /tn \"" + name + L"\" /f", output) != 0) {
            detail = "cleanup task stop unconfirmed: " + output; return false;
        }
    }
    // Removing the exact approval also makes a delayed current-generation worker refuse deletion.
    const auto guard = root + L"~old\\.zj-cleanup-" + id;
    if (!DeleteFileW(guard.c_str()) && GetLastError() != ERROR_FILE_NOT_FOUND) {
        detail = "cleanup approval could not be retired"; return false;
    }
    for (const wchar_t* name : {L".zj-old-del-request", L".zj-old-boot-cleanup", L".zj-old-cleanup-state", L".zj-old-cleanup-task"}) {
        const auto path = root + name;
        if (!DeleteFileW(path.c_str()) && GetLastError() != ERROR_FILE_NOT_FOUND) {
            detail = "cleanup request could not be retired"; return false;
        }
    }
    return true;
}

bool LastDeleteBootCleanupScheduled(wchar_t drive) {
    SwapLeftInfo info;
    return drive && ProbeDrive(drive, false, info) && info.bootCleanupScheduled;
}

void DeleteSwapLeftover(const SwapLeftInfo& i, DeleteProgressFn progress) {
    if (!i.drive) return;
    // PIT-197（2026-11-01 现场）：有暂存任务时**绝不能删 ~new** —— 删掉它救援层
    // 就换不动（zjswap 报 swap rc=2），只能反复重启进救援。判据用目标盘根上的
    // 契约日志 `_seedre*.log`（救援层就是靠它找任务的）。注意不能用
    // ContractDir()：程序目录可能和暂存时不是同一份（现场就是 C:\九转还原 vs
    // D:\...\dist 两处）。
    // 有删除请求时例外：请求只可能在"交换已成功、任务已消费"之后写入，
    // 此时残留的契约日志是历史文件，不能再拿它拦住删除（否则 ~new 永远删不掉）。
    if (i.isNew && !i.newDeleteRequested) {
        WIN32_FIND_DATAW fd = {};
        const std::wstring pat = RootPath(i.drive) + L"_seedre*.log";
        HANDLE h = FindFirstFileW(pat.c_str(), &fd);
        if (h != INVALID_HANDLE_VALUE) {
            FindClose(h);
            LogWarn("swap leftover: ~new kept (staged restore pending: " +
                    ToUtf8(fd.cFileName) + ")");
            return;
        }
    }
    std::wstring dir = RootPath(i.drive) + (i.isNew ? L"~new" : L"~old");
    // 2026-12-01：删除前复核确认时扫描到的这一代 ~old，而不是"这个盘符上的 ~old"。
    // 交换中断/新一轮还原可能已把目录换掉；代次不符时停止，交给用户重新查看。
    if (!i.isNew) {
        if (!i.oldVolume || !i.oldFile) {
            LogWarn("swap leftover delete: ~old generation unknown; refusing");
            return;
        }
        HANDLE pin = CreateFileW(
            dir.c_str(), FILE_READ_ATTRIBUTES,
            FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
            FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        BY_HANDLE_FILE_INFORMATION info = {};
        const bool ok = pin != INVALID_HANDLE_VALUE &&
                        GetFileInformationByHandle(pin, &info);
        if (pin != INVALID_HANDLE_VALUE) CloseHandle(pin);
        const std::uint64_t fileId =
            ok ? (static_cast<std::uint64_t>(info.nFileIndexHigh) << 32) |
                     info.nFileIndexLow
               : 0;
        if (!ok || !OldCleanupIdentityMatches(
                       dir, i.oldVolume, i.oldFile,
                       info.dwVolumeSerialNumber, fileId,
                       (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) !=
                           0)) {
            LogWarn("swap leftover delete: ~old generation changed; refusing "
                    "to delete a different tree");
            return;
        }
    }
    BusyMark(i.drive);
    auto t0 = std::chrono::steady_clock::now();
    LogInfo("swap leftover delete: " + DriveStr(i.drive) +
            (i.isNew ? " ~new" : " ~old") + " (age " +
            std::to_string(i.ageHours) + "h)");
    if (IsDir(dir)) {
        // 备份契约文件（仅 ~old；~new 没有契约）
        if (!i.isNew) BackupContractsBeforeDelete(dir);
        // 启用特权：~old 里有 TrustedInstaller 拥有的系统目录，普通管理员
        // 连删都删不了 —— 必须启用 SeTakeOwnershipPrivilege + SeBackup/
        // SeRestorePrivilege 才能夺权后删除（对齐 takeown /f）。
        EnablePriv(L"SeTakeOwnershipPrivilege");
        EnablePriv(L"SeBackupPrivilege");
        EnablePriv(L"SeRestorePrivilege");
        // 锚点日志：进入删除本体的标志 —— 之前只有 "swap leftover delete"
        // （决策）与 "contracts backed up"；此后到 delete done/incomplete 之间
        // 曾是日志盲区（0.7.52），现在 begin + 全局进度日志补齐。
        LogInfo("swap leftover tree delete begin: " + ToUtf8(dir));
        // 根目录预夺权：~old 整棵树常为 TrustedInstaller 所有，先给根授
        // Administrators 完全控制（子项在 ForceDeleteItem/DeleteRec 里逐个夺）。
        TakeOwnershipAndGrant(dir);
        // 诊断（0.7.54）：列出 ~old 顶层条目（前 20 + 总数）——看清"在删什么"
        {
            WIN32_FIND_DATAW fd;
            HANDLE h = FindFirstFileW((ExtPath(dir) + L"\\*").c_str(), &fd);
            if (h != INVALID_HANDLE_VALUE) {
                int n = 0;
                std::string listing;
                do {
                    if (std::wcscmp(fd.cFileName, L".") == 0 ||
                        std::wcscmp(fd.cFileName, L"..") == 0)
                        continue;
                    if (n < 20) {
                        if (n) listing += ", ";
                        listing += ToUtf8(fd.cFileName);
                        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
                            listing += "/";
                    }
                    ++n;
                } while (FindNextFileW(h, &fd));
                FindClose(h);
                LogInfo("swap leftover tree top (" + std::to_string(n) +
                        " entries): " + listing);
            } else {
                LogWarn("swap leftover tree top enum fail: err=" +
                        std::to_string(GetLastError()));
            }
        }
        DelStat st;
        DeleteRec(dir, st, progress ? &progress : nullptr, 0);
        // ── 权限兜底（2026-10-30）────────────────────────────────────
        // 首轮失败（典型：.NET/TrustedInstaller ACL，err=5）→ 系统 takeown +
        // icacls 批量处理剩余项，再删一次；仍不行 → 登记下次开机 SYSTEM 任务。
        bool bootCleanup = false;
        // 2026-10-30：批量 takeown /r 会把剩余树**再走一遍**；若剩余很多
        //（或带 junction），既慢又可能跟链接跑。超过 3000 项直接交给开机
        // SYSTEM 任务，不再二次扫描。
        const bool allowBatch = (st.fail <= 3000);
        // 只差 .zj-keepold（删除成功的常见收尾）→ 清标记 + rmdir，别走夺权
        {
            const std::wstring mk = ExtPath(dir) + L"\\.zj-keepold";
            if (GetFileAttributesW(mk.c_str()) != INVALID_FILE_ATTRIBUTES) {
                DeleteFileW(mk.c_str());
                RemoveDirectoryW(ExtPath(dir).c_str());
            }
        }
        if (IsDir(dir) && allowBatch) {
            std::string blog;
            LogInfo("swap leftover: batch takeown/icacls retry (fail=" +
                    std::to_string(st.fail) + ")");
            BatchTakeOwnAndGrant(dir, blog);
            LogInfo("swap leftover batch: " + blog);
            DelStat st2;
            DeleteRec(dir, st2, progress ? &progress : nullptr, 0);
            st.ok += st2.ok;
            st.fail = st2.fail;
            st.taken += st2.taken;
            // 只剩 .zj-keepold 时补删并 rmdir
            if (IsDir(dir)) {
                DeleteFileW((ExtPath(dir) + L"\\.zj-keepold").c_str());
                RemoveDirectoryW(ExtPath(dir).c_str());
            }
        }
        if (!i.isNew && IsDir(dir)) FinishEmptyOldRoot(dir);
        if (!i.isNew && IsDir(dir)) {
            bootCleanup = ScheduleBootCleanup(dir);
            LogWarn("swap leftover: remaining tree -> boot cleanup scheduled=" +
                    std::string(bootCleanup ? "yes" : "no"));
        }
        auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                      std::chrono::steady_clock::now() - t0)
                      .count();
        // 删完复核：~old 仍在 = 没删干净（用户实测「点了删除没反应」就是
        // 这里静默失败）——必须留账，否则下次启动又弹框、还原还被门禁拦。
        // beta.6（P3）：计数按"磁盘实际结果"归一 —— 中间 rmdir 失败、随后
        // 补删标记又成功时，不能把已解决的失败继续记成 fail（界面会报成功）。
        const bool stillThere = IsDir(dir);
        const long failNorm = NormalizeDeleteFail(st.fail, stillThere);
        if (failNorm != st.fail) {
            LogWarn("swap leftover fail counter normalized: " +
                    std::to_string(st.fail) + " -> " +
                    std::to_string(failNorm) +
                    (stillThere ? " (dir still present)" : " (resolved)"));
            st.fail = failNorm;
        }
        if (stillThere) {
            LogWarn("swap leftover delete incomplete: " + DriveStr(i.drive) +
                    (i.isNew ? " ~new" : " ~old") +
                    " ok=" + std::to_string(st.ok) +
                    " fail=" + std::to_string(st.fail) +
                    " taken=" + std::to_string(st.taken) +
                    " elapsed=" + std::to_string(ms) + "ms" +
                    (bootCleanup ? " (dir still present; boot cleanup scheduled)"
                                 : " (dir still present)"));
        } else {
            LogInfo("swap leftover delete done: " + DriveStr(i.drive) +
                    (i.isNew ? " ~new" : " ~old") +
                    " ok=" + std::to_string(st.ok) +
                    " fail=" + std::to_string(st.fail) +
                    " taken=" + std::to_string(st.taken) +
                    " elapsed=" + std::to_string(ms) + "ms");
        }
        // 最后回调一次（小树可能一次都没到 200 的阈值）
        if (progress) progress(st.ok, st.fail, st.taken);
    } else {
        LogWarn("swap leftover delete: " + DriveStr(i.drive) +
                (i.isNew ? " ~new" : " ~old") +
                " dir not found (already gone?)");
    }
    // ~old 已彻底消失 → 清掉救援层的清理请求标记 / 开机清理代次守卫
    if (!i.isNew && !IsDir(RootPath(i.drive) + L"~old")) {
        for (const wchar_t* mk :
             {L".zj-old-del-request", L".zj-old-boot-cleanup",
              L".zj-old-cleanup-state", L".zj-old-cleanup-task"}) {
            const std::wstring p = RootPath(i.drive) + mk;
            if (GetFileAttributesW(p.c_str()) == INVALID_FILE_ATTRIBUTES)
                continue;
            SetFileAttributesW(p.c_str(), FILE_ATTRIBUTE_NORMAL);
            if (DeleteFileW(p.c_str()))
                LogInfo("swap leftover: marker removed: " + ToUtf8(p));
        }
    }
    // ~new：删净 → 清删除请求/守卫并注销开机任务；删不净 → 登记开机 SYSTEM 重试
    // （用户 2026-11-09：删除必须达成，不能只报失败）。
    if (i.isNew) {
        const std::wstring root = RootPath(i.drive);
        if (!IsDir(root + L"~new")) {
            for (const wchar_t* mk :
                 {L".zj-new-del-request", L".zj-new-boot-cleanup"}) {
                const std::wstring p = root + mk;
                if (GetFileAttributesW(p.c_str()) == INVALID_FILE_ATTRIBUTES)
                    continue;
                SetFileAttributesW(p.c_str(), FILE_ATTRIBUTE_NORMAL);
                if (DeleteFileW(p.c_str()))
                    LogInfo("swap leftover: marker removed: " + ToUtf8(p));
            }
            std::string sout;
            RunProcess(SysToolPath(L"schtasks.exe"),
                       L"/delete /tn ZJSeedRecoverNewCleanup /f", sout);
        } else {
            const bool ok = ScheduleBootCleanupNew(root + L"~new");
            LogWarn(std::string("swap leftover: ~new still present -> boot "
                                "cleanup scheduled=") + (ok ? "yes" : "no"));
        }
    }
    BusyUnmark(i.drive);
}

namespace {

struct TrashCleanupHost {
    bool isPe = true;  // 无法确认环境时 fail-closed
    wchar_t runningDrive = 0;
};

TrashCleanupHost ReadTrashCleanupHost() {
    TrashCleanupHost host;
    HKEY key = nullptr;
    const LONG rc = RegOpenKeyExW(
        HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\MiniNT",
        0, KEY_READ, &key);
    if (rc == ERROR_SUCCESS) {
        RegCloseKey(key);
        return host;
    }
    if (rc != ERROR_FILE_NOT_FOUND && rc != ERROR_PATH_NOT_FOUND)
        return host;
    wchar_t win[MAX_PATH] = {};
    const UINT n = GetWindowsDirectoryW(win, MAX_PATH);
    if (n < 3 || n >= MAX_PATH || win[1] != L':')
        return host;
    host.isPe = false;
    host.runningDrive = win[0];
    return host;
}

bool MissingPathError(DWORD error) {
    return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND;
}

RecoveryTrashEntry ProbeRecoveryTrashEntry(const std::wstring& path,
                                           const std::wstring& name) {
    RecoveryTrashEntry entry;
    entry.name = name;
    const DWORD attr = GetFileAttributesW(ExtPath(path).c_str());
    if (attr == INVALID_FILE_ATTRIBUTES)
        return entry;
    entry.isDirectory = (attr & FILE_ATTRIBUTE_DIRECTORY) != 0;
    entry.isReparsePoint = (attr & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
    if (!entry.isDirectory || entry.isReparsePoint)
        return entry;
    // 不仅看 Windows：中断树可能只剩用户目录，或嵌有更早的保护容器。
    const wchar_t* protectedNames[] = {
        L"Windows", L"Users", L"Program Files", L"Program Files (x86)",
        L"ProgramData", L".zj-keepold", kRecoveryProtectionDir, L".zj-trash"};
    for (const wchar_t* child : protectedNames) {
        const DWORD a =
            GetFileAttributesW(ExtPath(path + L"\\" + child).c_str());
        if (a != INVALID_FILE_ATTRIBUTES) {
            entry.hasRecoveryData = true;
        } else if (!MissingPathError(GetLastError())) {
            return entry;
        }
    }
    entry.probeComplete = true;
    return entry;
}

// 旧任务会对整个 .zj-trash 执行 rd /s。先停任务、删代次守卫，再做任何逐项
// 清理；PE/离线卷只撤销我方这一个危险标记，不自动删除里面的系统/用户数据。
bool RetireLegacyTrashCleanup(const std::vector<wchar_t>& drives, bool isPe) {
    std::vector<std::wstring> guards;
    for (wchar_t drive : drives) {
        const std::wstring guard = RootPath(drive) + L".zj-trash-boot-cleanup";
        const DWORD attr = GetFileAttributesW(guard.c_str());
        if (attr != INVALID_FILE_ATTRIBUTES || !MissingPathError(GetLastError()))
            guards.push_back(guard);
    }
    if (guards.empty())
        return true;
    bool ok = true;
    if (!isPe) {
        std::string out;
        const int endRc = RunProcess(SysToolPath(L"schtasks.exe"),
                                     L"/end /tn ZJSeedRecoverTrashCleanup", out);
        const int deleteRc = RunProcess(
            SysToolPath(L"schtasks.exe"),
            L"/delete /tn ZJSeedRecoverTrashCleanup /f", out);
        if (endRc != 0 || deleteRc != 0) {
            // 非零也可能只是任务不存在/没有运行，不能断言正在删。但删除守卫
            // 只阻断尚未开始的任务，不能证明已越过守卫的 rd 实例已停止。
            // 两者无法确认时仍尽力废掉守卫，本轮不再自动清理任何垃圾。
            ok = false;
            LogWarn("legacy whole-trash cleanup stop/removal not confirmed "
                    "(end rc=" + std::to_string(endRc) + ", delete rc=" +
                    std::to_string(deleteRc) + "); disabling guards and "
                    "skipping automatic trash cleanup; an already-running "
                    "deletion may require manual confirmation");
        }
    }
    for (const std::wstring& guard : guards) {
        SetFileAttributesW(guard.c_str(), FILE_ATTRIBUTE_NORMAL);
        if (!DeleteFileW(guard.c_str()) && !MissingPathError(GetLastError())) {
            ok = false;
            LogWarn("legacy trash cleanup guard could not be retired: " +
                    ToUtf8(guard) + "; protected data must not be cleaned");
        }
    }
    return ok;
}

// 逐项判定后清普通残留，绝不向计划任务委托“整个容器”。
void CleanupTrashOnDrive(wchar_t drive) {
    const std::wstring root = RootPath(drive);
    const std::wstring trash = root + L".zj-trash";
    const DWORD attr = GetFileAttributesW(ExtPath(trash).c_str());
    if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY) ||
        (attr & FILE_ATTRIBUTE_REPARSE_POINT))
        return;
    // 不动 g_busy：容器与 ~old/~new 是不同目录，不能占住该盘的删除占位
    //（否则启动期的残留删除会被当成"已有删除线程"而跳过）。
    EnablePriv(L"SeTakeOwnershipPrivilege");
    EnablePriv(L"SeBackupPrivilege");
    EnablePriv(L"SeRestorePrivilege");
    LogInfo("trash cleanup: begin " + ToUtf8(trash));
    bool fail = false;
    bool preserved = false;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((ExtPath(trash) + L"\\*").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (std::wcscmp(fd.cFileName, L".") == 0 ||
                std::wcscmp(fd.cFileName, L"..") == 0)
                continue;
            const std::wstring p = trash + L"\\" + fd.cFileName;
            const RecoveryTrashEntry entry =
                ProbeRecoveryTrashEntry(p, fd.cFileName);
            if (!CanDeleteRecoveryTrashEntry(entry)) {
                preserved = true;
                LogInfo("trash cleanup: preserved possible recovery data " +
                        ToUtf8(p));
                continue;
            }
            TakeOwnershipAndGrant(p);
            DelStat st;
            DeleteRec(p, st, nullptr, 0);
            if (GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES) {
                fail = true;
                LogWarn("trash cleanup stuck: " + ToUtf8(p));
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    } else {
        fail = true;
        LogWarn("trash cleanup enum fail: " + ToUtf8(trash) + " err=" +
                std::to_string(GetLastError()));
    }
    if (!fail && !preserved) {
        SetFileAttributesW(ExtPath(trash).c_str(), FILE_ATTRIBUTE_NORMAL);
        RemoveDirectoryW(ExtPath(trash).c_str());
        if (IsDir(trash)) {
            fail = true;
            LogWarn("trash cleanup rmdir fail: " + ToUtf8(trash) + " err=" +
                    std::to_string(GetLastError()));
        }
    }
    if (!fail && !preserved) {
        LogInfo("trash cleanup done: " + ToUtf8(trash));
    } else if (fail) {
        LogWarn("trash cleanup incomplete; safe entries will retry on next "
                "program start (no whole-container boot deletion)");
    }
}

}  // namespace

int ExecuteOldCleanupJob(const std::wstring& jobPath, std::string& detail) {
    if (ReadTrashCleanupHost().isPe) { detail = "boot cleanup is not available in PE"; return 4; }
    OpLockGuard lock;
    if (!lock.ok()) { detail = "operation busy; cleanup kept for next boot"; return 1; }
    std::string conf, version, target, guardText, volumeText, fileText, logDir;
    if (!ReadStagedTextFile(jobPath, conf, detail) ||
        !ReadUniqueStagedValue(conf, "job_version", version) || version != "1" ||
        !ReadUniqueStagedValue(conf, "target", target) ||
        !ReadUniqueStagedValue(conf, "guard", guardText) ||
        !ReadUniqueStagedValue(conf, "volume_serial", volumeText) ||
        !ReadUniqueStagedValue(conf, "file_id", fileText) ||
        !ReadUniqueStagedValue(conf, "log_dir", logDir)) {
        detail = "invalid cleanup job; no deletion"; return 4;
    }
    auto number = [](const std::string& text, std::uint64_t& value) {
        value = 0;
        if (text.empty()) return false;
        for (unsigned char c : text) {
            if (c < '0' || c > '9' || value > (UINT64_MAX - (c - '0')) / 10) return false;
            value = value * 10 + c - '0';
        }
        return true;
    };
    std::uint64_t volume = 0, file = 0;
    const std::wstring dir = U2W(target);
    if (!number(volumeText, volume) || volume > UINT32_MAX || !number(fileText, file) ||
        !OldCleanupIdentityMatches(dir, static_cast<std::uint32_t>(volume), file,
            static_cast<std::uint32_t>(volume), file, false)) {
        detail = "invalid cleanup target identity; no deletion"; return 4;
    }
    if (!OldCleanupJobPathMatches(jobPath, static_cast<std::uint32_t>(volume), file)) {
        detail = "cleanup job filename does not bind this generation; no deletion"; return 4;
    }
    const std::wstring id = OldCleanupJobId(static_cast<std::uint32_t>(volume), file);
    const std::wstring task = L"ZJSeedRecoverOldCleanup-" + id;
    const std::wstring guard = dir + L"\\.zj-cleanup-" + id;
    const std::wstring root = dir.substr(0, 3);
    LogInit(U2W(logDir));
    const auto retire = [&] {
        std::string out;
        RunProcess(SysToolPath(L"schtasks.exe"), L"/delete /tn \"" + task + L"\" /f", out);
    };
    const auto record = [&](const std::string& text) {
        std::string error;
        WriteStagedTextFile(jobPath + L".result", text + "\n", error);
        LogInfo("old cleanup job: " + text);
    };
    const DWORD attr = GetFileAttributesW(ExtPath(dir).c_str());
    const DWORD attrError = GetLastError();
    if (attr == INVALID_FILE_ATTRIBUTES && MissingPathError(attrError)) {
        detail = "already removed"; record(detail); retire(); return 0;
    }
    ExistingPathIdentity current;
    if (!ReadExistingPathIdentity(dir, current, detail)) {
        detail = "target unreadable; not deleted"; record(detail); return 4;
    }
    if (!OldCleanupIdentityMatches(dir, static_cast<std::uint32_t>(volume), file,
            current.volumeSerial, current.fileId,
            attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_REPARSE_POINT))) {
        detail = "target generation changed; not deleted";
        record(detail); retire(); return 4;
    }
    std::string marker;
    const DWORD guardAttr = GetFileAttributesW(guard.c_str());
    if (U2W(guardText) != guard || guardAttr == INVALID_FILE_ATTRIBUTES ||
        (guardAttr & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) ||
        !ReadStagedTextFile(guard, marker, detail) || marker != "explicit-delete-this-generation\n") {
        detail = "cleanup approval guard absent/changed; not deleted";
        record(detail); retire(); return 4;
    }
    WriteSmallText(root + L".zj-old-cleanup-state", "running\n");
    EnablePriv(L"SeTakeOwnershipPrivilege"); EnablePriv(L"SeBackupPrivilege");
    EnablePriv(L"SeRestorePrivilege");
    DelStat stat;
    HANDLE rootPin = CreateFileW(ExtPath(dir).c_str(), FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    BY_HANDLE_FILE_INFORMATION rootInfo{};
    if (rootPin == INVALID_HANDLE_VALUE || !GetFileInformationByHandle(rootPin, &rootInfo) ||
        !OldCleanupIdentityMatches(dir, static_cast<std::uint32_t>(volume), file,
            rootInfo.dwVolumeSerialNumber,
            (static_cast<std::uint64_t>(rootInfo.nFileIndexHigh) << 32) | rootInfo.nFileIndexLow,
            (rootInfo.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0)) {
        if (rootPin != INVALID_HANDLE_VALUE) CloseHandle(rootPin);
        detail = "cleanup directory pin failed; no deletion"; record(detail); return 4;
    }
    DeleteRec(dir, stat, nullptr, 0);
    CloseHandle(rootPin);
    // Recheck generation before removing the approval guard and root.
    if (ReadExistingPathIdentity(dir, current, detail)) {
        if (current.fileId != file || current.volumeSerial != volume) {
            detail = "target generation changed during cleanup; not touched again";
            record(detail); retire(); return 4;
        }
        FinishEmptyOldRoot(dir);
    } else if (IsDir(dir)) {
        detail = "target unreadable after cleanup; root state not changed";
        record(detail); return 1;
    }
    if (IsDir(dir)) {
        WriteSmallText(root + L".zj-old-cleanup-state", "run-failed\n");
        detail = "executed but incomplete: deleted=" + std::to_string(stat.ok) +
            " failures=" + std::to_string(stat.fail);
        record(detail); return 1;
    }
    detail = "deleted requested generation"; record(detail); retire();
    for (const wchar_t* name : {L".zj-old-cleanup-state", L".zj-old-cleanup-task",
         L".zj-old-del-request"}) DeleteFileW((root + name).c_str());
    return 0;
}

void CleanupTrashContainers() {
    const TrashCleanupHost host = ReadTrashCleanupHost();
    std::vector<wchar_t> drives;
    wchar_t buf[512] = {0};
    if (!GetLogicalDriveStringsW(511, buf)) return;
    for (wchar_t* p = buf; *p; p += std::wcslen(p) + 1) {
        if (GetDriveTypeW(p) != DRIVE_FIXED) continue;
        drives.push_back(p[0]);
    }
    if (!RetireLegacyTrashCleanup(drives, host.isPe))
        return;
    for (wchar_t drive : drives) {
        if (CanAutoCleanTrash(host.isPe, drive, host.runningDrive))
            CleanupTrashOnDrive(drive);
    }
}

void CleanupTrashContainersAsync() {
    std::thread([] { CleanupTrashContainers(); }).detach();
}

void DeleteSwapLeftoverAsync(const SwapLeftInfo& i) {
    // 2026-10-30：同一盘只允许一个删除线程（否则每次开机/重复点击都会叠一个，
    // 互相抢文件句柄 + 重复 takeown，越删越慢）。先占位再起线程；线程结束时
    // DeleteSwapLeftover 里的 BusyUnmark 会释放。
    {
        std::lock_guard<std::mutex> lk(g_busyMx);
        if (g_busy.count(i.drive)) {
            LogInfo("swap leftover delete: already running for this drive, skip");
            return;
        }
        g_busy.insert(i.drive);
    }
    std::thread([i] { DeleteSwapLeftover(i); }).detach();
}

bool ScheduleSwapLeftoverCleanupAtBoot(const SwapLeftInfo& i,
                                       std::string& detail) {
    detail.clear();
    if (!i.drive || i.isNew) {
        detail = "not an old-system residue";
        return false;
    }
    const std::wstring dir = RootPath(i.drive) + L"~old";
    if (!IsDir(dir)) {
        detail = "~old is already absent";
        return true;
    }
    const bool ok = ScheduleBootCleanup(dir);
    detail = ok ? "SYSTEM cleanup task scheduled"
                : "SYSTEM cleanup task could not be scheduled";
    return ok;
}

void WaitSwapCleanup(wchar_t drive) {
    std::unique_lock<std::mutex> lk(g_busyMx);
    g_busyCv.wait(lk, [drive] { return g_busy.count(drive) == 0; });
}

// ⚠️ `UndoSwapLeftover` 已移除（PIT-139）：它曾是「返回旧系统」的 Windows 侧
// 实现 —— 根下同名一律 conflict 却把返回值写成 `conflict==0 && failed==0`，
// 于是「一有同名就报失败、其实一个字节都没搬」；且在 Windows 里改名正在运行的
// 系统树本就不可回滚。取代者见 ops::StageReturnOld + bootfiles/zjswap-undo.sh。

}  // namespace seedrecover
