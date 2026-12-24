// 单文件（便携）封装器：把 dist 全部文件按"顺序清单"追加在本 exe 末尾，
// 运行时解到固定目录再启动真正的程序（PIT-201）。
//
// 为什么不用 7-Zip SFX：stock 的 7z.sfx 只是"7z.exe 前端"，会把参数当 7z 命令
// （实测 `SeedRecover-Portable-CLI.exe version` → "Unknown command: version"）；
// 安装器版 7zSD.sfx 不在标准安装包里。这里自己封，格式极简、零依赖。
//
// 容器格式（全部小端）：
//   [stub exe]
//   repeat: ZJF1(raw)/ZJF2(legacy Huffman)/ZJF3(LZNT1)/ZJF4(LZMA+EOS)
//           | u32 nameLen | u64 storedLen | u64 rawLen | u64 mtime | UTF-8 name | data
//   'ZJEND'
//   'ZJFT' | u64 payloadStartOffset      ← 最后 12 字节，stub 用它定位
#include <windows.h>
#include <shellapi.h>

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "../common/portable_cache.h"
#include "../common/i18n.h"

namespace {

// PIT-202：单文件**合并成一个**（用户 2026-11-01 规格）——
// 有参数 → 附着到调用者控制台跑 SeedRecover.exe（CLI，输出可见、退出码透传）；
// 无参数 → 开 SeedRecoverUI.exe（GUI）。
const wchar_t* kCliExe = L"SeedRecover.exe";
const wchar_t* kGuiExe = L"SeedRecoverUI.exe";
const wchar_t* kTitle = L"NineTurn SeedRecover";

std::wstring DirOf(const std::wstring& p) {
    const size_t k = p.find_last_of(L"\\/");
    return k == std::wstring::npos ? std::wstring(L".") : p.substr(0, k);
}

std::wstring AppDataDir() {
    wchar_t buf[MAX_PATH] = {};
    if (GetEnvironmentVariableW(L"LOCALAPPDATA", buf, MAX_PATH) > 0 &&
        buf[0])
        return buf;
    if (GetWindowsDirectoryW(buf, MAX_PATH))
        return std::wstring(buf) + L"\\Temp";
    return L".";
}

bool ReadExact(HANDLE h, void* buf, DWORD n) {
    DWORD got = 0;
    return ReadFile(h, buf, n, &got, nullptr) && got == n;
}

unsigned long long FileSizeOf(HANDLE h) {
    LARGE_INTEGER li = {};
    return GetFileSizeEx(h, &li) ? (unsigned long long)li.QuadPart : 0;
}


}  // namespace

