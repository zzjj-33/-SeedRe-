// BCD 操作实现。
#include "bcd.h"

#include <windows.h>
#include <objbase.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <vector>
#include <sstream>

#include "../common/i18n.h"   // U2W（全项目唯一实现）
#include "../common/logger.h"
#include "../common/process.h"
#include "../common/relocate.h"
#include "bcd_parse.h"

namespace seedrecover {
namespace {
int RunBcdTool(const std::wstring& exe, const std::wstring& args, std::string& out);

bool ContainsGuid(const std::string& out, const std::wstring& guid) {
    // GUID 转窄串（纯 ASCII，直接截断即可）
    std::string narrow;
    narrow.reserve(guid.size());
    for (wchar_t c : guid)
        narrow.push_back(static_cast<char>(c));
    std::string a = out, b = narrow;
    std::transform(a.begin(), a.end(), a.begin(),
                   [](unsigned char c) { return std::tolower(c); });
    std::transform(b.begin(), b.end(), b.begin(),
                   [](unsigned char c) { return std::tolower(c); });
    return a.find(b) != std::string::npos;
}

}  // namespace

bool BcdEntryExists(const std::wstring& guid) {
    std::string out;
    bool present = false;
    return BcdQueryEntry(guid, present, out) && present;
}

bool BcdQueryEntry(const std::wstring& guid, bool& present, std::string& out) {
    present = false;
    if (RunBcdTool(SysToolPath(L"bcdedit.exe"), L"/enum " + guid + L" /v", out) != 0)
        return false;
    for (const auto& entry : BcdListEntries(out))
        if (SameGuidAscii(entry.id, guid)) { present = true; break; }
    return true;
}

int BcdGetBootmgrTimeout(std::string& log) {
    std::string out;
    RunProcess(SysToolPath(L"bcdedit.exe"), L"/enum {bootmgr}", out);
    int v = ParseBootmgrTimeout(out);
    if (v < 0)
        log += out;  // 解析不到 → 把原文留进日志，便于排查本地化/输出差异
    return v;
}

int BcdGetStoreBootmgrTimeout(const std::wstring& storePath, std::string& log) {
    if (storePath.empty()) return -1;
    std::string out;
    const int rc = RunBcdTool(
        SysToolPath(L"bcdedit.exe"),
        L"/store \"" + storePath + L"\" /enum {bootmgr}", out);
    if (rc != 0) {
        log += "bcdedit store timeout enum rc=" + std::to_string(rc) + ": " + out +
               "\n";
        return -1;
    }
    const int v = ParseBootmgrTimeout(out);
    if (v < 0) log += out;
    return v;
}

bool BcdSetBootmgrTimeout(int seconds, std::string& log) {
    // 写后读回校验（用户 2026-10-27 需求）：装了金山毒霸/360 一类底层拦截的机器上，
    // bcdedit 可能返回 0 却没真正落盘 → 常驻菜单 timeout 仍是 0 → 开机按什么都不停。
    // 失败重试一次（首次写入常触发安全软件首次询问/拦截），仍不符才判失败。
    for (int attempt = 1; attempt <= 2; ++attempt) {
        std::string out;
        int rc = RunProcess(SysToolPath(L"bcdedit.exe"),
                            L"/set {bootmgr} timeout " + std::to_wstring(seconds),
                            out);
        log += "bcdedit timeout set rc=" + std::to_string(rc) + " (attempt " +
               std::to_string(attempt) + "): " + out;
        if (rc != 0) continue;
        std::string rlog;
        int back = BcdGetBootmgrTimeout(rlog);
        log += "timeout readback=" + std::to_string(back) + "\n";
        if (back == seconds) return true;
        log += "timeout verify FAILED (wanted " + std::to_string(seconds) +
               ", got " + std::to_string(back) + ")\n";
    }
    return false;
}

bool BcdCreateBootsector(const std::wstring& guid, const std::wstring& desc,
                         wchar_t driveLetter, std::string& log) {
    std::string out;
    // 条目**已存在也不能跳过**：它可能是换机/换盘符/旧布局（救援文件曾放数据盘
    // D:）遗留下来的，device 还指着旧分区。若直接 return，就会出现"救援文件在
    // C:、BCD 条目 device=partition=D:"的错配 → bootmgr 去 D: 找 \grldr.mbr 找不到
    // → 报 0xc000000F（所需设备无法访问）。因此每次都必须把 device/path 刷成本次
    // 部署盘（幂等 = 自愈）。
    if (!BcdEntryExists(guid)) {
        // 关键：/application bootsector + path \grldr.mbr（PIT-001/002）。
        int rc = RunProcess(
            SysToolPath(L"bcdedit.exe"),
            L"/create " + guid + L" /d \"" + desc + L"\" /application bootsector",
            out);
        log += out;
        if (rc != 0)
            return false;
    } else {
        log += "entry exists, refresh device/path\n";
    }
    std::wstring dev = L"/set ";
    dev += guid;
    dev += L" device partition=";
    dev += driveLetter;
    dev += L":";
    int rc = RunProcess(SysToolPath(L"bcdedit.exe"), dev, out);
    log += out;
    if (rc != 0)
        return false;
    std::wstring path = L"/set " + guid + L" path \\grldr.mbr";
    rc = RunProcess(SysToolPath(L"bcdedit.exe"), path, out);
    log += out;
    if (rc != 0)
        return false;
    // 顺带刷新描述（旧条目可能残留旧版本文案）
    std::wstring descCmd = L"/set " + guid + L" description \"" + desc + L"\"";
    rc = RunProcess(SysToolPath(L"bcdedit.exe"), descCmd, out);
    log += out;
    if (rc != 0)
        return false;
    // displayorder：先摘（曾存在会报"找不到元素"，忽略），再 addlast 挂到末尾，
    // 避免重复调用 /addlast 在部分系统上对"已在列表中"的条目返回错误。
    RunBcdTool(SysToolPath(L"bcdedit.exe"),
               L"/displayorder " + guid + L" /remove", out);
    std::wstring order = L"/displayorder " + guid + L" /addlast";
    rc = RunBcdTool(SysToolPath(L"bcdedit.exe"), order, out);
    log += out;
    if (rc != 0) return false;
    // 产物复核：本轮全部命令都返回 0 也可能被安全软件"假放行"（用户 2026-10-27 需求）。
    if (!BcdEntryExists(guid)) {
        log += "entry verify FAILED: bcdedit /enum does not echo this guid\n";
        return false;
    }
    // PIT-250：不仅"条目在"，还要回读 description/device/path 三个**值** ——
    // 安全软件可以把 /set 假放行成 0 却让值保持旧内容（这正是升级后仍显示旧
    // 品牌名 "SeedRecover Recover Ev.." 的机理之一）。desc 只允许 ASCII
    // （check-brand 钉住 kMenuBcdDesc），所以可直接在输出里找子串。
    {
        std::string chk;
        RunProcess(SysToolPath(L"bcdedit.exe"), L"/enum " + guid, chk);
        auto hasCi = [&chk](const std::string& needle) {
            std::string low = chk;
            for (auto& c : low) c = (char)tolower((unsigned char)c);
            std::string n = needle;
            for (auto& c : n) c = (char)tolower((unsigned char)c);
            return low.find(n) != std::string::npos;
        };
        const std::string nd(desc.begin(), desc.end());
        const std::string wantDev =
            "partition=" + std::string(1, (char)driveLetter) + ":";
        if (nd.empty() || !hasCi(nd) || !hasCi(wantDev) ||
            !hasCi("grldr.mbr")) {
            log += "entry value verify FAILED (desc/device/path not echoed)\n";
            log += chk;
            return false;
        }
        log += "entry value verify ok\n";
    }
    log += "entry verify ok\n";
    return true;
}

std::string BcdGetBootsequence(std::string& log) {
    std::string out;
    RunProcess(SysToolPath(L"bcdedit.exe"), L"/enum {bootmgr}", out);
    std::string v = ParseBootsequence(out);
    if (v.empty())
        log += "bootsequence readback: none\n";
    else
        log += "bootsequence readback: " + v + "\n";
    return v;
}

bool BcdReadBootsequenceValues(std::wstring& values, std::string& log) {
    values.clear(); std::string output;
    if (RunBcdTool(SysToolPath(L"bcdedit.exe"), L"/enum {bootmgr}", output) != 0)
        return false;
    if (!ContainsGuid(output, L"{bootmgr}") &&
        !ContainsGuid(output, L"{9dea862c-5cdd-4e70-acc1-f32b344d4795}")) return false;
    bool collecting = false;
    for (size_t p = 0; p < output.size();) {
        size_t e = output.find('\n', p);
        if (e == std::string::npos) e = output.size();
        std::string line = output.substr(p, e - p); p = e + 1;
        const size_t key = line.find("bootsequence");
        if (key != std::string::npos) { collecting = true; line.erase(0, key + 12); }
        else if (!collecting) continue;
        const size_t first = line.find_first_not_of(" \t\r");
        if (first == std::string::npos) continue;
        line.erase(0, first);
        if (line.front() != '{') break;
        while (!line.empty()) {
            if (line.front() != '{') return false;
            const size_t last = line.find('}');
            if (last == std::string::npos) return false;
            const std::string id = line.substr(0, last + 1);
            for (char c : id)
                if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '{' || c == '}'))
                    return false;
            if (!values.empty()) values += L" ";
            values += U2W(id);
            line.erase(0, last + 1);
            const auto next = line.find_first_not_of(" \t\r");
            if (next == std::string::npos) break;
            line.erase(0, next);
        }
    }
    log += "bootsequence snapshot read\n";
    return true;
}

bool BcdRestoreBootsequenceValues(const std::wstring& previous,
                                  const std::wstring& armed, std::string& log) {
    std::wstring current;
    if (!BcdReadBootsequenceValues(current, log)) return false;
    if (_wcsicmp(current.c_str(), previous.c_str()) == 0) return true;
    if (_wcsicmp(current.c_str(), armed.c_str()) != 0) {
        log += "bootsequence changed by another writer; not overwritten\n"; return false;
    }
    std::string output;
    const auto args = previous.empty() ? L"/deletevalue {bootmgr} bootsequence"
        : L"/bootsequence " + previous;
    if (RunBcdTool(SysToolPath(L"bcdedit.exe"), args, output) != 0) return false;
    return BcdReadBootsequenceValues(current, log) &&
        _wcsicmp(current.c_str(), previous.c_str()) == 0;
}

bool BcdSetBootsequence(const std::wstring& guid, std::string& log) {
    // 写后读回校验（用户 2026-10-27 需求）：见 BcdSetBootmgrTimeout 的注释。
    // 这是"重启后能不能进救援层"的唯一开关 —— 被安全软件静默拦掉就一定会
    // 重启进原系统，D: 还白写了契约。故必须读回确认，失败重试一次。
    for (int attempt = 1; attempt <= 2; ++attempt) {
        std::string out;
        int rc = RunProcess(SysToolPath(L"bcdedit.exe"),
                            L"/bootsequence " + guid, out);
        log += "bcdedit /bootsequence rc=" + std::to_string(rc) +
               " (attempt " + std::to_string(attempt) + "): " + out;
        if (rc != 0) continue;
        std::string rlog;
        std::string back = BcdGetBootsequence(rlog);
        log += rlog;
        if (SameGuidAscii(back, guid)) return true;
        log += "bootsequence verify FAILED (wanted " +
               std::string(guid.begin(), guid.end()) + ", got " +
               (back.empty() ? std::string("<none>") : back) + ")\n";
    }
    return false;
}

