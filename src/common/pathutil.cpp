#include "pathutil.h"

#include <windows.h>

#include "selfarch.h"  // AppDir()（PIT-206 驱动导出目录）

#include <cwctype>
#include <mutex>

#include "portable_cache.h"  // 救援资产按需物化（单文件首启优化）
#include "logger.h"

namespace seedrecover {
namespace {

std::wstring TrimSpaces(const std::wstring& s) {
    size_t b = 0, e = s.size();
    while (b < e && iswspace(s[b])) ++b;
    while (e > b && iswspace(s[e - 1])) --e;
    return s.substr(b, e - b);
}

}  // namespace

bool IsVolumeRoot(const std::wstring& p0) {
    std::wstring p = TrimSpaces(p0);
    if (p.size() < 2 || p[1] != L':')
        return false;
    if (p.size() == 2)
        return true;
    return p.size() == 3 && (p[2] == L'\\' || p[2] == L'/');
}

std::wstring NormalizeVolumeRoot(const std::wstring& p0) {
    if (!IsVolumeRoot(p0))
        return p0;
    std::wstring p = TrimSpaces(p0);
    if (p[0] >= L'a' && p[0] <= L'z')
        p[0] = static_cast<wchar_t>(p[0] - (L'a' - L'A'));
    return p.substr(0, 2) + L"/";
}

std::wstring ParentDir(const std::wstring& path) {
    size_t i = path.find_last_of(L"\\/");
    if (i == std::wstring::npos)
        return std::wstring();
    if (i == 2 && path.size() > 2 && path[1] == L':')
        return path.substr(0, 3);  // `D:\a.wim` → `D:\`（盘符根目录要带分隔符）
    return path.substr(0, i);
}

std::wstring JoinPath(const std::wstring& dir, const std::wstring& name) {
    if (dir.empty()) return name;
    if (name.empty()) return dir;
    if (dir.back() == L'\\' || dir.back() == L'/') return dir + name;
    return dir + L"\\" + name;
}

bool MakeDirTree(const std::wstring& dir) {
    if (dir.empty())
        return false;
    DWORD attr = GetFileAttributesW(dir.c_str());
    if (attr != INVALID_FILE_ATTRIBUTES)
        return (attr & FILE_ATTRIBUTE_DIRECTORY) != 0;
    std::wstring parent = ParentDir(dir);
    if (!parent.empty() && parent != dir && !MakeDirTree(parent))
        return false;
    if (!CreateDirectoryW(dir.c_str(), nullptr) &&
        GetLastError() != ERROR_ALREADY_EXISTS)
        return false;
    return GetFileAttributesW(dir.c_str()) != INVALID_FILE_ATTRIBUTES;
}


bool IsPortableRuntime() {
    wchar_t origin[MAX_PATH + 1] = {};
    return GetEnvironmentVariableW(L"ZJ_ORIGIN_DIR", origin, MAX_PATH) > 0 &&
           origin[0] != 0;
}

std::wstring PortableOriginDir() {
    wchar_t origin[MAX_PATH + 1] = {};
    if (GetEnvironmentVariableW(L"ZJ_ORIGIN_DIR", origin, MAX_PATH) <= 0 ||
        !origin[0])
        return std::wstring();
    std::wstring d(origin);
    while (!d.empty() && (d.back() == L'\\' || d.back() == L'/'))
        d.pop_back();
    return d;
}

std::wstring PortableSourcePath() {
    wchar_t src[MAX_PATH + 1] = {};
    if (GetEnvironmentVariableW(L"ZJ_PORTABLE_SOURCE", src, MAX_PATH) <= 0 ||
        !src[0])
        return std::wstring();
    if (GetFileAttributesW(src) == INVALID_FILE_ATTRIBUTES)
        return std::wstring();
    return std::wstring(src);
}

bool PortableSourceOutsideTarget(const std::wstring& sourcePath,
                                 wchar_t targetLetter) {
    if (sourcePath.size() < 2 || sourcePath[1] != L':')
        return false;
    const wchar_t s = (wchar_t)towupper(sourcePath[0]);
    const wchar_t t = (wchar_t)towupper(targetLetter);
    if (s < L'A' || s > L'Z' || t < L'A' || t > L'Z')
        return false;
    return s != t;
}

std::wstring PickBootAssetRoot(bool appHasBootfiles, bool portable,
                               bool originHasBootfiles,
                               const std::wstring& appDir,
                               const std::wstring& originDir) {
    if (appHasBootfiles)
        return appDir;
    if (portable && originHasBootfiles && !originDir.empty())
        return originDir;
    return appDir;
}

namespace {

bool IsDirW(const std::wstring& p) {
    const DWORD attr = GetFileAttributesW(p.c_str());
    return attr != INVALID_FILE_ATTRIBUTES &&
           (attr & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

}  // namespace

std::wstring BootAssetDir() {
    const std::wstring app = AppDir();
    if (IsDirW(app + L"\\bootfiles")) return app;
    // Portable single-file: the first launch only extracts the shared core and
    // the native architecture, so rescue assets (kernel, grldr, BCD templates)
    // are materialized here the first time an operation actually needs them.
    // Failure keeps the previous fallback (origin dir) and only logs once.
    if (IsPortableRuntime()) {
        static std::once_flag once;
        static std::wstring result;
        std::call_once(once, [&] {
            const std::wstring source = PortableSourcePath();
            if (source.empty()) return;  // installed layout / external bootfiles
            std::string err;
            if (portable::Materialize(app, source, portable::kAuxBoot, err) &&
                IsDirW(app + L"\\bootfiles")) {
                result = app;
            } else {
                LogInfo("rescue assets not materialized (" + err +
                        "); using fallback bootfiles dir");
            }
        });
        if (!result.empty()) return result;
    }
    const std::wstring origin = PortableOriginDir();
    return PickBootAssetRoot(false, IsPortableRuntime(),
                             !origin.empty() && IsDirW(origin + L"\\bootfiles"),
                             app, origin);
}

std::wstring BootAssetPath(const wchar_t* relative) {
    return BootAssetDir() + L"\\bootfiles\\" + (relative ? relative : L"");
}

std::wstring BootAssetDirFor(const std::wstring& preferred) {
    if (!preferred.empty() && IsDirW(preferred + L"\\bootfiles")) return preferred;
    return BootAssetDir();
}

std::wstring CurrentUserName() {
    wchar_t buf[256] = {};
    DWORD n = 256;
    if (GetUserNameW(buf, &n) && buf[0]) return buf;
    return L"User";
}

std::wstring DriversRoot() {
    // PIT-212：单文件"加驱动"版把驱动打在**包内**（AppDir\Drivers）——
    // 便携运行时也要优先用它，否则异机还原的"自动调用"找不到刚打进去的驱动。
    const std::wstring inApp = AppDir() + L"\\Drivers";
    if (GetFileAttributesW(inApp.c_str()) != INVALID_FILE_ATTRIBUTES)
        return inApp;
    wchar_t origin[MAX_PATH + 1] = {};
    if (GetEnvironmentVariableW(L"ZJ_ORIGIN_DIR", origin, MAX_PATH) > 0 &&
        origin[0]) {
        std::wstring d(origin);
        while (!d.empty() && (d.back() == L'\\' || d.back() == L'/'))
            d.pop_back();
        if (!d.empty()) {
            const std::wstring cand = d + L"\\Drivers";
            // 可写判定：能建目录（或已存在）才算
            if (GetFileAttributesW(cand.c_str()) != INVALID_FILE_ATTRIBUTES ||
                CreateDirectoryW(cand.c_str(), nullptr))
                return cand;
        }
    }
    return AppDir() + L"\\Drivers";
}

}  // namespace seedrecover
