#include "vss_diag.h"

#include <windows.h>
#include <objbase.h>
#include <winver.h>
#include <winternl.h>
#include <xmllite.h>

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <cwctype>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

#include "logger.h"
#include "process.h"
#include "redact.h"
#include "relocate.h"
#include "version.h"

namespace vss {
namespace {

void Add(std::string& out, const char* fmt, ...) {
    char buf[2048] = {};
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    out += buf;
    out += '\n';
}

std::string ToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0,
                                nullptr, nullptr);
    std::string s(n > 0 ? n - 1 : 0, 0);
    if (n > 0)
        WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, s.data(), n, nullptr,
                            nullptr);
    return s;
}

std::string Safe(const std::wstring& w) {
    std::string s = ToUtf8(w);
    for (char& c : s) {
        if (c == '\r' || c == '\n' || c == '"') c = ' ';
    }
    return s;
}

std::wstring NormalizePath(std::wstring p) {
    for (wchar_t& c : p) {
        if (c == L'/') c = L'\\';
    }
    return p;
}

std::wstring SystemDrive() {
    wchar_t win[MAX_PATH] = {};
    if (GetWindowsDirectoryW(win, MAX_PATH) && win[0])
        return std::wstring(1, win[0]) + L":\\";
    return L"C:\\";
}

struct FileCloser {
    void operator()(void* h) const { if (h != INVALID_HANDLE_VALUE) CloseHandle(h); }
};
using File = std::unique_ptr<void, FileCloser>;

// 只在内存里读诊断原文（ZIP/崩溃时不留下原始事件文件）。先 Peek 再 Read，
// 不等待没有写出的字节；每次读也检查截止时间，避免连续输出将超时绕过。
int RunTool(const std::wstring& exe, const std::wstring& args, DWORD timeoutMs,
            std::string& out, DWORD& win32, size_t cap = 256 * 1024) {
    out.clear();
    win32 = 0;
    auto error = [&] { win32 = GetLastError(); return -1; };
    if (exe.find(L'\\') == std::wstring::npos) {
        win32 = ERROR_PATH_NOT_FOUND;
        return -1;
    }
    SECURITY_ATTRIBUTES sa = {sizeof(sa), nullptr, TRUE};
    HANDLE read = nullptr, write = nullptr;
    if (!CreatePipe(&read, &write, &sa, 0)) return error();
    File input(read), output(write);
    if (!SetHandleInformation(read, HANDLE_FLAG_INHERIT, 0)) return error();
    File nul(CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                         &sa, OPEN_EXISTING, 0, nullptr));
    if (nul.get() == INVALID_HANDLE_VALUE) return error();
    SIZE_T bytes = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes);
    if (!bytes) return error();
    std::vector<unsigned char> attrs(bytes);
    STARTUPINFOEXW si = {};
    si.StartupInfo.cb = sizeof(si);
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    si.StartupInfo.hStdOutput = write;
    si.StartupInfo.hStdError = write;
    si.StartupInfo.hStdInput = nul.get();
    si.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attrs.data());
    if (!InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &bytes))
        return error();
    HANDLE handles[] = {write, nul.get()};
    if (!UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                   handles, sizeof(handles), nullptr, nullptr)) {
        const int rc = error();
        DeleteProcThreadAttributeList(si.lpAttributeList);
        return rc;
    }
    PROCESS_INFORMATION pi = {};
    std::wstring cmd = L"\"" + exe + L"\" " + args;
    const ULONGLONG deadline = GetTickCount64() + timeoutMs;
    const BOOL ok = CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, TRUE,
                                   CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT,
                                   nullptr, nullptr, &si.StartupInfo, &pi);
    if (!ok) win32 = GetLastError();
    DeleteProcThreadAttributeList(si.lpAttributeList);
    if (!ok) return -1;
    File process(pi.hProcess), thread(pi.hThread);
    output.reset();
    std::string raw;
    int rc = 0;
    bool exited = false;
    for (;;) {
        const ULONGLONG now = GetTickCount64();
        if (now >= deadline) { rc = -2; break; }
        DWORD available = 0;
        if (!PeekNamedPipe(read, nullptr, 0, nullptr, &available, nullptr) &&
            GetLastError() != ERROR_BROKEN_PIPE) { rc = error(); break; }
        if (available) {
            if (raw.size() == cap) { rc = -3; break; }
            char buf[4096];
            DWORD got = 0;
            const DWORD take = static_cast<DWORD>(
                (std::min)({size_t(available), sizeof(buf), cap - raw.size()}));
            if (!ReadFile(read, buf, take, &got, nullptr) || !got) {
                rc = error();
                break;
            }
            raw.append(buf, got);
        } else if (exited) {
            DWORD code = 0;
            if (!GetExitCodeProcess(process.get(), &code)) rc = error();
            else rc = static_cast<int>(code);
            break;
        } else {
            const DWORD w = WaitForSingleObject(process.get(),
                                static_cast<DWORD>((std::min)(deadline - now, 15ULL)));
            if (w == WAIT_OBJECT_0) exited = true;  // 再读一轮，收末尾输出
            else if (w == WAIT_FAILED) { rc = error(); break; }
        }
    }
    if (rc < 0 && !exited) TerminateProcess(process.get(), 124);
    out = seedrecover::DecodeToolOutput(raw);
    return rc;
}

void AddCmd(std::string& out, const char* label, const wchar_t* exeName,
            const std::wstring& args, DWORD timeoutMs) {
    const std::wstring exe = seedrecover::SysToolPath(exeName);
    std::string text;
    DWORD err = 0;
    const int rc = RunTool(exe, args, timeoutMs, text, err);
    Add(out, "[cmd] %s (rc=%d win32=%lu)%s", label, rc, err,
        rc == -2 ? " [timeout]" : rc == -3 ? " [output capped]" : "");
    const size_t cap = 24000;
    if (text.size() > cap) {
        out.append(text.data(), cap);
        out += "\n<truncated>\n";
    } else {
        out += text;
        if (!text.empty() && text.back() != '\n') out += '\n';
    }
    if (text.empty()) out += "(no output)\n";
}

bool IsAdmin() {
    BOOL admin = FALSE;
    PSID sid = nullptr;
    SID_IDENTIFIER_AUTHORITY nt = {SECURITY_NT_AUTHORITY};
    if (AllocateAndInitializeSid(&nt, 2, SECURITY_BUILTIN_DOMAIN_RID,
                                 DOMAIN_ALIAS_RID_ADMINS, 0, 0, 0, 0, 0, 0,
                                 &sid)) {
        CheckTokenMembership(nullptr, sid, &admin);
        FreeSid(sid);
    }
    return admin != FALSE;
}

