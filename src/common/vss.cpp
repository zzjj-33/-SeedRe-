#include "common/i18n.h"
#include "vss.h"
#include <windows.h>
#include <objbase.h>
#include <vsbackup.h>
#include <winternl.h>
using seedrecover::Tr;
#include "common/wait.h"
#include "logger.h"
#include "vss_diag.h"

#include <algorithm>
#include <array>
#include <cwctype>
#include <string>
#include <vector>

using seedrecover::LogError;
using seedrecover::LogInfo;
using seedrecover::LogWarn;

namespace vss {
namespace {

struct SvcSpec {
    const wchar_t* name;
    const wchar_t* cn;
    const wchar_t* disp;
    const char* log;
};

bool QueryState(SC_HANDLE h, DWORD* state, DWORD* pid = nullptr) {
    SERVICE_STATUS_PROCESS s = {};
    DWORD need = 0;
    if (!QueryServiceStatusEx(h, SC_STATUS_PROCESS_INFO,
                              reinterpret_cast<LPBYTE>(&s), sizeof(s), &need))
        return false;
    *state = s.dwCurrentState;
    if (pid) *pid = s.dwProcessId;
    return true;
}

bool WaitState(SC_HANDLE h, DWORD want, DWORD timeout_ms) {
    return seedrecover::WaitServiceState(h, want, timeout_ms);
}

std::wstring FixHint(const SvcSpec& s) {
    std::wstring t = Tr(L"处理（任选其一，在管理员窗口操作）：\r\n");
    t += Tr(L"  1) Win+R 输入 services.msc → 找到「");
    t += s.disp;
    t += Tr(L"」→ 启动类型改为「手动」→ 点「启动」\r\n");
    t += Tr(L"  2) 命令行执行：sc config ");
    t += s.name;
    t += L" start= demand && sc start ";
    t += s.name;
    return t;
}

std::wstring Head() { return Tr(L"备份前检查失败："); }

std::array<SvcSpec, 2> SpecList() {
    return {{{L"VSS", Tr(L"卷影复制服务(VSS)"), L"Volume Shadow Copy", "vss"},
             {L"swprv", Tr(L"影子副本提供程序(swprv)"),
              L"Microsoft Software Shadow Copy Provider", "swprv"}}};
}

using CreateVssFn = HRESULT(STDAPICALLTYPE*)(IVssBackupComponents**);
using FreePropsFn = void(APIENTRY*)(VSS_SNAPSHOT_PROP*);

constexpr HRESULT kRpcChangedMode = static_cast<HRESULT>(0x80010106L);
constexpr HRESULT kRpcTooLate = static_cast<HRESULT>(0x80010119L);
constexpr HRESULT kVssSnapshotSetInProgress =
    static_cast<HRESULT>(0x80042316L);
constexpr HRESULT kVssAsyncPending = static_cast<HRESULT>(0x00042309L);
constexpr HRESULT kVssAsyncCancelled = static_cast<HRESULT>(0x0004230BL);

const VSS_ID kMicrosoftProvider = {
    0xb5946137, 0x7b9f, 0x4925,
    {0xaf, 0x80, 0x51, 0xab, 0xd6, 0x0b, 0x20, 0xd5}};

std::wstring HrHex(HRESULT hr) {
    wchar_t buf[32] = {};
    swprintf(buf, 32, L"0x%08lX", static_cast<unsigned long>(hr));
    return buf;
}

std::string HrAscii(HRESULT hr) {
    char buf[32] = {};
    snprintf(buf, sizeof(buf), "0x%08lX", static_cast<unsigned long>(hr));
    return buf;
}

// 2026-12-04 用户要求：VSS 关键步骤一步一句日志。成功也记，便于从
// “最后一条 step”直接判断卡在 COM、writer、StartSnapshotSet 还是
// DoSnapshotSet；失败同时保留 HRESULT 与耗时。
std::string ElapsedMs(ULONGLONG since) {
    return std::to_string(GetTickCount64() - since) + "ms";
}

void LogStepOk(const char* step, ULONGLONG since) {
    LogInfo(std::string("vss: step ") + step + " ok " + ElapsedMs(since));
}

void LogStepFail(const char* step, HRESULT hr, ULONGLONG since) {
    LogWarn(std::string("vss: step ") + step + " failed hr=" + HrAscii(hr) +
            " " + ElapsedMs(since));
}

void LogStepFailText(const char* step, const std::wstring& why,
                     ULONGLONG since) {
    LogWarn(std::string("vss: step ") + step + " failed: " +
            seedrecover::W2U(why) + " " + ElapsedMs(since));
}

bool WaitAsync(IVssAsync* async, DWORD timeout_ms, HRESULT* result,
               std::wstring& err) {
    if (!async) {
        err = L"VSS returned no async object";
        if (result) *result = E_FAIL;
        return false;
    }
    HRESULT hr = async->Wait(timeout_ms);
    if (FAILED(hr)) {
        async->Cancel();
        async->Release();
        err = L"async wait failed " + HrHex(hr);
        if (result) *result = hr;
        return false;
    }
    HRESULT final_hr = S_OK;
    INT reserved = 0;
    hr = async->QueryStatus(&final_hr, &reserved);
    async->Release();
    if (FAILED(hr)) {
        err = L"async query failed " + HrHex(hr);
        if (result) *result = hr;
        return false;
    }
    if (final_hr == kVssAsyncPending || final_hr == kVssAsyncCancelled ||
        FAILED(final_hr)) {
        err = L"async operation failed " + HrHex(final_hr);
        if (result) *result = final_hr;
        return false;
    }
    if (result) *result = final_hr;
    return true;
}

bool IsWindows8OrLater() {
    using RtlGetVersionFn = LONG(WINAPI*)(PRTL_OSVERSIONINFOW);
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    auto fn = reinterpret_cast<RtlGetVersionFn>(
        reinterpret_cast<void*>(GetProcAddress(ntdll, "RtlGetVersion")));
    RTL_OSVERSIONINFOW vi = {};
    vi.dwOSVersionInfoSize = sizeof(vi);
    if (fn && fn(&vi) == 0) {
        return vi.dwMajorVersion > 6 ||
               (vi.dwMajorVersion == 6 && vi.dwMinorVersion >= 2);
    }
    return false;
}

struct ComSecurity {
    HRESULT result;
    DWORD impersonation;
    DWORD capabilities;
};

const ComSecurity& InitComSecurity() {
    static const ComSecurity security = [] {
        const bool win8 = IsWindows8OrLater();
        const DWORD imp = win8 ? RPC_C_IMP_LEVEL_IMPERSONATE
                               : RPC_C_IMP_LEVEL_IDENTIFY;
        const DWORD caps = win8 ? EOAC_STATIC_CLOAKING : EOAC_NONE;
        HRESULT hr = CoInitializeSecurity(
            nullptr, -1, nullptr, nullptr, RPC_C_AUTHN_LEVEL_PKT_PRIVACY,
            imp, nullptr, caps, nullptr);
        LogInfo("vss: CoInitializeSecurity hr=" + HrAscii(hr) +
                " requested_authn=PKT_PRIVACY requested_imp=" +
                std::to_string(imp) + " requested_caps=" + std::to_string(caps) +
                (hr == kRpcTooLate ? " (existing process policy, not applied)" : ""));
        if (FAILED(hr) && hr != kRpcTooLate)
            LogWarn("vss: CoInitializeSecurity failed hr=" + HrAscii(hr));
        return ComSecurity{hr, imp, caps};
    }();
    return security;
}

// 轻量 VSS COM 就绪探针：只做 Create/InitializeForBackup/SetContext，不建快照。
// 服务刚 RUNNING 时 COM 端可能还没准备好；条件满足即返回，不必固定睡 800ms。
bool CreateComponentsOnce() {
    HMODULE dll = LoadLibraryW(L"vssapi.dll");
    if (!dll) return false;
    CreateVssFn create = reinterpret_cast<CreateVssFn>(reinterpret_cast<void*>(
        GetProcAddress(dll, "CreateVssBackupComponentsInternal")));
    if (!create)
        create = reinterpret_cast<CreateVssFn>(reinterpret_cast<void*>(
            GetProcAddress(dll,
                           "?CreateVssBackupComponents@@YAJPEAPEAVIVssBackupComponents@@@Z")));
    if (!create)
        create = reinterpret_cast<CreateVssFn>(reinterpret_cast<void*>(
            GetProcAddress(dll,
                           "?CreateVssBackupComponents@@YGJPAPAVIVssBackupComponents@@@Z")));
    bool ok = false;
    if (create) {
        IVssBackupComponents* vss = nullptr;
        if (SUCCEEDED(create(&vss)) && vss) {
            HRESULT hr = vss->InitializeForBackup(nullptr);
            if (SUCCEEDED(hr)) hr = vss->SetContext(VSS_CTX_BACKUP);
            ok = SUCCEEDED(hr);
            vss->Release();
        }
    }
    FreeLibrary(dll);
    return ok;
}

bool WaitForComReady(DWORD timeout_ms) {
    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (hr == RPC_E_CHANGED_MODE) return true;  // 已有其它 apartment，交给真实路径
    if (FAILED(hr)) return true;
    InitComSecurity();
    const bool ok =
        seedrecover::WaitUntil(CreateComponentsOnce, timeout_ms, 20, 250);
    CoUninitialize();
    return ok;
}

// VSS 请求者应显式启用备份/还原特权：管理员令牌里这些特权默认是“已分配但
// 未启用”。wimlib 在自己的 global_init 里会启用，但本程序的 WimEngine 是在
// VSS 快照之后才构造的；Dism++ 等请求者则在建快照前启用。现场第三方 provider
// 可能在 AddToSnapshotSet 阶段按调用方特权做访问检查。
void EnableBackupPrivileges() {
    HANDLE tok = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(),
                          TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &tok))
        return;
    struct Priv {
        const wchar_t* name;
        const char* log;
    };
    const Priv kPrivs[] = {
        {SE_BACKUP_NAME, "SeBackupPrivilege"},
        {SE_RESTORE_NAME, "SeRestorePrivilege"},
    };
    for (const Priv& p : kPrivs) {
        TOKEN_PRIVILEGES tp = {};
        tp.PrivilegeCount = 1;
        if (!LookupPrivilegeValueW(nullptr, p.name, &tp.Privileges[0].Luid))
            continue;
        tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
        SetLastError(ERROR_SUCCESS);
        AdjustTokenPrivileges(tok, FALSE, &tp, 0, nullptr, nullptr);
        if (GetLastError() == ERROR_NOT_ALL_ASSIGNED)
            LogWarn(std::string("vss: privilege not held: ") + p.log);
    }
    CloseHandle(tok);
}

