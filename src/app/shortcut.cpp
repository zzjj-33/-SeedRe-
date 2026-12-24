// 快捷方式实现。
#include "shortcut.h"

#include <objbase.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <windows.h>

#include <cwctype>

#include "common/i18n.h"

namespace seedrecover {

namespace {

bool SameNameNoCase(const wchar_t* a, const std::wstring& b) {
    return a && _wcsicmp(a, b.c_str()) == 0;
}

bool IsOurUiExe(const wchar_t* path) {
    if (!path || !*path) return false;
    const wchar_t* base = wcsrchr(path, L'\\');
    base = base ? base + 1 : path;
    return _wcsicmp(base, L"SeedRecoverUI.exe") == 0;
}

bool IsInstalledLayout(const std::wstring& target) {
    std::wstring low = target;
    for (auto& ch : low) ch = (wchar_t)towlower(ch);
    return low.find(L"\\program files\\seedrecover\\") != std::wstring::npos ||
           low.find(L"\\program files (x86)\\seedrecover\\") !=
               std::wstring::npos;
}

int RepairShortcutsIn(const std::wstring& dir, const std::wstring& targetExe,
                      const std::wstring& workingDir, std::string& log) {
    if (dir.empty()) return 0;
    int repaired = 0;
    WIN32_FIND_DATAW fd = {};
    HANDLE h = FindFirstFileW((dir + L"\\*.lnk").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        const std::wstring lnk = dir + L"\\" + fd.cFileName;
        IShellLinkW* link = nullptr;
        if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr,
                                    CLSCTX_INPROC_SERVER, IID_IShellLinkW,
                                    reinterpret_cast<void**>(&link))) ||
            !link)
            continue;
        IPersistFile* file = nullptr;
        wchar_t oldTarget[MAX_PATH * 2] = {};
        wchar_t oldWork[MAX_PATH * 2] = {};
        bool isOurs = false;
        if (SUCCEEDED(link->QueryInterface(IID_IPersistFile,
                                          reinterpret_cast<void**>(&file))) &&
            file) {
            if (SUCCEEDED(file->Load(lnk.c_str(), STGM_READ))) {
                if (SUCCEEDED(link->GetPath(oldTarget, ARRAYSIZE(oldTarget),
                                            nullptr, SLGP_RAWPATH)) &&
                    IsOurUiExe(oldTarget)) {
                    isOurs = true;
                    link->GetWorkingDirectory(oldWork,
                                              ARRAYSIZE(oldWork));
                }
            }
            file->Release();
        }
        link->Release();
        if (!isOurs) continue;
        if (_wcsicmp(oldTarget, targetExe.c_str()) == 0 &&
            _wcsicmp(oldWork, workingDir.c_str()) == 0)
            continue;
        std::wstring stem = fd.cFileName;
        if (stem.size() > 4 &&
            _wcsicmp(stem.c_str() + stem.size() - 4, L".lnk") == 0)
            stem.resize(stem.size() - 4);
        std::wstring out;
        if (CreateShortcut(dir, stem, targetExe, L"", out)) {
            ++repaired;
            log += "shortcut repaired: " + W2U(lnk) + " -> " +
                   W2U(targetExe) + " (old target=" + W2U(oldTarget) +
                   " work=" + W2U(oldWork) + ")\n";
        } else {
            log += "shortcut repair FAILED: " + W2U(lnk) + "\n";
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return repaired;
}

// 枚举一个桌面目录，删除 target 文件名命中的 .lnk。
int RemoveShortcutsIn(const std::wstring& dir,
                      const std::vector<std::wstring>& exeNames) {
    if (dir.empty())
        return 0;
    int removed = 0;
    WIN32_FIND_DATAW fd = {};
    HANDLE h = FindFirstFileW((dir + L"\\*.lnk").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE)
        return 0;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
            continue;
        const std::wstring lnk = dir + L"\\" + fd.cFileName;
        IShellLinkW* link = nullptr;
        if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr,
                                    CLSCTX_INPROC_SERVER, IID_IShellLinkW,
                                    reinterpret_cast<void**>(&link))) ||
            !link)
            continue;
        IPersistFile* file = nullptr;
        bool hit = false;
        if (SUCCEEDED(link->QueryInterface(IID_IPersistFile,
                                          reinterpret_cast<void**>(&file))) &&
            file) {
            if (SUCCEEDED(file->Load(lnk.c_str(), STGM_READ))) {
                wchar_t target[MAX_PATH * 2] = {};
                if (SUCCEEDED(link->GetPath(target, ARRAYSIZE(target), nullptr,
                                            SLGP_RAWPATH))) {
                    const wchar_t* base = wcsrchr(target, L'\\');
                    base = base ? base + 1 : target;
                    for (const auto& name : exeNames)
                        if (SameNameNoCase(base, name))
                            hit = true;
                }
            }
            file->Release();
        }
        link->Release();
        if (hit) {
            SetFileAttributesW(lnk.c_str(), FILE_ATTRIBUTE_NORMAL);
            if (DeleteFileW(lnk.c_str()))
                ++removed;
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return removed;
}

}  // namespace