void AddHeader(std::string& out) {
    SYSTEMTIME st = {};
    GetLocalTime(&st);
    BOOL wow = FALSE;
    IsWow64Process(GetCurrentProcess(), &wow);

    using RtlGetVersionFn = LONG(WINAPI*)(PRTL_OSVERSIONINFOW);
    RtlGetVersionFn fn = reinterpret_cast<RtlGetVersionFn>(
        reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"),
                                               "RtlGetVersion")));
    RTL_OSVERSIONINFOW vi = {};
    vi.dwOSVersionInfoSize = sizeof(vi);
    if (fn) fn(&vi);

    Add(out, "=== VSS diagnostics %04u-%02u-%02u %02u:%02u:%02u ===", st.wYear,
        st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    Add(out, "[env] version=%s admin=%d bits=%d wow64=%d os=%lu.%lu.%lu",
        SEEDRECOVER_VERSION, IsAdmin() ? 1 : 0,
        static_cast<int>(sizeof(void*) * 8), wow ? 1 : 0,
        static_cast<unsigned long>(vi.dwMajorVersion),
        static_cast<unsigned long>(vi.dwMinorVersion),
        static_cast<unsigned long>(vi.dwBuildNumber));
    Add(out, "[env] pid=%lu tid=%lu", GetCurrentProcessId(), GetCurrentThreadId());
    HKEY build = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
            L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", 0,
            KEY_QUERY_VALUE, &build) == ERROR_SUCCESS) {
        DWORD ubr = 0, type = 0, bytes = sizeof(ubr);
        if (RegQueryValueExW(build, L"UBR", nullptr, &type,
                reinterpret_cast<BYTE*>(&ubr), &bytes) == ERROR_SUCCESS &&
            type == REG_DWORD && bytes == sizeof(ubr))
            Add(out, "[env] os_ubr=%lu", ubr);
        RegCloseKey(build);
    }
}

void AddVolume(std::string& out, const std::wstring& source) {
    std::wstring path = NormalizePath(source.empty() ? SystemDrive() : source);
    wchar_t full[32768] = {};
    DWORD n = GetFullPathNameW(path.c_str(), 32768, full, nullptr);
    if (n > 0 && n < 32768) path.assign(full, n);

    wchar_t mount[MAX_PATH] = {};
    if (!GetVolumePathNameW(path.c_str(), mount, MAX_PATH)) {
        Add(out, "[volume] GetVolumePathName failed win32=%lu", GetLastError());
        return;
    }
    wchar_t guid[MAX_PATH] = {};
    GetVolumeNameForVolumeMountPointW(mount, guid, MAX_PATH);
    wchar_t fs[64] = {};
    DWORD serial = 0, maxLen = 0, flags = 0;
    GetVolumeInformationW(mount, nullptr, 0, &serial, &maxLen, &flags, fs, 64);
    ULARGE_INTEGER freeBytes = {};
    ULARGE_INTEGER totalBytes = {};
    GetDiskFreeSpaceExW(mount, &freeBytes, &totalBytes, nullptr);
    Add(out,
        "[volume] mount=%ls guid=%ls fs=%ls driveType=%lu "
        "total=%llu free=%llu",
        wcslen(mount) == 3 && mount[1] == L':' ? mount : L"<mounted directory>",
        guid, fs, GetDriveTypeW(mount),
        static_cast<unsigned long long>(totalBytes.QuadPart),
        static_cast<unsigned long long>(freeBytes.QuadPart));
}

void AddPrivileges(std::string& out) {
    HANDLE tok = nullptr;
    const bool thread = OpenThreadToken(GetCurrentThread(), TOKEN_QUERY, TRUE, &tok) != FALSE;
    if (!thread && (GetLastError() != ERROR_NO_TOKEN ||
                    !OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok))) {
        Add(out, "[priv] token=unavailable err=%lu", GetLastError());
        return;
    }
    File token(tok);
    Add(out, "[priv] effective_token=%s", thread ? "thread" : "process");
    auto number = [&](TOKEN_INFORMATION_CLASS kind, const char* label) {
        DWORD value = 0, got = 0;
        if (GetTokenInformation(tok, kind, &value, sizeof(value), &got))
            Add(out, "[priv] %s=%lu", label, value);
        else
            Add(out, "[priv] %s=unavailable win32=%lu", label, GetLastError());
    };
    number(TokenElevation, "elevated");
    number(TokenElevationType, "elevation_type");
    number(TokenSessionId, "session");
    if (thread) number(TokenImpersonationLevel, "impersonation_level");
    DWORD bytes = 0;
    GetTokenInformation(tok, TokenIntegrityLevel, nullptr, 0, &bytes);
    if (bytes && bytes <= 1024) {
        std::vector<BYTE> integrity(bytes);
        if (GetTokenInformation(tok, TokenIntegrityLevel, integrity.data(), bytes, &bytes)) {
            PSID sid = reinterpret_cast<TOKEN_MANDATORY_LABEL*>(integrity.data())->Label.Sid;
            if (IsValidSid(sid) && *GetSidSubAuthorityCount(sid))
                Add(out, "[priv] integrity_rid=%lu",
                    *GetSidSubAuthority(sid, *GetSidSubAuthorityCount(sid) - 1));
        } else
            Add(out, "[priv] integrity=unavailable win32=%lu", GetLastError());
    }
    DWORD len = 0;
    GetTokenInformation(tok, TokenPrivileges, nullptr, 0, &len);
    std::vector<BYTE> buf(len && len <= 65536 ? len : 1);
    if (!len || len > buf.size() ||
        !GetTokenInformation(tok, TokenPrivileges, buf.data(), len, &len)) {
        Add(out, "[priv] query failed err=%lu", GetLastError());
        return;
    }
    auto* tp = reinterpret_cast<TOKEN_PRIVILEGES*>(buf.data());
    struct Item {
        const wchar_t* name;
        const char* label;
    };
    const Item items[] = {
        {SE_BACKUP_NAME, "SeBackupPrivilege"},
        {SE_RESTORE_NAME, "SeRestorePrivilege"},
        {SE_SECURITY_NAME, "SeSecurityPrivilege"},
        {SE_IMPERSONATE_NAME, "SeImpersonatePrivilege"},
        {SE_TAKE_OWNERSHIP_NAME, "SeTakeOwnershipPrivilege"},
        {SE_MANAGE_VOLUME_NAME, "SeManageVolumePrivilege"},
    };
    for (const Item& item : items) {
        LUID luid = {};
        bool present = false;
        DWORD attrs = 0;
        if (LookupPrivilegeValueW(nullptr, item.name, &luid)) {
            for (DWORD i = 0; i < tp->PrivilegeCount; ++i) {
                if (tp->Privileges[i].Luid.LowPart == luid.LowPart &&
                    tp->Privileges[i].Luid.HighPart == luid.HighPart) {
                    present = true;
                    attrs = tp->Privileges[i].Attributes;
                    break;
                }
            }
        }
        Add(out, "[priv] %s present=%d enabled=%d attrs=0x%08lX", item.label,
            present ? 1 : 0, (attrs & SE_PRIVILEGE_ENABLED) ? 1 : 0, attrs);
    }
}