bool EnsureCom(bool* owned, std::wstring& err, HRESULT& hr) {
    hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (hr == kRpcChangedMode) {
        *owned = false;
        LogWarn("vss: COM already initialized in another apartment");
    } else if (FAILED(hr)) {
        err = L"CoInitializeEx failed " + HrHex(hr);
        return false;
    } else {
        *owned = true;
    }
    return true;
}

bool ResolveVolume(const std::wstring& source, std::wstring& volume,
                   std::wstring& mountPoint, std::wstring& relative,
                   std::wstring& err, DWORD& win32) {
    std::wstring path = source;
    for (wchar_t& c : path) {
        if (c == L'/') c = L'\\';
    }
    if (path.size() < 3 || path[1] != L':' || path[2] != L'\\') {
        wchar_t full[32768] = {};
        DWORD n = GetFullPathNameW(path.c_str(), 32768, full, nullptr);
        if (n == 0 || n >= 32768) {
            win32 = n == 0 ? GetLastError() : ERROR_BUFFER_OVERFLOW;
            err = L"cannot resolve path: " + path;
            return false;
        }
        path.assign(full, n);
        for (wchar_t& c : path) {
            if (c == L'/') c = L'\\';
        }
    }
    DWORD attr = GetFileAttributesW(path.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES ||
        !(attr & FILE_ATTRIBUTE_DIRECTORY)) {
        win32 = attr == INVALID_FILE_ATTRIBUTES ? GetLastError() : ERROR_DIRECTORY;
        err = L"source is not a directory: " + path;
        return false;
    }
    wchar_t mount[MAX_PATH] = {};
    if (!GetVolumePathNameW(path.c_str(), mount, MAX_PATH)) {
        win32 = GetLastError();
        err = L"GetVolumePathName failed for " + path + L" (error " +
              std::to_wstring(win32) + L")";
        return false;
    }
    wchar_t vol[MAX_PATH] = {};
    if (!GetVolumeNameForVolumeMountPointW(mount, vol, MAX_PATH)) {
        win32 = GetLastError();
        err = L"GetVolumeNameForVolumeMountPoint failed for " +
              std::wstring(mount) + L" (error " +
              std::to_wstring(win32) + L")";
        return false;
    }
    const std::wstring mp = mount;
    if (path.size() < mp.size() ||
        _wcsnicmp(path.c_str(), mp.c_str(), mp.size()) != 0) {
        win32 = ERROR_INVALID_NAME;
        err = L"source is outside its volume mount point: " + path;
        return false;
    }
    volume = vol;
    // AddToSnapshotSet 同时接受盘符根/挂载点与卷 GUID 路径；wimlib、Dism++
    // 等成熟请求者传的是盘符根（C:\）。部分第三方 provider/过滤驱动只对
    // 盘符形式稳定，传 GUID 路径可能返回 0x8004230F（提供程序异常）。
    // 这里保留 GUID 仅作日志身份，实际加入快照集用挂载点。
    mountPoint = mp;
    relative = path.substr(mp.size());
    while (!relative.empty() &&
           (relative.back() == L'\\' || relative.back() == L'/'))
        relative.pop_back();
    return true;
}

}  // namespace

