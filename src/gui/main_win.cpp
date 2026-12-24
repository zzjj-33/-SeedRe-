// SeedRecoverUI 入口（经典 Duilib，纯 Win32，MinGW 原生支持）。
// 注意：C++ 标准头已在 main_form.h 中先于 StdAfx.h 引入（PIT-012）。
#include "../common/i18n.h"
#include "main_form.h"
#include "main_skin_metrics.h"

#include "../boot/grub.h"  // seedrecover::ExeDir()（启动器布局下的应用根目录）
#include "ui_foreground.h"  // RestoreForeground（N19）
#include "../common/crash.h"     // 崩溃处理（minidump + 可读日志）
#include "../common/logger.h"    // LogInfo（启动耗时自检）
#include "../common/version.h"
#include "../common/process.h"   // MsSinceProcessStart
#include <commctrl.h>  // 删除进度条（msctls_progress32）
#include <algorithm>   // std::min（工作区收敛）
#include <cmath>       // lround（原生弹窗 DPI 缩放）
#include "native_style.h"
#include "ui_skin.h"   // DialogScale（原生弹窗按显示器 DPI 缩放）
#include <cstring>     // std::memcpy（动态取 GetDpiForMonitor）
#include "../common/selfarch.h"  // 位数自举：32 位程序在 64 位系统上换成 x64\同名
#include "../common/relocate.h"
#include "../common/pathutil.h"  // 运行目录搬迁（光盘/U盘：复制到本地固定分区）
#include "../app/shortcut.h"     // 第 4 条：普通自删只删桌面快捷方式
#include <shlobj.h>              // SHGetFolderPathW（桌面目录）
#include "../app/swapleft.h"     // A 引擎残留检测与分流（0.7）
#include "../app/ops.h"           // StageReturnOld / DetectReturnOldCapability（PIT-139）
#include "../disk/disk.h"         // PartitionInfo / EnumerateDisks（按盘符定位目标）
#include "../boot/bootpath.h"     // CheckStagedBootPath（引导方式不匹配确认，2026-11-09）
using seedrecover::Tr;
#include "confirm_dlg.h"
#include "instance_dlg.h"

namespace { std::wstring U2W8(const std::string& s) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring w(n > 0 ? n - 1 : 0, 0);
    if (n > 0) MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, &w[0], n);
    return w;
} }  // namespace