const char* ServiceStateName(DWORD st) {
    switch (st) {
    case SERVICE_STOPPED: return "STOPPED";
    case SERVICE_START_PENDING: return "START_PENDING";
    case SERVICE_STOP_PENDING: return "STOP_PENDING";
    case SERVICE_RUNNING: return "RUNNING";
    case SERVICE_CONTINUE_PENDING: return "CONTINUE_PENDING";
    case SERVICE_PAUSE_PENDING: return "PAUSE_PENDING";
    case SERVICE_PAUSED: return "PAUSED";
    default: return "UNKNOWN";
    }
}

const char* ServiceStartName(DWORD st) {
    switch (st) {
    case SERVICE_BOOT_START: return "BOOT";
    case SERVICE_SYSTEM_START: return "SYSTEM";
    case SERVICE_AUTO_START: return "AUTO";
    case SERVICE_DEMAND_START: return "DEMAND";
    case SERVICE_DISABLED: return "DISABLED";
    default: return "UNKNOWN";
    }
}

void AddService(std::string& out, const wchar_t* name) {
    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!scm) {
        Add(out, "[service] %ls scmOpenFailed=%lu", name, GetLastError());
        return;
    }
    SC_HANDLE h = OpenServiceW(scm, name, SERVICE_QUERY_STATUS);
    if (!h) {
        Add(out, "[service] %ls openFailed=%lu", name, GetLastError());
        CloseServiceHandle(scm);
        return;
    }
    SERVICE_STATUS_PROCESS ssp = {};
    DWORD need = 0;
    bool statusOk = QueryServiceStatusEx(
        h, SC_STATUS_PROCESS_INFO, reinterpret_cast<LPBYTE>(&ssp),
        sizeof(ssp), &need) != FALSE;
    const DWORD statusError = statusOk ? 0 : GetLastError();
    CloseServiceHandle(h);
    h = OpenServiceW(scm, name, SERVICE_QUERY_CONFIG);
    DWORD cfgSize = 0;
    if (h) QueryServiceConfigW(h, nullptr, 0, &cfgSize);
    std::vector<BYTE> cfg(cfgSize && cfgSize <= 8192 ? cfgSize : 1);
    bool cfgOk = h && cfgSize && cfgSize <= cfg.size() &&
                 QueryServiceConfigW(h,
                                     reinterpret_cast<LPQUERY_SERVICE_CONFIGW>(
                                         cfg.data()),
                                     cfgSize, &cfgSize) != FALSE;
    DWORD start = 0;
    if (cfgOk)
        start = reinterpret_cast<LPQUERY_SERVICE_CONFIGW>(cfg.data())
                    ->dwStartType;
    Add(out, "[service] %ls state=%s start=%s pid=%lu status_win32=%lu "
             "service_win32=%lu service_specific=%lu checkpoint=%lu", name,
        statusOk ? ServiceStateName(ssp.dwCurrentState) : "QUERY_FAILED",
        cfgOk ? ServiceStartName(start) : "QUERY_FAILED",
        ssp.dwProcessId, statusError, ssp.dwWin32ExitCode,
        ssp.dwServiceSpecificExitCode, ssp.dwCheckPoint);
    if (h) CloseServiceHandle(h);
    CloseServiceHandle(scm);
}

std::wstring RegText(HKEY key, const wchar_t* name) {
    DWORD type = 0, size = 0;
    if (RegQueryValueExW(key, name, nullptr, &type, nullptr, &size) !=
            ERROR_SUCCESS ||
        !size)
        return {};
    if (type == REG_DWORD && size == sizeof(DWORD)) {
        DWORD v = 0;
        if (RegQueryValueExW(key, name, nullptr, &type,
                             reinterpret_cast<LPBYTE>(&v), &size) ==
            ERROR_SUCCESS) {
            wchar_t buf[32] = {};
            swprintf(buf, 32, L"%lu", v);
            return buf;
        }
        return {};
    }
    std::wstring s(size / sizeof(wchar_t) + 1, L'\0');
    if (RegQueryValueExW(key, name, nullptr, &type,
                         reinterpret_cast<LPBYTE>(&s[0]), &size) !=
        ERROR_SUCCESS)
        return {};
    while (!s.empty() && s.back() == L'\0') s.pop_back();
    return s;
}

void AddProviderRegistry(std::string& out) {
    HKEY root = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                      L"SYSTEM\\CurrentControlSet\\Services\\VSS\\Providers",
                      0, KEY_READ, &root) != ERROR_SUCCESS) {
        Add(out, "[provider-reg] openFailed=%lu", GetLastError());
        return;
    }
    DWORD index = 0;
    for (;;) {
        wchar_t name[256] = {};
        DWORD nameLen = 256;
        FILETIME ft = {};
        LONG rc = RegEnumKeyExW(root, index++, name, &nameLen, nullptr, nullptr,
                                nullptr, &ft);
        if (rc == ERROR_NO_MORE_ITEMS) break;
        if (rc != ERROR_SUCCESS) {
            Add(out, "[provider-reg] enumFailed=%ld", rc);
            break;
        }
        HKEY sub = nullptr;
        if (RegOpenKeyExW(root, name, 0, KEY_READ, &sub) != ERROR_SUCCESS)
            continue;
        std::wstring display = RegText(sub, nullptr);
        if (display.empty()) display = RegText(sub, L"Name");
        std::wstring type = RegText(sub, L"Type");
        std::wstring version = RegText(sub, L"Version");
        std::wstring clsid = RegText(sub, L"CLSID");
        Add(out,
            "[provider-reg] guid=%ls name=\"%s\" type=%s version=\"%s\" "
            "clsid=%s",
            name, Safe(display).c_str(), Safe(type).c_str(),
            Safe(version).c_str(), Safe(clsid).c_str());
        RegCloseKey(sub);
    }
    RegCloseKey(root);
}