bool BcdExport(const std::wstring& backupPath) {
    static volatile LONG sequence = 0;
    const auto path = backupPath + L"-" + std::to_wstring(GetCurrentProcessId()) +
        L"-" + std::to_wstring(GetTickCount64()) + L"-" +
        std::to_wstring(InterlockedIncrement(&sequence)) + L".bak";
    if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) {
        LogWarn("bcd-export: target already exists " + W2U(path));
        return false;
    }
    std::string out;
    const int rc = RunBcdTool(SysToolPath(L"bcdedit.exe"),
                              L"/export \"" + path + L"\"", out);
    if (rc != 0) {
        LogWarn("bcd-export: bcdedit rc=" + std::to_string(rc) + " out=" +
                out);
        return false;
    }
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
        OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    BY_HANDLE_FILE_INFORMATION info{}; LARGE_INTEGER size{};
    const bool infoOk = h != INVALID_HANDLE_VALUE &&
        GetFileInformationByHandle(h, &info);
    const DWORD attrs = infoOk ? info.dwFileAttributes : 0;
    const DWORD openErr = h == INVALID_HANDLE_VALUE ? GetLastError() : 0;
    const bool ok = infoOk &&
        !(attrs & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) &&
        GetFileSizeEx(h, &size) && size.QuadPart > 0;
    if (!ok) {
        LogWarn("bcd-export: validation failed path=" + W2U(path) +
                " openErr=" + std::to_string(openErr) +
                " attrs=" + std::to_string(attrs) +
                " size=" + std::to_string(size.QuadPart));
    }
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    if (ok) LogInfo("bcd-export: ok bytes=" + std::to_string(size.QuadPart));
    return ok;
}

bool BcdBackupStore(const std::wstring& store, const std::wstring& directory, std::string& log) {
    // The live BCD file can be ACL-protected (SYSTEM/TrustedInstaller) or
    // protected by an OEM boot manager. SeBackupPrivilege + BACKUP_SEMANTICS
    // lets an elevated process read it without changing its ACL; if a filter
    // still blocks the raw read, the caller falls back to bcdedit /export.
    static int backupPriv = 0;  // 0 unknown, 1 enabled, -1 unavailable
    if (backupPriv == 0) {
        HANDLE tok = nullptr;
        if (!OpenProcessToken(GetCurrentProcess(),
                              TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &tok)) {
            log += "SeBackupPrivilege open token failed err=" +
                   std::to_string(GetLastError()) + "\n";
            backupPriv = -1;
        } else {
            LUID luid{};
            TOKEN_PRIVILEGES tp{};
            tp.PrivilegeCount = 1;
            tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
            if (!LookupPrivilegeValueW(nullptr, SE_BACKUP_NAME, &luid)) {
                log += "SeBackupPrivilege lookup failed err=" +
                       std::to_string(GetLastError()) + "\n";
                backupPriv = -1;
            } else {
                tp.Privileges[0].Luid = luid;
                SetLastError(ERROR_SUCCESS);
                const BOOL ok = AdjustTokenPrivileges(tok, FALSE, &tp, sizeof(tp),
                                                      nullptr, nullptr);
                const DWORD err = GetLastError();
                if (!ok || err == ERROR_NOT_ALL_ASSIGNED) {
                    log += "SeBackupPrivilege enable failed err=" +
                           std::to_string(err) + "\n";
                    backupPriv = -1;
                } else {
                    backupPriv = 1;
                }
            }
            CloseHandle(tok);
        }
    }
    auto read = [&](const std::wstring& path, std::vector<BYTE>& bytes, bool& missing) {
        missing = false;
        HANDLE h = CreateFileW(path.c_str(), GENERIC_READ,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
        if (h == INVALID_HANDLE_VALUE) {
            const DWORD error = GetLastError();
            missing = error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND;
            if (!missing) {
                log += "actual BCD store open failed: " + W2U(path) +
                       " (err=" + std::to_string(error) + ")\n";
            }
            return missing;
        }
        BY_HANDLE_FILE_INFORMATION info{}; LARGE_INTEGER n{}; DWORD got = 0;
        if (!GetFileInformationByHandle(h, &info)) {
            const DWORD error = GetLastError();
            log += "actual BCD store info failed: " + W2U(path) +
                   " (err=" + std::to_string(error) + ")\n";
            CloseHandle(h);
            return false;
        }
        if (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) {
            log += "actual BCD store is not a plain file: " + W2U(path) +
                   " (attrs=" + std::to_string(info.dwFileAttributes) + ")\n";
            CloseHandle(h);
            return false;
        }
        if (!GetFileSizeEx(h, &n)) {
            const DWORD error = GetLastError();
            log += "actual BCD store size failed: " + W2U(path) +
                   " (err=" + std::to_string(error) + ")\n";
            CloseHandle(h);
            return false;
        }
        if (n.QuadPart <= 0 || n.QuadPart > (64 << 20)) {
            log += "actual BCD store size out of range: " + W2U(path) +
                   " (size=" + std::to_string(n.QuadPart) + ")\n";
            CloseHandle(h);
            return false;
        }
        bytes.resize(static_cast<size_t>(n.QuadPart));
        const bool ok = ReadFile(h, bytes.data(), static_cast<DWORD>(bytes.size()),
                                 &got, nullptr) && got == bytes.size();
        if (!ok) {
            log += "actual BCD store read failed: " + W2U(path) +
                   " (err=" + std::to_string(GetLastError()) + ", got=" +
                   std::to_string(got) + "/" + std::to_string(bytes.size()) + ")\n";
        }
        CloseHandle(h); return ok;
    };
    std::vector<BYTE> original; bool missing = false;
    if (!read(store, original, missing)) { log += "actual BCD store backup read failed: " + W2U(store) + "\n"; return false; }
    if (missing) { log += "no previous BCD store: " + W2U(store) + "\n"; return true; }
    CreateDirectoryW(directory.c_str(), nullptr);
    static volatile LONG sequence = 0;
    const auto path = directory + L"\\BCD-store-" + std::to_wstring(GetCurrentProcessId()) +
        L"-" + std::to_wstring(GetTickCount64()) + L"-" +
        std::to_wstring(InterlockedIncrement(&sequence)) + L".bak";
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
        FILE_ATTRIBUTE_NORMAL, nullptr);
    DWORD wrote = 0;
    bool ok = h != INVALID_HANDLE_VALUE &&
        (original.empty() || (WriteFile(h, original.data(), static_cast<DWORD>(original.size()), &wrote, nullptr) && wrote == original.size())) &&
        FlushFileBuffers(h);
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    std::vector<BYTE> back, current;
    ok = ok && read(path, back, missing) && !missing && back == original &&
         read(store, current, missing) && !missing && current == original;
    log += (ok ? "actual BCD store backed up: " : "actual BCD store backup FAILED: ") +
        W2U(store) + " -> " + W2U(path) + "\n";
    return ok;
}