std::wstring BuildSnapshotSource(const std::wstring& devicePath,
                                 const std::wstring& relative) {
    if (devicePath.empty()) return std::wstring();
    std::wstring base = devicePath;
    while (!base.empty() &&
           (base.back() == L'\\' || base.back() == L'/'))
        base.pop_back();
    std::wstring rel = relative;
    while (!rel.empty() && (rel.front() == L'\\' || rel.front() == L'/'))
        rel.erase(rel.begin());
    while (!rel.empty() && (rel.back() == L'\\' || rel.back() == L'/'))
        rel.pop_back();
    for (wchar_t& c : rel) {
        if (c == L'/') c = L'\\';
    }
    if (rel.empty()) return base + L"\\";
    return base + L"\\" + rel + L"\\";
}

struct Snapshot::Impl {
    IVssBackupComponents* vss = nullptr;
    HMODULE vssapi = nullptr;
    FreePropsFn freeProps = nullptr;
    VSS_ID snapshotId = {};
    VSS_ID snapshotSetId = {};
    bool comOwned = false;
    bool setStarted = false;
    bool hasSnapshot = false;
    bool prepared = false;
    bool snapshotDone = false;
    bool writerAware = false;
    bool microsoftProvider = false;
    std::wstring devicePath;
    long lastHresult = 0;
};

Snapshot::Snapshot() : impl_(new Impl()) {}

Snapshot::~Snapshot() {
    Reset();
    delete impl_;
}

void Snapshot::Reset(bool backupCompleted) {
    if (!impl_) return;
    if (impl_->vss) {
        if (backupCompleted && impl_->writerAware && impl_->prepared && impl_->snapshotDone) {
            IVssAsync* async = nullptr;
            HRESULT hr = impl_->vss->BackupComplete(&async);
            if (SUCCEEDED(hr)) {
                std::wstring err;
                HRESULT final_hr = S_OK;
                if (!WaitAsync(async, 60000, &final_hr, err)) {
                    LogWarn("vss: BackupComplete: " + seedrecover::W2U(err));
                    leaveServicesRunning_ = true;
                    LogInfo("vss: AbortBackup hr=" + HrAscii(impl_->vss->AbortBackup()));
                }
            } else {
                LogWarn("vss: BackupComplete failed hr=" + HrAscii(hr));
                leaveServicesRunning_ = true;
                LogInfo("vss: AbortBackup hr=" + HrAscii(impl_->vss->AbortBackup()));
            }
        } else if (impl_->prepared || (impl_->setStarted && !impl_->snapshotDone)) {
            // 卷影集已经开始，但还没走到 PrepareForBackup/DoSnapshotSet 就失败了。
            // 如果只是 Release，VSS 可能仍认为上一轮创建“进行中”，下一次
            // StartSnapshotSet 会直接报 0x80042316，把后面的回退组合全部挡死。
            // 只中止自己的请求，不能以重启共享服务代替清理。
            HRESULT hr = impl_->vss->AbortBackup();
            LogInfo("vss: AbortBackup hr=" + HrAscii(hr));
            if (FAILED(hr)) leaveServicesRunning_ = true;
        }
        if (impl_->hasSnapshot) {
            LONG deleted = 0;
            VSS_ID nondeleted = {};
            HRESULT hr = impl_->vss->DeleteSnapshots(
                impl_->snapshotId, VSS_OBJECT_SNAPSHOT, TRUE, &deleted,
                &nondeleted);
            if (FAILED(hr)) {
                LogWarn("vss: DeleteSnapshots failed hr=" + HrAscii(hr));
                // Abort/auto-release can already have removed our own ID.
                if (hr != static_cast<HRESULT>(0x80042308L))
                    leaveServicesRunning_ = true;
            } else
                LogInfo("vss: DeleteSnapshots removed=" + std::to_string(deleted));
        }
        impl_->vss->Release();
        impl_->vss = nullptr;
    }
    if (impl_->vssapi) {
        FreeLibrary(impl_->vssapi);
        impl_->vssapi = nullptr;
    }
    if (impl_->comOwned) {
        CoUninitialize();
        impl_->comOwned = false;
    }
    impl_->freeProps = nullptr;
    impl_->snapshotId = {};
    impl_->snapshotSetId = {};
    impl_->setStarted = false;
    impl_->hasSnapshot = false;
    impl_->prepared = false;
    impl_->snapshotDone = false;
    impl_->writerAware = false;
    impl_->microsoftProvider = false;
    impl_->devicePath.clear();
    impl_->lastHresult = 0;
}