// ── 删除进度窗口（启动期 AskUndo 用；主窗尚未创建，状态栏不可用）──────────
// 极简 Win32 窗口：标题 + 一行文本（「正在删除旧系统… 已删 N 个文件」）。
// 删除线程 PostMessage 更新文本，完成后 PostQuitMessage 退出模态循环。
namespace {

#define WM_DEL_PROGRESS (WM_APP + 20)  // wParam=ok, lParam=fail
#define WM_DEL_DONE     (WM_APP + 21)  // wParam=stillThere (0/1)

const wchar_t* kDelProgClass = L"SeedRecoverDelProg";
// 删除线程栈：DeleteRec 递归删整棵 Windows 树（WinSxS/AppData 深路径），
// 每帧 WIN32_FIND_DATAW≈592B + 两个 wstring ≈700B；默认 1MB 栈在极深树
// 可栈溢出（EXCEPTION_STACK_OVERFLOW）。8MB 对应约 12000 层，远超真实树深。
constexpr DWORD kDeleteWorkerStackBytes = 8 * 1024 * 1024;
HFONT g_delFont = nullptr;
double g_delFontScale = 0.0;
double g_delScale = 1.0;
HWND g_delBar = nullptr;
ULONGLONG g_delStart = 0;

int DS(int px) { return (int)lround(px * g_delScale); }

LRESULT CALLBACK DelProgWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_CREATE: {
            g_delStart = GetTickCount64();
            g_delBar = CreateWindowExW(
                0, PROGRESS_CLASSW, nullptr,
                WS_CHILD | WS_VISIBLE | PBS_MARQUEE | PBS_SMOOTH, DS(26), DS(125), DS(428),
                DS(10), hwnd, (HMENU)100, GetModuleHandleW(nullptr), nullptr);
            native_style::progress(g_delBar);
            if (g_delBar && !SendMessageW(g_delBar, PBM_SETMARQUEE, TRUE, 30))
                SetTimer(hwnd, 7, 120, nullptr);  // 无 v6 控件时退回定时器
            CreateWindowExW(0, L"BUTTON", Tr(L"在后台继续"),
                            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW, DS(284),
                            DS(158), DS(170), DS(40), hwnd, (HMENU)1,
                            GetModuleHandleW(nullptr), nullptr);
            return 0;
        }
        case WM_DRAWITEM: return native_style::button(lp,g_delScale);
        case WM_TIMER:
            if (wp == 7 && g_delBar) {
                static int pos = 0;
                pos = (pos + 7) % 100;
                SendMessageW(g_delBar, PBM_SETPOS, pos, 0);
            }
            return 0;
        case WM_COMMAND:
            if (LOWORD(wp) == 1) {  // 「在后台继续」
                ShowWindow(hwnd, SW_HIDE);
                // 重新启用主窗，否则隐藏进度窗后主界面"点不动"
                HWND ow = (HWND)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
                if (ow) EnableWindow(ow, TRUE);
                seedrecover::LogInfo(
                    "swap leftover delete UI: hidden by user (continue in "
                    "background)");
            }
            return 0;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC hdc = BeginPaint(hwnd, &ps);
            RECT rc;
            GetClientRect(hwnd, &rc);
            HBRUSH bg = CreateSolidBrush(RGB(0xff, 0xff, 0xff));
            FillRect(hdc, &rc, bg);
            DeleteObject(bg);
            SetBkMode(hdc, TRANSPARENT);
            SetTextColor(hdc, RGB(0x1b, 0x24, 0x32));
            if (g_delFont) SelectObject(hdc, g_delFont);
            wchar_t buf[256];
            int len = GetWindowTextW(hwnd, buf, 256);
            RECT tr = {DS(26), DS(20), rc.right - DS(26), DS(117)};
            DrawTextW(hdc, buf, len, &tr, DT_LEFT | DT_WORDBREAK | DT_NOPREFIX);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_ERASEBKGND:
            return 1;
        case WM_CLOSE:
            // 2026-10-30：以前直接 return 0 → 用户点 X "完全没反应"（本次
            // 客户投诉的就是这个）。现在改成**隐藏窗口、删除转后台继续**：
            // 既能给用户反馈，又不会半途中止。
            ShowWindow(hwnd, SW_HIDE);
            {
                HWND ow = (HWND)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
                if (ow) EnableWindow(ow, TRUE);
            }
            seedrecover::LogInfo(
                "swap leftover delete UI: user closed -> continue in background");
            return 0;
        case WM_DEL_PROGRESS: {
            wchar_t t[256];
            // 格式串含中文 → 必须 Tr()（i18n 门禁 C1）
            const unsigned long long el =
                (GetTickCount64() - g_delStart) / 1000;
            if (el >= 5) {
                // 2026-10-30 用户规格：预计要删很久时，明确告诉用户可以先去忙
                swprintf(t, 256,
                         Tr(L"正在删除旧系统…\n已删除 %ld 个文件，失败 %ld 个，已用 %llu 秒\n"
                            L"文件较多，可能要几分钟：可点「在后台继续」去做别的，删完会提示"),
                         (long)wp, (long)lp, el);
            } else {
                swprintf(t, 256,
                         Tr(L"正在删除旧系统…\n已删除 %ld 个文件，失败 %ld 个，已用 %llu 秒"),
                         (long)wp, (long)lp, el);
            }
            SetWindowTextW(hwnd, t);
            InvalidateRect(hwnd, nullptr, TRUE);
            return 0;
        }
        case WM_DEL_DONE:
            DestroyWindow(hwnd);
            PostQuitMessage(0);
            return 0;
        default:
            return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

// 模态运行删除：起工作线程 → 消息循环收进度 → 完成后返回「~old 是否仍在」。
// 返回 true=~old 仍在（未删完/失败），false=已删完（dir 已消失）。
// ⚠️ 两处失败路径（建窗/CreateThread 失败）必须 return true ——
// 返回 false 会被调用方当成"已删成功"，提示误导用户。

// 0.7.54 诊断：真实删除工作放在独立函数。
// 现场证据（1016-4）：日志停在 tree delete begin、无 crash dump、窗口一闪消失
// = 进程在 DeleteRec 内死亡。MinGW 不支持 MSVC 的 __try/__except →
// 改用 AddVectoredExceptionHandler：异常发生时先把异常码用纯 Win32 写进
// 主日志，再继续搜索（最终仍会被未处理过滤器/系统终止，但留了线索）。
static LONG WINAPI DelWorkerVeh(PEXCEPTION_POINTERS ep) {
    static LONG busy = 0;
    if (InterlockedExchange(&busy, 1) != 0)
        return EXCEPTION_CONTINUE_SEARCH;  // 防重入（异常处理里再崩就放行）
    if (!ep || !ep->ExceptionRecord)
        return EXCEPTION_CONTINUE_SEARCH;
    DWORD code = ep->ExceptionRecord->ExceptionCode;
    void* addr = ep->ExceptionRecord->ExceptionAddress;
    // 只记录"看起来致命"的异常码，避免 C++ 内部 EH（0xE06D7363 等）噪音
    if (code == EXCEPTION_ACCESS_VIOLATION || code == EXCEPTION_STACK_OVERFLOW ||
        code == EXCEPTION_ILLEGAL_INSTRUCTION ||
        code == EXCEPTION_PRIV_INSTRUCTION ||
        code == EXCEPTION_IN_PAGE_ERROR) {
        char buf[96];
        int n = snprintf(buf, sizeof(buf),
                         "[VEH] delete worker exception code=0x%08lX addr=%p\r\n",
                         (unsigned long)code, addr);
        if (n > 0)
            seedrecover::LogSehNote(buf, (unsigned long)n);
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

static void DoDeleteWork(const seedrecover::SwapLeftInfo& info, HWND hwnd) {
    // 0.7.55：C++ 异常兜底 —— std::wstring 分配失败/实现定义异常不该带走进程。
    // （访问违例是 SEH 不是 C++ 异常，由上方 VEH 捕获；这里只拦得住 C++ 层。）
    try {
        seedrecover::DeleteSwapLeftover(
            info, [hwnd](long ok, long fail, long) {
                PostMessageW(hwnd, WM_DEL_PROGRESS, (WPARAM)ok, (LPARAM)fail);
            });
    } catch (const std::exception& e) {
        seedrecover::LogWarn(std::string("swap leftover delete: exception: ") +
                            e.what());
    } catch (...) {
        seedrecover::LogWarn("swap leftover delete: unknown C++ exception");
    }
}

// 删除线程的上下文与入口。
// 入口必须是**独立函数且带 WINAPI（__stdcall）**：无捕获 lambda 的调用约定是
// __cdecl，x86 上与 LPTHREAD_START_ROUTINE（__stdcall）不兼容，只能靠
// -fpermissive 勉强转换 —— 那是编译器在替我们冒险，不是正确写法。
struct DelWorkerCtx {
    seedrecover::SwapLeftInfo info;
    HWND hwnd;
};

static DWORD WINAPI DelWorkerProc(LPVOID p) {
    auto* c = static_cast<DelWorkerCtx*>(p);
    // 2026-10-30：删 2.7 万文件会把磁盘打满、explorer 都卡（客户现场
    // 两个 explorer dump）。用后台模式让前台优先（Win7+ 有效）；
    // 代价是删得稍慢，但界面/桌面不再"假死"。
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN);
    // VEH 兜底（0.7.54）：删除线程内致命异常先落一条再放行 —
    // 崩溃过滤器若没写出 dump 也留线索。线程结束时移除。
    PVOID veh = AddVectoredExceptionHandler(1, DelWorkerVeh);
    DoDeleteWork(c->info, c->hwnd);
    if (veh)
        RemoveVectoredExceptionHandler(veh);
    // 删完复核目录是否还在
    std::wstring dir = std::wstring(1, c->info.drive) +
                       (c->info.isNew ? L":\\~new" : L":\\~old");
    bool still = GetFileAttributesW(dir.c_str()) != INVALID_FILE_ATTRIBUTES;
    PostMessageW(c->hwnd, WM_DEL_DONE, still ? 1 : 0, 0);
    delete c;
    return 0;
}

// 2026-12-03：只有子目录顶层全是已知程序文件（或允许的运行库前缀）时，
// 才整棵递归删除；混入用户文件时保留整个子目录，避免承诺“其他文件保留”
// 与 rmdir /s /q 的行为冲突。
bool DirOnlyHasOwnedEntries(const std::wstring& dir,
                            const std::vector<const wchar_t*>& allowed,
                            bool allowApiRuntime) {
    const std::wstring pattern = dir + L"\\*";
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW(pattern.c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE)
        return GetLastError() == ERROR_FILE_NOT_FOUND ||
               GetLastError() == ERROR_PATH_NOT_FOUND;
    bool onlyOwned = true;
    do {
        const std::wstring name = fd.cFileName;
        if (name == L"." || name == L"..") continue;
        bool ok = false;
        for (const wchar_t* a : allowed) {
            if (_wcsicmp(name.c_str(), a) == 0) { ok = true; break; }
        }
        if (!ok && allowApiRuntime &&
            name.rfind(L"api-ms-win-", 0) == 0 && name.size() > 4 &&
            _wcsicmp(name.c_str() + name.size() - 4, L".dll") == 0)
            ok = true;
        if (!ok) { onlyOwned = false; break; }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return onlyOwned;
}

// 程序自删（用户 2026-10-20 规格：删除旧系统后自删）。
// 正在运行的 exe/DLL 不能当场删除 —— 起一个**分离的** cmd：等本进程退出后
// 反复删除**本程序拥有的文件/目录**（最多 30 次），目录里若混有用户文件则保留
// 这些文件，只有目录已空时才移除目录；单文件版再补删原始 EXE（在缓存目录之外）。
// 返回 false = 删除助手没有启动，调用方不能向用户宣称“已删除/将删除”。
bool ScheduleProgramSelfDelete(const std::wstring& dir,
                               const std::wstring& extraFile) {
    if (dir.size() < 4)
        return false;
    static const wchar_t* kOwnedFiles[] = {
        L"SeedRecover.exe", L"SeedRecoverUI.exe", L"SeedRecoverCheck.exe",
        L"SeedRecover_x86.exe", L"SeedRecoverUI_x86.exe",
        L"SeedRecoverCheck_x86.exe", L"SeedRecover-Portable.exe",
        L"SeedRecover-Portable-CLI.exe", L"SeedRecoverUpdater.exe",
        L"libwim-15.dll", L"ucrtbase.dll",
        L"version.json", L"README.txt", L"LICENSE", L"SHA256SUMS.txt",
        L"THIRD_PARTY_LICENSES.txt", L"restore-task.conf",
        L"restore-task.json",
    };
    static const std::vector<const wchar_t*> kX64 = {
        L"SeedRecover.exe", L"SeedRecoverUI.exe", L"SeedRecoverCheck.exe",
        L"libwim-15.dll", L"ucrtbase.dll",
    };
    static const std::vector<const wchar_t*> kLang = {
        L"en.lang", L"zh-CN.lang", L"zh-TW.lang",
    };
    static const std::vector<const wchar_t*> kSkin = {
        L"main.xml", L"confirm.xml", L"instance.xml", L"passwd.xml",
        L"main-chrome.png", L"title-logo.png", L"top-100.png",
        L"top-200.png", L"top-fixed-100.png", L"top-fixed-200.png",
        L"top-band.png", L"bottom-band.png", L"themes",
    };
    static const std::vector<const wchar_t*> kResources = {
        L"README.txt", L"SeedRecover.ico",
    };
    static const std::vector<const wchar_t*> kBootfiles = {
        L"bcd", L"sb", L"alpine", L"grldr", L"grldr.mbr",
        L"initramfs-zjrestore.cpio.gz", L"vmlinuz-zjrestore",
        L"mbr-boot-code.bin", L"ntfs-boot-code.bin",
        L"ntfs-boot-cont.bin", L"portable-stub.exe",
        L"portable-stub-gui.exe", L"rescue-build.txt",
        L"zj-ea-apply.exe", L"zj-restore-boot.exe", L"zjlog.sh",
        L"zjrestore-lite.sh", L"zjtarget.sh", L"Drivers-README.txt",
    };
    struct OwnedDir {
        const wchar_t* name;
        const std::vector<const wchar_t*>* allowed;
        bool apiRuntime;
    };
    const OwnedDir kOwnedDirs[] = {
        {L"lang", &kLang, false},
        {L"skin", &kSkin, false},
        {L"resources", &kResources, false},
        {L"bootfiles", &kBootfiles, false},
        {L"x64", &kX64, true},
    };
    const auto quoted = [&](const std::wstring& p) {
        return L"\"" + p + L"\"";
    };
    std::vector<std::wstring> safeDirs;
    for (const auto& d : kOwnedDirs) {
        const std::wstring path = dir + L"\\" + d.name;
        if (DirOnlyHasOwnedEntries(path, *d.allowed, d.apiRuntime))
            safeDirs.push_back(path);
        else
            seedrecover::LogInfo("self-delete: keeping dir with foreign files: " +
                                seedrecover::W2U(path));
    }
    std::wstring cmdline =
        L"cmd.exe /c ping -n 5 127.0.0.1 >nul & set \"zjdone=\" & "
        L"for /l %i in (1,1,30) do @(";
    for (const wchar_t* name : kOwnedFiles)
        cmdline += L"del /f /q " + quoted(dir + L"\\" + name) +
                   L" 2>nul & ";
    // 运行库按前缀成组，避免把用户自己的同名文件当成程序文件。
    cmdline += L"del /f /q " + quoted(dir + L"\\api-ms-win-*.dll") +
               L" 2>nul & ";
    for (const auto& path : safeDirs)
        cmdline += L"rmdir /s /q " + quoted(path) + L" 2>nul & ";
    cmdline += L"if not exist " + quoted(dir + L"\\SeedRecoverUI.exe") +
               L" if not exist " + quoted(dir + L"\\libwim-15.dll") +
               L" set \"zjdone=1\") & "
               L"if defined zjdone (rmdir " + quoted(dir) +
               L" 2>nul & ";
    if (!extraFile.empty())
        cmdline += L"del /f /q " + quoted(extraFile) + L" 2>nul & ";
    cmdline += L"exit /b)";
    std::vector<wchar_t> mut(cmdline.begin(), cmdline.end());
    mut.push_back(0);
    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi = {};
    if (CreateProcessW(nullptr, mut.data(), nullptr, nullptr, FALSE,
                       CREATE_NO_WINDOW | DETACHED_PROCESS, nullptr, nullptr,
                       &si, &pi)) {
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
        seedrecover::LogInfo("self-delete scheduled (owned program files "
                            "will be removed after exit; user files kept; "
                            "original portable exe=" +
                            seedrecover::W2U(extraFile) + ")");
        return true;
    }
    seedrecover::LogWarn("self-delete spawn failed err=" +
                        std::to_string(GetLastError()));
    return false;
}

bool PathIsUnderDir(const std::wstring& path, const std::wstring& dir) {
    if (dir.empty() || path.size() < dir.size())
        return false;
    if (_wcsnicmp(path.c_str(), dir.c_str(), dir.size()) != 0)
        return false;
    return path.size() == dir.size() || path[dir.size()] == L'\\';
}

bool PathOnAnyDesktop(const std::wstring& dir) {
    wchar_t buf[MAX_PATH] = {};
    if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_DESKTOPDIRECTORY, nullptr,
                                   SHGFP_TYPE_CURRENT, buf)) &&
        PathIsUnderDir(dir, buf))
        return true;
    buf[0] = 0;
    if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_COMMON_DESKTOPDIRECTORY,
                                   nullptr, SHGFP_TYPE_CURRENT, buf)) &&
        PathIsUnderDir(dir, buf))
        return true;
    return false;
}