void AddVssAccessControl(std::string& out) {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                      L"SYSTEM\\CurrentControlSet\\Services\\VSS\\VssAccessControl",
                      0, KEY_READ, &key) != ERROR_SUCCESS)
        return;
    for (DWORD i = 0;; ++i) {
        wchar_t name[512] = {};
        DWORD nameLen = 512;
        DWORD type = 0;
        DWORD value = 0;
        DWORD size = sizeof(value);
        LONG rc = RegEnumValueW(key, i, name, &nameLen, nullptr, &type,
                                reinterpret_cast<LPBYTE>(&value), &size);
        if (rc == ERROR_NO_MORE_ITEMS) break;
        if (rc != ERROR_SUCCESS) break;
        // Account names are not needed to tell whether overrides exist.
        Add(out, "[vss-access] entry=%lu allow=%lu", i,
            type == REG_DWORD ? value : 0);
    }
    RegCloseKey(key);
}

void AddComponents(std::string& out) {
    wchar_t win[MAX_PATH] = {};
    if (!GetWindowsDirectoryW(win, MAX_PATH)) return;
    struct Item {
        const wchar_t* rel;
        const char* label;
    };
    const Item items[] = {
        {L"\\System32\\swprv.dll", "swprv.dll"},
        {L"\\System32\\vssapi.dll", "vssapi.dll"},
        {L"\\System32\\vssvc.exe", "vssvc.exe"},
        {L"\\System32\\drivers\\volsnap.sys", "volsnap.sys"},
        {L"\\System32\\wbem\\vsswmi.dll", "vsswmi.dll"},
    };
    for (const Item& item : items) {
        std::wstring path = std::wstring(win) + item.rel;
        WIN32_FILE_ATTRIBUTE_DATA fad = {};
        if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fad)) {
            Add(out, "[component] %s path=%ls missing", item.label,
                path.c_str());
            continue;
        }
        const unsigned long long size =
            (static_cast<unsigned long long>(fad.nFileSizeHigh) << 32) |
            fad.nFileSizeLow;
        std::wstring ver = L"?";
        DWORD dummy = 0;
        DWORD vSize = GetFileVersionInfoSizeW(path.c_str(), &dummy);
        if (vSize) {
            std::vector<BYTE> data(vSize);
            if (GetFileVersionInfoW(path.c_str(), 0, vSize, data.data())) {
                VS_FIXEDFILEINFO* fi = nullptr;
                UINT fiLen = 0;
                if (VerQueryValueW(data.data(), L"\\",
                                   reinterpret_cast<void**>(&fi), &fiLen) &&
                    fi && fiLen >= sizeof(VS_FIXEDFILEINFO)) {
                    wchar_t buf[64] = {};
                    swprintf(buf, 64, L"%u.%u.%u.%u",
                             HIWORD(fi->dwFileVersionMS),
                             LOWORD(fi->dwFileVersionMS),
                             HIWORD(fi->dwFileVersionLS),
                             LOWORD(fi->dwFileVersionLS));
                    ver = buf;
                }
            }
        }
        Add(out, "[component] %s path=%ls size=%llu version=%ls", item.label,
            path.c_str(), size, ver.c_str());
    }
}

void AddFilters(std::string& out, const std::wstring& mount) {
    AddCmd(out, "fltmc filters", L"fltmc.exe", L"filters", 5000);
    if (!mount.empty()) {
        std::wstring v = mount;
        while (!v.empty() && v.back() == L'\\') v.pop_back();
        AddCmd(out, "fltmc instances", L"fltmc.exe",
               L"instances -v \"" + v + L"\"", 5000);
    }
    // sysdiag.sys is Huorong's file-system filter. It is the only common
    // non-Microsoft filter seen on the 2026-12-03 user machine, where VSS
    // AddToSnapshotSet failed with 0x8004230F. Keep this marker in the
    // support bundle so a future log can prove/deny the correlation without
    // asking the user to reproduce the failure.
    if (out.find("sysdiag") != std::string::npos) {
        Add(out, "[known-filter] sysdiag=Huorong (presence does not establish cause)");
    }
}

constexpr std::uint64_t kSecond = 10000000ULL;  // FILETIME ticks
constexpr std::uint64_t kBefore = 90 * kSecond;
constexpr std::uint64_t kAfter = 30 * kSecond;
constexpr auto kWindowPrefix = "vss-window-v1 ";