bool Snapshot::valid() const {
    return impl_ && impl_->hasSnapshot && !impl_->devicePath.empty();
}

const std::wstring& Snapshot::devicePath() const {
    static const std::wstring empty;
    return impl_ ? impl_->devicePath : empty;
}

bool Snapshot::writerAware() const { return impl_ && impl_->writerAware; }
bool Snapshot::microsoftProvider() const {
    return impl_ && impl_->microsoftProvider;
}
long Snapshot::lastHresult() const { return impl_ ? impl_->lastHresult : 0; }

bool Snapshot::CreateMode(const std::wstring& source, bool writerAware,
                          bool microsoftProvider, std::wstring& shadowSource,
                          std::wstring& err) {
    return CreateModeType(source, writerAware, microsoftProvider, VSS_BT_COPY,
                          shadowSource, err);
}

bool Snapshot::CreateModeType(const std::wstring& source, bool writerAware,
                              bool microsoftProvider, long backupType,
                              std::wstring& shadowSource, std::wstring& err,
                              bool useContext, bool gatherWriters,
                              bool bootableSystemState, HotBackupIncident* incident) {
    const ULONGLONG tChain = GetTickCount64();
    ULONGLONG t = tChain;
    Reset();
    shadowSource.clear();
    err.clear();
    EnableBackupPrivileges();
    impl_->writerAware = writerAware;
    impl_->microsoftProvider = microsoftProvider;

    std::wstring volume;
    std::wstring mountPoint;
    std::wstring relative;
    const LONG context = writerAware ? static_cast<LONG>(VSS_CTX_BACKUP)
                                     : static_cast<LONG>(VSS_CTX_FILE_SHARE_BACKUP);
    const auto profile = [&] {
        return "[request] context=" + (useContext ? std::to_string(context) : "implicit-default") +
               " provider=" + std::string(microsoftProvider ?
                   "{b5946137-7b9f-4925-af80-51abd60b20d5}" : "GUID_NULL") +
               " writers=" + std::to_string(writerAware) +
               " gather_writers=" + std::to_string(writerAware && gatherWriters) +
               " backup_type=" + std::to_string(backupType) +
               " bootable=" + std::to_string(bootableSystemState) +
               " select_components=0 partial_files=0";
    };
    DWORD win32 = ERROR_SUCCESS;
    if (!ResolveVolume(source, volume, mountPoint, relative, err, win32)) {
        if (incident) incident->Observe("resolve-volume", win32, profile(), "win32");
        impl_->lastHresult = HRESULT_FROM_WIN32(win32);
        LogStepFailText("resolve-volume", err, t);
        return false;
    }
    LogStepOk("resolve-volume", t);
    t = GetTickCount64();

    HRESULT comInit = E_FAIL;
    if (!EnsureCom(&impl_->comOwned, err, comInit)) {
        if (incident) incident->Observe("CoInitializeEx", comInit, profile());
        impl_->lastHresult = comInit;
        LogStepFailText("com-init", err, t);
        return false;
    }
    const ComSecurity& security = InitComSecurity();
    const char* factory = "CreateVssBackupComponentsInternal";
    std::string asyncOutcome;
    auto observe = [&](const char* step, long code, const char* kind = "hresult") {
        if (!incident) return;
        wchar_t set[48] = {}, id[48] = {};
        if (impl_->setStarted) StringFromGUID2(impl_->snapshotSetId, set, 48);
        if (impl_->hasSnapshot) StringFromGUID2(impl_->snapshotId, id, 48);
        const std::wstring root = SanitizeVssEventText(mountPoint);
        incident->Observe(step, code, profile() + " mount=" + seedrecover::W2U(root) +
            " volume=" + seedrecover::W2U(volume) +
            " set_id=" + seedrecover::W2U(set) + " snapshot_id=" + seedrecover::W2U(id) +
            " elapsed=" + ElapsedMs(t) + "\n[com] CoInitializeEx_MTA=" + HrAscii(comInit) +
            " CoInitializeSecurity=" + HrAscii(security.result) +
            " requested_authn=PKT_PRIVACY requested_imp=" + std::to_string(security.impersonation) +
            " requested_caps=" + std::to_string(security.capabilities) +
            " policy=" + (security.result == kRpcTooLate ? "preexisting" :
                          SUCCEEDED(security.result) ? "applied" : "unknown") +
            " factory=" + factory + (asyncOutcome.empty() ? "" : "\n[async] " + asyncOutcome), kind);
    };
    LogStepOk("com-init", t);
    t = GetTickCount64();

    impl_->vssapi = LoadLibraryW(L"vssapi.dll");
    if (!impl_->vssapi) {
        win32 = GetLastError();
        observe("load-vssapi", win32, "win32");
        err = L"cannot load vssapi.dll";
        LogStepFailText("load-vssapi", err, t);
        Reset();
        impl_->lastHresult = HRESULT_FROM_WIN32(win32);
        return false;
    }
    CreateVssFn create =
        reinterpret_cast<CreateVssFn>(reinterpret_cast<void*>(GetProcAddress(
            impl_->vssapi, "CreateVssBackupComponentsInternal")));
    if (!create) {
        factory = "CreateVssBackupComponents-x64-export";
        create = reinterpret_cast<CreateVssFn>(reinterpret_cast<void*>(GetProcAddress(
            impl_->vssapi,
            "?CreateVssBackupComponents@@YAJPEAPEAVIVssBackupComponents@@@Z")));
    }
    if (!create) {
        factory = "CreateVssBackupComponents-x86-export";
        create = reinterpret_cast<CreateVssFn>(reinterpret_cast<void*>(GetProcAddress(
            impl_->vssapi,
            "?CreateVssBackupComponents@@YGJPAPAVIVssBackupComponents@@@Z")));
    }
    impl_->freeProps = reinterpret_cast<FreePropsFn>(reinterpret_cast<void*>(GetProcAddress(
        impl_->vssapi, "VssFreeSnapshotPropertiesInternal")));
    if (!impl_->freeProps) {
        impl_->freeProps = reinterpret_cast<FreePropsFn>(reinterpret_cast<void*>(GetProcAddress(
            impl_->vssapi, "VssFreeSnapshotProperties")));
    }
    if (!create || !impl_->freeProps) {
        observe("vssapi-exports", ERROR_PROC_NOT_FOUND, "win32");
        err = L"vssapi exports not found";
        LogStepFailText("vssapi-exports", err, t);
        Reset();
        impl_->lastHresult = HRESULT_FROM_WIN32(ERROR_PROC_NOT_FOUND);
        return false;
    }
    LogStepOk("vssapi-exports", t);
    t = GetTickCount64();

    IVssBackupComponents* vss = nullptr;
    HRESULT hr = create(&vss);
    if (FAILED(hr) || !vss) {
        if (SUCCEEDED(hr)) hr = E_UNEXPECTED;
        observe("CreateVssBackupComponents", hr);
        err = L"CreateVssBackupComponents failed " + HrHex(hr);
        LogStepFail("create-components", hr, t);
        Reset();
        impl_->lastHresult = static_cast<long>(hr);
        return false;
    }
    impl_->vss = vss;
    LogStepOk("create-components", t);

    auto fail = [&](const wchar_t* step, HRESULT step_hr, ULONGLONG since) {
        observe(seedrecover::W2U(step).c_str(), step_hr);
        err = std::wstring(step) + L" failed " + HrHex(step_hr);
        LogWarn(std::string("vss: step ") + seedrecover::W2U(step) +
                " failed hr=" + HrAscii(step_hr) + " " + ElapsedMs(since));
        Reset();
        impl_->lastHresult = static_cast<long>(step_hr);
        return false;
    };

    t = GetTickCount64();
    hr = vss->InitializeForBackup(nullptr);
    if (FAILED(hr)) return fail(L"InitializeForBackup", hr, t);
    LogStepOk("InitializeForBackup", t);

    t = GetTickCount64();
    if (useContext) {
        hr = vss->SetContext(context);
        if (FAILED(hr)) return fail(L"SetContext", hr, t);
        LogStepOk("SetContext", t);
    } else {
        LogStepOk("SetContext skipped (default)", t);
    }

    t = GetTickCount64();
    hr = vss->SetBackupState(FALSE, bootableSystemState,
                             static_cast<VSS_BACKUP_TYPE>(backupType), FALSE);
    if (FAILED(hr)) return fail(L"SetBackupState", hr, t);
    LogStepOk("SetBackupState", t);

    if (writerAware && gatherWriters) {
        t = GetTickCount64();
        LogInfo("vss: step GatherWriterMetadata begin");
        IVssAsync* async = nullptr;
        hr = vss->GatherWriterMetadata(&async);
        if (FAILED(hr)) return fail(L"GatherWriterMetadata", hr, t);
        HRESULT final_hr = S_OK;
        std::wstring waitErr;
        if (!WaitAsync(async, 120000, &final_hr, waitErr)) {
            asyncOutcome = seedrecover::W2U(waitErr);
            return fail(L"GatherWriterMetadata", final_hr, t);
        }
        LogStepOk("GatherWriterMetadata", t);
    }

    t = GetTickCount64();
    hr = vss->StartSnapshotSet(&impl_->snapshotSetId);
    if (FAILED(hr)) return fail(L"StartSnapshotSet", hr, t);
    impl_->setStarted = true;
    LogStepOk("StartSnapshotSet", t);

    t = GetTickCount64();
    VSS_ID provider = microsoftProvider ? kMicrosoftProvider : GUID_NULL;
    LogInfo("vss: step AddToSnapshotSet begin volume=" +
            seedrecover::W2U(mountPoint) + " guid=" + seedrecover::W2U(volume) +
            " provider=" +
            std::string(microsoftProvider ? "microsoft" : "default"));
    hr = vss->AddToSnapshotSet(&mountPoint[0], provider, &impl_->snapshotId);
    if (FAILED(hr)) return fail(L"AddToSnapshotSet", hr, t);
    impl_->hasSnapshot = true;
    LogStepOk("AddToSnapshotSet", t);

    // 默认 context 的 compat 模式必须 Prepare；显式 FILE_SHARE_BACKUP
    // （no-writers）在部分系统上 Prepare 会返回 VSS_E_BAD_STATE，保持旧行为
    // 跳过，交给 DoSnapshotSet 或下一模式。
    if (writerAware || !useContext) {
        t = GetTickCount64();
        LogInfo("vss: step PrepareForBackup begin");
        IVssAsync* prepareAsync = nullptr;
        hr = vss->PrepareForBackup(&prepareAsync);
        if (FAILED(hr)) return fail(L"PrepareForBackup", hr, t);
        HRESULT prepareHr = S_OK;
        std::wstring prepareErr;
        if (!WaitAsync(prepareAsync, 120000, &prepareHr, prepareErr)) {
            asyncOutcome = seedrecover::W2U(prepareErr);
            return fail(L"PrepareForBackup", prepareHr, t);
        }
        impl_->prepared = true;
        LogStepOk("PrepareForBackup", t);
    }

    t = GetTickCount64();
    LogInfo("vss: step DoSnapshotSet begin");
    IVssAsync* async = nullptr;
    hr = vss->DoSnapshotSet(&async);
    if (FAILED(hr)) return fail(L"DoSnapshotSet", hr, t);
    HRESULT final_hr = S_OK;
    std::wstring waitErr;
    if (!WaitAsync(async, 180000, &final_hr, waitErr)) {
        asyncOutcome = seedrecover::W2U(waitErr);
        return fail(L"DoSnapshotSet", final_hr, t);
    }
    impl_->snapshotDone = true;
    LogStepOk("DoSnapshotSet", t);

    t = GetTickCount64();
    VSS_SNAPSHOT_PROP props = {};
    hr = vss->GetSnapshotProperties(impl_->snapshotId, &props);
    if (FAILED(hr)) {
        if (props.m_pwszSnapshotDeviceObject)
            impl_->freeProps(&props);
        return fail(L"GetSnapshotProperties", hr, t);
    }
    std::wstring device;
    if (props.m_pwszSnapshotDeviceObject)
        device = props.m_pwszSnapshotDeviceObject;
    impl_->freeProps(&props);
    if (device.empty() || device.rfind(L"\\\\?\\", 0) != 0) {
        observe("snapshot-device-path", E_UNEXPECTED);
        err = L"unexpected snapshot device path: " + device;
        LogStepFailText("snapshot-device-path", err, t);
        impl_->lastHresult = static_cast<long>(E_UNEXPECTED);
        Reset();
        impl_->lastHresult = static_cast<long>(E_UNEXPECTED);
        return false;
    }
    LogStepOk("GetSnapshotProperties", t);

    impl_->devicePath = device;
    shadowSource = BuildSnapshotSource(device, relative);
    if (shadowSource.empty()) {
        observe("build-snapshot-source", E_UNEXPECTED);
        err = L"empty snapshot source path";
        LogStepFailText("build-snapshot-source", err, t);
        impl_->lastHresult = static_cast<long>(E_UNEXPECTED);
        Reset();
        impl_->lastHresult = static_cast<long>(E_UNEXPECTED);
        return false;
    }
    err.clear();
    LogInfo("vss: snapshot chain ok " + ElapsedMs(tChain) +
            " mode=" + std::string(writerAware ? "writers" : "no-writers") +
            " provider=" + std::string(microsoftProvider ? "microsoft" : "default") +
            " backupType=" + std::to_string(backupType) +
            " device=" + seedrecover::W2U(device));
    return true;
}