int APIENTRY wWinMain(HINSTANCE, HINSTANCE, LPWSTR, int) {
    const unsigned long long t0 = GetTickCount64();
    seedrecover::InitI18n(nullptr);
    wchar_t self[MAX_PATH] = {};
    if (!GetModuleFileNameW(nullptr, self, MAX_PATH)) return 1;
    // CRT-free outer entry supplies the original single-file container path.
    wchar_t source[MAX_PATH] = {};
    const DWORD sourceLen = GetEnvironmentVariableW(L"ZJ_PORTABLE_SOURCE", source, MAX_PATH);
    if (sourceLen >= MAX_PATH) return 1;
    if (sourceLen) memcpy(self, source, (sourceLen + 1) * sizeof(wchar_t));

    // PIT-210（用户 2026-11-02：单文件打开前会闪一下黑框）：
    // **先判断有没有参数**，GUI 模式立刻把控制台藏掉/释放 —— 以前要等 49MB
    // 解压完才 FreeConsole，控制台窗口就一直亮着（看起来像"闪一下"甚至更久）。
    std::wstring cmdArgs = GetCommandLineW();
    {
        size_t i = 0;
        while (i < cmdArgs.size() && cmdArgs[i] == L' ') ++i;
        if (i < cmdArgs.size() && cmdArgs[i] == L'"') {
            const size_t j = cmdArgs.find(L'"', i + 1);
            i = (j == std::wstring::npos) ? cmdArgs.size() : j + 1;
        } else {
            const size_t j = cmdArgs.find(L' ', i);
            i = (j == std::wstring::npos) ? cmdArgs.size() : j;
        }
        cmdArgs = cmdArgs.substr(i);
        while (!cmdArgs.empty() && cmdArgs[0] == L' ') cmdArgs.erase(0, 1);
    }
    const bool wantCli = !cmdArgs.empty();
    if (!wantCli) {
        if (HWND con = GetConsoleWindow()) ShowWindow(con, SW_HIDE);
        FreeConsole();
    }

    HANDLE h = CreateFileW(self, GENERIC_READ, FILE_SHARE_READ, nullptr,
                           OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return 1;
    const unsigned long long total = FileSizeOf(h);
    unsigned char foot[12] = {};
    if (total < 12) {
        CloseHandle(h);
        return 1;
    }
    LARGE_INTEGER pos = {};
    pos.QuadPart = (LONGLONG)(total - 12);
    SetFilePointerEx(h, pos, nullptr, FILE_BEGIN);
    if (!ReadExact(h, foot, 12) || memcmp(foot, "ZJFT", 4) != 0) {
        CloseHandle(h);
        const wchar_t* message = L"This file is not a valid SeedRecover portable.";
        if (wantCli) std::fwprintf(stderr, L"%ls\n", message);
        else MessageBoxW(nullptr, message, kTitle, MB_OK | MB_ICONERROR);
        return 1;
    }
    unsigned long long payload = 0;
    memcpy(&payload, foot + 4, 8);
    if (payload >= total) {
        CloseHandle(h);
        return 1;
    }

    // PIT-268: never overwrite a live/partial cache. Keep the fixed app path
    // and migrate runtime evidence only after a complete, verified extraction.
    seedrecover::portable::CacheSession cache;
    std::string cacheError;
    const bool prepared = seedrecover::portable::PrepareCache(
        h, payload, total, AppDataDir() + L"\\SeedRecover", cache, cacheError);
    CloseHandle(h);
    if (!prepared) {
        std::wstring detail(cacheError.begin(), cacheError.end());
        std::wstring message = seedrecover::Tr(L"无法准备单文件工作目录，未启动程序。旧文件和待执行任务已保留。\n"
            L"请关闭正在运行的芥子还原，检查磁盘空间和目录权限后重试。\n\n") + detail;
        if (wantCli) std::fwprintf(stderr, L"%ls\n", message.c_str());
        else MessageBoxW(nullptr, message.c_str(), kTitle, MB_OK | MB_ICONERROR);
        return 1;
    }
    const std::wstring dest = cache.app;

    // 告诉子进程"原始单文件在哪" —— imgsearch 用它先扫用户真正放文件的目录
    //（否则解压到 %LOCALAPPDATA% 后，"exe 上一级"规则扫的是程序目录，找不到镜像）。
    SetEnvironmentVariableW(L"ZJ_ORIGIN_DIR", DirOf(self).c_str());

    // 缓存命中方式只作诊断，不影响动作：reuse-quick=包身份+大小/时间封签，
    // reuse-verify=逐项 SHA-256，extract=本次解包。GUI 启动日志会原样记录，
    // 现场“启动慢”可直接区分是缓存校验还是界面首帧。
    if (!cache.mode.empty() || !cache.note.empty() || !cache.timing.empty()) {
        std::wstring diag(cache.mode.begin(), cache.mode.end());
        if (!cache.note.empty()) {
            diag += L";";
            diag.append(cache.note.begin(), cache.note.end());
        }
        if (!cache.timing.empty()) {
            diag += L";";
            diag.append(cache.timing.begin(), cache.timing.end());
        }
        diag += L";prepare_ms=";
        diag += std::to_wstring(GetTickCount64() - t0);
        SetEnvironmentVariableW(L"ZJ_PORTABLE_CACHE", diag.c_str());
    }
    // Let the child report time-to-first-frame relative to the container start.
    {
        wchar_t tick[32] = {};
        swprintf(tick, 32, L"%llu", t0);
        SetEnvironmentVariableW(L"ZJ_PORTABLE_T0", tick);
    }

    // 参数已在入口处解析好（PIT-210：GUI 模式要尽早藏掉控制台）
    const std::wstring& args = cmdArgs;

    // Launch the real native child directly, so its entire lifetime is leased.
    // A GUI architecture launcher exits immediately after spawning x64.
    SYSTEM_INFO native{};
    GetNativeSystemInfo(&native);
    const wchar_t* exe = wantCli ? kCliExe : kGuiExe;
    std::wstring target = dest + L"\\" + exe;
    if (native.wProcessorArchitecture != PROCESSOR_ARCHITECTURE_INTEL &&
        GetFileAttributesW((dest + L"\\x64\\" + exe).c_str()) != INVALID_FILE_ATTRIBUTES)
        target = dest + L"\\x64\\" + exe;
    else {
        const auto fallback = dest + (wantCli ? L"\\SeedRecover_x86.exe" : L"\\SeedRecoverUI_x86.exe");
        if (GetFileAttributesW(fallback.c_str()) != INVALID_FILE_ATTRIBUTES) target = fallback;
    }
    if (GetFileAttributesW(target.c_str()) == INVALID_FILE_ATTRIBUTES) {
        const wchar_t* message = L"Extraction incomplete (main program missing).";
        if (wantCli) std::fwprintf(stderr, L"%ls\n", message);
        else MessageBoxW(nullptr, message, kTitle, MB_OK | MB_ICONERROR);
        return 1;
    }
    // 把原始命令行（去掉本 exe 那一段）透传
    if (!wantCli) {
        // 双击打开：控制台在入口已释放/隐藏，直接开 GUI
        SHELLEXECUTEINFOW info{};
        info.cbSize = sizeof(info);
        info.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC;
        info.lpVerb = L"open";
        info.lpFile = target.c_str();
        info.lpDirectory = dest.c_str();
        info.nShow = SW_SHOWNORMAL;
        if (!ShellExecuteExW(&info)) return 1;
        cache.ReleaseLock();
        if (info.hProcess) {
            WaitForSingleObject(info.hProcess, INFINITE);
            CloseHandle(info.hProcess);
        }
        return 0;
    }
    // CLI 模式：附着到调用者控制台（cmd/PowerShell），把 stdout/stderr 接到
    // CONOUT$，子进程继承 → 输出能看见、退出码能透传。
    // 附着失败（从资源管理器带参数启动等）→ 退回开 GUI，不静默。
    // 控制台子系统进程本身就有控制台；没有才附着。**附着失败也继续跑** ——
    // 绝不能退回开 GUI（那会让 `xxx.exe version` 变成弹窗口，脚本拿不到输出）。
    // 控制台版 stub 天生有控制台；GUI 版（PIT-215）没有，要附着到调用者控制台。
    // ⚠️ 顺序很重要：**先看调用者有没有给 stdout**（cmd 的 `> file` 重定向）。
    //    有就不能 AttachConsole —— 附着会把 std 句柄换成控制台，重定向的文件就空了
    //    （2026-11-03 实测：`SeedRecover-Portable.exe version > x.txt` 得到空文件）。
    HANDLE hOut = GetStdHandle(STD_OUTPUT_HANDLE);
    const bool haveStdOut = (hOut != nullptr && hOut != INVALID_HANDLE_VALUE);
    if (GetConsoleWindow() == nullptr && !haveStdOut) {
        if (!AttachConsole(ATTACH_PARENT_PROCESS)) {
            if (AllocConsole()) {
                SetConsoleOutputCP(GetACP());
            }
        }
        hOut = GetStdHandle(STD_OUTPUT_HANDLE);
    }
    if (hOut == nullptr || hOut == INVALID_HANDLE_VALUE) {
        hOut = CreateFileW(L"CONOUT$", GENERIC_READ | GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_EXISTING, 0, nullptr);
        if (hOut != INVALID_HANDLE_VALUE) {
            SetStdHandle(STD_OUTPUT_HANDLE, hOut);
            SetStdHandle(STD_ERROR_HANDLE, hOut);
        }
    }
    // cmd 的 `> file` 句柄未必带可继承标志 → 直接传给子进程会失效（实测输出丢失）。
    // 复制一份可继承的再传。
    // 2026-12-08（Win7 x86 现场）：GUI 子系统 stub 从批处理重定向启动时没有
    // stdin，GetStdHandle 可能返回 NULL/INVALID_HANDLE_VALUE。STARTF_USESTDHANDLES
    // 里只要有这种值，CreateProcessW 就会在 CLI 子进程启动前失败
    // （ERROR_INVALID_HANDLE，“句柄无效”）。无效句柄一律换成可继承的 NUL 兜底。
    auto inherit = [](HANDLE h, DWORD access) -> HANDLE {
        HANDLE d = nullptr;
        if (h && h != INVALID_HANDLE_VALUE &&
            DuplicateHandle(GetCurrentProcess(), h, GetCurrentProcess(), &d,
                            0, TRUE, DUPLICATE_SAME_ACCESS))
            return d;
        h = CreateFileW(L"NUL", access, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                        OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE) return nullptr;
        if (!DuplicateHandle(GetCurrentProcess(), h, GetCurrentProcess(), &d,
                             0, TRUE, DUPLICATE_SAME_ACCESS))
            d = nullptr;
        CloseHandle(h);
        return d;
    };
    hOut = inherit(hOut, GENERIC_WRITE);
    HANDLE hIn = inherit(GetStdHandle(STD_INPUT_HANDLE), GENERIC_READ);
    HANDLE hErr = inherit(GetStdHandle(STD_ERROR_HANDLE), GENERIC_WRITE);
    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    if (hIn && hOut && hErr) {
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdInput = hIn;
        si.hStdOutput = hOut;
        si.hStdError = hErr;
    } else {
        if (hIn) CloseHandle(hIn);
        if (hOut) CloseHandle(hOut);
        if (hErr) CloseHandle(hErr);
        hIn = hOut = hErr = nullptr;
    }
    PROCESS_INFORMATION pi = {};
    std::wstring cmd = L"\"" + target + L"\" " + args;
    BOOL started = CreateProcessW(target.c_str(), &cmd[0], nullptr, nullptr,
                                  si.dwFlags == STARTF_USESTDHANDLES, 0,
                                  nullptr, dest.c_str(), &si, &pi);
    if (!started && si.dwFlags == STARTF_USESTDHANDLES) {
        const DWORD first = GetLastError();
        if (first == ERROR_INVALID_HANDLE) {
            // 兜底：不再显式传句柄，让 CLI 子进程自己继承/附着控制台。
            // 这条只在旧系统异常句柄组合下触发，不影响正常的 PIPE/重定向。
            STARTUPINFOW retry = {};
            retry.cb = sizeof(retry);
            started = CreateProcessW(target.c_str(), &cmd[0], nullptr, nullptr, FALSE,
                                     0, nullptr, dest.c_str(), &retry, &pi);
        }
    }
    if (hIn) CloseHandle(hIn);
    if (hOut) CloseHandle(hOut);
    if (hErr) CloseHandle(hErr);
    if (!started) {
        const DWORD e = GetLastError();
        std::fwprintf(stderr, L"Cannot start (error %lu)\n", e);
        return 1;
    }
    cache.ReleaseLock();
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD rc = 0;
    GetExitCodeProcess(pi.hProcess, &rc);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return (int)rc;
}
