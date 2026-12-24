// 新硬盘分区向导（纯 Win32；见 initdisk_dlg.h）。所有文案走 Tr（i18n）。
// 2026-10-21 用户 VM 反馈：窗口加高 30px；小容量磁盘按规则推荐（Win10/11
// 可用<65GB → 整盘做系统盘；Win7 60GB → 30GB 系统 + 其余数据）。
#include <cmath>

#include "common/i18n.h"
#include "initdisk_dlg.h"
#include "ui_skin.h"
#include "native_style.h"
#include "ui_foreground.h"  // RestoreForeground（N19）

#include <cstdio>
#include <cstdlib>

using seedrecover::DiskScheme;
using seedrecover::InitDiskRequest;
using seedrecover::InitDiskResult;
using seedrecover::PartSizeHint;

namespace {

const wchar_t* kClass = L"SeedRecoverInitDisk";
const int kIdGpt = 1001, kIdMbr = 1002, kIdSize = 1003, kIdWarn = 1006;
const int kIdHint = 1007;

struct Ctx {
    InitDiskRequest req;
    InitDiskResult res;
    double scale=1.;
    HWND heading=nullptr;
    bool done = false;
    HWND gpt = nullptr, mbr = nullptr, edit = nullptr, warn = nullptr;
    HWND hint = nullptr, espInfo = nullptr;
    HFONT font = nullptr;
    PartSizeHint gptHint, mbrHint;
};

std::wstring SizeText(unsigned long long bytes) {
    wchar_t b[64] = {};
    swprintf(b, 64, L"%.1f GB", bytes / 1073741824.0);
    return b;
}

BOOL CALLBACK SetFontProc(HWND ch, LPARAM lp) {
    SendMessageW(ch, WM_SETFONT, (WPARAM)lp, TRUE);
    return TRUE;
}

void SetAllFont(Ctx* c, HWND hwnd) {
    EnumChildWindows(hwnd, SetFontProc, (LPARAM)c->font);
}

DiskScheme SelectedScheme(Ctx* c) {
    return (SendMessageW(c->gpt, BM_GETCHECK, 0, 0) == BST_CHECKED)
               ? DiskScheme::Gpt
               : DiskScheme::Mbr;
}

unsigned long long EditValue(Ctx* c) {
    wchar_t buf[32] = {};
    GetWindowTextW(c->edit, buf, 32);
    return wcstoul(buf, nullptr, 10);
}

PartSizeHint& HintOf(Ctx* c, DiskScheme s) {
    return s == DiskScheme::Gpt ? c->gptHint : c->mbrHint;
}

std::wstring WarningText(Ctx* c) {
    const bool gpt = SelectedScheme(c) == DiskScheme::Gpt;
    std::wstring w = seedrecover::Tr(L"创建分区会清空整块硬盘。请核对上方的硬盘型号和容量。");
    if (gpt && !c->req.uefiSession) {
        w += L"\n";
        w += seedrecover::Tr(L"当前恢复环境以 Legacy 方式启动：创建 GPT 盘后，"
                            L"请在 BIOS 中改为 UEFI 启动，否则系统无法引导；"
                            L"若无法启动，可用「修复 Windows 启动」。");
    } else if (!gpt && c->req.uefiSession) {
        w += L"\n";
        w += seedrecover::Tr(L"当前恢复环境以 UEFI 方式启动：创建 MBR 盘后，"
                            L"请在 BIOS 中改为 Legacy/CSM 启动。");
    }
    return w;
}

void UpdateWarn(Ctx* c) {
    if (!c->warn) return;
    SetWindowTextW(c->warn, WarningText(c).c_str());
    InvalidateRect(c->warn, nullptr, TRUE);
}

void UpdateHint(Ctx* c) {
    if (!c->hint) return;
    const PartSizeHint& h = HintOf(c, SelectedScheme(c));
    unsigned long long v = EditValue(c);
    wchar_t b[256] = {};
    if (v == 0 || v > h.usableGb) {
        swprintf(b,256,seedrecover::Tr(L"请输入 1 到 %llu GB 之间的容量。"),h.usableGb);
    } else if (h.usableGb - v >= 5) {
        swprintf(b, 256,
                 seedrecover::Tr(L"将创建：系统盘 %lluGB + 数据盘约 %lluGB"), v,
                 h.usableGb - v);
    } else {
        swprintf(b, 256,
                 seedrecover::Tr(L"将创建：系统盘 %lluGB（剩余不足 5GB，"
                                L"不创建数据盘）"),
                 v);
    }
    SetWindowTextW(c->hint, b);
    if (c->espInfo) {
        SetWindowTextW(c->espInfo,
                       SelectedScheme(c) == DiskScheme::Gpt
                           ? seedrecover::Tr(L"ESP 300MB / MSR 16MB（自动创建）")
                           : seedrecover::Tr(L"MBR 方案：不创建 ESP / MSR"));
    }
}

// 切换方案时把系统盘大小恢复为该方案的推荐值（用户仍可再改）。
void ApplySchemeDefaults(Ctx* c) {
    const PartSizeHint& h = HintOf(c, SelectedScheme(c));
    wchar_t b[32] = {};
    swprintf(b, 32, L"%llu", h.systemGb);
    SetWindowTextW(c->edit, b);
    UpdateHint(c);
    UpdateWarn(c);
}

void Finish(Ctx* c, HWND hwnd, const InitDiskResult& result = {}) {
    c->res = result;
    c->done = true;
    DestroyWindow(hwnd);
}

LRESULT CALLBACK Proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* c = reinterpret_cast<Ctx*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
        case WM_CREATE: {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
            c = reinterpret_cast<Ctx*>(cs->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)c);
            c->font = CreateFontW(-15, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                  DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                                  CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                  DEFAULT_PITCH | FF_DONTCARE,
                                  L"Microsoft YaHei UI");
            c->gptHint = seedrecover::SuggestPartitionSizes(
                c->req.win7Family, DiskScheme::Gpt, c->req.disk.sizeBytes);
            c->mbrHint = seedrecover::SuggestPartitionSizes(
                c->req.win7Family, DiskScheme::Mbr, c->req.disk.sizeBytes);
            // 标题/磁盘信息
            wchar_t info[512] = {};
            swprintf(info, 512,
                     seedrecover::Tr(L"磁盘 %u：%ls%ls\n容量：%ls"),
                     c->req.disk.index,
                     c->req.disk.model.empty() ? seedrecover::Tr(L"本地磁盘")
                                               : c->req.disk.model.c_str(),
                     c->req.disk.serial.empty()
                         ? seedrecover::Tr(L" [序列号不可读]")
                         : (std::wstring(L" (") + c->req.disk.serial + L")")
                               .c_str(),
                     SizeText(c->req.disk.sizeBytes).c_str());
            c->heading=CreateWindowW(L"STATIC", seedrecover::Tr(L"选择分区方式"),
                          WS_CHILD | WS_VISIBLE | SS_LEFT, 26, 19, 550, 31, hwnd,
                          nullptr, cs->hInstance, nullptr);
            CreateWindowW(L"STATIC", info,
                          WS_CHILD | WS_VISIBLE | SS_LEFT | SS_NOPREFIX, 26, 58, 548, 56, hwnd,
                          nullptr, cs->hInstance, nullptr);
            // 方案一（GPT）
            const auto* opt1=seedrecover::Tr(L"GPT    适用于以 UEFI 启动的电脑");
            c->gpt = CreateWindowW(
                L"BUTTON", opt1,
                WS_CHILD | WS_VISIBLE | BS_AUTORADIOBUTTON | BS_MULTILINE | WS_TABSTOP,
                26, 121, 548, 30, hwnd, (HMENU)(INT_PTR)kIdGpt, cs->hInstance,
                nullptr);
            // 方案二（MBR）
            const auto* opt2=seedrecover::Tr(L"MBR    适用于以传统 BIOS 启动的电脑");
            c->mbr = CreateWindowW(
                L"BUTTON", opt2,
                WS_CHILD | WS_VISIBLE | BS_AUTORADIOBUTTON | BS_MULTILINE | WS_TABSTOP,
                26, 160, 548, 30, hwnd, (HMENU)(INT_PTR)kIdMbr, cs->hInstance,
                nullptr);
            CreateWindowW(L"STATIC", seedrecover::Tr(L"系统盘大小（GB）"),
                          WS_CHILD | WS_VISIBLE | SS_LEFT, 26, 216, 234, 26,
                          hwnd, nullptr, cs->hInstance, nullptr);
            c->edit = CreateWindowW(
                L"EDIT", L"",
                WS_CHILD | WS_VISIBLE | WS_BORDER | ES_NUMBER | ES_LEFT | WS_TABSTOP, 268,
                212, 121, 28, hwnd, (HMENU)(INT_PTR)kIdSize, cs->hInstance,
                nullptr);
            c->hint = CreateWindowW(L"STATIC", L"",
                                    WS_CHILD | WS_VISIBLE | SS_LEFT, 26, 254,
                                    548, 26, hwnd, (HMENU)(INT_PTR)kIdHint,
                                    cs->hInstance, nullptr);
            c->espInfo = CreateWindowW(
                L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_LEFT, 26, 284, 548,
                26, hwnd, nullptr, cs->hInstance, nullptr);
            c->warn = CreateWindowW(
                L"STATIC", L"",
                WS_CHILD | WS_VISIBLE | SS_LEFT, 26, 328, 548, 93, hwnd,
                (HMENU)(INT_PTR)kIdWarn, cs->hInstance, nullptr);
            CreateWindowW(L"BUTTON", seedrecover::Tr(L"核对分区方案"),
                          WS_CHILD | WS_VISIBLE | BS_OWNERDRAW | WS_TABSTOP, 408, 430,
                          166, 40, hwnd, (HMENU)IDOK, cs->hInstance, nullptr);
            CreateWindowW(L"BUTTON", seedrecover::Tr(L"取消"),
                          WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW, 265, 430, 133, 40, hwnd,
                          (HMENU)IDCANCEL, cs->hInstance, nullptr);
            SetAllFont(c, hwnd);
            SendMessageW(c->edit,EM_SETMARGINS,EC_LEFTMARGIN|EC_RIGHTMARGIN,MAKELPARAM(7,6));
            // 可选性：技术硬限制时禁用对应单选
            if (!c->req.gptAllowed)
                EnableWindow(c->gpt, FALSE);
            if (!c->req.mbrAllowed)
                EnableWindow(c->mbr, FALSE);
            const bool preferGpt = c->req.preferred == DiskScheme::Gpt || !c->req.mbrAllowed;
            if (!c->req.gptAllowed && !c->req.mbrAllowed) EnableWindow(GetDlgItem(hwnd,IDOK),FALSE);
            SendMessageW(c->gpt, BM_SETCHECK,
                         preferGpt && c->req.gptAllowed ? BST_CHECKED
                                                        : BST_UNCHECKED,
                         0);
            SendMessageW(c->mbr, BM_SETCHECK,
                         (!preferGpt || !c->req.gptAllowed) &&
                                 c->req.mbrAllowed
                             ? BST_CHECKED
                             : BST_UNCHECKED,
                         0);
            ApplySchemeDefaults(c);
            if (IsWindowVisible(hwnd)) SetFocus(c->edit);
            return 0;
        }
        case WM_COMMAND: {
            const int id = LOWORD(wp);
            if (id == kIdGpt || id == kIdMbr) {
                ApplySchemeDefaults(c);
                return 0;
            }
            if (id == kIdSize && HIWORD(wp) == EN_CHANGE) {
                UpdateHint(c);
                return 0;
            }
            if (id == IDOK && c) {
                const bool gpt=SendMessageW(c->gpt,BM_GETCHECK,0,0)==BST_CHECKED;
                const bool mbr=SendMessageW(c->mbr,BM_GETCHECK,0,0)==BST_CHECKED;
                if (gpt==mbr || (gpt && !c->req.gptAllowed) || (mbr && !c->req.mbrAllowed)) return 0;
                const unsigned long long v = EditValue(c);
                if (v == 0) {
                    MessageBoxW(hwnd, seedrecover::Tr(L"请输入系统盘大小（GB）"),
                                seedrecover::Tr(L"分区"), MB_OK | MB_ICONWARNING);
                    return 0;
                }
                const PartSizeHint& h = HintOf(c, SelectedScheme(c));
                if (v > h.usableGb) {
                    wchar_t q[256] = {};
                    swprintf(q, 256,
                             seedrecover::Tr(L"系统盘容量超过可用空间（约 "
                                            L"%lluGB）"),
                             h.usableGb);
                    MessageBoxW(hwnd, q, seedrecover::Tr(L"分区"),
                                MB_OK | MB_ICONWARNING);
                    return 0;
                }
                // 小盘规则：剩余 <5GB 时不创建数据盘（用户 2026-10-21）。
                const bool createData =
                    (h.usableGb > v) && (h.usableGb - v >= 5);
                unsigned long long minGb = c->req.minSystemGb;
                if (minGb > h.usableGb) minGb = h.usableGb;
                if (v < minGb) {
                    wchar_t q[256] = {};
                    swprintf(q, 256,
                             seedrecover::Tr(L"系统盘 %lluGB 低于建议值 "
                                            L"%lluGB，可能不够系统更新使用。"
                                            L"仍要继续吗？"),
                             v, minGb);
                    if (MessageBoxW(hwnd, q, seedrecover::Tr(L"分区"),
                                    MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) !=
                        IDYES)
                        return 0;
                }
                seedrecover::PartInitPlan plan;
                plan.diskIndex = c->req.disk.index;
                plan.diskModel = c->req.disk.model;
                plan.diskSerial = c->req.disk.serial;
                plan.diskLocator = c->req.disk.locator;
                plan.allowMissingSerial = c->req.disk.serial.empty();
                plan.diskSizeBytes = c->req.disk.sizeBytes;
                plan.scheme = SelectedScheme(c);
                plan.systemGb = v;
                plan.win7Family = c->req.win7Family;
                plan.createData = createData;
                std::wstring err;
                if (!seedrecover::ValidatePartInitPlan(plan,
                                                      c->req.disk.sizeBytes,
                                                      err)) {
                    MessageBoxW(hwnd, err.c_str(), seedrecover::Tr(L"分区"),
                                MB_OK | MB_ICONWARNING);
                    return 0;
                }
                Finish(c, hwnd, InitDiskResult::FromValidatedPlan(plan));
                return 0;
            }
            if (id == IDCANCEL) {
                if (c) Finish(c, hwnd);
                return 0;
            }
            return 0;
        }
        case WM_CLOSE:
            if (c) Finish(c, hwnd);
            return 0;
        case WM_DRAWITEM:
            return native_style::button(lp,c?c->scale:1.,wp==IDOK);
        case WM_CTLCOLORBTN:
        case WM_CTLCOLORSTATIC:
            return native_style::label(wp,c && HWND(lp)==c->warn,c && HWND(lp)==c->espInfo);
        case WM_PAINT: {
            // 0.9.33（用户 2026-10-26）：部分 PE/主题下标题窗框几乎看不见，
            // 分区方案窗口与背景糊在一起。这里在客户区边缘补一圈灰色实线，
            // 不依赖视觉样式/阴影。
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(hwnd, &ps);
            RECT rc;
            GetClientRect(hwnd, &rc);
            if (c) {
                const int y=rc.bottom-(int)lround(c->scale*75);
                const int pad=(int)lround(c->scale*26);
                ui_skin::Line(dc,pad,y,rc.right-pad,y,1.f,0xFFE3E9F1);
            }
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_DESTROY:
            if (c) {
                c->done = true;
                if (c->font) DeleteObject(c->font);
                c->font = nullptr;
            }
            return 0;
        default:
            break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// ─────────────────── 多块空盘：让用户选一块（2026-12-01） ───────────────────
// 用户反馈：PE 里插着多块空盘时，旧版只弹“请只保留一块后重试”，既不告诉
// 用户哪块可选，也不给继续入口。这里列出 FindEmptyDisks() 的结果，选中后
// 仍走原有的分区向导；取消则什么都不动。
const wchar_t* kPickClass = L"SeedRecoverPickDisk";
const int kPickList = 2001;

struct PickCtx {
    const std::vector<seedrecover::EmptyDiskInfo>* disks = nullptr;
    int picked = -1;
    bool done = false;
    HWND title = nullptr, list = nullptr, hint = nullptr;
    HWND next = nullptr, cancel = nullptr;
    HFONT font = nullptr;
    double scale = 1.0;
};

int S(const PickCtx* c, int px) {
    return (int)lround(px * (c ? c->scale : 1.0));
}

std::wstring PickItemText(const seedrecover::EmptyDiskInfo& d) {
    wchar_t buf[512] = {};
    swprintf(buf, 512, seedrecover::Tr(L"磁盘 %u：%ls  %ls  %ls"), d.index,
             d.model.empty() ? seedrecover::Tr(L"本地磁盘") : d.model.c_str(),
             SizeText(d.sizeBytes).c_str(),
             d.initialized ? seedrecover::Tr(L"已初始化，无分区")
                           : seedrecover::Tr(L"未分区（RAW）"));
    return buf;
}

// 2026-12-05 用户反馈：多空盘选择框固定 560×368，上方列表留白过大，
// 小屏/高 DPI 下底部按钮贴边甚至被裁。这里按客户区实际高度重排：
// 标题固定、列表吃掉剩余空间、提示与按钮从底部往上摆，窗口本身在
// ShowEmptyDiskPicker 里按内容 + 工作区大小计算外框。
void LayoutPick(HWND hwnd, PickCtx* c) {
    if (!c) return;
    RECT rc{};
    GetClientRect(hwnd, &rc);
    const int pad = S(c, 24), gap = S(c, 12), titleH = S(c, 28),
              hintH = S(c, 26), btnH = S(c, 40);
    int btnY = rc.bottom - pad - btnH;
    int hintY = btnY - gap - hintH;
    int listTop = pad + titleH + gap;
    int listH = hintY - gap - listTop;
    if (listH < S(c, 80)) listH = S(c, 80);
    int listW = rc.right - pad * 2;
    if (listW < S(c, 200)) listW = S(c, 200);
    if (c->title) MoveWindow(c->title, pad, pad, listW, titleH, TRUE);
    if (c->list) MoveWindow(c->list, pad, listTop, listW, listH, TRUE);
    if (c->hint) MoveWindow(c->hint, pad, hintY, listW, hintH, TRUE);
    const int nextW = S(c, 130), cancelW = S(c, 124);
    const int nextX = rc.right - pad - nextW;
    const int cancelX = nextX - S(c, 10) - cancelW;
    if (c->next) MoveWindow(c->next, nextX, btnY, nextW, btnH, TRUE);
    if (c->cancel) MoveWindow(c->cancel, cancelX, btnY, cancelW, btnH, TRUE);
}

LRESULT CALLBACK PickProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* c = reinterpret_cast<PickCtx*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
        case WM_CREATE: {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
            c = reinterpret_cast<PickCtx*>(cs->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)c);
            c->font = CreateFontW(-(LONG)lround(16.0 * c->scale), 0, 0, 0,
                                  FW_NORMAL, FALSE, FALSE, FALSE,
                                  DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                                  CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                  DEFAULT_PITCH | FF_DONTCARE,
                                  L"Microsoft YaHei UI");
            c->title = CreateWindowW(
                L"STATIC",
                seedrecover::Tr(L"请选择用来安装系统的空硬盘"),
                WS_CHILD | WS_VISIBLE | SS_LEFT, 20, 14, 520, 26, hwnd, nullptr,
                cs->hInstance, nullptr);
            c->list = CreateWindowW(
                L"LISTBOX", L"",
                WS_CHILD | WS_VISIBLE | WS_BORDER | WS_TABSTOP | WS_VSCROLL |
                    LBS_NOTIFY | LBS_NOINTEGRALHEIGHT,
                20, 46, 520, 210, hwnd, (HMENU)(INT_PTR)kPickList,
                cs->hInstance, nullptr);
            if (c->disks) {
                for (const auto& d : *c->disks) {
                    const std::wstring t = PickItemText(d);
                    SendMessageW(c->list, LB_ADDSTRING, 0, (LPARAM)t.c_str());
                }
                SendMessageW(c->list, LB_SETCURSEL, 0, 0);
            }
            c->hint = CreateWindowW(
                L"STATIC",
                seedrecover::Tr(L"核对型号和容量后，点击「下一步」选择分区方式。"),
                WS_CHILD | WS_VISIBLE | SS_LEFT, 20, 264, 520, 26, hwnd,
                nullptr, cs->hInstance, nullptr);
            c->next = CreateWindowW(L"BUTTON", seedrecover::Tr(L"下一步"),
                                    WS_CHILD | WS_VISIBLE | BS_OWNERDRAW | WS_TABSTOP,
                                    330, 292, 100, 32, hwnd, (HMENU)IDOK,
                                    cs->hInstance, nullptr);
            c->cancel = CreateWindowW(L"BUTTON", seedrecover::Tr(L"取消"),
                                      WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW, 440, 292, 90, 32,
                                      hwnd, (HMENU)IDCANCEL, cs->hInstance,
                                      nullptr);
            EnumChildWindows(hwnd, SetFontProc, (LPARAM)c->font);
            LayoutPick(hwnd, c);
            SendMessageW(c->title,WM_SETFONT,(WPARAM)ui_skin::GetFontHandle(S(c,18),true),TRUE);
            if (IsWindowVisible(hwnd)) SetFocus(c->list);
            return 0;
        }
        case WM_DRAWITEM:
            return native_style::button(lp,c?c->scale:1.,wp==IDOK);
        case WM_CTLCOLORSTATIC:
            return native_style::label(wp,false,c && HWND(lp)==c->hint);
        case WM_SIZE:
            if (c && wp != SIZE_MINIMIZED) LayoutPick(hwnd, c);
            return 0;
        case WM_COMMAND: {
            const int id = LOWORD(wp);
            if (id == IDOK && c) {
                const int sel =
                    (int)SendMessageW(c->list, LB_GETCURSEL, 0, 0);
                if (sel < 0) {
                    MessageBoxW(hwnd,
                                seedrecover::Tr(L"请先选择一块硬盘。"),
                                seedrecover::Tr(L"创建分区"),
                                MB_OK | MB_ICONWARNING);
                    return 0;
                }
                c->picked = sel;
                c->done = true;
                DestroyWindow(hwnd);
                return 0;
            }
            if (id == IDCANCEL) {
                if (c) {
                    c->done = true;
                    DestroyWindow(hwnd);
                }
                return 0;
            }
            if (id == kPickList && HIWORD(wp) == LBN_DBLCLK) {
                SendMessageW(hwnd, WM_COMMAND,
                             MAKEWPARAM(IDOK, BN_CLICKED), 0);
                return 0;
            }
            return 0;
        }
        case WM_CLOSE:
            if (c) {
                c->done = true;
                DestroyWindow(hwnd);
            }
            return 0;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(hwnd, &ps);
            RECT rc;
            GetClientRect(hwnd, &rc);
            if (c) {
                const int y=rc.bottom-(int)lround(c->scale*75);
                const int pad=(int)lround(c->scale*26);
                ui_skin::Line(dc,pad,y,rc.right-pad,y,1.f,0xFFE3E9F1);
            }
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_DESTROY:
            if (c) {
                c->done = true;
                if (c->font) DeleteObject(c->font);
                c->font = nullptr;
            }
            return 0;
        default:
            break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

}  // namespace