bool Snapshot::Create(const std::wstring& source, std::wstring& shadowSource,
                      std::wstring& err,
                      const std::function<bool()>& cancelled,
                      HotBackupIncident* incident) {
    struct Mode {
        bool writers;
        bool microsoft;
        const char* label;
        long backupType;
        bool defaultContext = false;
    };
    // Keep the existing compatibility profiles; none is a reason to restart SCM services.
    static const Mode modes[] = {
        {true, true, "microsoft+writers", VSS_BT_COPY},
        {false, true, "microsoft+no-writers", VSS_BT_COPY},
        {true, false, "default+writers", VSS_BT_COPY},
        {false, false, "default+no-writers", VSS_BT_COPY},
        {true, true, "microsoft+writers+full", VSS_BT_FULL},
        {false, true, "microsoft+no-writers+full", VSS_BT_FULL},
        {false, false, "compat", VSS_BT_COPY, true},
    };
    err.clear();
    std::wstring firstRealErr;
    long firstRealHr = 0;
    leaveServicesRunning_ = false;
    LogInfo("vss: snapshot attempts begin source=" + seedrecover::W2U(source));
    const ULONGLONG tAll = GetTickCount64();
    for (const auto& mode : modes) {
        if (cancelled && cancelled()) {
            err = Tr(L"已取消（用户终止）");
            LogInfo("vss: cancelled by user before next snapshot mode");
            return false;
        }
        std::wstring attemptErr;
        const ULONGLONG tAttempt = GetTickCount64();
        LogInfo(std::string("vss: attempt ") + mode.label +
                " begin backupType=" + (mode.backupType == VSS_BT_COPY ? "copy" : "full"));
        if (CreateModeType(source, mode.writers, mode.microsoft, mode.backupType,
                           shadowSource, attemptErr, !mode.defaultContext,
                           !mode.defaultContext, true, incident)) {
            LogInfo(std::string("vss: attempt ") + mode.label + " ok " +
                    ElapsedMs(tAttempt) + " total=" + ElapsedMs(tAll));
            return true;
        }
        if (incident) incident->Commit();
        const long hr = impl_->lastHresult;
        LogWarn(std::string("vss: attempt ") + mode.label + " failed after " +
                ElapsedMs(tAttempt) + " hr=" + HrAscii(static_cast<HRESULT>(hr)) +
                ": " + seedrecover::W2U(attemptErr));
        err = attemptErr;
        const bool inProgress = hr == static_cast<long>(kVssSnapshotSetInProgress);
        if (!inProgress && firstRealErr.empty()) {
            firstRealErr = attemptErr;
            firstRealHr = hr;
        }
        if (inProgress) leaveServicesRunning_ = true;
        // Another requester can own the active snapshot set. Also stop if cleanup
        // did not confirm that our requester was safely aborted.
        if (leaveServicesRunning_) {
            LogInfo("vss: no further modes; shared requester busy or cleanup uncertain");
            break;
        }
    }
    const long lastAttemptHr = impl_->lastHresult;
    if (!firstRealErr.empty()) {
        err = firstRealErr;
        impl_->lastHresult = firstRealHr;
    }
    if (err.empty())
        err = L"no VSS mode was attempted";
    LogWarn("vss: snapshot chain failed total=" + ElapsedMs(tAll) +
            " firstReal=" + HrAscii(static_cast<HRESULT>(firstRealHr)) +
            " lastAttempt=" + HrAscii(static_cast<HRESULT>(lastAttemptHr)));
    err = Tr(L"创建 VSS 快照失败：") + err;
    const std::wstring hint = HresultHint(impl_->lastHresult);
    if (!hint.empty()) err += L"\n" + hint;
    return false;
}