// 用户 2026-11-14 第 4 条：
//   strongest=false（普通“删除旧系统并自删”）只删**桌面快捷方式**；程序确实
//     在桌面上时才删那个桌面目录。Program Files 安装、日志、U 盘/光盘副本不删。
//   strongest=true（「更多功能 → 自删除」）删除程序文件/本程序日志；目录内的
//     用户文件保留，只有目录已空时才移除目录。
bool SelfDeleteScoped(const std::wstring& dir, bool strongest) {
    const int links = seedrecover::RemoveDesktopShortcutsForExeNames(
        {L"SeedRecover.exe", L"SeedRecoverUI.exe"});
    seedrecover::LogInfo("self-delete: desktop shortcuts removed=" +
                        std::to_string(links) + " scope=" +
                        (strongest ? "program-owned" : "desktop-only"));
    if (!strongest && !PathOnAnyDesktop(dir)) {
        seedrecover::LogInfo("self-delete: program dir kept (not on desktop): " +
                            seedrecover::W2U(dir));
        return true;  // 按设计保留，不是删除失败
    }
    const std::wstring original =
        strongest ? seedrecover::PortableSourcePath() : std::wstring();
    return ScheduleProgramSelfDelete(dir, original);
}

bool RunDeleteWithProgress(HWND owner, const seedrecover::SwapLeftInfo& it) {
    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = DelProgWndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    wc.lpszClassName = kDelProgClass;
    RegisterClassExW(&wc);

    // 字体：微软雅黑 14；按当前显示器 DPI 重建，避免副屏缩放后仍用小字。
    g_delScale = FitDialogScale(owner,DialogScale(owner),500,270);
    if (!g_delFont || std::abs(g_delFontScale - g_delScale) > 0.01) {
        if (g_delFont) DeleteObject(g_delFont);
        g_delFont = CreateFontW(-(LONG)lround(16.0 * g_delScale), 0, 0, 0,
                                FW_NORMAL, FALSE, FALSE, FALSE,
                                DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                                CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");
        g_delFontScale = g_delScale;
    }

    // 屏幕居中，96-DPI 基准 420x200
    const auto rect=native_style::centered(owner,DS(480),DS(220),WS_POPUP | WS_CAPTION | WS_SYSMENU,WS_EX_TOOLWINDOW);
    HWND hwnd = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW, kDelProgClass,
        Tr(L"删除旧系统"),
        WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN,
        rect.left, rect.top, rect.right-rect.left, rect.bottom-rect.top, owner, nullptr,
        GetModuleHandleW(nullptr), nullptr);
    if (!hwnd) {
        seedrecover::LogWarn("swap leftover delete UI: CreateWindowExW failed err=" +
                            std::to_string(GetLastError()));
        return true;  // 失败 = ~old 仍在（不能报成"已删成功"）
    }

    // 2026-10-30（客户实测）：删除期间**禁用主窗**。进度窗是 TOPMOST，
    // 主窗若还能点，用户点「日志」会弹出一个被进度窗挡住的确认框 → 看起来
    // "按钮点不动"。把 owner 记到窗口里，隐藏进度窗时再恢复。
    ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)owner);
    if (owner) ::EnableWindow(owner, FALSE);
    // 初始文案
    SetWindowTextW(hwnd, Tr(L"正在删除旧系统…\n准备中…"));
    ShowWindow(hwnd, SW_SHOW);
    UpdateWindow(hwnd);
    seedrecover::LogInfo("swap leftover delete UI: progress window shown, dir=" +
                        std::string(1, (char)it.drive) +
                        (it.isNew ? ":\\~new" : ":\\~old"));

    // 工作线程：删除 + PostMessage 进度
    auto* ctx = new DelWorkerCtx{it, hwnd};
    // 0.7.55 栈加固：DeleteRec 递归删整棵 Windows 树（WinSxS/AppData 深路径），
    // 每帧 WIN32_FIND_DATAW≈592B + 两个 wstring ≈700B；默认 1MB 栈在极深树
    // 可栈溢出（EXCEPTION_STACK_OVERFLOW，VEH 0.7.54 可见 code=0xC00000FD）。
    // 提到 8MB —— 8MB/700B ≈ 12000 层，远超真实 Windows 树深度。
    HANDLE hThread = CreateThread(nullptr, kDeleteWorkerStackBytes,
                                  DelWorkerProc, ctx, 0, nullptr);
    if (!hThread) {
        seedrecover::LogWarn("swap leftover delete UI: CreateThread failed err=" +
                            std::to_string(GetLastError()));
        DestroyWindow(hwnd);
        if (owner) ::EnableWindow(owner, TRUE);  // 别把主窗永远禁着
        return true;  // 失败 = ~old 仍在（不能报成"已删成功"）
    }
    CloseHandle(hThread);

    // 模态消息循环（直到 WM_DEL_DONE → DestroyWindow → PostQuitMessage）
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (owner) ::EnableWindow(owner, TRUE);
    seedrecover::LogInfo("swap leftover delete UI: message loop exited");
    // 从 WM_QUIT 的 wParam 取不出 stillThere（已 destroy）→ 用目录复核
    std::wstring dir = std::wstring(1, it.drive) +
                       (it.isNew ? L":\\~new" : L":\\~old");
    return GetFileAttributesW(dir.c_str()) != INVALID_FILE_ATTRIBUTES;
}

}  // namespace