std::uint64_t UtcNow() {
    FILETIME ft{};
    GetSystemTimeAsFileTime(&ft);
    return (std::uint64_t(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
}

std::wstring UtcIso(std::uint64_t ticks) {
    FILETIME f{static_cast<DWORD>(ticks), static_cast<DWORD>(ticks >> 32)};
    SYSTEMTIME t{};
    if (!FileTimeToSystemTime(&f, &t) || t.wYear < 1601 || t.wYear > 9999)
        return {};
    wchar_t s[48] = {};
    swprintf(s, 48, L"%04u-%02u-%02uT%02u:%02u:%02u.%07lluZ",
             t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond,
             static_cast<unsigned long long>(ticks % kSecond));
    return s;
}

IncidentWindow Around(std::uint64_t ticks) {
    return {ticks > kBefore ? ticks - kBefore : 0, ticks + kAfter};
}

bool ValidWindow(IncidentWindow w) {
    return w.from && w.through >= w.from && w.through - w.from <= kBefore + kAfter
           && !UtcIso(w.from).empty() && !UtcIso(w.through).empty();
}

struct ReleaseCom {
    template <class T> void operator()(T* p) const { p->Release(); }
};

struct FreeDll {
    void operator()(HMODULE m) const { FreeLibrary(m); }
};

// Keep explicit event-log data, not the computer/account identity or opaque Binary.
// XmlLite handles XML entities (including markup inside event fields) without DTDs.
bool FormatEvents(const std::string& xml, std::string& out, unsigned& count) {
    out.clear();
    count = 0;
    if (xml.empty() || xml.size() > 512 * 1024) return false;
    wchar_t sys[MAX_PATH] = {};
    const UINT n = GetSystemDirectoryW(sys, MAX_PATH);
    if (!n || n >= MAX_PATH) return false;
    HMODULE dll = LoadLibraryW((std::wstring(sys) + L"\\xmllite.dll").c_str());
    std::unique_ptr<std::remove_pointer_t<HMODULE>, FreeDll> module(dll);
    if (!dll) return false;
    using CreateReader = HRESULT(WINAPI*)(REFIID, void**, IMalloc*);
    const auto create = reinterpret_cast<CreateReader>(
        reinterpret_cast<void*>(GetProcAddress(dll, "CreateXmlReader")));
    if (!create) return false;
    constexpr IID iid{0x7279fc81, 0x709d, 0x4095, {0xb6,0x3d,0x69,0xfe,0x4b,0x0d,0x90,0x30}};
    IXmlReader* reader = nullptr;
    if (FAILED(create(iid, reinterpret_cast<void**>(&reader), nullptr)) || !reader)
        return false;
    std::unique_ptr<IXmlReader, ReleaseCom> readerHold(reader);
    if (FAILED(reader->SetProperty(XmlReaderProperty_DtdProcessing, DtdProcessing_Prohibit)))
        return false;
    IStream* stream = nullptr;
    if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &stream))) return false;
    std::unique_ptr<IStream, ReleaseCom> streamHold(stream);
    ULONG size = static_cast<ULONG>(xml.size()), written = 0;
    LARGE_INTEGER start{};
    if (FAILED(stream->Write(xml.data(), size, &written)) || written != size ||
        FAILED(stream->Seek(start, STREAM_SEEK_SET, nullptr)) ||
        FAILED(reader->SetInput(stream)))
        return false;

    auto attr = [&](const wchar_t* key) {
        std::wstring value;
        if (reader->MoveToAttributeByName(key, nullptr) == S_OK) {
            const wchar_t* p = nullptr;
            UINT len = 0;
            if (reader->GetValue(&p, &len) == S_OK && p && len <= 128)
                value.assign(p, len);
            reader->MoveToElement();
        }
        return value;
    };
    std::string event;
    std::wstring names[10], field, fieldName;
    UINT fieldDepth = 0;
    bool eventOpen = false, message = false, body = false, root = false, rootClosed = false;
    unsigned dataIndex = 0;
    HRESULT hr = S_OK;
    XmlNodeType node;
    auto emit = [&] {
        const char* kind = fieldName == L"message" ? "message" :
            (fieldName.rfind(L"EventData.", 0) == 0 ||
             fieldName.rfind(L"UserData.", 0) == 0 ? "body" : "system");
        const std::wstring clean = SanitizeVssEventText(field);
        if (!clean.empty()) {
            if (!strcmp(kind, "message")) message = true;
            if (!strcmp(kind, "body")) body = true;
            event += "  " + ToUtf8(fieldName) + ":\n    ";
            for (char c : ToUtf8(clean)) {
                event += c;
                if (c == '\n') event += "    ";
            }
            event += '\n';
        }
        field.clear();
        fieldName.clear();
    };
    auto attribute = [&](const wchar_t* key, const char* label) {
        const std::wstring val = attr(key);
        if (!val.empty())
            event += std::string("  ") + label + "=" +
                     Safe(SanitizeVssEventText(val)) + "\n";
    };
    while ((hr = reader->Read(&node)) == S_OK) {
        UINT depth = 0;
        if (reader->GetDepth(&depth) != S_OK)
            return false;
        // XmlLite reports EndElement at the depth inside the closing tag.
        if (node == XmlNodeType_EndElement) {
            if (!depth) return false;
            --depth;
        }
        if (depth >= std::size(names))
            return false;
        if (node == XmlNodeType_Element || node == XmlNodeType_EndElement) {
            const wchar_t* local = nullptr;
            UINT len = 0;
            if (reader->GetLocalName(&local, &len) != S_OK || !local || len > 128)
                return false;
            const std::wstring name(local, len);
            const bool ending = node == XmlNodeType_EndElement;
            const bool empty = !ending && reader->IsEmptyElement();
            if (!ending) names[depth] = name;
            if (depth == 0) {
                if (name != L"Events") return false;
                root = true;
                rootClosed = ending || empty;
            } else if (depth == 1 && name == L"Event") {
                if (!ending) {
                    event = "[event]\n";
                    message = body = false;
                    dataIndex = 0;
                    eventOpen = !empty;
                } else if (eventOpen) {
                    event += body ? "  payload=present\n" : "  payload=no_text_fields\n";
                    event += message ? "  message=present\n" : "  message=unavailable\n";
                    if (out.size() + event.size() > 192 * 1024) {
                        out += "[events] formatted output limit reached\n";
                        return false;
                    }
                    out += event;
                    ++count;
                    eventOpen = false;
                }
            } else if (eventOpen && !ending && depth == 3 && names[2] == L"System") {
                if (name == L"Provider") { attribute(L"Name", "provider"); attribute(L"Guid", "provider_guid"); }
                else if (name == L"TimeCreated") attribute(L"SystemTime", "utc");
                else if (name == L"Execution") { attribute(L"ProcessID", "pid"); attribute(L"ThreadID", "tid"); }
                else if (name == L"Correlation") {
                    attribute(L"ActivityID", "activity_id");
                    attribute(L"RelatedActivityID", "related_activity_id");
                } else if (!empty &&
                           (name == L"EventID" || name == L"EventRecordID" ||
                            name == L"Level" || name == L"Channel" || name == L"Task" ||
                            name == L"Opcode" || name == L"Keywords")) {
                    if (name == L"EventID") attribute(L"Qualifiers", "qualifiers");
                    fieldName = name;
                    fieldDepth = depth;
                }
            } else if (eventOpen && !ending && depth == 3 && names[2] == L"EventData") {
                if (name == L"Data" && !empty) {
                    const std::wstring label = attr(L"Name");
                    fieldName = L"EventData." + std::to_wstring(++dataIndex);
                    if (label.find_first_not_of(L"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_") ==
                        std::wstring::npos && !label.empty()) {
                        fieldName += L"." + label;
                        // Some manifests use private fields without labelling their values.
                        const auto test = SanitizeVssEventText(label + L"=value");
                        if (test == L"<redacted>") {
                            event += "  " + ToUtf8(fieldName) + ": <redacted>\n";
                            fieldName.clear();
                        }
                    }
                    fieldDepth = depth;
                } else if (name == L"Binary") {
                    event += "  EventData.Binary=<omitted>\n";
                }
            } else if (eventOpen && !ending && !empty && depth == 3 &&
                       names[2] == L"RenderingInfo" && name == L"Message") {
                fieldName = L"message";
                fieldDepth = depth;
            } else if (eventOpen && !ending && !empty && depth >= 4 &&
                       names[2] == L"UserData" && name != L"Binary" &&
                       name != L"Computer" && name != L"Security") {
                field.clear();
                fieldName = L"UserData." + name;
                if (SanitizeVssEventText(name + L"=value") == L"<redacted>")
                    fieldName.clear();
                fieldDepth = depth;
            } else if (eventOpen && ending && !fieldName.empty() && depth == fieldDepth) {
                emit();
            }
        } else if (!fieldName.empty() && depth == fieldDepth + 1 &&
                   (node == XmlNodeType_Text || node == XmlNodeType_CDATA ||
                    node == XmlNodeType_Whitespace)) {
            const wchar_t* value = nullptr;
            UINT len = 0;
            constexpr size_t cap = 4096;
            if (reader->GetValue(&value, &len) == S_OK && value && field.size() < cap) {
                const size_t take = (std::min)(size_t(len), cap - field.size());
                field.append(value, take);
                if (take < len) field += L"\n<field capped>";
            }
        }
    }
    return hr == S_FALSE && root && rootClosed;
}