std::wstring HresultHint(long hr) {
    switch (static_cast<unsigned long>(hr)) {
    case 0x8004230FUL:
        return Tr(L"卷影复制提供程序返回异常（0x8004230F）。这不等于服务未启动。需要完成备份时，可以用「重启后备份」。");
    case 0x80042316UL:
        return Tr(L"卷影复制仍在忙（0x80042316）。可等其他备份结束后再试，程序不会重启共享服务。");
    case 0x80042306UL:
        return Tr(L"卷影提供程序拒绝了本次快照（0x80042306）。请重启电脑后重试，或改用「更多功能 >>」里的「重启后备份」。");
    case 0x80070005UL:
        return Tr(L"创建卷影副本需要管理员权限（0x80070005）。请以管理员身份运行后重试。");
    default:
        return std::wstring();
    }
}

void EnsureComSecurity() { InitComSecurity(); }

bool Probe(const std::wstring& source, std::vector<ProbeResult>& results,
           std::wstring& err) {
    results.clear();
    struct Mode {
        bool writerAware;
        bool microsoftProvider;
        const wchar_t* label;
    };
    static const Mode modes[] = {
        {true, true, L"Microsoft provider + writers"},
        {false, true, L"Microsoft provider + no writers"},
        {true, false, L"default provider + writers"},
        {false, false, L"default provider + no writers"},
    };
    for (const Mode& mode : modes) {
        Snapshot snapshot;
        ProbeResult result;
        result.mode = mode.label;
        result.ok = snapshot.CreateMode(source, mode.writerAware,
                                        mode.microsoftProvider,
                                        result.devicePath, result.error);
        result.hresult = snapshot.lastHresult();
        results.push_back(result);
    }
    {
        // 与 wimlib-imagex 相同的顺序：默认 context/provider、bootable=TRUE。
        Snapshot snapshot;
        ProbeResult result;
        result.mode = L"compat (wimlib-order)";
        result.ok = snapshot.CreateModeType(
            source, false, false, VSS_BT_COPY, result.devicePath,
            result.error, /*useContext=*/false, /*gatherWriters=*/false,
            /*bootableSystemState=*/true);
        result.hresult = snapshot.lastHresult();
        results.push_back(result);
    }
    err.clear();
    return true;
}