int RemoveDesktopShortcutsForExeNames(const std::vector<std::wstring>& exeNames) {
    if (exeNames.empty())
        return 0;
    HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const bool uninit = SUCCEEDED(hr);
    int removed = 0;
    wchar_t dir[MAX_PATH] = {};
    if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_COMMON_DESKTOPDIRECTORY,
                                   nullptr, SHGFP_TYPE_CURRENT, dir)))
        removed += RemoveShortcutsIn(dir, exeNames);
    dir[0] = 0;
    if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_DESKTOPDIRECTORY, nullptr,
                                   SHGFP_TYPE_CURRENT, dir)))
        removed += RemoveShortcutsIn(dir, exeNames);
    if (uninit)
        CoUninitialize();
    return removed;
}

int RepairDesktopShortcuts(const std::wstring& targetExe,
                           const std::wstring& workingDir, std::string& log) {
    if (workingDir.empty() || !IsOurUiExe(targetExe.c_str()) ||
        !IsInstalledLayout(targetExe))
        return 0;
    HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const bool uninit = SUCCEEDED(hr);
    int repaired = 0;
    wchar_t dir[MAX_PATH] = {};
    if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_COMMON_DESKTOPDIRECTORY,
                                   nullptr, SHGFP_TYPE_CURRENT, dir)))
        repaired += RepairShortcutsIn(dir, targetExe, workingDir, log);
    dir[0] = 0;
    if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_DESKTOPDIRECTORY, nullptr,
                                   SHGFP_TYPE_CURRENT, dir)))
        repaired += RepairShortcutsIn(dir, targetExe, workingDir, log);
    if (uninit)
        CoUninitialize();
    return repaired;
}

bool CreateShortcut(const std::wstring& folder, const std::wstring& name,
                    const std::wstring& target,
                    const std::wstring& targetArgs, std::wstring& outPath) {
    outPath.clear();
    HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    bool uninit = SUCCEEDED(hr);
    bool ok = false;
    do {
        IShellLinkW* link = nullptr;
        hr = CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER,
                              IID_IShellLinkW,
                              reinterpret_cast<void**>(&link));
        if (FAILED(hr) || !link)
            break;
        link->SetPath(target.c_str());
        if (!targetArgs.empty())
            link->SetArguments(targetArgs.c_str());
        wchar_t dir[MAX_PATH] = {};
        wcsncpy_s(dir, target.c_str(), _TRUNCATE);
        wchar_t* slash = wcsrchr(dir, L'\\');
        if (slash)
            *slash = 0;
        link->SetWorkingDirectory(dir);
        IPersistFile* file = nullptr;
        hr = link->QueryInterface(IID_IPersistFile,
                                  reinterpret_cast<void**>(&file));
        link->Release();
        if (FAILED(hr) || !file)
            break;
        outPath = folder + L"\\" + name + L".lnk";
        // 旧快捷方式可能是只读/系统属性；先归零再覆盖，避免 Save 失败后
        // 用户继续点到旧的目标路径（2026-12-05 现场）。
        SetFileAttributesW(outPath.c_str(), FILE_ATTRIBUTE_NORMAL);
        hr = file->Save(outPath.c_str(), TRUE);
        file->Release();
        ok = SUCCEEDED(hr);
        if (!ok)
            outPath.clear();
    } while (0);
    if (uninit)
        CoUninitialize();
    return ok;
}

}  // namespace seedrecover
