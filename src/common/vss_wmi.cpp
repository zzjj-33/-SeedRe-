// WMI Win32_ShadowCopy 回退：让卷影在 WMI/系统提供程序进程里创建，
// 绕开本进程的 COM 安全、令牌特权或 provider 选择差异。
// 只用于 VSS COM 四种组合都失败后的兼容路径；成功创建的卷影由 RAII 删除。
#include "vss.h"

#include <windows.h>
#include <oleauto.h>
#include <wbemidl.h>

#include <string>

#include "common/i18n.h"
#include "logger.h"
#include "process.h"
#include "relocate.h"

namespace vss {
namespace {

template <typename T>
class ComPtr {
public:
    ComPtr() = default;
    ~ComPtr() { reset(); }
    ComPtr(const ComPtr&) = delete;
    ComPtr& operator=(const ComPtr&) = delete;

    T** put() {
        reset();
        return &p_;
    }
    T* get() const { return p_; }
    T* operator->() const { return p_; }
    explicit operator bool() const { return p_ != nullptr; }
    void reset() {
        if (p_) {
            p_->Release();
            p_ = nullptr;
        }
    }

private:
    T* p_ = nullptr;
};

class Bstr {
public:
    explicit Bstr(const wchar_t* s) : v_(SysAllocString(s ? s : L"")) {}
    ~Bstr() { SysFreeString(v_); }
    Bstr(const Bstr&) = delete;
    Bstr& operator=(const Bstr&) = delete;
    operator BSTR() const { return v_; }

private:
    BSTR v_ = nullptr;
};

std::wstring Normalize(std::wstring p) {
    for (wchar_t& c : p) {
        if (c == L'/') c = L'\\';
    }
    return p;
}

bool ResolveMount(const std::wstring& source, std::wstring& mount,
                  std::wstring& relative, std::wstring& err) {
    std::wstring path = Normalize(source);
    if (path.empty()) path = L"C:\\";
    wchar_t full[32768] = {};
    DWORD n = GetFullPathNameW(path.c_str(), 32768, full, nullptr);
    if (n == 0 || n >= 32768) {
        err = L"GetFullPathName failed for " + path;
        return false;
    }
    path.assign(full, n);
    wchar_t mp[MAX_PATH] = {};
    if (!GetVolumePathNameW(path.c_str(), mp, MAX_PATH)) {
        err = L"GetVolumePathName failed for " + path + L" (error " +
              std::to_wstring(GetLastError()) + L")";
        return false;
    }
    mount = mp;
    if (mount.empty() || mount.back() != L'\\') mount += L'\\';
    if (path.size() < mount.size() ||
        _wcsnicmp(path.c_str(), mount.c_str(), mount.size()) != 0) {
        err = L"source is outside its volume mount point: " + path;
        return false;
    }
    relative = path.substr(mount.size());
    while (!relative.empty() &&
           (relative.front() == L'\\' || relative.front() == L'/'))
        relative.erase(relative.begin());
    while (!relative.empty() &&
           (relative.back() == L'\\' || relative.back() == L'/'))
        relative.pop_back();
    for (wchar_t& c : relative) {
        if (c == L'/') c = L'\\';
    }
    return true;
}

bool InitCom(bool& owned, std::wstring& err) {
    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (hr == RPC_E_CHANGED_MODE) {
        err = L"COM already initialized in another apartment";
        return false;
    }
    if (FAILED(hr)) {
        err = L"CoInitializeEx failed 0x" + std::to_wstring(static_cast<unsigned long>(hr));
        return false;
    }
    owned = true;
    EnsureComSecurity();
    return true;
}

bool Connect(IWbemServices** out, std::wstring& err) {
    ComPtr<IWbemLocator> loc;
    HRESULT hr = CoCreateInstance(CLSID_WbemLocator, nullptr,
                                  CLSCTX_INPROC_SERVER, IID_IWbemLocator,
                                  reinterpret_cast<void**>(loc.put()));
    if (FAILED(hr) || !loc) {
        err = L"CoCreateInstance(WbemLocator) failed";
        return false;
    }
    Bstr ns(L"ROOT\\CIMV2");
    hr = loc->ConnectServer(ns, nullptr, nullptr, nullptr, 0, nullptr, nullptr,
                            out);
    if (FAILED(hr) || !*out) {
        err = L"WMI ConnectServer failed";
        return false;
    }
    hr = CoSetProxyBlanket(*out, RPC_C_AUTHN_WINNT, RPC_C_AUTHZ_NONE, nullptr,
                           RPC_C_AUTHN_LEVEL_CALL, RPC_C_IMP_LEVEL_IMPERSONATE,
                           nullptr, EOAC_NONE);
    if (FAILED(hr)) {
        (*out)->Release();
        *out = nullptr;
        err = L"CoSetProxyBlanket failed";
        return false;
    }
    return true;
}

const wchar_t* ReturnCodeText(long rc) {
    switch (rc) {
    case 0: return L"Success";
    case 1: return L"Access denied";
    case 2: return L"Invalid argument";
    case 3: return L"Volume not found";
    case 4: return L"Volume not supported";
    case 5: return L"Unsupported context";
    case 6: return L"Insufficient storage";
    case 7: return L"Volume in use";
    case 8: return L"Maximum snapshots reached";
    case 9: return L"Another shadow copy operation in progress";
    case 10: return L"Provider vetoed";
    case 11: return L"Provider not registered";
    case 12: return L"Provider failure";
    case 13: return L"Unknown error";
    default: return L"Unknown return code";
    }
}

bool GetString(IWbemClassObject* obj, const wchar_t* name,
               std::wstring& value) {
    value.clear();
    if (!obj) return false;
    VARIANT v;
    VariantInit(&v);
    HRESULT hr = obj->Get(name, 0, &v, nullptr, nullptr);
    if (SUCCEEDED(hr) && v.vt == VT_BSTR && v.bstrVal) value = v.bstrVal;
    VariantClear(&v);
    return !value.empty();
}

bool WritePendingMarker(const std::wstring& id);
void RemovePendingMarker(const std::wstring& id);

bool CreateWmiShadow(const std::wstring& mount, std::wstring& shadowId,
                     std::wstring& devicePath, std::wstring& providerId,
                     std::wstring& err) {
    bool owned = false;
    if (!InitCom(owned, err)) return false;
    ComPtr<IWbemServices> svc;
    bool ok = false;
    do {
        if (!Connect(svc.put(), err)) break;
        Bstr clsName(L"Win32_ShadowCopy");
        ComPtr<IWbemClassObject> cls;
        HRESULT hr = svc->GetObject(clsName, 0, nullptr, cls.put(), nullptr);
        if (FAILED(hr) || !cls) {
            err = L"WMI GetObject(Win32_ShadowCopy) failed";
            break;
        }
        ComPtr<IWbemClassObject> inClass;
        hr = cls->GetMethod(L"Create", 0, inClass.put(), nullptr);
        if (FAILED(hr) || !inClass) {
            err = L"WMI GetMethod(Create) failed";
            break;
        }
        ComPtr<IWbemClassObject> inInst;
        hr = inClass->SpawnInstance(0, inInst.put());
        if (FAILED(hr) || !inInst) {
            err = L"WMI SpawnInstance failed";
            break;
        }
        auto put = [&](const wchar_t* name, const wchar_t* value) {
            VARIANT v;
            VariantInit(&v);
            v.vt = VT_BSTR;
            v.bstrVal = SysAllocString(value);
            const HRESULT h = inInst->Put(name, 0, &v, 0);
            VariantClear(&v);
            return SUCCEEDED(h);
        };
        if (!put(L"Volume", mount.c_str()) ||
            !put(L"Context", L"ClientAccessible")) {
            err = L"WMI Put(Create params) failed";
            break;
        }
        ComPtr<IWbemClassObject> outInst;
        Bstr method(L"Create");
        hr = svc->ExecMethod(clsName, method, 0, nullptr, inInst.get(),
                             outInst.put(), nullptr);
        if (FAILED(hr) || !outInst) {
            err = L"WMI ExecMethod(Create) failed";
            break;
        }
        VARIANT rv;
        VariantInit(&rv);
        long rc = -1;
        if (SUCCEEDED(outInst->Get(L"ReturnValue", 0, &rv, nullptr, nullptr))) {
            if (rv.vt == VT_I4)
                rc = rv.lVal;
            else if (rv.vt == VT_UI4)
                rc = static_cast<long>(rv.ulVal);
        }
        VariantClear(&rv);
        if (rc != 0) {
            err = L"Win32_ShadowCopy.Create returned " +
                  std::to_wstring(rc) + L" (" + ReturnCodeText(rc) + L")";
            break;
        }
        if (!GetString(outInst.get(), L"ShadowID", shadowId) ||
            shadowId.empty()) {
            err = L"Win32_ShadowCopy.Create returned no ShadowID";
            break;
        }
        // 2026-12-03：拿到 ShadowID 后立即落强杀标记，再查询 DeviceObject。
        // 查询本身可能无限等待；不能等查询返回才写标记。
        if (!WritePendingMarker(shadowId))
            seedrecover::LogWarn("vss: cannot persist WMI shadow marker id=" +
                                seedrecover::W2U(shadowId));

        std::wstring query =
            L"SELECT ID,DeviceObject,ProviderID,VolumeName FROM "
            L"Win32_ShadowCopy WHERE ID='" + shadowId + L"'";
        Bstr wql(L"WQL");
        Bstr bq(query.c_str());
        ComPtr<IEnumWbemClassObject> en;
        hr = svc->ExecQuery(wql, bq,
                            WBEM_FLAG_FORWARD_ONLY | WBEM_FLAG_RETURN_IMMEDIATELY,
                            nullptr, en.put());
        if (FAILED(hr) || !en) {
            err = L"WMI ExecQuery(Win32_ShadowCopy) failed";
            break;
        }
        ComPtr<IWbemClassObject> obj;
        ULONG got = 0;
        hr = en->Next(WBEM_INFINITE, 1, obj.put(), &got);
        if (FAILED(hr) || got == 0) {
            err = L"WMI shadow instance not found";
            break;
        }
        GetString(obj.get(), L"DeviceObject", devicePath);
        GetString(obj.get(), L"ProviderID", providerId);
        if (devicePath.empty()) {
            err = L"WMI shadow has no DeviceObject";
            break;
        }
        ok = true;
    } while (false);
    if (owned) CoUninitialize();
    return ok;
}

bool DeleteWmiShadow(const std::wstring& shadowId) {
    bool owned = false;
    std::wstring err;
    if (!InitCom(owned, err)) return false;
    bool ok = false;
    {
        ComPtr<IWbemServices> svc;
        if (Connect(svc.put(), err)) {
            std::wstring path = L"Win32_ShadowCopy.ID=\"" + shadowId + L"\"";
            Bstr bpath(path.c_str());
            ComPtr<IWbemClassObject> inst;
            HRESULT hr = svc->GetObject(bpath, 0, nullptr, inst.put(), nullptr);
            if (SUCCEEDED(hr) && inst) {
                std::wstring objPath;
                GetString(inst.get(), L"__PATH", objPath);
                if (!objPath.empty()) {
                    hr = svc->ExecMethod(Bstr(objPath.c_str()), Bstr(L"Delete"),
                                         0, nullptr, nullptr, nullptr, nullptr);
                    if (SUCCEEDED(hr)) ok = true;
                }
                if (!ok) {
                    hr = svc->DeleteInstance(bpath, 0, nullptr, nullptr);
                    if (SUCCEEDED(hr)) ok = true;
                }
            }
        }
    }
    if (owned) CoUninitialize();
    if (!ok) {
        std::string out;
        const int rc = seedrecover::RunProcess(
            seedrecover::SysToolPath(L"vssadmin.exe"),
            L"delete shadows /shadow=" + shadowId + L" /quiet", out);
        ok = rc == 0;
        if (!ok)
            seedrecover::LogWarn("vss: vssadmin delete shadow failed rc=" +
                                std::to_string(rc));
    }
    if (ok)
        seedrecover::LogInfo("vss: WMI shadow deleted id=" +
                            seedrecover::W2U(shadowId));
    else
        seedrecover::LogWarn("vss: WMI shadow delete failed id=" +
                            seedrecover::W2U(shadowId));
    return ok;
}

// 强杀兜底标记：内容就是 WMI ShadowID。正常析构删除卷影后同步删除标记；
// 标记残留说明上次进程在卷影存活期间被强杀，下次启动按 ID 再删一次。
std::wstring PendingMarkerPath() {
    const std::wstring base = seedrecover::LogBaseDir();
    if (base.empty()) return std::wstring();
    return base + L"\\logs\\wmi-shadow.pending";
}

bool WritePendingMarker(const std::wstring& id) {
    const std::wstring path = PendingMarkerPath();
    if (path.empty() || id.empty()) return false;
    const std::wstring dir = seedrecover::LogBaseDir() + L"\\logs";
    CreateDirectoryW(dir.c_str(), nullptr);
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    const DWORD bytes = static_cast<DWORD>(id.size() * sizeof(wchar_t));
    const bool ok = WriteFile(h, id.data(), bytes, &written, nullptr) != FALSE &&
                    written == bytes && FlushFileBuffers(h) != FALSE;
    CloseHandle(h);
    if (!ok) DeleteFileW(path.c_str());
    return ok;
}

std::wstring ReadPendingMarker() {
    const std::wstring path = PendingMarkerPath();
    if (path.empty()) return std::wstring();
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return std::wstring();
    wchar_t buf[256] = {};
    DWORD got = 0;
    const bool ok = ReadFile(h, buf, sizeof(buf) - sizeof(wchar_t), &got,
                             nullptr) != FALSE;
    CloseHandle(h);
    if (!ok || got < sizeof(wchar_t)) return std::wstring();
    std::wstring id(buf, got / sizeof(wchar_t));
    while (!id.empty() && (id.back() == L'\0' || id.back() == L'\r' ||
                           id.back() == L'\n' || id.back() == L' '))
        id.pop_back();
    return id;
}

void RemovePendingMarker(const std::wstring& id) {
    if (id.empty()) return;
    if (ReadPendingMarker() != id) return;
    DeleteFileW(PendingMarkerPath().c_str());
}

}  // namespace

WmiSnapshot::~WmiSnapshot() {
    if (!shadowId_.empty() && DeleteWmiShadow(shadowId_))
        RemovePendingMarker(shadowId_);
}

bool WmiSnapshot::Create(const std::wstring& source,
                         std::wstring& shadowSource, std::wstring& err) {
    shadowId_.clear();
    devicePath_.clear();
    providerId_.clear();
    shadowSource.clear();
    err.clear();

    // 上次进程被强杀留下的卷影先清掉；没有标记时只有一次文件存在性检查。
    CleanupPendingWmiSnapshot();

    std::wstring mount;
    std::wstring relative;
    if (!ResolveMount(source, mount, relative, err)) return false;
    if (!CreateWmiShadow(mount, shadowId_, devicePath_, providerId_, err)) {
        if (!shadowId_.empty()) {
            DeleteWmiShadow(shadowId_);
            RemovePendingMarker(shadowId_);
            shadowId_.clear();
        }
        return false;
    }
    if (devicePath_.rfind(L"\\\\?\\", 0) != 0) {
        err = L"unexpected WMI shadow device path: " + devicePath_;
        DeleteWmiShadow(shadowId_);
        RemovePendingMarker(shadowId_);
        shadowId_.clear();
        return false;
    }
    shadowSource = BuildSnapshotSource(devicePath_, relative);
    if (shadowSource.empty()) {
        err = L"empty WMI snapshot source";
        DeleteWmiShadow(shadowId_);
        RemovePendingMarker(shadowId_);
        shadowId_.clear();
        return false;
    }
    seedrecover::LogInfo("vss: WMI shadow id=" + seedrecover::W2U(shadowId_) +
                        " provider=" + seedrecover::W2U(providerId_) +
                        " volume=" + seedrecover::W2U(mount) +
                        " device=" + seedrecover::W2U(devicePath_));
    return true;
}

void CleanupPendingWmiSnapshot() {
    const std::wstring id = ReadPendingMarker();
    if (id.empty()) return;
    if (DeleteWmiShadow(id)) {
        RemovePendingMarker(id);
        seedrecover::LogInfo("vss: stale WMI shadow cleaned id=" +
                            seedrecover::W2U(id));
    } else {
        seedrecover::LogWarn("vss: stale WMI shadow cleanup failed id=" +
                            seedrecover::W2U(id));
    }
}

}  // namespace vss