bool BcdRestoreLatestStoreBackup(const std::wstring& store, std::string& log) {
    const std::wstring dir = LogBaseDir() + L"\\logs";
    std::wstring best;
    FILETIME bestTime{};
    for (const wchar_t* pat : {L"\\BCD-store-*.bak",
                               L"\\BCD-live-rollback-*.bak"}) {
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW((dir + pat).c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE)
            continue;
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
                continue;
            if (best.empty() ||
                CompareFileTime(&fd.ftLastWriteTime, &bestTime) > 0) {
                best = dir + L"\\" + fd.cFileName;
                bestTime = fd.ftLastWriteTime;
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    if (best.empty()) {
        log += "no BCD store backup available\n";
        return false;
    }
    SetFileAttributesW(store.c_str(), FILE_ATTRIBUTE_NORMAL);
    if (!CopyFileW(best.c_str(), store.c_str(), FALSE)) {
        log += "restore BCD store FAILED: " + W2U(best) + " -> " +
               W2U(store) + " err=" + std::to_string(GetLastError()) + "\n";
        return false;
    }
    log += "restored BCD store from " + W2U(best) + "\n";
    return true;
}

bool BcdBackupStoreOrExport(const std::wstring& store,
                            const std::wstring& directory, std::string& log) {
    if (BcdBackupStore(store, directory, log)) return true;
    // On a running UEFI Windows the ESP BCD is the live BCD hive: the OS can
    // keep it open, so a byte-for-byte CreateFile copy may fail with sharing
    // or access denied while bcdedit (which owns the hive) still exports it.
    // Every BCD mutation in the cold-backup path uses bcdedit, so the live
    // export is the authoritative rollback backup. Keep the raw copy as the
    // preferred layer; fall back to the live export only when it is blocked.
    log += "raw BCD store copy unavailable; exporting live store as rollback backup\n";
    if (!BcdExport(directory + L"\\BCD-live-rollback")) {
        log += "live BCD export FAILED; refusing to arm\n";
        return false;
    }
    log += "live BCD export OK (rollback backup)\n";
    return true;
}

// ── 安全模式：一次性开关 + 自动退出（2026-11-06）────────────────────────
// 背景：旧实现只写 `safeboot minimal`，没有反向动作 —— 用户只要不再打开本
// 程序（或忘了再点一次「日志」），就会**永远停在安全模式**。现在改成：
//   设置前先建一个「登录即清 safeboot」的计划任务（SYSTEM + 最高权限，避免
//   UAC 过滤导致 bcdedit 无权），任务跑完自删任务与脚本；武装失败则拒绝设置。
namespace {

const wchar_t* kSafeBootExitTask = L"zj-safeboot-exit";

// 单元测试注入点（默认 nullptr = 走真实进程）。
BcdToolRunner g_bcdToolRunner = nullptr;
BcdEntryProbe g_bcdEntryProbe = nullptr;
thread_local BootVariableJournal* g_bootmgrJournal = nullptr;
thread_local std::wstring g_originalBcdArgs;
thread_local std::string* g_originalBcdOutput = nullptr;

int RunBcdRaw(const std::wstring& exe, const std::wstring& args, std::string& out) {
    if (g_bcdEntryProbe && !g_bcdToolRunner) {
        out = "incomplete BCD test fixture: process runner missing";
        return 1;  // never fall through to host journal reads/writes
    }
    return g_bcdToolRunner ? g_bcdToolRunner(exe, args, out) : RunProcess(exe, args, out);
}
std::wstring StorePrefix(const std::wstring& store) {
    return store.empty() ? L"" : L"/store \"" + store + L"\" ";
}
bool ReadBootmgrVariable(const std::wstring& name, bool& exists, BootVariableJournal::Bytes& bytes) {
    const auto split = name.find(L'\n');
    if (split == std::wstring::npos) return false;
    std::string text, value;
    if (RunBcdRaw(SysToolPath(L"bcdedit.exe"), StorePrefix(name.substr(0, split)) +
        L"/enum {bootmgr} /v", text) != 0 ||
        !BcdBootmgrField(text, W2U(name.substr(split + 1)), exists, value)) return false;
    bytes.assign(value.begin(), value.end()); return true;
}
bool WriteBootmgrVariable(const std::wstring& name, bool exists, const BootVariableJournal::Bytes& bytes) {
    const auto split = name.find(L'\n');
    if (split == std::wstring::npos) return false;
    std::wstring args = g_originalBcdArgs;
    if (args.empty()) args = StorePrefix(name.substr(0, split)) +
        (exists ? L"/set {bootmgr} " : L"/deletevalue {bootmgr} ") + name.substr(split + 1) +
        (exists ? L" " + U2W(std::string(bytes.begin(), bytes.end())) : L"");
    std::string out;
    const int rc = RunBcdRaw(SysToolPath(L"bcdedit.exe"), args, out);
    if (g_originalBcdOutput) *g_originalBcdOutput = out;
    return rc == 0;
}

int RunBcdTool(const std::wstring& exe, const std::wstring& args,
               std::string& out) {
    if (!g_bootmgrJournal) return RunBcdRaw(exe, args, out);
    std::wstring store, cmd = args;
    if (cmd.rfind(L"/store \"", 0) == 0) {
        const size_t end = cmd.find(L'"', 8);
        if (end == std::wstring::npos) return 1;
        store = cmd.substr(8, end - 8); cmd = cmd.substr(end + 1);
        while (!cmd.empty() && cmd[0] == L' ') cmd.erase(0, 1);
    }
    std::wstring field, wanted;
    bool exists = true;
    const std::wstring set = L"/set {bootmgr} ", del = L"/deletevalue {bootmgr} ";
    if (cmd.rfind(L"/default ", 0) == 0) { field = L"default"; wanted = cmd.substr(9); }
    else if (cmd.rfind(set, 0) == 0) {
        const auto rest = cmd.substr(set.size()); const auto space = rest.find(L' ');
        field = rest.substr(0, space); wanted = space == std::wstring::npos ? L"" : rest.substr(space + 1);
    } else if (cmd.rfind(del, 0) == 0) { field = cmd.substr(del.size()); exists = false; }
    else if (cmd.rfind(L"/displayorder ", 0) == 0) {
        field = L"displayorder";
        std::wistringstream words(cmd.substr(14)); std::wstring id, op;
        words >> id >> op;
        for (auto& c : id) c = static_cast<wchar_t>(towlower(c));
        bool priorExists = false; BootVariableJournal::Bytes prior;
        if (!ReadBootmgrVariable(store + L"\n" + field, priorExists, prior)) return 1;
        std::wistringstream old(U2W(std::string(prior.begin(), prior.end())));
        std::wstring item; std::vector<std::wstring> order;
        while (old >> item) if (item != id) order.push_back(item);
        if (op == L"/addfirst") order.insert(order.begin(), id);
        else if (op == L"/addlast") order.push_back(id);
        else if (op != L"/remove") return RunBcdRaw(exe, args, out);
        for (const auto& v : order) wanted += (wanted.empty() ? L"" : L" ") + v;
        exists = !wanted.empty();
    }
    if (field != L"default" && field != L"displayorder" && field != L"timeout" && field != L"displaybootmenu")
        return RunBcdRaw(exe, args, out);
    for (auto& c : wanted) c = static_cast<wchar_t>(towlower(c));
    const auto value = W2U(wanted);
    g_originalBcdArgs = args; g_originalBcdOutput = &out;
    const bool ok = g_bootmgrJournal->Set(store + L"\n" + field, exists,
        BootVariableJournal::Bytes(value.begin(), value.end()));
    g_originalBcdArgs.clear(); g_originalBcdOutput = nullptr;
    if (!ok) out += "\nbootmgr write/snapshot/readback failed\n";
    return ok ? 0 : 1;
}

std::wstring SafeBootExitScript() {
    wchar_t dir[MAX_PATH] = L"";
    ::GetSystemDirectoryW(dir, MAX_PATH);
    return std::wstring(dir) + L"\\" + kSafeBootExitTask + L".cmd";
}

bool WriteAsciiFile(const std::wstring& path, const char* text) {
    HANDLE h = ::CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr,
                             CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    const DWORD n = static_cast<DWORD>(::strlen(text));
    DWORD wrote = 0;
    const bool ok = ::WriteFile(h, text, n, &wrote, nullptr) && wrote == n;
    ::CloseHandle(h);
    return ok;
}

}  // namespace

void BcdSetToolRunnerForTest(BcdToolRunner fn) {
    g_bcdToolRunner = fn;
    if (!fn) g_bcdEntryProbe = nullptr;
}
void BcdSetEntryProbeForTest(BcdEntryProbe fn) { g_bcdEntryProbe = fn; }

bool BcdRemoveRecoveryBootReferences(std::string& log) {
    log += "remove rescue BCD entries and one-time references\n";
    const auto query = [&](const wchar_t* guid, bool& present, std::string& output) {
        if (!BcdQueryEntry(guid, present, output)) return false;
        if (present) return true;
        // Empty replies remain unknown. A localized no-match reply needs an
        // independently successful full object enumeration, not a language list
        // or displayorder (which omits hidden/orphan entries).
        if (output.empty()) { log += "empty rescue query; payload kept\n"; return false; }
        std::string all;
        std::vector<std::string> ids;
        if (RunBcdTool(SysToolPath(L"bcdedit.exe"), L"/enum all /v", all) != 0 ||
            !BcdEnumeratedObjectIds(all, ids)) {
            log += "full BCD object enumeration inconclusive; payload kept\n"; return false;
        }
        for (const auto& id : ids) if (SameGuidAscii(id, guid)) { present = true; break; }
        return true;
    };
    const auto read = [&](std::vector<std::string>& sequence) {
        sequence.clear(); std::string out, value; bool exists = false;
        if (RunBcdTool(SysToolPath(L"bcdedit.exe"), L"/enum {bootmgr} /v", out) != 0 ||
            !BcdBootmgrField(out, "bootsequence", exists, value)) return false;
        if (!exists) return true;
        std::istringstream tokens(value); std::string id;
        while (tokens >> id) {
            if (id.size() != 38 || id.front() != '{' || id.back() != '}') return false;
            for (size_t i=1; i<37; ++i) {
                if (i==9 || i==14 || i==19 || i==24) { if (id[i]!='-') return false; }
                else if (!std::isxdigit(static_cast<unsigned char>(id[i]))) return false;
            }
            sequence.push_back(id);
        }
        return !sequence.empty();
    };
    const auto without = [](std::vector<std::string> sequence, const wchar_t* guid) {
        sequence.erase(std::remove_if(sequence.begin(), sequence.end(), [&](const std::string& id) {
            return SameGuidAscii(id, guid);
        }), sequence.end());
        return sequence;
    };
    // Snapshot before object deletion: bcdedit /delete itself can trim references.
    std::vector<std::string> original;
    if (!read(original)) { log += "one-time state unknown; not modified\n"; return false; }
    const auto wanted = without(without(original, RecoveryGuid()), TemporaryGuid());
    bool present[2]{}; const wchar_t* const ids[] = {RecoveryGuid(), TemporaryGuid()};
    std::string out;
    for (int i=0; i<2; ++i) if (!query(ids[i], present[i], out)) return false;
    if (!present[0] && !present[1] && original == wanted) return true;
    if (!g_bcdToolRunner && !BcdExport(LogBaseDir() + L"\\logs\\BCD-before-removal")) {
        log += "actual live BCD backup failed; not modified\n"; return false;
    }
    auto expected = original;
    for (int i=0; i<2; ++i) {
        if (!present[i]) continue;
        std::vector<std::string> current;
        if (!read(current) || current != expected) {
            log += "one-time state changed by another writer; not overwritten\n"; return false;
        }
        // Actual readback remains authoritative even after a nonzero exit.
        RunBcdTool(SysToolPath(L"bcdedit.exe"), L"/delete " + std::wstring(ids[i]) + L" /f", out);
        bool remaining = true;
        if (!query(ids[i], remaining, out) || remaining || !read(current)) return false;
        if (current != expected && current != without(expected, ids[i])) {
            log += "unrelated one-time reference changed during deletion; files kept\n"; return false;
        }
        expected = current;
    }
    std::vector<std::string> current;
    if (!read(current) || current != expected) return false;
    if (current != wanted) {
        std::wstring sequence;
        for (const auto& id : wanted) sequence += (sequence.empty() ? L"" : L" ") + U2W(id);
        const auto args = sequence.empty() ? std::wstring(L"/deletevalue {bootmgr} bootsequence")
                                          : L"/bootsequence " + sequence;
        if (RunBcdTool(SysToolPath(L"bcdedit.exe"), args, out) != 0) return false;
    }
    bool ok = read(current) && current == wanted;
    // A later deletion/another writer may recreate an earlier object. Verify
    // the final object set too, not just its one-time reference list.
    for (const auto* guid : ids) {
        bool remaining = true;
        if (!query(guid, remaining, out) || remaining) ok = false;
    }
    log += ok ? "rescue references removed; unrelated one-time order verified\n"
              : "rescue reference removal readback failed; files kept\n";
    return ok;
}

BcdBootmgrTransaction::BcdBootmgrTransaction(std::string& log)
    : log_(log), journal_(ReadBootmgrVariable, WriteBootmgrVariable) {
    active_ = g_bootmgrJournal == nullptr;
    if (active_) g_bootmgrJournal = &journal_;
}
BcdBootmgrTransaction::~BcdBootmgrTransaction() { if (!done_) Rollback(); }
bool BcdBootmgrTransaction::Rollback() {
    if (done_) return true;
    done_ = true;
    if (!active_) return false;
    g_bootmgrJournal = nullptr;
    const bool ok = journal_.Rollback();
    log_ += ok ? "bootmgr fields restored (verified)\n" : "bootmgr field rollback INCOMPLETE; foreign state kept\n";
    return ok;
}
void BcdBootmgrTransaction::Commit() {
    if (active_) g_bootmgrJournal = nullptr;
    done_ = true;
}

SafeBootState BcdGetSafeBootState(std::string& log) {
    std::string out;
    int rc = RunBcdTool(SysToolPath(L"bcdedit.exe"), L"/enum {current}", out);
    log += "bcdedit enum {current} rc=" + std::to_string(rc) + "\n";
    if (rc != 0) {
        log += out;
        return SafeBootState::Unknown;  // 判定不了，调用方按"可能置位"处理
    }
    return ParseSafeBootSet(out) ? SafeBootState::Minimal : SafeBootState::None;
}

bool BcdSetSafeBoot(bool enable, std::string& log) {
    std::string out;
    int rc = RunBcdTool(SysToolPath(L"bcdedit.exe"),
                        enable ? L"/set {current} safeboot minimal"
                               : L"/deletevalue {current} safeboot",
                        out);
    log += std::string("bcdedit safeboot ") + (enable ? "set" : "clear") +
           " rc=" + std::to_string(rc) + ": " + out + "\n";
    // 写后读回：安全软件可能返回 0 却没落盘（与 bootmgr timeout 同一类坑）。
    SafeBootState st = BcdGetSafeBootState(log);
    if (enable) return st == SafeBootState::Minimal;
    // 清除方向幂等：本来就没有 safeboot 时 /deletevalue 返回非 0，不是失败。
    return st == SafeBootState::None;
}

bool BcdArmSafeBootAutoExit(std::string& log) {
    const std::wstring script = SafeBootExitScript();
    static const char kBody[] =
        "@echo off\r\n"
        "bcdedit /deletevalue {current} safeboot > "
        "\"%SystemRoot%\\Temp\\zj-safeboot-exit.log\" 2>&1\r\n"
        "schtasks /delete /tn zj-safeboot-exit /f >> "
        "\"%SystemRoot%\\Temp\\zj-safeboot-exit.log\" 2>&1\r\n"
        "del /f /q \"%~f0\"\r\n";
    if (!WriteAsciiFile(script, kBody)) {
        log += "auto-exit script write FAILED (System32 not writable)\n";
        return false;
    }
    std::string out;
    int rc = RunBcdTool(SysToolPath(L"schtasks.exe"),
                        L"/create /f /tn " + std::wstring(kSafeBootExitTask) +
                            L" /tr \"cmd.exe /c " + script +
                            L"\" /sc onlogon /rl highest /ru SYSTEM",
                        out);
    log += "schtasks create rc=" + std::to_string(rc) + ": " + out + "\n";
    if (rc != 0) return false;
    // 产物复核：任务必须真的进库（同"假放行"坑）。
    std::string qout;
    int qrc = RunBcdTool(SysToolPath(L"schtasks.exe"),
                         L"/query /tn " + std::wstring(kSafeBootExitTask), qout);
    log += "schtasks query rc=" + std::to_string(qrc) + "\n";
    return qrc == 0;
}

bool BcdDisarmSafeBootAutoExit(std::string& log) {
    std::string out;
    int qrc = RunBcdTool(SysToolPath(L"schtasks.exe"),
                         L"/query /tn " + std::wstring(kSafeBootExitTask), out);
    if (qrc != 0) {  // 本来就没有 → 幂等成功
        log += "auto-exit task absent\n";
        ::DeleteFileW(SafeBootExitScript().c_str());
        return true;
    }
    int rc = RunBcdTool(SysToolPath(L"schtasks.exe"),
                        L"/delete /f /tn " + std::wstring(kSafeBootExitTask),
                        out);
    log += "schtasks delete rc=" + std::to_string(rc) + ": " + out + "\n";
    ::DeleteFileW(SafeBootExitScript().c_str());
    return rc == 0;
}

bool BcdSetSafeBootOnce(bool enable, std::string& log) {
    if (!enable) {
        const bool cleared = BcdSetSafeBoot(false, log);
        BcdDisarmSafeBootAutoExit(log);
        return cleared;
    }
    if (!BcdArmSafeBootAutoExit(log)) {
        log += "safe boot REFUSED: auto-exit could not be armed\n";
        return false;  // fail-closed：进得去却出不来，宁可不进
    }
    if (!BcdSetSafeBoot(true, log)) {
        BcdDisarmSafeBootAutoExit(log);  // 没设上就不留任务
        return false;
    }
    return true;
}

// ── 任意 BCD 存储：产物断言 / 死条目清理（PIT-209）────────────────────
namespace {

std::string W2U8(const std::wstring& w) {
    if (w.empty()) return std::string();
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0,
                                nullptr, nullptr);
    if (n <= 0) return std::string();
    std::string s((size_t)n, 0);
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &s[0], n, nullptr,
                        nullptr);
    return s;
}

std::string ToLowerAscii(std::string v) {
    for (auto& c : v)
        c = (char)std::tolower((unsigned char)c);
    return v;
}

bool IsStandardWindowsDescription(const std::string& description) {
    std::string d = ToLowerAscii(description);
    while (!d.empty() && std::isspace((unsigned char)d.front())) d.erase(d.begin());
    while (!d.empty() && std::isspace((unsigned char)d.back())) d.pop_back();
    return d == "windows" || d == "microsoft windows" ||
           d == "windows 7" || d == "windows 8" || d == "windows 8.1" ||
           d == "windows 10" || d == "windows 11";
}

struct DriveItem {
    wchar_t letter = 0;
    std::wstring dev;  // \Device\HarddiskVolumeN
    std::wstring vol;  // \\?\Volume{GUID}\ （卷 GUID 路径）
};

struct VolMap {
    std::vector<DriveItem> items;
    void Build() {
        const DWORD mask = GetLogicalDrives();
        for (wchar_t c = L'A'; c <= L'Z'; ++c) {
            if (!(mask & (1u << (c - L'A')))) continue;
            DriveItem it;
            it.letter = c;
            const std::wstring d(1, c);
            wchar_t dev[1024] = {};
            if (QueryDosDeviceW((d + L":").c_str(), dev, 1024) <= 0) continue;
            it.dev = dev;
            wchar_t vol[1024] = {};
            const std::wstring root = d + L":\\";
            if (GetVolumeNameForVolumeMountPointW(root.c_str(), vol, 1024))
                it.vol = vol;
            items.push_back(it);
        }
    }
};


// 目标分区的三种写法（与 bcd_parse 的 candidates 约定一致）。
std::vector<std::string> VolumeIds(const std::wstring& winDir) {
    std::vector<std::string> ids;
    if (winDir.size() < 2 || winDir[1] != L':') return ids;
    const std::wstring dl(1, (wchar_t)towupper(winDir[0]));
    ids.push_back(W2U8(dl + L":"));
    wchar_t dev[1024] = {};
    if (QueryDosDeviceW((dl + L":").c_str(), dev, 1024) > 0)
        ids.push_back(W2U8(dev));
    wchar_t vol[1024] = {};
    const std::wstring root = dl + L":\\";
    if (GetVolumeNameForVolumeMountPointW(root.c_str(), vol, 1024))
        ids.push_back(W2U8(vol));
    return ids;
}

std::wstring FirstOsDefaultDevice(const std::vector<BcdEntryInfo>& os) {
    for (const auto& e : os)
        if (e.isDefault) return U2W(e.device);
    return os.empty() ? std::wstring() : U2W(os.front().device);
}

BcdEntryState ProbeBcdEntry(const BcdEntryInfo& entry, bool uefi) {
    if (g_bcdEntryProbe)
        return g_bcdToolRunner ? g_bcdEntryProbe(entry, uefi) : BcdEntryState::Unknown;
    if (entry.device.empty() || entry.path.empty()) return BcdEntryState::Invalid;
    if (entry.isLoader && (entry.osdevice.empty() || entry.systemroot.empty()))
        return BcdEntryState::Invalid;
    VolMap map; map.Build();
    for (const auto& item : map.items) {
        const std::wstring root = std::wstring(1, item.letter) + L":";
        const std::vector<std::string> ids = {W2U8(root), W2U8(item.dev), W2U8(item.vol)};
        if (!BcdDeviceMatchesVolume(entry.device, ids)) continue;
        if (entry.isLoader && !BcdEntryTargetsVolume(entry, ids))
            return BcdEntryState::Invalid;
        const auto path = ToLowerAscii(entry.path);
        const auto systemroot = ToLowerAscii(entry.systemroot);
        if (path.empty() || path[0] != '\\' || path.find("..") != std::string::npos)
            return BcdEntryState::Invalid;
        if (entry.isLoader && (systemroot.empty() || systemroot[0] != '\\' ||
            systemroot.find("..") != std::string::npos ||
            path != systemroot + "\\system32\\winload." + (uefi ? "efi" : "exe")))
            return BcdEntryState::Invalid;
        std::vector<std::wstring> files = {root + U2W(entry.path)};
        std::wstring systemHive;
        if (entry.isLoader) {
            files.push_back(root + U2W(entry.systemroot) + L"\\System32\\ntoskrnl.exe");
            systemHive = root + U2W(entry.systemroot) + L"\\System32\\config\\SYSTEM";
            files.push_back(systemHive);
        }
        wchar_t currentWin[1024] = {};
        const UINT currentLength = GetSystemWindowsDirectoryW(currentWin, 1024);
        BOOL wow64 = FALSE;
        IsWow64Process(GetCurrentProcess(), &wow64);
        const std::wstring nativePrefix = currentLength && currentLength < 1024
            ? std::wstring(currentWin) + L"\\System32\\" : std::wstring();
        for (const auto& file : files) {
            std::wstring readPath = file;
            // PIT-193/285: a 32-bit reader must not inspect SysWOW64 instead of
            // the running 64-bit OS. Offline Windows on other volumes is unchanged.
            if (wow64 && !nativePrefix.empty() &&
                _wcsnicmp(file.c_str(), nativePrefix.c_str(), nativePrefix.size()) == 0)
                readPath = std::wstring(currentWin) + L"\\Sysnative\\" + file.substr(nativePrefix.size());
            HANDLE h = CreateFileW(readPath.c_str(), GENERIC_READ,
                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (h == INVALID_HANDLE_VALUE) {
                const DWORD error = GetLastError();
                // A running Windows owns its SYSTEM hive. Do not require an
                // offline-style file handle to preserve that already-running OS.
                if (file == systemHive && (error == ERROR_SHARING_VIOLATION ||
                    error == ERROR_LOCK_VIOLATION || error == ERROR_ACCESS_DENIED)) {
                    const std::wstring entryWin = root + U2W(entry.systemroot);
                    HKEY mini = nullptr, active = nullptr;
                    const LONG pe = RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                        L"SYSTEM\\CurrentControlSet\\Control\\MiniNT", 0, KEY_QUERY_VALUE, &mini);
                    if (mini) RegCloseKey(mini);
                    const bool current = currentLength && currentLength < 1024 &&
                        _wcsicmp(currentWin, entryWin.c_str()) == 0 &&
                        (pe == ERROR_FILE_NOT_FOUND || pe == ERROR_PATH_NOT_FOUND);
                    if (current && RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SYSTEM", 0,
                                               KEY_QUERY_VALUE, &active) == ERROR_SUCCESS) {
                        RegCloseKey(active);
                        continue;
                    }
                }
                return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND
                    ? BcdEntryState::Invalid : BcdEntryState::Unknown;
            }
            CloseHandle(h);
        }
        return BcdEntryState::Usable;
    }
    // An unavailable mapping may be an offline/locked volume, not a dead OS.
    return BcdEntryState::Unknown;
}