namespace seedrecover {

int ShowEmptyDiskPicker(HWND owner, const std::vector<EmptyDiskInfo>& disks) {
    if (disks.empty()) return -1;
    PickCtx ctx;
    ctx.disks = &disks;
    static bool reg = false;
    HINSTANCE inst = GetModuleHandleW(nullptr);
    if (!reg) {
        WNDCLASSEXW wc = {};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = PickProc;
        wc.hInstance = inst;
        wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
        wc.lpszClassName = kPickClass;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        RegisterClassExW(&wc);
        reg = true;
    }
    // 2026-12-05：按内容 + 工作区自适应。列表高度按磁盘条数取 3–6 行，
    // 单块/两块空盘时不再留 200px 空白；用 AdjustWindowRectEx 把标题/边框
    // 算进去，避免“按钮在客户区坐标里看着够、实际被非客户区裁掉”。
    ctx.scale = FitDialogScale(owner,DialogScale(owner),620,402);
    int rows = static_cast<int>(disks.size());
    if (rows < 3) rows = 3;
    if (rows > 6) rows = 6;
    const int clientW = (int)lround(600 * ctx.scale);
    const int clientH = (int)lround(
        (24 + 28 + 12 + rows * 28 + 12 + 26 + 12 + 40 + 24) * ctx.scale);
    RECT work=native_style::workArea(owner);
    RECT adj = {0, 0, clientW, clientH};
    AdjustWindowRectEx(&adj, WS_POPUP | WS_CAPTION | WS_SYSMENU, FALSE,
                       WS_EX_DLGMODALFRAME | WS_EX_TOOLWINDOW);
    int w = adj.right - adj.left;
    int h = adj.bottom - adj.top;
    const int maxW = (work.right - work.left) - S(&ctx, 16);
    const int maxH = (work.bottom - work.top) - S(&ctx, 16);
    if (w > maxW) w = maxW;
    if (h > maxH) h = maxH;
    if (w < S(&ctx, 360)) w = S(&ctx, 360);
    if (h < S(&ctx, 280)) h = S(&ctx, 280);
    const int x = work.left + ((work.right - work.left) - w) / 2;
    const int y = work.top + ((work.bottom - work.top) - h) / 2;
    HWND hwnd = CreateWindowExW(
        WS_EX_DLGMODALFRAME | WS_EX_TOOLWINDOW, kPickClass,
        Tr(L"选择要安装系统的硬盘"), WS_POPUP | WS_CAPTION | WS_SYSMENU,
        x, y, w, h, owner, nullptr, inst, &ctx);
    if (!hwnd) return -1;
    if (owner) EnableWindow(owner, FALSE);
    ShowWindow(hwnd, SW_SHOW);
    UpdateWindow(hwnd);
    SetForegroundWindow(hwnd);
    SetFocus(ctx.list);
    MSG m;
    while (!ctx.done && GetMessageW(&m, nullptr, 0, 0)) {
        if (!IsDialogMessageW(hwnd, &m)) {
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
    }
    if (owner) {
        EnableWindow(owner, TRUE);
        seedrecover::RestoreForeground(owner);
    }
    return (ctx.picked >= 0 && ctx.picked < (int)disks.size()) ? ctx.picked
                                                               : -1;
}

InitDiskResult ShowInitDiskDialog(HWND owner, const InitDiskRequest& req) {
    Ctx ctx;
    ctx.req = req;
    static bool reg = false;
    HINSTANCE inst = GetModuleHandleW(nullptr);
    if (!reg) {
        WNDCLASSEXW wc = {};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = Proc;
        wc.hInstance = inst;
        wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
        wc.lpszClassName = kClass;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        RegisterClassExW(&wc);
        reg = true;
    }
    const double scale = FitDialogScale(owner,DialogScale(owner),620,540);
    ctx.scale=scale;
    const auto rect=native_style::centered(owner,native_style::px(scale,600),native_style::px(scale,493),
                WS_POPUP | WS_CAPTION | WS_SYSMENU,WS_EX_DLGMODALFRAME | WS_EX_TOOLWINDOW);
    HWND hwnd=CreateWindowExW(WS_EX_DLGMODALFRAME | WS_EX_TOOLWINDOW,kClass,
        Tr(L"为新硬盘创建分区"),WS_POPUP | WS_CAPTION | WS_SYSMENU,
        rect.left,rect.top,rect.right-rect.left,rect.bottom-rect.top,owner,nullptr,inst,&ctx);
    if (!hwnd) return ctx.res;
    if (HFONT scaled = ScaleNativeDialog(hwnd, scale, ctx.font)) {
        if (ctx.font) DeleteObject(ctx.font);
        ctx.font = scaled;
    }
    SendMessageW(ctx.heading,WM_SETFONT,(WPARAM)ui_skin::GetFontHandle(native_style::px(scale,20),true),TRUE);
    if (owner) EnableWindow(owner, FALSE);
    ShowWindow(hwnd, SW_SHOW);
    UpdateWindow(hwnd);
    SetForegroundWindow(hwnd);
    SetFocus(ctx.edit);
    MSG m;
    while (!ctx.done && GetMessageW(&m, nullptr, 0, 0)) {
        if (!IsDialogMessageW(hwnd, &m)) {
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
    }
    if (owner) {
        EnableWindow(owner, TRUE);
        // N19（2026-11-07）：同上，失败要兜底并留痕（见 ui_foreground.cpp）。
        seedrecover::RestoreForeground(owner);
    }
    return ctx.res;
}

}  // namespace seedrecover