std::string QueryEvents(const std::vector<IncidentWindow>& windows, DWORD budget) {
    std::string out;
    std::wstring predicate;
    for (const auto& w : windows) {
        if (!ValidWindow(w)) continue;
        if (!predicate.empty()) predicate += L" or ";
        const auto from = UtcIso(w.from);
        const auto through = UtcIso(w.through);
        predicate += L"TimeCreated[@SystemTime >= '" + from +
                     L"' and @SystemTime <= '" + through + L"']";
        Add(out, "[event-window] from=%ls through=%ls", from.c_str(), through.c_str());
    }
    if (predicate.empty()) return out + "[events] invalid_window\n";
    const std::wstring exe = seedrecover::SysToolPath(L"wevtutil.exe");
    std::wstring serviceNames =
        L"Data[@Name='param1']='VSS' or Data[@Name='param1']='swprv'";
    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (scm) {
        for (const auto* svc : {L"VSS", L"swprv"}) {
            wchar_t display[256] = {};
            DWORD n = static_cast<DWORD>(std::size(display));
            if (GetServiceDisplayNameW(scm, svc, display, &n) && *display &&
                !wcspbrk(display, L"'\"\r\n"))
                serviceNames += std::wstring(L" or Data[@Name='param1']='") + display + L"'";
        }
        CloseServiceHandle(scm);
    }
    struct Query { const wchar_t* channel; const wchar_t* filter; const wchar_t* dataFilter; };
    // Reserve a query for the provider failure itself: a storm of other
    // events (e.g. writer 8194) must not crowd older 12293s out of the limit.
    const Query queries[] = {
        {L"Application", L"Provider[@Name='VSS' or @Name='Microsoft-Windows-VSS']"
                         L" and (EventID=12293 or EventID=12289 or EventID=12292)", L""},
        {L"System", L"Provider[@Name='volsnap' or @Name='Microsoft-Windows-VolSnap']", L""},
        {L"Application", L"Provider[@Name='VSS' or @Name='Microsoft-Windows-VSS']"
                         L" and EventID!=12293 and EventID!=12289 and EventID!=12292", L""},
        {L"System", L"Provider[@Name='Service Control Manager']", serviceNames.c_str()},
    };
    const ULONGLONG deadline = GetTickCount64() + budget;
    for (const Query& q : queries) {
        Add(out, "[events] channel=%ls filter=%ls count_limit=16", q.channel, q.filter);
        // Older event providers may lack message resources. In that case retry
        // raw XML, never treat rendered text as the only source of the body.
        for (bool formatted : {true, false}) {
            const ULONGLONG now = GetTickCount64();
            if (now >= deadline) { out += "  status=budget_exhausted\n"; break; }
            const std::wstring filter = *q.dataFilter ?
                std::wstring(L" and EventData[") + q.dataFilter + L"]" : L"";
            const std::wstring args = std::wstring(L"qe ") + q.channel + L" \"/q:*[System[(" +
                q.filter + L") and (" + predicate + L")]" + filter +
                L"]\" /rd:true /c:16 /e:Events /uni:true /f:" +
                (formatted ? L"RenderedXml" : L"XML");
            std::string raw, fields;
            DWORD error = 0;
            // Leave time for the other channel and a raw fallback.
            const int rc = RunTool(exe, args,
                static_cast<DWORD>((std::min)(deadline - now, 2200ULL)), raw, error);
            unsigned count = 0;
            const bool parsed = FormatEvents(raw, fields, count);
            const DWORD code = rc == -1 ? error : static_cast<DWORD>(rc);
            const char* status = rc == -2 ? "timeout" :
                rc == -3 ? "output_limit" :
                code == ERROR_ACCESS_DENIED ? "access_denied" :
                code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND ? "unavailable" :
                rc != 0 ? "query_error" :
                !parsed && !raw.empty() ? "xml_unavailable" :
                !count ? "no_matching_events" : "ok";
            Add(out, "  format=%s status=%s rc=%d win32=%lu complete_records=%u",
                formatted ? "rendered_xml" : "raw_xml", status, rc, error, count);
            if (count >= 16) out += "  possible_additional_events=true\n";
            out += fields;
            if ((rc == 0 && (parsed || raw.empty())) ||
                code == ERROR_ACCESS_DENIED || code == ERROR_FILE_NOT_FOUND ||
                code == ERROR_PATH_NOT_FOUND)
                break;
        }
    }
    return out;
}

std::string Collect(const std::wstring& source, bool full) {
    std::string out;
    AddHeader(out);
    const std::wstring path = NormalizePath(source.empty() ? SystemDrive() : source);
    AddVolume(out, path);
    AddPrivileges(out);
    AddService(out, L"VSS");
    AddService(out, L"swprv");
    AddProviderRegistry(out);
    AddVssAccessControl(out);
    AddComponents(out);

    wchar_t mount[MAX_PATH] = {};
    GetVolumePathNameW(path.c_str(), mount, MAX_PATH);
    AddFilters(out, mount);

    if (!full) return out;

    AddCmd(out, "vssadmin list providers", L"vssadmin.exe",
           L"list providers", 8000);
    AddCmd(out, "vssadmin list writers", L"vssadmin.exe", L"list writers",
           15000);
    AddCmd(out, "vssadmin list shadowstorage", L"vssadmin.exe",
           L"list shadowstorage", 8000);
    AddCmd(out, "vssadmin list shadows", L"vssadmin.exe", L"list shadows",
           8000);
    return out;
}

void LogLines(const char* tag, const std::string& report, bool warn) {
    size_t pos = 0;
    while (pos < report.size()) {
        size_t end = report.find('\n', pos);
        if (end == std::string::npos) end = report.size();
        std::string line = report.substr(pos, end - pos);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!line.empty()) {
            const std::string msg = std::string("vss diag: ") + line;
            if (warn)
                seedrecover::LogWarn(msg);
            else
                seedrecover::LogInfo(msg);
        }
        pos = end + 1;
    }
    (void)tag;
}

}  // namespace

std::string EncodeIncidentWindow(IncidentWindow window) {
    if (!ValidWindow(window)) return {};
    return std::string(kWindowPrefix) + std::to_string(window.from) + " " +
           std::to_string(window.through);
}