BcdEntryState DefaultEntryState(const std::string& text, bool uefi) {
    bool exists = false; std::string id;
    if (!BcdBootmgrField(text, "default", exists, id)) return BcdEntryState::Unknown;
    if (!exists || id.empty()) return BcdEntryState::Invalid;
    for (const auto& entry : BcdListEntries(text))
        if (ToLowerAscii(entry.id) == id) return ProbeBcdEntry(entry, uefi);
    return BcdEntryState::Invalid;  // dangling reference, not a usable default
}

}  // namespace

bool BcdEnumStore(const std::wstring& storePath, std::string& out,
                  std::string& log) {
    if (storePath.empty()) { log += "BCD target store missing; not using live store\n"; return false; }
    const int rc = RunBcdTool(SysToolPath(L"bcdedit.exe"),
                              L"/store \"" + storePath + L"\" /enum all /v", out);
    if (rc != 0) {
        log += "bcdedit /store enum failed rc=" + std::to_string(rc) + "\n";
        return false;
    }
    return true;
}

bool BcdDeleteEntry(const std::wstring& storePath, const std::wstring& guid,
                    std::string& log) {
    if (storePath.empty()) { log += "BCD target store missing; not deleting\n"; return false; }
    std::string out;
    const int rc = RunBcdTool(SysToolPath(L"bcdedit.exe"),
                              L"/store \"" + storePath + L"\" /delete " + guid +
                                  L" /f",
                              out);
    log += "bcdedit delete " + std::string(guid.begin(), guid.end()) +
           " rc=" + std::to_string(rc) + ": " + out + "\n";
    return rc == 0;
}

bool BcdDeleteActiveEntry(const std::wstring& guid, std::string& log) {
    bool present = false;
    std::string out;
    if (!BcdQueryEntry(guid, present, out)) {
        log += "active BCD query failed before delete; kept\n";
        return false;
    }
    if (!present) {
        log += "active BCD entry already absent\n";
        return true;
    }
    const int rc = RunBcdTool(SysToolPath(L"bcdedit.exe"),
                              L"/delete " + guid + L" /f", out);
    log += "bcdedit delete active " + std::string(guid.begin(), guid.end()) +
           " rc=" + std::to_string(rc) + ": " + out + "\n";
    if (rc != 0) return false;
    std::string back;
    if (!BcdQueryEntry(guid, present, back) || present) {
        log += "active BCD entry still present after delete\n";
        return false;
    }
    return true;
}

