// 提取进度窗实现（modeless，见 iso_progress_dlg.h）。
#include "iso_progress_dlg.h"

#include <commctrl.h>

#include <cmath>
#include <cstdio>
#include <new>

#include "common/i18n.h"
#include "common/logger.h"
#include "gui/ui_skin.h"
#include "native_style.h"

namespace seedrecover {
namespace {

const wchar_t* kIsoProgressClass = L"SeedRecoverIsoProgress";
constexpr int kIdCancel = 1;

struct IsoDialogState {
    std::atomic<bool>* cancel = nullptr;
    HWND owner = nullptr;
    HWND hwnd = nullptr;
    HWND bar = nullptr;
    HWND text = nullptr;
    HWND detail = nullptr;
    HWND cancelBtn = nullptr;
    HFONT font = nullptr;
    HBRUSH background = nullptr;
    double scale = 1.0;
};

int S(const IsoDialogState* st, int px) {
    return (int)lround(px * (st ? st->scale : 1.0));
}

void SetChildFont(HWND child, LPARAM font) {
    SendMessageW(child, WM_SETFONT, static_cast<WPARAM>(font), TRUE);
}

void RequestCancel(IsoDialogState* st) {
    if (!st) return;
    if (st->cancel) st->cancel->store(true);
    if (st->cancelBtn) {
        EnableWindow(st->cancelBtn, FALSE);
        SetWindowTextW(st->cancelBtn, Tr(L"正在取消…"));
    }
    if (st->text) SetWindowTextW(st->text, Tr(L"正在停止提取并删除临时文件…"));
    LogInfo("GUI iso extract: cancel requested");
}

LRESULT CALLBACK IsoProgressProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* st = reinterpret_cast<IsoDialogState*>(
        GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
        case WM_CREATE: {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
            st = static_cast<IsoDialogState*>(cs->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA,
                              reinterpret_cast<LONG_PTR>(st));
            st->hwnd = hwnd;
            st->background = CreateSolidBrush(RGB(0xFF, 0xFF, 0xFF));
            st->font = CreateFontW(-(LONG)lround(15.0 * st->scale), 0, 0, 0,
                                   FW_NORMAL, FALSE, FALSE, FALSE,
                                   DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                                   CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                   DEFAULT_PITCH | FF_DONTCARE,
                                   L"Microsoft YaHei UI");
            st->text = CreateWindowExW(
                0, L"STATIC", Tr(L"正在从 ISO 复制镜像…"),
                WS_CHILD | WS_VISIBLE | SS_LEFT, S(st, 26), S(st, 20),
                S(st, 428), S(st, 32), hwnd, nullptr,
                GetModuleHandleW(nullptr), nullptr);
            st->detail = CreateWindowExW(
                0, L"STATIC", Tr(L"准备中…"),
                WS_CHILD | WS_VISIBLE | SS_LEFT, S(st, 26), S(st, 62),
                S(st, 428), S(st, 24), hwnd, nullptr,
                GetModuleHandleW(nullptr), nullptr);
            st->bar = CreateWindowExW(
                0, PROGRESS_CLASSW, nullptr,
                WS_CHILD | WS_VISIBLE | PBS_SMOOTH, S(st, 26), S(st, 100),
                S(st, 428), S(st, 10), hwnd,
                reinterpret_cast<HMENU>(100),
                GetModuleHandleW(nullptr), nullptr);
            st->cancelBtn = CreateWindowExW(
                0, L"BUTTON", Tr(L"取消"),
                WS_CHILD | WS_VISIBLE | BS_OWNERDRAW | WS_TABSTOP, S(st, 322), S(st, 138),
                S(st, 132), S(st, 40), hwnd,
                reinterpret_cast<HMENU>(kIdCancel),
                GetModuleHandleW(nullptr), nullptr);
            for (HWND child : {st->text, st->detail, st->bar, st->cancelBtn})
                if (child) SetChildFont(child, reinterpret_cast<LPARAM>(st->font));
            if (st->text) SendMessageW(st->text,WM_SETFONT,(WPARAM)ui_skin::GetFontHandle(S(st,18),true),TRUE);
            if (st->bar) {
                native_style::progress(st->bar);
                SendMessageW(st->bar, PBM_SETRANGE32, 0, 100);
                SendMessageW(st->bar, PBM_SETPOS, 0, 0);
            }
            return 0;
        }
        case WM_DRAWITEM:
            return native_style::button(lp,st?st->scale:1.);
        case WM_CTLCOLORSTATIC:
            return native_style::label(wp,false,st && (HWND)lp==st->detail);
        case WM_ERASEBKGND: {
            HDC dc = reinterpret_cast<HDC>(wp);
            RECT rc{};
            GetClientRect(hwnd, &rc);
            FillRect(dc, &rc, st && st->background
                                  ? st->background
                                  : GetSysColorBrush(COLOR_WINDOW));
            return 1;
        }
        case WM_COMMAND:
            if (LOWORD(wp) == kIdCancel) {
                RequestCancel(st);
                return 0;
            }
            break;
        case WM_KEYDOWN:
            if (wp == VK_ESCAPE) {
                RequestCancel(st);
                return 0;
            }
            break;
        case WM_CLOSE:
            // 不在这里 Destroy：主窗的 worker 还在写盘，等它收手后由
            // CMainForm::OnIsoExtractDone 统一关闭，避免对已销毁窗口 PostMessage。
            RequestCancel(st);
            return 0;
        case WM_ISO_PROGRESS: {
            auto* info = reinterpret_cast<IsoProgressInfo*>(lp);
            if (!info) return 0;
            if (st && st->bar)
                SendMessageW(st->bar, PBM_SETPOS, info->percent, 0);
            if (st && st->detail) {
                wchar_t buf[192] = {};
                swprintf(buf, 192,
                         Tr(L"已完成 %d%%（%.1f / %.1f GB）"),
                         info->percent, info->done / 1073741824.0,
                         info->total / 1073741824.0);
                SetWindowTextW(st->detail, buf);
            }
            delete info;
            return 0;
        }
        case WM_DESTROY:
            if (st) {
                SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
                if (st->owner) EnableWindow(st->owner, TRUE);
                if (st->font) DeleteObject(st->font);
                if (st->background) DeleteObject(st->background);
                delete st;
            }
            return 0;
        default:
            break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

bool EnsureClass() {
    static bool registered = false;
    if (registered) return true;
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = IsoProgressProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = nullptr;
    wc.lpszClassName = kIsoProgressClass;
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
        return false;
    registered = true;
    return true;
}

}  // namespace

HWND CreateIsoExtractProgress(HWND owner, std::atomic<bool>* cancel) {
    if (!owner || !EnsureClass()) return nullptr;
    auto* state = new (std::nothrow) IsoDialogState;
    if (!state) return nullptr;
    state->cancel = cancel;
    state->owner = owner;
    state->scale = FitDialogScale(owner,DialogScale(owner),500,242);
    const auto r=native_style::centered(owner,native_style::px(state->scale,480),
        native_style::px(state->scale,200),WS_POPUP|WS_CAPTION|WS_SYSMENU,WS_EX_TOOLWINDOW);
    HWND hwnd = CreateWindowExW(
        WS_EX_TOOLWINDOW | WS_EX_TOPMOST, kIsoProgressClass,
        Tr(L"从 ISO 提取安装文件"),
        WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN, r.left, r.top, r.right-r.left, r.bottom-r.top, owner,
        nullptr, GetModuleHandleW(nullptr), state);
    if (!hwnd) {
        LogError("GUI iso extract: CreateWindowExW failed err=" +
                 std::to_string(GetLastError()));
        delete state;
        return nullptr;
    }
    EnableWindow(owner, FALSE);
    ShowWindow(hwnd, SW_SHOW);
    UpdateWindow(hwnd);
    SetForegroundWindow(hwnd);
    SetFocus(hwnd);  // 让未点按钮时的 ESC 直接到进度窗，而不是被按钮吞掉。
    return hwnd;
}

void CloseIsoExtractProgress(HWND hwnd) {
    if (hwnd && IsWindow(hwnd)) DestroyWindow(hwnd);
}

}  // namespace seedrecover