bool DecodeIncidentWindow(const std::string& header, IncidentWindow& window) {
    window = {};
    if (header.size() > 60 || header.rfind(kWindowPrefix, 0) != 0) return false;
    size_t pos = strlen(kWindowPrefix);
    auto number = [&](std::uint64_t& value) {
        const size_t begin = pos;
        while (pos < header.size() && header[pos] >= '0' && header[pos] <= '9') {
            if (pos - begin >= 18) return false;
            value = value * 10 + (header[pos++] - '0');
        }
        return pos > begin;
    };
    IncidentWindow candidate;
    if (!number(candidate.from) || pos == header.size() || header[pos++] != ' ' ||
        !number(candidate.through) || pos != header.size() || !ValidWindow(candidate))
        return false;
    window = candidate;
    return true;
}

std::wstring SanitizeVssEventText(const std::wstring& text) {
    const std::wstring input = seedrecover::RedactSensitiveCommandLine(text);
    std::wstring out;
    auto letter = [](wchar_t c) { return (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z'); };
    auto digit = [](wchar_t c) { return c >= L'0' && c <= L'9'; };
    auto sep = [](wchar_t c) {
        return iswspace(c) || c == L'\'' || c == L'"' || c == L',' ||
               c == L';' || c == L')' || c == L']' || c == L'>';
    };
    size_t pos = 0;
    while (pos < input.size()) {
        size_t end = input.find(L'\n', pos);
        if (end == std::wstring::npos) end = input.size();
        std::wstring line = input.substr(pos, end - pos);
        if (!line.empty() && line.back() == L'\r') line.pop_back();
        std::wstring lower = line;
        for (wchar_t& c : lower) if (c >= L'A' && c <= L'Z') c += L'a' - L'A';
        bool privateLine = false;
        // Match literal Chinese event keys as well (用户名, 密码, 账户, 帐户).
        // These are machine input tokens and do not depend on the UI language.
        for (const auto* key : {L"password", L"passwd", L"credential", L"bearer ",
                L"token=", L"token:", L"secret=", L"user name", L"username",
                L"user=", L"user:", L"userid", L"account", L"computername",
                L"computer name", L"securityid", L"\u7528\u6237\u540d",
                L"\u5bc6\u7801", L"\u8d26\u6237", L"\u5e10\u6237"}) {
            if (lower.find(key) != std::wstring::npos) { privateLine = true; break; }
        }
        if (privateLine) {
            out += L"<redacted>";
        } else {
            // Keep a canonical volume/device identifier, not an arbitrary path.
            const auto starts = [&](size_t i, const wchar_t* s) {
                return lower.compare(i, wcslen(s), s) == 0;
            };
            const auto boundary = [&](size_t i) { return i == line.size() || sep(line[i]); };
            for (size_t i = 0; i < line.size();) {
                const size_t remaining = line.size() - i;
                if (remaining >= 3 && starts(i, L"s-1-") &&
                    (i == 0 || !letter(line[i - 1]))) {
                    size_t j = i + 4;
                    while (j < line.size() && (digit(line[j]) || line[j] == L'-')) ++j;
                    out += L"<sid>";
                    i = j;
                    continue;
                }
                size_t safe = 0;
                if (remaining >= 2 && letter(line[i]) && line[i + 1] == L':') {
                    if (boundary(i + 2)) safe = 2;
                    else if ((line[i + 2] == L'\\' || line[i + 2] == L'/') &&
                             boundary(i + 3)) safe = 3;
                } else if (starts(i, L"\\\\?\\volume{")) {
                    constexpr size_t first = 11;
                    constexpr size_t close = first + 36;
                    bool guid = remaining > close && line[i + close] == L'}';
                    for (size_t j = 0; guid && j < 36; ++j) {
                        wchar_t c = lower[i + first + j];
                        guid = j == 8 || j == 13 || j == 18 || j == 23 ? c == L'-' :
                               digit(c) || (c >= L'a' && c <= L'f');
                    }
                    if (guid) {
                        size_t j = i + close + 1;
                        if (j < line.size() && line[j] == L'\\') ++j;
                        if (boundary(j)) safe = j - i;
                    }
                } else {
                    size_t j = i;
                    if (starts(j, L"\\\\?\\globalroot")) j += 14;
                    if (starts(j, L"\\device\\harddiskvolume")) {
                        j += 22;
                        if (starts(j, L"shadowcopy")) j += 10;
                        const size_t digits = j;
                        while (j < line.size() && digit(line[j])) ++j;
                        if (j != digits && boundary(j)) safe = j - i;
                    }
                }
                if (safe) {
                    out.append(line, i, safe);
                    i += safe;
                    continue;
                }
                const bool absolute = remaining > 2 && letter(line[i]) &&
                    line[i + 1] == L':' && (line[i + 2] == L'\\' || line[i + 2] == L'/');
                if (absolute || line[i] == L'\\') {
                    // A quoted path has an exact boundary. Unquoted Windows
                    // paths can contain spaces, so don't guess where they end.
                    wchar_t quote = i ? line[i - 1] : 0;
                    if (quote != L'\'' && quote != L'"') {
                        while (!out.empty() && !iswspace(out.back()) &&
                               out.back() != L'=' && out.back() != L'(' &&
                               out.back() != L'[')
                            out.pop_back();  // e.g. DOMAIN\user
                        out += L"<path or identity>";
                        break;
                    }
                    out += L"<path or identity>";
                    const size_t closing = line.find(quote, i);
                    i = closing == std::wstring::npos ? line.size() : closing;
                    continue;
                }
                const wchar_t c = line[i++];
                if (c == L'\t' || c >= L' ') out += c;
            }
        }
        if (end == input.size()) break;
        out += L'\n';
        pos = end + 1;
    }
    return out;
}

bool FormatVssEventXml(const std::string& xml, std::string& out, unsigned& count) {
    return FormatEvents(xml, out, count);
}

namespace {

bool WriteIncidentFile(const std::wstring& target, const std::string& data) {
    // The retry path updates only its own record. No raw XML is ever stored.
    const std::wstring temp = target + L".tmp";
    File file(CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                          FILE_ATTRIBUTE_NORMAL, nullptr));
    if (file.get() == INVALID_HANDLE_VALUE) {
        seedrecover::LogWarn("vss diag: incident write open win32=" +
                             std::to_string(GetLastError()));
        return false;
    }
    DWORD written = 0;
    const bool ok = WriteFile(file.get(), data.data(), static_cast<DWORD>(data.size()),
                              &written, nullptr) && written == data.size();
    DWORD error = ok ? ERROR_SUCCESS : GetLastError();
    file.reset();
    if (ok) {
        if (MoveFileExW(temp.c_str(), target.c_str(),
                        MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
            return true;
        error = GetLastError();
    }
    seedrecover::LogWarn("vss diag: incident commit failed win32=" +
                         std::to_string(error));
    DeleteFileW(temp.c_str());
    return false;
}

std::vector<IncidentWindow> ReadWindows(const std::wstring& path) {
    File f(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
                       nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    if (f.get() == INVALID_HANDLE_VALUE) return {};
    char header[128] = {};
    DWORD got = 0;
    if (!ReadFile(f.get(), header, sizeof(header), &got, nullptr)) return {};
    const std::string text(header, got);
    std::vector<IncidentWindow> windows;
    size_t pos = 0;
    for (unsigned i = 0; i < 2; ++i) {
        const size_t end = text.find('\n', pos);
        IncidentWindow w;
        if (end == std::string::npos || !DecodeIncidentWindow(text.substr(pos, end - pos), w)) break;
        windows.push_back(w);
        pos = end + 1;
    }
    return windows;
}

std::string CollectIncidentHistory(std::vector<std::wstring> dirs) {
    if (dirs.empty()) {
        const std::wstring root = seedrecover::LogBaseDir();
        if (!root.empty()) dirs.push_back(root + L"\\logs");
    }
    struct Saved { std::wstring name; std::vector<IncidentWindow> windows; };
    std::vector<Saved> records;
    unsigned errors = 0;
    for (const auto& dir : dirs) {
        WIN32_FIND_DATAW fd{};
        HANDLE find = FindFirstFileW((dir + L"\\vss-incident-*.txt").c_str(), &fd);
        if (find == INVALID_HANDLE_VALUE) {
            const DWORD e = GetLastError();
            if (e != ERROR_FILE_NOT_FOUND && e != ERROR_PATH_NOT_FOUND) ++errors;
            continue;
        }
        do {
            if (fd.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))
                continue;
            auto windows = ReadWindows(dir + L"\\" + fd.cFileName);
            if (windows.empty()) { ++errors; continue; }
            const std::wstring name(fd.cFileName);
            constexpr size_t prefix = 13;  // vss-incident-
            if (name.size() <= prefix + 4 ||
                name.find_first_not_of(L"0123456789-", prefix) != name.size() - 4)
                continue;
            const auto seen = std::find_if(records.begin(), records.end(),
                [&](const Saved& s) { return s.name == name; });
            if (seen == records.end()) records.push_back({name, std::move(windows)});
        } while (FindNextFileW(find, &fd));
        FindClose(find);
    }
    std::sort(records.begin(), records.end(), [](const Saved& a, const Saved& b) {
        return a.windows.front().from > b.windows.front().from;
    });
    std::string out = "\n=== VSS incident event recheck (original UTC windows) ===\n";
    Add(out, "[incident-recheck] records=%zu read_errors=%u", records.size(), errors);
    if (records.empty()) return out + "[incident-recheck] no_saved_failure_window\n";
    const size_t take = (std::min)(records.size(), size_t(2));
    for (size_t i = 0; i < take; ++i) {
        Add(out, "[incident-recheck] record=%ls", records[i].name.c_str());
        out += QueryEvents(records[i].windows, 6500);
    }
    if (records.size() > take) out += "[incident-recheck] older windows retained in logs; not queried again\n";
    return out;
}

}  // namespace

void HotBackupIncident::Observe(const char* step, long code, const std::string& detail,
                                const char* codeKind) {
    const bool add = !strcmp(step, "AddToSnapshotSet");
    if (first_ && (!add || firstAdd_)) return;
    const auto when = UtcNow();
    const bool first = !first_;
    if (first) {
        first_ = when;
        static LONG sequence = 0;
        stem_ = L"vss-incident-" + std::to_wstring(when) + L"-" +
                std::to_wstring(GetCurrentProcessId()) + L"-" +
                std::to_wstring(InterlockedIncrement(&sequence));
        AddHeader(details_);
    }
    if (add) firstAdd_ = when;
    Add(details_, "[failure] role=%s step=%s %s=0x%08lX utc=%ls utc_filetime=%llu "
                  "pid=%lu tid=%lu tick_ms=%llu",
        first ? (add ? "first+first-add" : "first") : "first-add",
        step, codeKind, static_cast<unsigned long>(code), UtcIso(when).c_str(),
        static_cast<unsigned long long>(when), GetCurrentProcessId(),
        GetCurrentThreadId(), static_cast<unsigned long long>(GetTickCount64()));
    if (!detail.empty()) details_ += detail + '\n';
    AddPrivileges(details_);
    AddService(details_, L"VSS");
    AddService(details_, L"swprv");
    dirty_ = true;
}

bool HotBackupIncident::Commit() {
    if (!first_) return false;
    if (!dirty_) return true;
    std::string data = EncodeIncidentWindow(Around(first_)) + '\n';
    if (firstAdd_ && firstAdd_ != first_) data += EncodeIncidentWindow(Around(firstAdd_)) + '\n';
    data += details_;
    if (logDir_.empty()) return false;
    CreateDirectoryW(logDir_.c_str(), nullptr);
    const std::wstring target = logDir_ + L"\\" + stem_ + L".txt";
    if (!WriteIncidentFile(target, data)) {
        LogLines("incident", details_, true);  // existing session log as a fallback
        return false;
    }
    dirty_ = false;
    seedrecover::LogFileInfo("vss diag: incident saved " + ToUtf8(stem_));
    return true;
}

void HotBackupIncident::CollectEvents() {
    if (!first_ || logDir_.empty()) return;
    Commit();
    std::vector<IncidentWindow> windows{Around(first_)};
    if (firstAdd_ && firstAdd_ != first_) windows.push_back(Around(firstAdd_));
    std::string data = "[incident-events] record=" + ToUtf8(stem_) +
                       ".txt captured_after_request_cleanup=true\n";
    data += QueryEvents(windows, 6000);
    if (WriteIncidentFile(logDir_ + L"\\" + stem_ + L"-events.log", data))
        seedrecover::PruneLogDirToBudget(logDir_, 32ull << 20, 24ull << 20);
}

std::string CollectDiagnostics(const std::wstring& source,
                               const std::vector<std::wstring>& logDirs) {
    // Query the original episode before vssadmin list writers can create new
    // activity. Current provider/space/writer state is explicitly separate.
    std::string out = CollectIncidentHistory(logDirs);
    out += "\n=== Current VSS environment (not the incident) ===\n";
    out += Collect(source, true);
    return out;
}

void LogEnvironment(const std::wstring& source) {
    const std::string report = Collect(source, false);
    LogLines("env", report, false);
}

}  // namespace vss