bool BcdSetStoreBootmgr(const std::wstring& storePath, const wchar_t* element,
                        const wchar_t* value, std::string& log) {
    std::string out;
    const int rc = RunBcdTool(
        SysToolPath(L"bcdedit.exe"),
        L"/store \"" + storePath + L"\" /set {bootmgr} " + element + L" " +
            value,
        out);
    log += "bcdedit set {bootmgr} " + W2U8(element) +
           " rc=" + std::to_string(rc) + "\n";
    return rc == 0;
}

bool BcdDelStoreBootmgr(const std::wstring& storePath, const wchar_t* element,
                        std::string& log) {
    std::string out;
    const int rc = RunBcdTool(SysToolPath(L"bcdedit.exe"),
                              L"/store \"" + storePath +
                                  L"\" /deletevalue {bootmgr} " + element,
                              out);
    log += "bcdedit deletevalue {bootmgr} rc=" + std::to_string(rc) + "\n";
    return rc == 0;
}

bool VerifyBcdStore(const std::wstring& storePath, const std::wstring& winDir,
                    bool uefi, std::string& detail) {
    std::string out;
    if (!BcdEnumStore(storePath, out, detail)) return false;
    std::string why;
    if (!BcdEnumShowsOsEntry(out, &why)) {
        detail = "BCD incomplete: " + why;
        return false;
    }
    const std::vector<BcdEntryInfo> os = BcdListOsEntries(out);
    const std::wstring dev = FirstOsDefaultDevice(os);
    // BIOS 模板 BCD 的 device 是 `boot`（随固件走）→ 不能按分区校验
    if (!dev.empty() && _wcsicmp(dev.c_str(), L"boot") != 0) {
        const std::vector<std::string> ids = VolumeIds(winDir);
        if (!BcdOsEntryTargetsVolume(out, ids, &why) &&
            DefaultEntryState(out, uefi) == BcdEntryState::Invalid) {
            detail = "BCD boot entry: " + why;
            return false;
        }
    }
    if (uefi && !BcdOsEntryIsUefiLoader(out, &why)) {
        detail = "BCD loader: " + why;
        return false;
    }
    return true;
}

namespace {
size_t CountGuidAscii(const std::string& text, const std::string& id) {
    const std::string hay = ToLowerAscii(text);
    const std::string needle = ToLowerAscii(id);
    if (needle.empty()) return 0;
    size_t n = 0, p = 0;
    while ((p = hay.find(needle, p)) != std::string::npos) {
        ++n;
        p += needle.size();
    }
    return n;
}
}  // namespace

BcdPruneResult BcdPruneUnknownWindowsLoaders(const std::wstring& storePath,
                                             const std::wstring& targetWinDir,
                                             std::string& log) {
    BcdPruneResult result;
    (void)targetWinDir;
    std::string before;
    if (!BcdEnumStore(storePath, before, log)) return result;
    if (!g_bcdToolRunner &&
        !BcdBackupStoreOrExport(storePath, LogBaseDir() + L"\\logs", log))
        return result;

    bool haveDef = false, haveOrder = false, haveNext = false;
    std::string def, order, next;
    if (!BcdBootmgrField(before, "default", haveDef, def) ||
        !BcdBootmgrField(before, "displayorder", haveOrder, order) ||
        !BcdBootmgrField(before, "bootsequence", haveNext, next))
        return result;

    const auto entries = BcdListEntries(before);
    std::vector<std::string> bad;
    for (const auto& e : entries) {
        if (!e.isLoader || !IsStandardWindowsDescription(e.description)) continue;
        // Never touch the current default or a one-shot target.
        if (e.isDefault || (haveDef && SameGuidAscii(e.id, U2W(def))) ||
            ContainsGuid(next, U2W(e.id)))
            continue;
        // Only the unambiguous 0xc000000e shape: both device fields literally
        // unknown. Empty/unreadable fields are not proof of corruption.
        if (ToLowerAscii(e.device) != "unknown" ||
            ToLowerAscii(e.osdevice) != "unknown")
            continue;
        if (ToLowerAscii(e.systemroot) != "\\windows") continue;
        const std::string path = ToLowerAscii(e.path);
        if (path != "\\windows\\system32\\winload.efi" &&
            path != "\\windows\\system32\\winload.exe")
            continue;
        // identifier + displayorder are the only legitimate references; anything
        // else (bootsequence/resumeobject/another manager) means keep it.
        if (CountGuidAscii(before, e.id) > 2) {
            log += "prune-unknown: keep referenced loader " + e.id + "\n";
            continue;
        }
        bad.push_back(e.id);
    }
    if (bad.empty()) {
        result.ok = true;
        result.removed = 0;
        result.reachable = 0;
        for (const auto& e : entries)
            if (e.reachable && e.isLoader) ++result.reachable;
        return result;
    }

    std::string newOrder;
    std::istringstream tokens(order);
    std::string token;
    while (tokens >> token) {
        bool drop = false;
        for (const auto& id : bad)
            if (SameGuidAscii(id, U2W(token))) {
                drop = true;
                break;
            }
        if (drop) continue;
        if (!newOrder.empty()) newOrder += " ";
        newOrder += token;
    }
    if (newOrder.empty()) {
        log += "prune-unknown: refusing to empty {bootmgr} displayorder\n";
        return result;
    }

    bool writesOk = true;
    if (!BcdSetStoreBootmgr(storePath, L"displayorder",
                            U2W(newOrder).c_str(), log))
        writesOk = false;
    int removed = 0;
    for (const auto& id : bad) {
        log += "prune-unknown: remove corrupt Windows loader " + id +
               " (device/osdevice=unknown)\n";
        if (BcdDeleteEntry(storePath, U2W(id), log))
            ++removed;
        else
            writesOk = false;
    }
    result.removed = removed;

    std::string after;
    if (!BcdEnumStore(storePath, after, log)) return result;
    const auto finalEntries = BcdListEntries(after);
    for (const auto& id : bad)
        for (const auto& e : finalEntries)
            if (SameGuidAscii(e.id, U2W(id))) {
                log += "prune-unknown: deleted entry still present " + id + "\n";
                writesOk = false;
            }
    bool fDef = false, fOrder = false, fNext = false;
    std::string fDefVal, fOrderVal, fNextVal;
    if (!BcdBootmgrField(after, "default", fDef, fDefVal) ||
        !BcdBootmgrField(after, "displayorder", fOrder, fOrderVal) ||
        !BcdBootmgrField(after, "bootsequence", fNext, fNextVal)) {
        writesOk = false;
    } else {
        if (haveDef != fDef || (haveDef && def != fDefVal)) writesOk = false;
        if (!fOrder || newOrder != fOrderVal) writesOk = false;
        if (haveNext != fNext || (haveNext && next != fNextVal)) writesOk = false;
    }
    result.reachable = 0;
    for (const auto& e : finalEntries)
        if (e.reachable && e.isLoader) ++result.reachable;
    result.ok = writesOk;
    return result;
}

BcdPruneResult BcdPruneDeadEntries(const std::wstring& storePath,
                                   const std::wstring& targetWinDir,
                                   std::string& log) {
    BcdPruneResult result;
    std::string before;
    if (!BcdEnumStore(storePath, before, log)) return result;
    if (!g_bcdToolRunner && !BcdBackupStoreOrExport(storePath, LogBaseDir() + L"\\logs", log)) return result;
    const auto aliases = VolumeIds(targetWinDir);
    const auto entries = BcdListEntries(before);
    bool nextExists = false; std::string nextIds;
    if (!BcdBootmgrField(before, "bootsequence", nextExists, nextIds)) return result;
    const auto target = [&](const BcdEntryInfo& e) {
        return e.isLoader && BcdEntryTargetsVolume(e, aliases) &&
            ToLowerAscii(e.systemroot) == "\\windows" &&
            (ToLowerAscii(e.path) == "\\windows\\system32\\winload.efi" ||
             ToLowerAscii(e.path) == "\\windows\\system32\\winload.exe");
    };
    std::string protectedTarget;
    for (const auto& e : entries) if (e.reachable && target(e) &&
        (IsStandardWindowsDescription(e.description) || SameGuidAscii(e.id, WindowsLoaderGuid()))) {
        if (protectedTarget.empty() || e.isDefault || SameGuidAscii(e.id, WindowsLoaderGuid()))
            protectedTarget = e.id;
    }
    const auto protectedEntry = [&](const BcdEntryInfo& e) {
        return e.isDefault || (!protectedTarget.empty() && SameGuidAscii(e.id, U2W(protectedTarget))) ||
            ContainsGuid(nextIds, U2W(e.id));
    };
    VolMap map; map.Build();
    const auto canonical = [](const BcdEntryInfo& e) {
        const auto path = ToLowerAscii(e.path), root = ToLowerAscii(e.systemroot);
        return e.isLoader && !root.empty() && root[0] == '\\' && root.find("..") == std::string::npos &&
            (path == root + "\\system32\\winload.efi" || path == root + "\\system32\\winload.exe");
    };
    const auto provenMissing = [&](const BcdEntryInfo& e) {
        if (!canonical(e) || !IsStandardWindowsDescription(e.description)) return false;
        // Only a positively mapped, coherent loader can turn file-not-found
        // into deletion. Unknown mappings, split devices and malformed metadata stay.
        bool mapped = false;
        for (const auto& item : map.items) {
            const std::vector<std::string> ids = {std::string(1,static_cast<char>(item.letter)) + ":",
                                                W2U8(item.dev), W2U8(item.vol)};
            if (BcdEntryTargetsVolume(e, ids)) { mapped = true; break; }
        }
        return mapped && ProbeBcdEntry(e, ToLowerAscii(e.path).back() == 'i') == BcdEntryState::Invalid;
    };
    const auto equivalent = [&](const BcdEntryInfo& a, const BcdEntryInfo& b) {
        return canonical(a) && canonical(b) &&
            BcdDeviceMatchesVolume(a.device, {b.device}) &&
            BcdDeviceMatchesVolume(a.osdevice, {b.osdevice}) &&
            ToLowerAscii(a.path) == ToLowerAscii(b.path) &&
            ToLowerAscii(a.systemroot) == ToLowerAscii(b.systemroot) &&
            a.extraOptions == b.extraOptions;
    };
    int removed = 0;
    bool writesOk = true;
    std::vector<BcdEntryInfo> kept;
    for (const auto& e : entries) if (e.reachable && protectedEntry(e)) kept.push_back(e);
    for (const auto& e : entries) {
        if (!e.reachable || protectedEntry(e)) continue;
        if (!IsStandardWindowsDescription(e.description)) {
            if (e.isLoader) log += "prune: keep custom loader " + e.id + "\n";
            continue;
        }
        const bool touchesTarget = BcdDeviceMatchesVolume(e.device, aliases) ||
                                   BcdDeviceMatchesVolume(e.osdevice, aliases);
        bool erase = !touchesTarget && provenMissing(e);
        for (const auto& k : kept)
            if (IsStandardWindowsDescription(k.description) && equivalent(e, k)) erase = true;
        if (!erase) { kept.push_back(e); continue; }
        log += "prune: remove proven dead/exact duplicate loader " + e.id + "\n";
        if (BcdDeleteEntry(storePath, U2W(e.id), log)) ++removed;
        else writesOk = false;
    }
    result.removed = removed;
    std::string after;
    if (!BcdEnumStore(storePath, after, log)) return result;
    const auto finalEntries = BcdListEntries(after);
    for (const auto& protectedBefore : kept) if (protectedEntry(protectedBefore)) {
        const auto at = std::find_if(finalEntries.begin(), finalEntries.end(), [&](const BcdEntryInfo& e) {
            return SameGuidAscii(e.id, U2W(protectedBefore.id));
        });
        if (at == finalEntries.end() || !at->reachable ||
            at->device != protectedBefore.device || at->osdevice != protectedBefore.osdevice ||
            at->path != protectedBefore.path || at->systemroot != protectedBefore.systemroot ||
            at->extraOptions != protectedBefore.extraOptions) {
            log += "prune: protected entry changed/disappeared; not successful\n";
            return result;
        }
    }
    bool finalNextExists = false; std::string finalNext;
    if (!BcdBootmgrField(after, "bootsequence", finalNextExists, finalNext) ||
        nextExists != finalNextExists || nextIds != finalNext) {
        log += "prune: one-shot reference changed; not successful\n";
        return result;
    }
    result.reachable = 0;
    for (const auto& e : finalEntries) if (e.isLoader && e.reachable) ++result.reachable;
    result.ok = writesOk;
    return result;
}