bool BackupGuard::Ensure(std::wstring& err, HotBackupIncident* incident) {
    err.clear();
    auto observe = [&](const char* step, DWORD code, const char* service = "-") {
        if (incident) incident->Observe(step, code,
            std::string("[precheck] service=") + service, "win32");
    };

    BOOL wow = FALSE;
    if (IsWow64Process(GetCurrentProcess(), &wow) && wow) {
        observe("precheck-wow64", ERROR_NOT_SUPPORTED);
        err = Head() + Tr(L"当前以 32 位程序运行在 64 位 Windows 上。\r\n" L"wimlib 的卷影快照不支持 WOW64 模式，热备份必然失败（rc=89）。\r\n" L"请改用安装目录 x64\\ 下的 64 位程序后重试。");
        LogError("vss precheck: 32-bit process on 64-bit OS (WoW64), snapshot unsupported");
        return false;
    }

    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!scm) {
        const DWORD e = GetLastError();
        observe("precheck-open-scm", e);
        err = Head() + Tr(L"无法打开服务控制管理器（错误 ") +
              std::to_wstring(e) + Tr(L"）。");
        return false;
    }

    bool ok = true;
    bool startedAny = false;
    const auto specs = SpecList();
    for (size_t i = 0; i < specs.size() && ok; ++i) {
        const SvcSpec& s = specs[i];
        // A working service need not grant this requester START or STOP access.
        SC_HANDLE h = OpenServiceW(scm, s.name, SERVICE_QUERY_STATUS);
        if (!h) {
            DWORD e = GetLastError();
            observe("precheck-open-service-query", e, s.log);
            if (e == ERROR_SERVICE_DOES_NOT_EXIST)
                err = Head() + Tr(L"系统缺少服务「") + s.cn +
                      Tr(L"」（服务不存在），无法创建卷影快照。\r\n" L"（精简/封装版 Windows 可能删除了它；不修复则备份必报 " L"rc=89: Unable to create a filesystem snapshot。）");
            else
                err = Head() + Tr(L"无法打开服务「") + s.cn + Tr(L"」（错误 ") +
                      std::to_wstring(e) + Tr(L"）。");
            ok = false;
            break;
        }
        DWORD st = 0;
        if (!QueryState(h, &st)) {
            const DWORD e = GetLastError();
            observe("precheck-query-service-status", e, s.log);
            err = Head() + Tr(L"读取服务「") + s.cn + Tr(L"」状态失败（错误 ") +
                  std::to_wstring(e) + Tr(L"）。");
            CloseServiceHandle(h);
            ok = false;
            break;
        }
        if (st == SERVICE_RUNNING || st == SERVICE_START_PENDING) {
            LogInfo(std::string("vss precheck: ") + s.log + " already running or starting");
            if (st == SERVICE_START_PENDING && !WaitState(h, SERVICE_RUNNING, 30000)) {
                observe("precheck-wait-existing-start", ERROR_TIMEOUT, s.log);
                err = Head() + Tr(L"服务「") + s.cn +
                      Tr(L"」启动超时（30 秒未进入运行状态），可能被安全软件或策略拦截。\r\n") +
                      FixHint(s);
                ok = false;
            }
            CloseServiceHandle(h);
            continue;
        }
        CloseServiceHandle(h);
        h = OpenServiceW(scm, s.name, SERVICE_QUERY_STATUS | SERVICE_START);
        if (!h) {
            DWORD e = GetLastError();
            observe("precheck-open-service-start", e, s.log);
            err = Head() + Tr(L"无法打开服务「") + s.cn + Tr(L"」（错误 ") +
                  std::to_wstring(e) + Tr(L"）。");
            ok = false;
            break;
        }
        const bool started = StartServiceW(h, 0, nullptr) != FALSE;
        const DWORD startError = started ? ERROR_SUCCESS : GetLastError();
        LogInfo(std::string("vss precheck: start ") + s.log +
                " win32=" + std::to_string(startError));
        if (!started && startError != ERROR_SERVICE_ALREADY_RUNNING) {
            observe("precheck-start-service", startError, s.log);
            if (startError == ERROR_SERVICE_DISABLED)
                err = Head() + Tr(L"服务「") + s.cn +
                      Tr(L"」已被禁用，无法创建卷影快照。\r\n") +
                      FixHint(s);
            else
                err = Head() + Tr(L"启动服务「") + s.cn +
                      Tr(L"」失败（错误 ") + std::to_wstring(startError) +
                      Tr(L"）。\r\n") + FixHint(s);
            ok = false;
        } else if (!WaitState(h, SERVICE_RUNNING, 30000)) {
            observe("precheck-wait-service-running", ERROR_TIMEOUT, s.log);
            err = Head() + Tr(L"服务「") + s.cn +
                  Tr(L"」启动超时（30 秒未进入运行状态），可能被安全软件或策略拦截。\r\n") +
                  FixHint(s);
            ok = false;
        } else if (started) {
            DWORD pid = 0;
            startedAny = true;
            if (QueryState(h, &st, &pid) && st == SERVICE_RUNNING && pid != 0) {
                startedPid_[i] = pid;
                LogInfo(std::string("vss precheck: started ") + s.log +
                        " owned_pid=" + std::to_string(pid));
            } else {
                LogWarn(std::string("vss precheck: started ") + s.log +
                        " but its instance could not be verified; will not stop it");
            }
        } else {
            LogInfo(std::string("vss precheck: ") + s.log + " was started by another requester");
        }
        CloseServiceHandle(h);
    }
    CloseServiceHandle(scm);
    if (ok && startedAny) {
        if (!WaitForComReady(3000))
            LogWarn("vss precheck: COM not ready after 3s; will still try");
        else
            LogInfo("vss precheck: services ready");
    }
    return ok;
}