// 「更多功能 → 自删除（含程序目录）」/「删除日志」的对外入口。
// 必须在匿名命名空间之外：调用方在 main_form_bootmenu.cpp。
bool SeedRecoverSelfDeleteScoped(HWND owner, bool strongest) {
    (void)owner;
    return SelfDeleteScoped(seedrecover::AppDir(), strongest);
}

bool SeedRecoverDeleteSwapLeftWithProgress(HWND owner,
                                          const seedrecover::SwapLeftInfo& it) {
    // RunDeleteWithProgress 返回 true = 目录仍在；对外改成 true = 删除成功。
    return !RunDeleteWithProgress(owner, it);
}

void SeedRecoverClearLogs(HWND owner) {
    const std::wstring dir = seedrecover::LogBaseDir() + L"\\logs";
    const int removed = seedrecover::PruneLogDirToBudget(dir, 1, 0);
    seedrecover::LogInfo("clear-logs: removed=" + std::to_string(removed) +
                        " dir=" + seedrecover::W2U(dir));
    std::wstring msg = seedrecover::Tr(L"已删除日志文件数量：");
    msg += std::to_wstring(removed);
    msg += seedrecover::Tr(L"\n当前会话日志在程序退出后才能删除，保留到下次启动清理。");
    MessageBoxW(owner, msg.c_str(), seedrecover::Tr(L"删除日志"),
                MB_OK | MB_ICONINFORMATION);
}

using namespace DuiLib;