bool BcdConsolidateWindowsMenu(const std::wstring& storePath,
                               const std::wstring& winDir, int& removed,
                               std::string& log) {
    removed = 0;
    std::string before;
    if (!BcdEnumStore(storePath, before, log)) return false;
    if (!g_bcdToolRunner &&
        !BcdBackupStoreOrExport(storePath, LogBaseDir() + L"\\logs", log))
        return false;
    const auto aliases = VolumeIds(winDir);
    const auto entries = BcdListEntries(before);
    bool nextExists = false;
    std::string nextIds;
    if (!BcdBootmgrField(before, "bootsequence", nextExists, nextIds))
        return false;
    const auto isTargetLoader = [&](const BcdEntryInfo& e) {
        if (!e.isLoader || !BcdEntryTargetsVolume(e, aliases) ||
            ToLowerAscii(e.systemroot) != "\\windows")
            return false;
        const auto p = ToLowerAscii(e.path);
        return p == "\\windows\\system32\\winload.exe" ||
               p == "\\windows\\system32\\winload.efi";
    };
    const auto isOurs = [](const BcdEntryInfo& e) {
        if (SameGuidAscii(e.id, RecoveryGuid()) ||
            SameGuidAscii(e.id, TemporaryGuid()) ||
            SameGuidAscii(e.id, WindowsLoaderGuid()))
            return true;
        // 旧版把临时内核放在 \EFI\ZJRESTORE\（LEGACY 技术标识）；当前版本
        // 不再生成该路径。整理启动菜单时一并清掉，避免旧临时项永远留在
        // BCD 里（2026-12-06 现场：NineRestore Temporary Restore 指向已不
        // 存在的 vmlinuz-zjtemp.efi）。
        const auto p = ToLowerAscii(e.path);
        return p.rfind("\\efi\\zjrestore\\", 0) == 0;
    };
    // 保留哪一条本系统的标准 loader：默认项优先，其次产品固定 GUID，最后第一条。
    std::string keeper;
    for (const auto& e : entries) {
        if (!e.reachable || !isTargetLoader(e)) continue;
        if (e.isDefault) {
            keeper = e.id;
            break;
        }
        if (keeper.empty()) keeper = e.id;
        if (SameGuidAscii(e.id, WindowsLoaderGuid())) keeper = e.id;
    }
    std::vector<std::string> deleted;
    if (keeper.empty()) {
        // 认不出本机 Windows loader（例如 `device boot` 的模板库/未知布局）→
        // 一条也不删：宁可菜单不整理，也不能把唯一的启动项删掉。
        log += "consolidate: no local Windows loader matched; nothing changed\n";
        return true;
    }
    auto referencedByNext = [&](const BcdEntryInfo& e) {
        return ContainsGuid(nextIds, U2W(e.id));
    };
    for (const auto& e : entries) {
        if (!e.reachable || referencedByNext(e)) continue;
        if (!keeper.empty() && SameGuidAscii(e.id, U2W(keeper))) continue;
        if (isOurs(e)) {
            // 本程序自己的恢复/临时/固定 loader 项：不是保留项就删。
            if (BcdDeleteEntry(storePath, U2W(e.id), log)) {
                ++removed;
                deleted.push_back(e.id);
            }
            continue;
        }
        if (isTargetLoader(e) && IsStandardWindowsDescription(e.description)) {
            // 同一个 C:\Windows 的标准 Windows 重复项：合并成一条。
            if (BcdDeleteEntry(storePath, U2W(e.id), log)) {
                ++removed;
                deleted.push_back(e.id);
            }
            continue;
        }
        if (e.isLoader) log += "consolidate: keep custom loader " + e.id + "\n";
    }
    bool writesOk = true;
    if (!keeper.empty()) {
        // 保持**原有 displayorder 顺序**（BCD /enum all 的条目顺序不是菜单顺序）。
        bool ordExists = false;
        std::string curOrder;
        BcdBootmgrField(before, "displayorder", ordExists, curOrder);
        std::vector<std::string> ids;
        for (size_t p = curOrder.find('{'); p != std::string::npos;
             p = curOrder.find('{', p + 1)) {
            const size_t e = curOrder.find('}', p);
            if (e == std::string::npos) break;
            ids.push_back(curOrder.substr(p, e - p + 1));
            p = e;
        }
        std::string order;
        for (const auto& id : ids) {
            if (std::find_if(deleted.begin(), deleted.end(), [&](const std::string& d) {
                    return SameGuidAscii(d, U2W(id));
                }) != deleted.end())
                continue;
            if (!order.empty()) order += " ";
            order += id;
        }
        if (!ContainsGuid(order, U2W(keeper))) {
            if (!order.empty()) order += " ";
            order += keeper;
        }
        if (!BcdSetStoreBootmgr(storePath, L"displayorder", U2W(order).c_str(), log))
            writesOk = false;
        if (!BcdSetStoreBootmgr(storePath, L"default", U2W(keeper).c_str(), log))
            writesOk = false;
    }
    // 回读：保留项仍在且可达；删掉的 GUID 不再出现；bootsequence 未变。
    std::string after;
    if (!BcdEnumStore(storePath, after, log)) return false;
    const auto finalEntries = BcdListEntries(after);
    bool keepFound = keeper.empty();
    for (const auto& e : finalEntries) {
        if (!keeper.empty() && SameGuidAscii(e.id, U2W(keeper)) && e.reachable)
            keepFound = true;
        for (const auto& d : deleted)
            if (SameGuidAscii(e.id, U2W(d))) {
                log += "consolidate: deleted entry still present " + d + "\n";
                writesOk = false;
            }
    }
    if (!keepFound) {
        log += "consolidate: kept Windows loader missing/unreachable\n";
        writesOk = false;
    }
    if (!keeper.empty()) {
        bool defExists = false;
        std::string defVal, orderVal;
        if (!BcdBootmgrField(after, "default", defExists, defVal) || !defExists ||
            !SameGuidAscii(defVal, U2W(keeper))) {
            log += "consolidate: default not pointing at the kept Windows loader\n";
            writesOk = false;
        }
        if (!BcdBootmgrField(after, "displayorder", defExists, orderVal) ||
            !ContainsGuid(orderVal, U2W(keeper))) {
            log += "consolidate: displayorder lost the kept Windows loader\n";
            writesOk = false;
        }
    }
    bool finalNextExists = false;
    std::string finalNext;
    if (!BcdBootmgrField(after, "bootsequence", finalNextExists, finalNext) ||
        nextExists != finalNextExists || nextIds != finalNext) {
        log += "consolidate: one-shot reference changed\n";
        return false;
    }
    return writesOk;
}

bool BcdQuietSingleOsMenu(const std::wstring& storePath, std::string& log) {
    std::string out;
    if (!BcdEnumStore(storePath, out, log)) return false;
    if (!g_bcdToolRunner && !BcdBackupStoreOrExport(storePath, LogBaseDir() + L"\\logs", log)) return false;
    // 只在"displayorder 里真的只有一条、且它就是一个 Windows 系统"时收敛 ——
    // 有 GRUB4DOS 常驻菜单/多系统的机器一律不动（宁可多等 1 秒，不误删入口）。
    int total = 0;
    std::string keep;
    bool isLoader = false;
    for (const auto& e : BcdListEntries(out)) {
        if (!e.reachable) continue;
        ++total;
        keep = e.id;
        isLoader = e.isLoader;
    }
    if (total != 1 || !isLoader) {
        log += "menu: keep (displayorder entries=" + std::to_string(total) +
               ")\n";
        return false;
    }
    BcdSetStoreBootmgr(storePath, L"displayorder", U2W(keep).c_str(), log);
    // 2026-12-06 用户定稿：已有等待时间原样保留，不再强制 0；
    // 只有字段完全缺失（新装机）才补 0。displaybootmenu 也不动，避免
    // 把用户原来隐藏的菜单重新打开。
    bool hasTimeout = false;
    std::string timeoutValue;
    if (!BcdBootmgrField(out, "timeout", hasTimeout, timeoutValue)) {
        log += "menu: timeout unreadable; left untouched\n";
        return false;
    }
    if (!hasTimeout || timeoutValue == "30") {
        BcdSetStoreBootmgr(storePath, L"timeout", L"0", log);
        log += "menu: single OS -> default/missing timeout, set 0\n";
    } else {
        log += "menu: single OS -> timeout kept (" + timeoutValue + ")\n";
    }
    return true;
}

// ── 跨大版本还原：BCD 显示名自愈（PIT-258，现场 2026-11-10）─────────────
namespace {

int BuildFromNtoskrnl(const std::wstring& winDir) {
    const std::wstring f = winDir + L"\\System32\\ntoskrnl.exe";
    DWORD dummy = 0;
    const DWORD sz = GetFileVersionInfoSizeW(f.c_str(), &dummy);
    if (!sz) return 0;
    std::vector<BYTE> buf(sz);
    if (!GetFileVersionInfoW(f.c_str(), 0, sz, buf.data())) return 0;
    VS_FIXEDFILEINFO* fi = nullptr;
    UINT len = 0;
    if (!VerQueryValueW(buf.data(), L"\\", reinterpret_cast<void**>(&fi), &len) ||
        !fi || len < sizeof(VS_FIXEDFILEINFO))
        return 0;
    return static_cast<int>(HIWORD(fi->dwFileVersionLS));
}

int BuildFromRegistry() {
    HKEY k = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                      L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", 0,
                      KEY_QUERY_VALUE, &k) != ERROR_SUCCESS)
        return 0;
    wchar_t buf[32] = {};
    DWORD cb = sizeof(buf) - sizeof(wchar_t);
    DWORD type = 0;
    int build = 0;
    if (RegQueryValueExW(k, L"CurrentBuildNumber", nullptr, &type,
                         reinterpret_cast<LPBYTE>(buf), &cb) == ERROR_SUCCESS &&
        (type == REG_SZ || type == REG_EXPAND_SZ))
        build = _wtoi(buf);
    RegCloseKey(k);
    return build;
}

const char* OsNameFromBuild(int build) {
    if (build >= 22000) return "Windows 11";
    if (build >= 10240) return "Windows 10";
    if (build >= 9600) return "Windows 8.1";
    if (build >= 7600) return "Windows 7";
    return nullptr;
}