void BackupGuard::Finish(bool leaveRunning) {
    const unsigned long pids[] = {startedPid_[0], startedPid_[1]};
    startedPid_[0] = startedPid_[1] = 0;
    if (!pids[0] && !pids[1]) return;
    if (leaveRunning) {
        LogInfo("vss: service cleanup skipped; shared requester busy or cleanup uncertain");
        return;
    }
    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!scm) {
        LogWarn("vss: service cleanup could not open SCM");
        return;
    }
    const auto specs = SpecList();
    for (int i = 1; i >= 0; --i) {
        if (!pids[i]) continue;
        const SvcSpec& s = specs[i];
        SC_HANDLE h = OpenServiceW(scm, s.name, SERVICE_QUERY_STATUS | SERVICE_STOP);
        if (!h) {
            LogWarn(std::string("vss: cannot open service for cleanup: ") + s.log +
                    " win32=" + std::to_string(GetLastError()));
            continue;
        }
        DWORD st = 0;
        DWORD pid = 0;
        if (!QueryState(h, &st, &pid) || st != SERVICE_RUNNING || pid != pids[i]) {
            LogInfo(std::string("vss: not stopping ") + s.log + "; instance no longer matches");
        } else {
            SERVICE_STATUS ss = {};
            if (ControlService(h, SERVICE_CONTROL_STOP, &ss) &&
                WaitState(h, SERVICE_STOPPED, 10000))
                LogInfo(std::string("vss precheck: stopped ") + s.log +
                        " after backup (started by this operation)");
            else
                LogWarn(std::string("vss: did not confirm stopped state for ") + s.log);
        }
        CloseServiceHandle(h);
    }
    CloseServiceHandle(scm);
}

BackupGuard::~BackupGuard() { Finish(); }

}  // namespace vss