namespace {
// 主窗口客户区就是整窗；与 main.xml 和装饰图使用同一设计比例。
const wchar_t* kWndClass = L"SeedRecoverUI";  // = CMainForm::GetWindowClassName()

// 启动时取光标所在显示器的有效 DPI；Win7 没有 Shcore/GetDpiForMonitor 时
// 回退到系统 LOGPIXELSX。窗口随后在主显示器/光标所在屏居中。
int StartupDpi() {
    POINT pt{};
    ::GetCursorPos(&pt);
    const HMONITOR mon = ::MonitorFromPoint(pt, MONITOR_DEFAULTTOPRIMARY);
    using GetDpiForMonitorFn = HRESULT(WINAPI*)(HMONITOR, int, UINT*, UINT*);
    if (HMODULE shcore = ::LoadLibraryW(L"Shcore.dll")) {
        const FARPROC proc = ::GetProcAddress(shcore, "GetDpiForMonitor");
        GetDpiForMonitorFn fn = nullptr;
        static_assert(sizeof(fn) == sizeof(proc), "function pointer size");
        if (proc) std::memcpy(&fn, &proc, sizeof(fn));
        if (fn) {
            UINT dx = 0, dy = 0;
            const HRESULT hr = fn(mon, 0 /* MDT_EFFECTIVE_DPI */, &dx, &dy);
            ::FreeLibrary(shcore);
            if (SUCCEEDED(hr) && dx) return (int)dx;
        } else {
            ::FreeLibrary(shcore);
        }
    }
    HDC dc = ::GetDC(nullptr);
    const int dpi = dc ? ::GetDeviceCaps(dc, LOGPIXELSX) : 96;
    if (dc) ::ReleaseDC(nullptr, dc);
    return dpi > 0 ? dpi : 96;
}

// 先按 DPI 曲线缩放，再保证窗口不超过当前工作区（小屏/低分辨率兜底）。
main_skin::Scale3 StartupScale() {
    main_skin::Scale3 scale = main_skin::ScaleForDpi(StartupDpi());
    POINT pt{};
    ::GetCursorPos(&pt);
    const HMONITOR mon = ::MonitorFromPoint(pt, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (::GetMonitorInfoW(mon, &mi)) {
        const double availW = (mi.rcWork.right - mi.rcWork.left) - 32.0;
        const double availH = (mi.rcWork.bottom - mi.rcWork.top) - 64.0;
        double fit = 1.0;
        if (main_skin::kWidth * scale.x > availW)
            fit = (std::min)(fit, availW / (main_skin::kWidth * scale.x));
        if (main_skin::kWindowHeight * scale.y > availH)
            fit = (std::min)(fit, availH / (main_skin::kWindowHeight * scale.y));
        scale.x *= fit;
        scale.y *= fit;
        scale.font *= fit;
    }
    if (scale.x < main_skin::kMinScale) scale.x = main_skin::kMinScale;
    if (scale.y < main_skin::kMinScale) scale.y = main_skin::kMinScale;
    if (scale.font < main_skin::kMinScale) scale.font = main_skin::kMinScale;
    if (scale.x > main_skin::kMaxScale) scale.x = main_skin::kMaxScale;
    if (scale.y > main_skin::kMaxScale) scale.y = main_skin::kMaxScale;
    if (scale.font > main_skin::kMaxScale) scale.font = main_skin::kMaxScale;
    return scale;
}

// 单实例互斥体名：Global\ = 整机唯一（跨会话）。命名内核对象要
// SeCreateGlobalPrivilege —— 本 exe 已 requireAdministrator 提权，所以拿得到；
// 万一 CreateMutex 失败则降级为「不做单实例检查」，不影响主流程。
const wchar_t* kMutexName = L"Global\\SeedRecoverUI_SingleInstance";

// 查旧实例是否正在执行备份/还原。查询失败（超时 / 被 UIPI 拦截）一律当作「忙」：
// 安全优先 —— 宁可不给关，也不能让用户误关掉正在写盘的进程。
bool QueryPrevBusy(HWND hPrev) {
    DWORD_PTR r = 0;
    if (!::SendMessageTimeoutW(hPrev, WM_SR_QUERY_BUSY, 0, 0, SMTO_ABORTIFHUNG, 1500, &r))
        return true;
    return r != 0;
}

// 把已有窗口带到前台（必要时还原最小化）。本进程刚被用户启动、握有前台权限，
// 因此 SetForegroundWindow 到别的进程的窗口是被允许的。
void ActivatePrev(HWND hPrev) {
    ::ShowWindow(hPrev, ::IsIconic(hPrev) ? SW_RESTORE : SW_SHOW);
    ::BringWindowToTop(hPrev);
    ::SetForegroundWindow(hPrev);
}

// 请旧实例退出，并等它真正走完（最多 5s），避免两个实例短暂并存。
void ClosePrevAndWait(HWND hPrev) {
    DWORD pid = 0;
    ::GetWindowThreadProcessId(hPrev, &pid);
    HANDLE hp = pid ? ::OpenProcess(SYNCHRONIZE, FALSE, pid) : nullptr;
    ::PostMessageW(hPrev, WM_CLOSE, 0, 0);
    if (hp) {
        ::WaitForSingleObject(hp, 5000);
        ::CloseHandle(hp);
    }
}

// 立即重启（与 CMainForm::RebootNow 同款实现；本块在 WinMain 里、还没有窗体）。
// 不用 shutdown.exe 的 /t：那会弹「一分钟后关闭」对话框。两条路都记返回码。
using seedrecover::LogInfo;
using seedrecover::LogWarn;
using seedrecover::RunProcess;
using seedrecover::SysToolPath;
using seedrecover::Tr;
void RebootNowG() {
    HANDLE hToken = nullptr;
    if (::OpenProcessToken(::GetCurrentProcess(),
                           TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &hToken)) {
        TOKEN_PRIVILEGES tp = {};
        tp.PrivilegeCount = 1;
        if (::LookupPrivilegeValueW(nullptr, SE_SHUTDOWN_NAME,
                                    &tp.Privileges[0].Luid)) {
            tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
            ::SetLastError(0);
            if (!::AdjustTokenPrivileges(hToken, FALSE, &tp, 0, nullptr,
                                         nullptr) ||
                ::GetLastError() == ERROR_NOT_ALL_ASSIGNED)
                LogWarn("reboot: enable SeShutdownPrivilege failed err=" +
                        std::to_string(::GetLastError()));
        }
        ::CloseHandle(hToken);
    }
    if (!::ExitWindowsEx(EWX_REBOOT | EWX_FORCEIFHUNG,
                         SHTDN_REASON_MAJOR_APPLICATION |
                             SHTDN_REASON_MINOR_MAINTENANCE |
                             SHTDN_REASON_FLAG_PLANNED)) {
        DWORD e1 = ::GetLastError();
        std::string out;
        int rc = RunProcess(SysToolPath(L"shutdown.exe"), L"/r /t 0", out);
        LogWarn("reboot: ExitWindowsEx failed err=" + std::to_string(e1) +
                "; shutdown.exe rc=" + std::to_string(rc) + " out=" + out);
    } else {
        LogInfo("reboot: ExitWindowsEx ok");
    }
}

// 2026-12-02：返回旧系统的准备阶段包含 BCD 导出、软件目录落盘、契约写入，
// 慢盘/杀软下可能数秒。确认后显示一个不可取消的忙碌窗，worker 里执行
// StageReturnOld；窗口保持重绘，避免“界面卡死被强杀”留下半成品。
namespace {
constexpr wchar_t kReturnBusyClass[] = L"ZjReturnOldBusy";

LRESULT CALLBACK ReturnBusyProc(HWND h, UINT msg, WPARAM w, LPARAM l) {
    switch (msg) {
    case WM_CREATE: {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(l);
        const double scale = cs && cs->lpCreateParams
                                 ? *static_cast<const double*>(cs->lpCreateParams)
                                 : 1.0;
        const auto S = [scale](int px) { return (int)lround(px * scale); };
        HFONT font = CreateFontW(-(LONG)lround(18.0 * scale), 0, 0, 0,
                                 FW_NORMAL, FALSE, FALSE, FALSE,
                                 DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                                 CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                 DEFAULT_PITCH | FF_DONTCARE,
                                 L"Microsoft YaHei UI");
        SetWindowLongPtrW(h, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(font));
        HWND label = CreateWindowExW(
            0, L"STATIC", Tr(L"正在准备返回旧系统，请稍候…"),
            WS_CHILD | WS_VISIBLE | SS_LEFT, S(26), S(28), S(428), S(44),
            h, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (label && font) SendMessageW(label, WM_SETFONT, (WPARAM)font, TRUE);
        HWND bar = CreateWindowExW(
            0, PROGRESS_CLASSW, nullptr,
            WS_CHILD | WS_VISIBLE | PBS_MARQUEE, S(26), S(84), S(428), S(10),
            h, nullptr, GetModuleHandleW(nullptr), nullptr);
        native_style::progress(bar);
        if (bar) SendMessageW(bar, PBM_SETMARQUEE, TRUE, 30);
        return 0;
    }
    case WM_CLOSE:
        return 0;  // 准备阶段不允许用户取消
    case WM_CTLCOLORSTATIC: return native_style::label(w);
    case WM_DESTROY: {
        HFONT font = reinterpret_cast<HFONT>(GetWindowLongPtrW(h, GWLP_USERDATA));
        if (font) DeleteObject(font);
        SetWindowLongPtrW(h, GWLP_USERDATA, 0);
        return 0;
    }
    }
    return DefWindowProcW(h, msg, w, l);
}

bool RunReturnOldWithProgress(HWND owner, const seedrecover::PartitionInfo& target,
                              bool allowMismatch, int& rc, std::string& err) {
    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = ReturnBusyProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    wc.hCursor = LoadCursorW(nullptr, IDC_WAIT);
    wc.lpszClassName = kReturnBusyClass;
    RegisterClassExW(&wc);
    double scale = FitDialogScale(owner,DialogScale(owner),500,180);
    const auto rect=native_style::centered(owner,native_style::px(scale,480),native_style::px(scale,130),
        WS_POPUP|WS_CAPTION,WS_EX_TOOLWINDOW);
    HWND hwnd = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW, kReturnBusyClass,
        Tr(L"返回旧系统"), WS_POPUP | WS_CAPTION,
        rect.left, rect.top, rect.right-rect.left, rect.bottom-rect.top, owner, nullptr,
        GetModuleHandleW(nullptr), &scale);
    if (!hwnd) return false;
    if (owner) EnableWindow(owner, FALSE);
    ShowWindow(hwnd, SW_SHOW);
    UpdateWindow(hwnd);

    std::atomic<bool> done{false};
    std::thread worker([&] {
        try {
            rc = seedrecover::StageReturnOld(target, err, nullptr, allowMismatch);
        } catch (...) {
            rc = 1;
            err = "exception while staging return-old";
        }
        done = true;
    });
    while (!done) {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        HANDLE wh = reinterpret_cast<HANDLE>(
            static_cast<uintptr_t>(worker.native_handle()));
        MsgWaitForMultipleObjects(1, &wh, FALSE, 30, QS_ALLINPUT);
    }
    worker.join();
    DestroyWindow(hwnd);
    if (owner) EnableWindow(owner, TRUE);
    if (owner) SetForegroundWindow(owner);
    return true;
}
}  // namespace

// ── 「返回旧系统」（PIT-139，方案 C）──────────────────────────────────
// **先确认、后暂存**：确认框的「取消」是安全项（回车/ESC 都落这里）——
// 用户选了取消就必须**一个字节都没动**，否则 BCD 里的单次启动会在他下次
// 手动重启时把机器带回救援层（那不是他想要的）。
// 确认之后才 StageReturnOld（写契约 + 部署引导 + 单次启动），成功即重启。
// 目录反向交换（根 -> ~new 后丢弃；~old -> 根）一律在 Linux 救援层完成：
// 在 Windows 里改名正在运行的系统树不可回滚，救援层里没有进程占用。
// owner = 主窗口 HWND：PIT-140（用户 2026-10-13）——启动期弹框原来一律传
// nullptr，于是对话框与主窗口是两个互不相关的顶层窗口：既不在主窗口之上
// （用户看到「处理备返的旧系统」藏在主界面背后），也没有模态禁用（主界面
// 还能点）。带 owner 后 RunModal 会 EnableWindow(owner,FALSE) 并且**被拥有
// 窗口永远在 owner 之上**（Win32 Z 序保证），正好满足「不选择不允许做其它事」。
bool StageReturnOldFlow(HWND owner, wchar_t drive) {
    seedrecover::PartitionInfo target;
    seedrecover::PartitionStyle tgtStyle = seedrecover::PartitionStyle::Unknown;
    bool found = false;
    for (const auto& d : seedrecover::EnumerateDisks())
        for (const auto& p : d.parts)
            if (!p.letter.empty() &&
                ::towupper(p.letter[0]) == ::towupper(drive)) {
                target = p;
                tgtStyle = d.style;
                found = true;
            }
    if (!found) {
        ::MessageBoxW(owner, Tr(L"找不到该分区，无法返回旧系统。"),
                      Tr(L"返回旧系统"), MB_OK | MB_ICONWARNING);
        return false;
    }
    bool hasOld = false, hasRoot = false;
    std::string det;
    if (!seedrecover::DetectReturnOldCapability(target, &hasOld, &hasRoot,
                                               det) ||
        !hasOld) {
        ::MessageBoxW(owner,
                      (std::wstring(Tr(L"该分区上没有可用的旧系统（~old\\Windows）。\n")) +
                       U2W8(det))
                          .c_str(),
                      Tr(L"返回旧系统"), MB_OK | MB_ICONWARNING);
        return false;
    }
    // 引导方式不匹配：用户 2026-11-09 定案 —— 警告 + "我确认，仍要继续"
    //（默认取消）。确认后传 allowBootPathMismatch=true；CLI 无交互 → 保持拒绝。
    bool allowMismatch = false;
    switch (seedrecover::CheckStagedBootPath(seedrecover::IsUefiFirmware(),
                                            tgtStyle)) {
        case seedrecover::StagedBootPath::Ok:
            break;
        default:
            if (::MessageBoxW(
                    owner,
                    Tr(L"警告：当前启动方式与目标盘分区格式不一致，重启后可能"
                       L"进不了恢复环境。\n\n仍要继续吗？"),
                    Tr(L"引导方式不一致"),
                    MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES) {
                LogInfo("return-old cancelled by user (boot path mismatch)");
                return false;
            }
            allowMismatch = true;
            break;
    }
    std::wstring msg =
        std::wstring(Tr(L"将重启进入恢复环境，把旧系统搬回根目录。")) + L"\n" +
        Tr(L"当前新系统将被丢弃，无法再使用。") + L"\n" +
        Tr(L"确认后立即重启执行。");
    if (CConfirmDlg::Ask2(owner, Tr(L"返回旧系统"), msg, Tr(L"取消"),
                          Tr(L"立即重启"),
                          /*defaultIsRight=*/false) != 1) {
        LogInfo("return-old cancelled by user (nothing was written)");
        return false;
    }
    std::string err;
    bool needReboot = false;
    int rc = 1;
    if (!RunReturnOldWithProgress(owner, target, allowMismatch, rc, err))
        rc = seedrecover::StageReturnOld(target, err, &needReboot, allowMismatch);
    if (rc != 0) {
        ::MessageBoxW(owner,
                      (std::wstring(Tr(L"无法返回旧系统：\n")) + U2W8(err))
                          .c_str(),
                      Tr(L"返回旧系统"), MB_OK | MB_ICONWARNING);
        return false;
    }
    RebootNowG();
    return true;
}
}  // namespace

// Shared GUI entry: startup and explicit More-menu rollback use the same confirmation.
bool ShowReturnOldFlow(HWND owner, wchar_t drive) {
    return StageReturnOldFlow(owner, drive);
}

int APIENTRY WinMain(HINSTANCE hInstance, HINSTANCE, LPSTR, int) {
    // 位数自举：32 位 GUI 在 64 位 Windows 上换成 <ExeDir>\x64\SeedRecoverUI.exe 再跑
    {
        int reexecCode = 0;
        if (seedrecover::ReexecX64IfNeeded(&reexecCode, /*wait=*/false))
            return reexecCode;
    }
    // 崩溃处理：装在最前面（真实进程），崩溃时把 dump+文本写到 <日志根>\logs\crash\。
    seedrecover::InstallCrashHandler(seedrecover::LogBaseDir());
    // i18n：词典必须在任何 Tr() 与建窗之前装好（皮肤 XML 也是在建窗时翻译的）。
    // GUI 只认 SEEDRECOVER_LANG 环境变量 + 系统界面语言（CLI 另支持 --lang）。
    seedrecover::InitI18n(nullptr);
    // 临时目录兜底（PIT-192）：刚还原完的新系统可能连 %TEMP% 目录都没有，
    // 不建出来会让 wimlib / dism 的临时动作全部失败。
    seedrecover::EnsureTempDir();
    CPaintManagerUI::SetInstance(hInstance);
    // 资源根 = **应用目录**（不是 exe 目录）：启动器布局下 exe 在 <root>\x86\ 或 \x64\ 子目录里，
    // 而 skin\ 放在 <root>（与位数无关）→ 必须用 seedrecover::ExeDir()（它会自动上移一级）。
    CDuiString skinPath = seedrecover::ExeDir().c_str();
    skinPath += _T("\\skin\\");
    CPaintManagerUI::SetResourcePath(skinPath.GetData());

    HRESULT hr = ::CoInitialize(nullptr);
    if (FAILED(hr))
        return 1;

    // ── 单实例检查 ────────────────────────────────────────────────────
    // hMutex 持有到进程退出（不主动 CloseHandle）：只要本进程活着，后来者
    // 就会拿到 ERROR_ALREADY_EXISTS。
    HANDLE hMutex = ::CreateMutexW(nullptr, FALSE, kMutexName);
    if (hMutex && ::GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND hPrev = ::FindWindowW(kWndClass, nullptr);
        if (hPrev) {
            int choice = CInstanceDlg::Ask(QueryPrevBusy(hPrev));
            if (choice == CInstanceDlg::kUsePrevious) {
                ActivatePrev(hPrev);
                ::CloseHandle(hMutex);
                ::CoUninitialize();
                return 0;
            }
            if (choice == CInstanceDlg::kQuit) {
                ::CloseHandle(hMutex);
                ::CoUninitialize();
                return 0;
            }
            // kUseCurrent：请旧实例退出并等它收尾
            ClosePrevAndWait(hPrev);
            // 旧实例若因正在执行任务而拒绝关闭（或没响应），此刻仍在运行。
            // 绝不硬闯成双实例 —— 把它带回前台，本进程退出。
            hPrev = ::FindWindowW(kWndClass, nullptr);
            if (hPrev) {
                ActivatePrev(hPrev);
                // N19（2026-11-07）：原来 owner=nullptr，提示框可能出现在别处且不跟随
                // 旧实例窗口。以旧实例主窗为 owner，保证提示框压在该窗口之上。
                ::MessageBoxW(hPrev,
                              Tr(L"之前的程序正在执行任务，无法关闭。\n" L"已为你切回该窗口，请等任务结束后再重新打开。"),
                              Tr(L"芥子还原"), MB_OK | MB_ICONINFORMATION);
                ::CloseHandle(hMutex);
                ::CoUninitialize();
                return 0;
            }
        }
        // 找不到窗口：旧实例正在启动/退出途中 —— 直接继续，让本次成为新实例。
    }
    (void)hMutex;  // 另有分支已 CloseHandle；此处仅表示「本进程持锁」这一语义

    // 2026-11-30 用户定稿：主界面按 DPI 自动缩放。100% → 约 960×540，
    // 200% → 1500×844；必须先设比例，GetSkinFile 会据此缩放 XML 坐标/字号。
    main_skin::SetScale(StartupScale());
    CMainForm* pWnd = new CMainForm();
    // 老界面是「自绘无外框」窗口：WS_POPUP → 没有系统标题栏、没有可拉伸边框
    // （界面1 右下角无缩放拖柄）；最小化/关闭全部自绘（CWindowBtnUI）。
    // WS_EX_APPWINDOW 让无外框窗口仍然出现在任务栏。
    // 第二个参数是窗口标题 —— 无边框窗口（WS_POPUP + WS_EX_APPWINDOW）在任务栏
    // 与 Alt+Tab 里显示的就是它，必须是产品名而不是文件名/内部代号。
    HWND h = pWnd->Create(nullptr, Tr(L"芥子还原"),
                          WS_POPUP | WS_CLIPSIBLINGS | WS_CLIPCHILDREN,
                          WS_EX_APPWINDOW, 0, 0, main_skin::W(), main_skin::H());
    if (!h) {
        delete pWnd;
        ::CoUninitialize();
        return 2;
    }
    seedrecover::StartupPhase("create-window");
    // 窗口/任务栏图标（问题清单 E1；2026-11-16 用户裁定）：
    // 只有 GUI 通用入口（根目录 SeedRecoverUI.exe）内嵌品牌图标，真正的 x64/x86
    // 主程序不再内嵌 —— 否则同一个文件夹里会出现多个一模一样的图标，用户分不清
    // 该双击哪个。这里先试内嵌资源（老包/用户自打包仍可能带），没有再运行时读
    // <AppDir>\resources\SeedRecover.ico，最后才退回系统默认图标。
    // 从文件加载的图标归本进程所有，随窗口活到进程结束，不必 DestroyIcon。
    {
        const int cxSmall = ::GetSystemMetrics(SM_CXSMICON);
        const int cySmall = ::GetSystemMetrics(SM_CYSMICON);
        auto iconFromFile = [](int cx, int cy) -> HICON {
            const std::wstring ico =
                seedrecover::AppDir() + L"\\resources\\SeedRecover.ico";
            const UINT flags = LR_LOADFROMFILE |
                               ((cx > 0 && cy > 0) ? 0u : (UINT)LR_DEFAULTSIZE);
            return (HICON)::LoadImageW(nullptr, ico.c_str(), IMAGE_ICON, cx, cy,
                                      flags);
        };
        HICON ib = (HICON)::LoadImageW(hInstance, MAKEINTRESOURCEW(1), IMAGE_ICON,
                                       0, 0, LR_DEFAULTSIZE | LR_SHARED);
        if (!ib) ib = iconFromFile(0, 0);
        if (!ib) ib = ::LoadIconW(nullptr, IDI_APPLICATION);
        HICON is = (HICON)::LoadImageW(hInstance, MAKEINTRESOURCEW(1), IMAGE_ICON,
                                       cxSmall, cySmall, LR_SHARED);
        if (!is) is = iconFromFile(cxSmall, cySmall);
        if (!is) is = ::LoadIconW(nullptr, IDI_APPLICATION);
        if (ib)
            ::SendMessageW(h, WM_SETICON, ICON_BIG, (LPARAM)ib);
        if (is)
            ::SendMessageW(h, WM_SETICON, ICON_SMALL, (LPARAM)is);
    }
    // 圆角：WindowImplBase 只在 WM_SIZE 里套 SetWindowRgn（WinImplBase.cpp:211），
    // 而 XML（含 roundcorner）是在 WM_CREATE 期间才解析的，首次 WM_SIZE 可能更早，
    // 故建窗后手动再套一次（幂等，重复设置无副作用）。
    const int corner = main_skin::CornerDiameter();
    HRGN hRgn = ::CreateRoundRectRgn(0, 0, main_skin::W() + 1, main_skin::H() + 1,
                                     corner, corner);
    if (::SetWindowRgn(h, hRgn, TRUE) == 0)
        ::DeleteObject(hRgn);  // 成功时 region 归系统所有，不可再删

    pWnd->CenterWindow();
    pWnd->ShowWindow(true);
    // 先把首帧画出来，再做 swap 扫描等启动后置工作；否则窗口虽然 Show，
    // 用户看到的仍是空白/残影（2026-11-30 用户反馈打开慢）。
    ::UpdateWindow(h);
    seedrecover::StartupPhase("window-shown");  // 问题 2：到这里界面必须已经出来

    // （Q1「先落盘后搬家」，用户 2026-10-18：启动搬迁块已删除 —— 搬家等用户
    //  点「确定还原」后再做，避免"只想看看界面就复制一份"。SettleHome 由
    //  StageRestoreImpl 在确认后自动调用，仅还原/返回旧系统触发。）

    // ── A 引擎残留分流（0.7，用户 2026-10-09 规格；决策表 docs/23 §5）──────
    //   Delete → 后台删（不卡开窗）；Reuse/Redo → 只记日志（还原时接着处理）；
    //   AskUndo → 弹框询问（默认「保留不动」= 安全项；撤销 = 把旧系统搬回根）。
    {
        // 只在当前 Windows 系统盘逐项清理已确认可丢弃的垃圾；
        // .zj-rollback 和 legacy old-* 始终保留，不再整容器清空。
        seedrecover::CleanupTrashContainersAsync();
        for (const auto& it : seedrecover::ScanSwapLeftovers()) {
            const seedrecover::SwapLeftVerdict v =
                seedrecover::DecideSwapLeftover(it);
            const std::string tagN =
                std::string(1, (char)it.drive) + ": " +
                (it.isNew ? "~new" : "~old");
            if (v.action == seedrecover::SwapLeftAction::Delete) {
                seedrecover::LogInfo("swap leftover: " + tagN + " -> delete (" +
                                    v.reason + ")");
                seedrecover::DeleteSwapLeftoverAsync(it);
            } else if (v.action == seedrecover::SwapLeftAction::AskCleanup) {
                if (it.bootCleanupScheduled && !it.bootCleanupRunFailed) {
                    PostMessageW(h, WM_CLEANUP_STATUS, 0, (LPARAM)new std::wstring(
                        Tr(L"旧系统残留已登记开机清理，无需重复操作；结果会保留在日志中。")));
                    continue;
                }
                const std::wstring tagW =
                    std::wstring(1, it.drive) + L":\\~old";
                std::wstring msg =
                    std::wstring(Tr(L"发现无法返回的旧系统残留：")) + tagW + L"\n" +
                    Tr(L"其中没有完整的 Windows 目录，通常是权限导致的删除残留。") +
                    L"\n";
                if (it.bootCleanupScheduled) {
                    msg += Tr(L"已登记为开机 SYSTEM 自动清理；也可现在继续删除。");
                } else if (it.bootCleanupRunFailed) {
                    msg += Tr(L"开机清理已执行但未删净；请查看日志中的实际错误，可立即重试。");
                    msg += std::wstring(L"\n") + Tr(L"已登记任务仍会在下次开机重试；“暂不处理”不会取消任务。");
                } else if (it.bootCleanupScheduleFailed) {
                    msg += Tr(L"上次登记开机清理失败，可现在重试或重新登记。");
                } else if (it.bootCleanupGuard) {
                    msg += Tr(L"检测到开机清理标记，但任务状态未确认，可重新登记。");
                } else {
                    msg += Tr(L"可立即获取权限后删除，或登记为下次开机自动删除。");
                }
                const int pick = CConfirmDlg::Ask3(
                    h, Tr(L"清理旧系统残留"), msg, Tr(L"暂不处理"),
                    Tr(L"立即删除"), Tr(L"重启时删除"),
                    it.bootCleanupScheduled ? 2 : 1,
                    /*midDisabled=*/false, /*escIdx=*/0);
                if (pick == 1) {
                    const bool stillThere = RunDeleteWithProgress(h, it);
                    std::wstring done =
                        stillThere
                            ? Tr(L"残留尚未完全删除。")
                            : Tr(L"旧系统残留已删除。");
                    if (stillThere &&
                        seedrecover::LastDeleteBootCleanupScheduled(it.drive))
                        done += Tr(L"\n已登记为下次开机由 SYSTEM 自动清理。");
                    else if (stillThere)
                        done += Tr(L"\n未能登记开机清理，请查看日志后重试。");
                    MessageBoxW(h, done.c_str(), Tr(L"清理旧系统残留"),
                                stillThere ? MB_ICONWARNING
                                           : MB_ICONINFORMATION);
                } else if (pick == 2) {
                    std::string detail;
                    const bool ok =
                        seedrecover::ScheduleSwapLeftoverCleanupAtBoot(it, detail);
                    MessageBoxW(
                        h,
                        ok ? Tr(L"已登记：下次开机将由 SYSTEM 尝试获取权限并清理残留；结果请以日志和目录是否消失为准。")
                           : Tr(L"登记开机清理失败，请查看日志或选择立即删除。"),
                        Tr(L"清理旧系统残留"),
                        ok ? MB_ICONINFORMATION : MB_ICONWARNING);
                    if (ok)
                        seedrecover::LogInfo("old residue cleanup scheduled: " +
                                            detail);
                    else
                        seedrecover::LogWarn("old residue cleanup schedule failed: " +
                                            detail);
                } else {
                    seedrecover::LogInfo("non-bootable ~old residue kept by user: " +
                                        tagN);
                }
            } else if (v.action == seedrecover::SwapLeftAction::AskUndo) {
                const std::wstring tagW =
                    std::wstring(1, it.drive) + L": " +
                    (it.isNew ? L"~new" : L"~old");
                if (!it.isNew) {
                    // 首启（克隆后第一次进新系统，用户 2026-10-17 规格）：
                    // 旧日志"搬进程序目录"已在本窗体建窗期做过（main_form.cpp
                    // ::InitWindow，必须在收痕迹/清散件之前）—— 这里只负责问。
                    // 备返保留的 ~old（用户当初勾了「备返」）→ 三选：
                    // 保留（安全项，回车/ESC 都落这里）/ 返回旧系统 / 删除。
                    // 「返回旧系统」= 重启进 Linux 救援层做反向交换（PIT-139），
                    // 不在 Windows 里改名正在运行的系统树。
                    const std::wstring oldRoot = std::wstring(1, it.drive) + L":\\~old";
                    const bool legacy = it.oldRecord.choice == seedrecover::OldSystemChoice::Missing;
                    const bool canReturn = seedrecover::OldSystemFilesAvailable(oldRoot);
                    std::wstring msg3 = legacy
                        ? std::wstring(Tr(L"存在 ~OLD 旧版遗留目录：")) + oldRoot + L"\n" +
                          Tr(L"缺少处理标记，默认选择“删除”；确认后将永久清除目录及其中全部文件。") + L"\n" +
                          Tr(L"如需保留旧系统或取回文件，请选择“保留并不再提示”。")
                        : std::wstring(Tr(L"发现装机前保留的旧系统：")) + oldRoot + L"\n" +
                          Tr(L"保留可用于返回装机前的旧系统；删除将永久释放空间。") + L"\n" +
                          Tr(L"删除后自删只清除桌面快捷方式；Program Files 安装与日志保留。");
                    if (!canReturn) msg3 += std::wstring(L"\n") + Tr(L"旧系统关键文件不完整或不可读，目前不能返回；保留仍可用于取回文件。");
                    msg3 += std::wstring(L"\n") + Tr(L"关闭或按 ESC 取消，不删除。软件版本：") + SEEDRECOVER_VERSION_W;
                    ConfirmOptions oldOptions;
                    int r = CConfirmDlg::Ask4(
                        h, Tr(L"处理装机前的旧系统"), msg3,
                        Tr(L"保留并不再提示"), Tr(L"返回旧系统"), Tr(L"删除旧系统"),
                        Tr(L"删旧系统并自删除"),
                        seedrecover::OldSystemDialogDefault(it.oldRecord), &oldOptions, !canReturn, true);
                    if (r < 0) continue;
                    auto saveChoice = [&](seedrecover::OldSystemChoice choice) {
                        std::string error;
                        const bool keeping = choice == seedrecover::OldSystemChoice::Keep ||
                                             choice == seedrecover::OldSystemChoice::KeepSilent;
                        const bool ok = it.oldFile && (keeping
                            ? seedrecover::CancelSwapLeftoverDeletion(it, error) &&
                              seedrecover::WriteOldSystemRecord(oldRoot, choice, error, it.oldVolume, it.oldFile)
                            : seedrecover::WriteOldSystemDeletionRecord(oldRoot, choice, error, it.oldVolume, it.oldFile));
                        if (!ok) MessageBoxW(h, Tr(L"处理标记未能保存，未执行删除。请查看日志后重试。"),
                            Tr(L"旧系统处理"), MB_OK | MB_ICONWARNING);
                        if (!ok) seedrecover::LogWarn("old-system choice write failed: " + error);
                        return ok;
                    };
                    if (r == 1) {
                        StageReturnOldFlow(h, it.drive);
                    } else if (r == 3) {
                        // 用户 2026-10-20 规格：先删旧系统 → 删启动菜单 →
                        // 删本程序（自删）。两步确认（默认「否」）。
                        if (MessageBoxW(
                                h,
                                Tr(L"将删除旧系统、启动菜单，并清除桌面快捷方式"
                                   "（Program Files 安装与日志保留）。\n"
                                   "此操作不可恢复。\n确定继续吗？"),
                                Tr(L"删除旧系统后自删"),
                                MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) !=
                            IDYES)
                            continue;
                        if (!saveChoice(seedrecover::OldSystemChoice::DeleteSelf)) continue;
                        seedrecover::LogInfo("swap leftover: " + tagN +
                                            " -> delete + self-delete (confirmed)");
                        bool stillThere = RunDeleteWithProgress(h, it);
                        if (stillThere) {
                            std::wstring m2 = Tr(
                                L"删除未完全成功，~old 仍有残留；"
                                L"为避免留下半成品，本次未删除本程序。\n"
                                L"可稍后重试，或重启后再删。");
                            if (seedrecover::LastDeleteBootCleanupScheduled(it.drive))
                                m2 += Tr(L"\n\n部分文件已登记为"
                                         L"「下次开机自动清除」（重启后生效）。");
                            MessageBoxW(h, m2.c_str(), Tr(L"删除旧系统"),
                                        MB_OK | MB_ICONWARNING);
                            continue;
                        }
                        std::string blog;
                        if (!seedrecover::RemoveRecoveryMenu(blog)) {
                            MessageBoxW(
                                h,
                                Tr(L"启动菜单或执行数据清除未完全成功，已取消删除本程序。\n"
                                   "可稍后用「清除引导项」重试。"),
                                Tr(L"删除旧系统"), MB_OK | MB_ICONWARNING);
                            continue;
                        }
                        // 用户 2026-11-14 第 4 条：普通自删只清桌面快捷方式（+程序
                        // 确实在桌面时的桌面目录），保留 Program Files 安装、日志
                        // 与 U 盘/光盘副本；自删除在「更多功能」里单独提供。
                        const bool selfDeleteScheduled =
                            SelfDeleteScoped(seedrecover::AppDir(),
                                             /*strongest=*/false);
                        if (!selfDeleteScheduled) {
                            MessageBoxW(
                                h,
                                Tr(L"旧系统与启动菜单已清理，桌面快捷方式已尝试移除，"
                                   L"但未能启动删除程序文件的助手。\n"
                                   L"程序目录会保留，请稍后手动删除。"),
                                Tr(L"删除旧系统后自删"),
                                MB_OK | MB_ICONWARNING);
                        } else {
                            MessageBoxW(
                                h,
                                Tr(L"旧系统、启动菜单与桌面快捷方式已清理，"
                                   L"程序即将退出。\nProgram Files 安装与日志按设置保留；"
                                   L"彻底删除请用「工具箱 → 清理与卸载 → 删除本程序」。"),
                                Tr(L"删除旧系统后自删"),
                                MB_OK | MB_ICONINFORMATION);
                        }
                        ::DestroyWindow(h);
                        delete pWnd;
                        ::CoUninitialize();
                        return 0;
                    } else if (r == 2) {
                        if (!saveChoice(seedrecover::OldSystemChoice::Delete)) continue;
                        seedrecover::LogInfo("swap leftover: " + tagN +
                                            " -> delete (user chose, keepold)");
                        // 删除 + 进度窗口（~old 是整棵旧系统树，可能几分钟；
                        // 主窗尚未创建，状态栏不可用 → 用临时进度窗）。
                        bool stillThere = RunDeleteWithProgress(h, it);
                        std::wstring doneMsg =
                            stillThere
                                ? std::wstring(
                                      Tr(L"删除未完全成功，~old 仍有残留。\n"))
                                  + Tr(L"部分文件可能被占用；可稍后重试，") +
                                      L"\n" +
                                      Tr(L"或登记开机清理；该残留不再直接阻断下一次还原。") +
                                      (seedrecover::LastDeleteBootCleanupScheduled(it.drive)
                                           ? Tr(L"\n\n已登记为「下次开机自动清除」"
                                                L"（结果请以执行日志为准）。")
                                           : std::wstring())
                                : std::wstring(Tr(L"旧系统已删除，释放磁盘空间。"));
                        MessageBoxW(h, doneMsg.c_str(),
                                    Tr(L"删除旧系统"),
                                    stillThere ? MB_ICONWARNING : MB_ICONINFORMATION);
                    } else {
                        // 用户 2026-11-15：第一个按钮改为“保留并不再提示”，
                        // 不再用勾选框；保留即写 KeepSilent（更多功能仍可返回）。
                        if (!saveChoice(seedrecover::OldSystemChoice::KeepSilent))
                            continue;
                        seedrecover::LogInfo("swap leftover kept by user: " +
                                            tagN + " (keep-silent)");
                    }
                    continue;
                }
                // 中断残留（根已空缺，旧系统还在 ~old）→ 两选。
                std::wstring msg =
                    std::wstring(Tr(L"发现中断残留：")) + tagW + L"\n" +
                    Tr(L"返回旧系统 = 重启把旧系统搬回根目录；") + L"\n" +
                    Tr(L"保留 = 当前不作更改；再次还原时，受保护的旧系统将移入 .zj-rollback。") + L"\n" +
                    Tr(L"保护目录不会自动清理，需要取回文件时请保留该目录。");
                if (CConfirmDlg::Ask2(h, Tr(L"检测到还原残留"), msg,
                                      Tr(L"保留不动"), Tr(L"返回旧系统"),
                                      /*defaultIsRight=*/false) == 1) {
                    StageReturnOldFlow(h, it.drive);
                } else {
                    seedrecover::LogInfo("swap leftover kept by user: " + tagN +
                                        " (" + v.reason + ")");
                }
            } else {
                seedrecover::LogInfo("swap leftover: " + tagN + " -> " +
                                    v.reason);
            }
        }
    }

    seedrecover::StartupPhase("swap-scan");

    // 0.7.55 窗口置前：启动期弹框（relocate 光盘检测 / AskUndo 残留分流 /
    // StageReturnOldFlow 内 MessageBox）是模态自绘框，关闭后主窗 Z 序仍可能在
    // explorer 文件夹窗口之后（用户反馈：确认复制后主窗"藏到文件夹后面"）。
    // 进主消息循环前强制拉到前台 —— 此时用户刚与我们的弹框交互，拥有前台权。
    // N19（2026-11-07）：统一走 RestoreForeground —— 返回值被检查，失败时
    // AttachThreadInput 重试、再退到 Z 序兜底并写日志，不再静默失败。
    seedrecover::RestoreForeground(h);

    // 启动耗时自检（进程创建 → 窗口显示）：排障用，设 `SEEDRECOVER_STARTUP_TIMING=1` 打开。
    if (seedrecover::StartupTimingEnabled())
        seedrecover::LogInfo("startup: " +
                            std::to_string(seedrecover::MsSinceProcessStart()) +
                            " ms (process -> window shown)");
    CPaintManagerUI::MessageLoop();
    delete pWnd;

    ::CoUninitialize();
    return 0;
}