bool NormalLoaderOptions(const BcdEntryInfo& entry) {
    // Ordinary metadata is not a special boot profile. Unknown settings and
    // explicit debugging/safe-mode/custom-kernel profiles belong to the user.
    for (const auto& option : entry.extraOptions) {
        const auto split = option.find('=');
        const auto key = ToLowerAscii(option.substr(0, split));
        const auto value = split == std::string::npos ? std::string() : ToLowerAscii(option.substr(split + 1));
        if (key == "locale" || key == "resumeobject" || key == "recoverysequence" ||
            key == "recoveryenabled" || key == "allowedinmemorysettings" ||
            key == "isolatedcontext" || key == "detecthal") continue;
        if (key == "inherit" && (value == "{bootloadersettings}" ||
            value == "{6efb52bf-1766-41db-a6b3-0ee5eff72bd7}")) continue;
        if (key == "nx" && (value == "optin" || value == "optout" || value == "alwayson")) continue;
        if (key == "bootmenupolicy" && (value == "standard" || value == "legacy")) continue;
        if ((key == "debug" || key == "bootlog" || key == "sos" || key == "testsigning") &&
            (value == "no" || value == "false" || value == "0")) continue;
        if (key == "hypervisorlaunchtype" && value == "auto") continue;
        return false;
    }
    return true;
}

// The inherited default of a freshly restored BIOS store normally keeps the
// source system's description ("Windows 10", "Windows 10.22H2 Pro x64", ...).
// A standard loader with another OS family is an intentional multi-boot choice;
// only the same family counts as the stale source duplicate.
bool DescriptionMatchesOsFamily(const std::string& description, const char* name) {
    if (!name || !*name) return false;
    const std::string d = ToLowerAscii(description);
    const std::string n = ToLowerAscii(name);
    if (d == n) return true;
    if (d.size() <= n.size() || d.compare(0, n.size(), n) != 0) return false;
    const char next = d[n.size()];
    return next == ' ' || next == '.' || next == '-' || next == '(' || next == ',';
}

}  // namespace

bool BcdEnsureWindowsLoaderEntry(const std::wstring& storePath,
                                 const std::wstring& winDir, bool uefi,
                                 std::string& log, bool preferTargetDefault) {
    if (storePath.empty() || winDir.size() < 2 || winDir[1] != L':' ||
        GetFileAttributesW(winDir.c_str()) == INVALID_FILE_ATTRIBUTES) {
        log += "windows-loader: invalid store/Windows directory\n";
        return false;
    }

    const wchar_t drive = static_cast<wchar_t>(towupper(winDir[0]));
    std::wstring guid = WindowsLoaderGuid();
    const std::wstring prefix = L"/store \"" + storePath + L"\" ";
    std::string before;
    if (!BcdEnumStore(storePath, before, log)) return false;

    // PIT-285: do not redirect the fixed product GUID away from another OS.
    const auto ids = VolumeIds(winDir);
    const auto entries = BcdListEntries(before);
    bool reservedUsed = false;
    const BcdEntryInfo* reusable = nullptr;
    for (const auto& e : entries) {
        if (SameGuidAscii(e.id, WindowsLoaderGuid())) reservedUsed = true;
        const auto path = ToLowerAscii(e.path);
        if (!e.isLoader || ToLowerAscii(e.systemroot) != "\\windows" ||
            (path != "\\windows\\system32\\winload.efi" && path != "\\windows\\system32\\winload.exe") ||
            !NormalLoaderOptions(e)) continue;
        // BIOS's single-loader self-contained template uses boot-relative
        // devices. Only the target's own conventional store establishes that
        // meaning; an arbitrary/shared UEFI store must not claim such an entry.
        const bool bootTemplate = !uefi &&
            _wcsicmp(storePath.c_str(), (std::wstring(1, drive) + L":\\Boot\\BCD").c_str()) == 0 &&
            BcdListOsEntries(before).size() == 1 &&
            ToLowerAscii(e.device) == "boot" && ToLowerAscii(e.osdevice) == "boot";
        if (!BcdEntryTargetsVolume(e, ids) && !bootTemplate) continue;
        if (!SameGuidAscii(e.id, WindowsLoaderGuid()) &&
            !IsStandardWindowsDescription(e.description)) continue;
        if (!reusable || e.isDefault) reusable = &e;
    }
    if (reusable) guid = U2W(reusable->id);
    else if (reservedUsed) {
        GUID fresh = {}; wchar_t value[40] = {};
        if (FAILED(CoCreateGuid(&fresh)) || !StringFromGUID2(fresh, value, 40)) {
            log += "windows-loader: unable to allocate a distinct OS entry\n";
            return false;
        }
        guid = value;
    }
    bool haveDefault = false, haveOrder = false;
    std::string oldDefault, oldOrder;
    if (!BcdBootmgrField(before, "default", haveDefault, oldDefault) ||
        !BcdBootmgrField(before, "displayorder", haveOrder, oldOrder)) {
        // 以前这里静默 return false，用户只看到"…启动项："后面什么都不剩。
        log += "windows-loader: {bootmgr} default/displayorder unreadable; left "
               "untouched\n";
        return false;
    }
    const bool sameDefault = haveDefault && SameGuidAscii(oldDefault, guid);
    const int build = BuildFromNtoskrnl(winDir);
    const char* name = OsNameFromBuild(build);
    if (!name) name = "Windows";
    // 2026-12-06 现场 0xc000000e（PIT-308）：恢复后的 BCD 里 default 指向一条
    // device/osdevice = unknown 的 Windows loader，F9 选另一条 partition=C:
    // 才能进系统。这不是“另一 OS 的未知默认”，而是确证损坏的默认项；必须
    // 让有效 loader 接管 default，否则修复引导只会补条目、不改默认。
    const BcdEntryInfo* oldDefaultEntry = nullptr;
    for (const auto& e : entries) {
        if (SameGuidAscii(e.id, U2W(oldDefault))) {
            oldDefaultEntry = &e;
            break;
        }
    }
    const bool defaultUnknownDevice = oldDefaultEntry &&
        (ToLowerAscii(oldDefaultEntry->device) == "unknown" ||
         ToLowerAscii(oldDefaultEntry->osdevice) == "unknown");
    // 新盘还原继承了源系统 BCD：源盘仍在线时 bcdedit 会把 default 的
    // partition=C: 解析成正在运行的系统，DefaultEntryState 因而误判“可用”。
    // 独立启动目标盘时源分区不在，默认项就是 0xc000000e。只有还原入口传
    // preferTargetDefault；同族标准的源默认由目标接管，菜单顺序保持不动。
    bool inheritedSourceDefault = false;
    if (preferTargetDefault && !uefi && oldDefaultEntry && !sameDefault) {
        const std::string dev = ToLowerAscii(oldDefaultEntry->device);
        const std::string path = ToLowerAscii(oldDefaultEntry->path);
        const std::string root = ToLowerAscii(oldDefaultEntry->systemroot);
        const std::string targetTag = "partition=" +
            std::string(1, static_cast<char>(towlower(drive))) + ":";
        inheritedSourceDefault = oldDefaultEntry->isLoader &&
            path == "\\windows\\system32\\winload.exe" &&
            root == "\\windows" &&
            dev.rfind("partition=", 0) == 0 && dev != targetTag &&
            !BcdEntryTargetsVolume(*oldDefaultEntry, ids) &&
            DescriptionMatchesOsFamily(oldDefaultEntry->description, name);
    }
    const auto defaultState = sameDefault ? BcdEntryState::Usable :
        (defaultUnknownDevice || inheritedSourceDefault ? BcdEntryState::Invalid :
                                DefaultEntryState(before, uefi));
    const bool takeOverKeepOrder = inheritedSourceDefault;
    // Unknown means we cannot take over another OS's default, not that we
    // cannot append and strictly verify an independent target entry.
    if (defaultState == BcdEntryState::Unknown)
        log += "windows-loader: default identity/readability unknown; preserve its default/order\n";
    const bool keepDefault = defaultState != BcdEntryState::Invalid;
    if (takeOverKeepOrder)
        log += "windows-loader: inherited source default is another partition; "
               "target takes over default (order kept)\n";
    if (!g_bcdToolRunner && !BcdBackupStoreOrExport(storePath, LogBaseDir() + L"\\logs", log)) return false;

    bool exists = false;
    bool correctType = false;
    for (const auto& e : BcdListEntries(before)) {
        if (!SameGuidAscii(e.id, guid)) continue;
        exists = true;
        correctType = e.isLoader;
        break;
    }
    if (exists && !correctType) {
        log += "windows-loader: selected GUID has wrong application type; left untouched\n";
        return false;  // do not destroy an unrelated application object
    }

    std::wstring description;
    for (const char* p = name; *p; ++p)
        description.push_back(static_cast<wchar_t>(*p));
    if (reusable && !IsStandardWindowsDescription(reusable->description))
        description = U2W(reusable->description);

    auto run = [&](const std::wstring& args, const char* what,
                   bool required = true) {
        std::string out;
        const int rc = RunBcdTool(SysToolPath(L"bcdedit.exe"), prefix + args,
                                  out);
        log += std::string("windows-loader: ") + what +
               " rc=" + std::to_string(rc) + ": " + out + "\n";
        return !required || rc == 0;
    };

    if (!exists &&
        !run(L"/create " + guid + L" /d \"" + description +
                 L"\" /application osloader",
             "create"))
        return false;
    if ((!(reusable && !IsStandardWindowsDescription(reusable->description)) &&
         !run(L"/set " + guid + L" description \"" + description + L"\"", "description")) ||
        !run(L"/set " + guid + L" device partition=" +
                 std::wstring(1, drive) + L":",
             "device") ||
        !run(L"/set " + guid + L" osdevice partition=" +
                 std::wstring(1, drive) + L":",
             "osdevice") ||
        !run(L"/set " + guid + L" path \\Windows\\system32\\" +
                 (uefi ? std::wstring(L"winload.efi")
                       : std::wstring(L"winload.exe")),
             "path") ||
        !run(L"/set " + guid + L" systemroot \\Windows", "systemroot"))
        return false;

    const bool alreadyListed = ContainsGuid(oldOrder, guid);
    if (keepDefault) {
        if (!alreadyListed && !run(L"/displayorder " + guid + L" /addlast", "displayorder-addlast"))
            return false;
        log += "windows-loader: existing default and order kept\n";
    } else if (takeOverKeepOrder) {
        if (!alreadyListed && !run(L"/displayorder " + guid + L" /addlast", "displayorder-addlast"))
            return false;
        if (!run(L"/default " + guid, "default")) return false;
        log += "windows-loader: inherited source default replaced; order kept\n";
    } else {
        if (!run(L"/displayorder " + guid + L" /addfirst", "displayorder-addfirst") ||
            !run(L"/default " + guid, "default")) return false;
        log += "windows-loader: missing/invalid default replaced\n";
    }

    std::string after;
    if (!BcdEnumStore(storePath, after, log)) return false;
    bool exact = false;
    std::string fieldDetail;
    for (const auto& e : BcdListEntries(after)) {
        if (!SameGuidAscii(e.id, guid)) continue;
        exact = e.isLoader && e.reachable &&
            BcdLoaderFieldsMatch(e, "partition=" + std::string(1, static_cast<char>(drive)) + ":",
                std::string("\\Windows\\system32\\winload.") + (uefi ? "efi" : "exe"),
                "\\Windows", &fieldDetail);
        if (!exact)
            log += "windows-loader: readback entry is not loader/reachable/"
                   "default\n";
        break;
    }
    std::string detail;
    bool newHasDefault = false, newHasOrder = false;
    std::string newDefault, newOrder;
    const std::string guidAscii = ToLowerAscii(W2U8(guid));
    const std::string expectedOrder = alreadyListed ? oldOrder :
        oldOrder + (oldOrder.empty() ? "" : " ") + guidAscii;
    std::string replacedOrder = guidAscii;
    std::istringstream tokens(oldOrder); std::string token;
    while (tokens >> token)
        if (token != guidAscii) replacedOrder += " " + token;
    const std::string finalOrder = takeOverKeepOrder ? expectedOrder : replacedOrder;
    if (!BcdBootmgrField(after, "default", newHasDefault, newDefault) ||
        !BcdBootmgrField(after, "displayorder", newHasOrder, newOrder) ||
        !newHasDefault || !newHasOrder ||
        (keepDefault ? newDefault != oldDefault || newOrder != expectedOrder
                     : newDefault != guidAscii || newOrder != finalOrder)) {
        log += "windows-loader: readback FAILED: default/displayorder mismatch\n";
        return false;
    }
    if (!exact || !VerifyBcdStore(storePath, winDir, uefi, detail)) {
        log += "windows-loader: readback FAILED: " + fieldDetail + detail + "\n";
        return false;
    }
    log += std::string("windows-loader: verified; third-party entries kept; ") +
           "description=" + name + "\n";
    return true;
}

bool BcdVerifyTargetWindowsLoader(const std::wstring& storePath,
    const std::wstring& winDir, bool uefi, std::string& log) {
    std::string text;
    if (!BcdEnumStore(storePath, text, log)) return false;
    const auto aliases = VolumeIds(winDir);
    // 2026-12-06 现场：OEM 镜像的 loader 描述是 "Windows 10.22H2 Pro x64"，
    // 不是标准 "Windows 10"。整理启动菜单删掉重复项后，唯一剩下的目标
    // loader 因此被判“missing or changed”，整理报失败。目标身份由卷 +
    // systemroot + winload 路径决定，描述只用于显示，不能当判据。
    for (const auto& e : BcdListEntries(text)) {
        if (e.isLoader && e.reachable && BcdEntryTargetsVolume(e, aliases) &&
            ToLowerAscii(e.path) == std::string("\\windows\\system32\\winload.") + (uefi ? "efi" : "exe") &&
            ToLowerAscii(e.systemroot) == "\\windows") return true;
    }
    log += "windows-loader: final TARGET loader missing or changed after cleanup\n";
    return false;
}

bool BcdFinalizeWindowsLoaderEntry(const std::wstring& storePath,
    const std::wstring& winDir, bool uefi, std::string& log, bool quietMenu,
    bool preferTargetDefault) {
    if (!BcdEnsureWindowsLoaderEntry(storePath, winDir, uefi, log,
                                     preferTargetDefault)) return false;
    if (!BcdPruneUnknownWindowsLoaders(storePath, winDir, log).ok) return false;
    if (!BcdPruneDeadEntries(storePath, winDir, log).ok) return false;
    if (quietMenu) BcdQuietSingleOsMenu(storePath, log); // multiple systems are not an error
    return BcdVerifyTargetWindowsLoader(storePath, winDir, uefi, log);
}

bool BcdRenameOsEntryForVolume(wchar_t targetDrive, const std::wstring& winDir,
                               std::string& log, const std::wstring& storePath) {
    // PIT-285: never let an offline rename fall back to the live system store.
    if (storePath.empty() || storePath.find_first_of(L"\"\r\n") != std::wstring::npos) {
        log += "os-hint: explicit BCD store required; no command issued\n";
        return false;
    }
    const std::wstring prefix = L"/store \"" + storePath + L"\" ";
    const int build = BuildFromNtoskrnl(winDir);
    const char* want = OsNameFromBuild(build);
    if (!want) {
        log += "os-hint: build=" + std::to_string(build) +
               " unrecognized, left untouched\n";
        return false;
    }
    std::string out;
    const int rc = RunBcdTool(SysToolPath(L"bcdedit.exe"), prefix + L"/enum all /v", out);
    if (rc != 0) {
        log += "os-hint: bcdedit /enum all rc=" + std::to_string(rc) + "\n";
        return false;
    }
    const std::string vol(1, static_cast<char>(targetDrive));
    const std::string volTag = vol + ":";
    const auto ids = VolumeIds(std::wstring(1, targetDrive) + L":\\Windows");
    std::vector<BcdEntryInfo> cand;
    for (const auto& e : BcdListEntries(out)) {
        if (!e.isLoader) continue;
        if (!BcdEntryTargetsVolume(e, ids)) continue;
        const auto path = ToLowerAscii(e.path);
        if ((path != "\\windows\\system32\\winload.efi" &&
             path != "\\windows\\system32\\winload.exe") ||
            ToLowerAscii(e.systemroot) != "\\windows") continue;
        if (!IsStandardWindowsDescription(e.description)) continue;
        cand.push_back(e);
    }
    if (cand.empty()) {
        log += "os-hint: no loader entry for " + volTag +
               ", left untouched (bcdboot will name it)\n";
        return false;
    }
    const BcdEntryInfo* pick = nullptr;
    for (const auto& e : cand)
        if (e.isDefault) pick = &e;
    if (!pick && cand.size() == 1) pick = &cand.front();
    if (!pick) {
        log += "os-hint: " + std::to_string(cand.size()) +
               " entries on " + volTag + ", ambiguous -> left untouched\n";
        return false;
    }
    // 只认标准版本词：自定义名字（不含 Windows x 的）不覆盖。
    static const char* kNames[] = {"Windows 11", "Windows 10", "Windows 8.1",
                                   "Windows 7"};
    const char* have = nullptr;
    for (const char* n : kNames) {
        if (ToLowerAscii(pick->description) == ToLowerAscii(n)) {
            have = n;
            break;
        }
    }
    if (!have) {
        log += "os-hint: custom description, left untouched\n";
        return false;
    }
    if (std::strcmp(have, want) == 0) {
        log += std::string("os-hint: ok (") + want + ")\n";
        return true;
    }
    std::wstring w, guid;
    for (const char* p = want; *p; ++p) w.push_back((wchar_t)*p);
    for (char c : pick->id) guid.push_back((wchar_t)c);
    if (!g_bcdToolRunner && !BcdBackupStoreOrExport(storePath, LogBaseDir() + L"\\logs", log))
        return false;
    std::string sout;
    const int src = RunBcdTool(SysToolPath(L"bcdedit.exe"),
                               prefix + L"/set " + guid + L" description \"" + w + L"\"",
                               sout);
    log += std::string("os-hint: ") + have + " -> " + want +
           " on " + volTag + " rc=" + std::to_string(src) + "\n";
    if (src != 0) return false;
    std::string after;
    if (!BcdEnumStore(storePath, after, log)) return false;
    for (const auto& e : BcdListEntries(after))
        if (SameGuidAscii(e.id, guid) && BcdEntryTargetsVolume(e, ids) &&
            e.path == pick->path && e.systemroot == pick->systemroot &&
            ToLowerAscii(e.description) == ToLowerAscii(want)) return true;
    log += "os-hint: description/volume readback failed\n";
    return false;
}

bool BcdSyncOsDescription(std::string& log) {
    const int build = BuildFromRegistry();
    const char* want = OsNameFromBuild(build);
    if (!want) {
        log += "os-name: build=" + std::to_string(build) +
               " unrecognized, left untouched\n";
        return false;
    }
    // 用 {current}（正在运行的系统）而不是 {default}：多系统机器上默认项可能
    // 是另一套 Windows，改错条目比不改更糟。
    std::string out;
    const int erc = RunBcdTool(SysToolPath(L"bcdedit.exe"),
                               L"/enum {current}", out);
    if (erc != 0) {
        log += "os-name: bcdedit enum {current} rc=" + std::to_string(erc) +
               "\n";
        return false;
    }
    static const char* kNames[] = {"Windows 11", "Windows 10", "Windows 8.1",
                                   "Windows 7"};
    const auto current = BcdListEntries(out);
    if (current.size() != 1 || !current.front().isLoader ||
        !IsStandardWindowsDescription(current.front().description)) {
        log += "os-name: custom/unknown current entry left untouched\n";
        return false;
    }
    const char* have = nullptr;
    for (const char* n : kNames) {
        if (ToLowerAscii(current.front().description) == ToLowerAscii(n)) {
            have = n;
            break;
        }
    }
    if (!have) {
        log += "os-name: no Windows version word in description, left "
               "untouched\n";
        return false;
    }
    if (std::strcmp(have, want) == 0) {
        log += std::string("os-name: ok (") + want + ")\n";
        return true;
    }
    std::wstring w;
    for (const char* p = want; *p; ++p) w.push_back((wchar_t)*p);
    std::string sout;
    const int rc = RunBcdTool(SysToolPath(L"bcdedit.exe"),
                              L"/set {current} description \"" + w + L"\"",
                              sout);
    log += std::string("os-name: ") + have + " -> " + want +
           " rc=" + std::to_string(rc) + "\n";
    return rc == 0;
}

bool BcdCleanupFirmwareOrphans(int& removed, std::string& log) {
    removed = 0;
    // 固件启动对象存在 NVRAM 里，不走 /store：默认 store 就是本机的系统库，
    // 固件枚举与它无关（这也是为什么本函数不需要 ESP 挂载）。
    std::string fw, order;
    const int rcFw =
        RunBcdTool(SysToolPath(L"bcdedit.exe"), L"/enum FIRMWARE", fw);
    if (rcFw != 0) {
        log += "firmware enum failed rc=" + std::to_string(rcFw) + "\n";
        return false;
    }
    const int rcOrd = RunBcdTool(SysToolPath(L"bcdedit.exe"),
                                 L"/enum {fwbootmgr}", order);
    if (rcOrd != 0) {
        log += "fwbootmgr enum failed rc=" + std::to_string(rcOrd) + "\n";
        return false;
    }
    std::vector<std::string> ids;
    if (!BcdFirmwareCleanupIds(fw, order, ids)) {
        log += "firmware object sets unreadable; nothing deleted\n";
        return false;
    }
    // 上限：异常输出也不会让一次整理长时间写 NVRAM（每次删除都要回读）。
    if (ids.size() > 32) {
        log += "firmware cleanup limited to 32 of " +
               std::to_string(ids.size()) + "\n";
        ids.resize(32);
    }
    std::vector<std::string> deleted;
    for (const auto& id : ids) {
        std::string out;
        const int rc = RunBcdTool(SysToolPath(L"bcdedit.exe"),
                                  L"/delete " + U2W(id), out);
        log += "delete firmware " + id + " rc=" + std::to_string(rc) + "\n";
        if (rc == 0) {
            deleted.push_back(id);
            ++removed;
        }
    }
    if (deleted.empty())
        return ids.empty();  // 没有可删对象 = 成功；有对象却一条都没删掉 = 失败
    // 回读：删掉的对象必须从 FIRMWARE 枚举里消失（bcdedit 退出码 0 不等于删掉了）。
    std::string after;
    if (RunBcdTool(SysToolPath(L"bcdedit.exe"), L"/enum FIRMWARE", after) != 0) {
        log += "firmware readback failed\n";
        return false;
    }
    const std::vector<std::string> remain = BcdObjectIds(after);
    int still = 0;
    for (const auto& id : deleted)
        if (std::find(remain.begin(), remain.end(), ToLowerAscii(id)) !=
            remain.end())
            ++still;
    if (still > 0) {
        log += "firmware delete NOT confirmed for " + std::to_string(still) +
               " object(s)\n";
        removed -= still;
        return false;
    }
    log += "firmware cleanup verified: " + std::to_string(removed) +
           " object(s) removed\n";
    return true;
}

}  // namespace seedrecover
