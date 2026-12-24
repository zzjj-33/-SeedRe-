#include <algorithm>
#include "common/i18n.h"
#include "common/logger.h"
#include "dialog_text.h"
#include "confirm_dlg.h"
#include "ui_foreground.h"  // RestoreForeground（N19）
#include "app/ui_text.h"    // PickDangerHighlight（第 7 条：重要警告红字）

using seedrecover::Tr;
#include "ui_skin.h"

namespace {
// Dialog coordinates at 96 dpi. Buttons remain reachable even with a long message.
const int kWndW = 540, kQuadW = 660, kWndH = 202, kLineH = 24;
const int kCorner = 18, kButtonH = 38, kButtonGap = 36, kBottomGap = 22;
const int kOptH = 33;
int MsgLineCount(const std::wstring& msg) {
    int lines = 1;
    for (wchar_t c : msg)
        if (c == L'\n' && ++lines >= 12)
            return 12;
    return lines;
}

// 自适应几何：按钮顶部 = 最后一行文字底部 + 固定间距；窗口底部 = 按钮底部
// + 固定留白。这样不会再出现“按钮下移了、窗口没长高 → 底部被裁掉”。
int MessageBottom(int lines) { return 60 + lines * kLineH; }
int ButtonTop(int lines, int optRows = 0) {
    return (std::max)(142,MessageBottom(lines) + kButtonGap + optRows * kOptH);
}
int WindowHeight(int lines, int optRows = 0) {
    const int h = ButtonTop(lines, optRows) + kButtonH + kBottomGap;
    return h > kWndH ? h : kWndH;
}

// 标题只占**单行**（skin/confirm.xml 的 DlgTitle 是 22,12,300,38 单行标签，
// CSkinLabelUI 用 TextOut 绘制、不认 '\n'，超出宽度的部分直接画到框外）。
// 2026-10-27 用户实测（PIT-183）：镜像检查把整段 3 行提示误传给 title →
// 屏上只剩「将对整个镜像做完整性校验（逐字扫描）。几十GB的镜」且右侧被切。
// 这里兜底降级：首行做标题、其余行并回正文，并留日志便于修调用方。
void NormalizeTitleAndMsg(std::wstring& title, std::wstring& msg) {
    const size_t nl = title.find(L'\n');
    if (nl == std::wstring::npos) return;
    std::wstring rest = title.substr(nl + 1);
    title = title.substr(0, nl);
    msg = rest + (msg.empty() ? std::wstring() : L"\n" + msg);
    seedrecover::LogWarn("confirm dlg: multi-line title downgraded into message "
                        "(fix the caller)");
}

}  // namespace

CDuiString CConfirmDlg::GetSkinFolder() { return _T("skin\\"); }
CDuiString CConfirmDlg::GetSkinFile() {
    // 词典把皮肤 XML 的 UI 文案翻好再交给 builder（它认 "<" 开头的整段 XML，
    // 见 UIDlgBuilder.cpp）；读不到/无译文时回退原文件名，行为与改动前一致。
    std::wstring xml = seedrecover::LoadSkinXml(L"confirm.xml");
    if (!xml.empty()) return CDuiString(xml.c_str());
    return _T("confirm.xml");
}
LPCTSTR   CConfirmDlg::GetWindowClassName() const { return _T("SeedRecoverUI.Confirm"); }

CControlUI* CConfirmDlg::CreateControl(LPCTSTR pstrClass) {
    return CreateSkinControl(pstrClass);
}

void CConfirmDlg::InitWindow() {
    m_alive = true;
    CControlUI* t = m_PaintManager.FindControl(_T("DlgTitle"));
    if (t && !m_title.empty()) {
        t->SetText(m_title.c_str());
        if (m_centerTitle) t->SetAttribute(_T("align"), _T("center"));
        t->SetToolTip(m_title.c_str());
    }
    CControlUI* b1 = m_PaintManager.FindControl(_T("BtnExit"));
    if (b1 && !m_leftText.empty())
        b1->SetText(m_leftText.c_str());
    CControlUI* b2 = m_PaintManager.FindControl(_T("BtnReboot"));
    if (b2 && !m_rightText.empty())
        b2->SetText(m_rightText.c_str());
    CControlUI* bm = m_PaintManager.FindControl(_T("BtnMid"));
    CControlUI* b4 = m_PaintManager.FindControl(_T("BtnMore"));
    // 三选（Ask3）/ 四选（Ask4）模式；4/5 行消息时整体下移 kLineH 的整数倍
    // —— RunModal 已把窗口加高同样的量。
    const bool three = !m_midText.empty();
    const bool quad = !m_moreText.empty();
    const int lines = MsgLineCount(m_msg);
    const int buttonTop = ButtonTop(lines, m_optRows);
    // PIT-211：勾选框（格式化 / 改机器名）摆在正文与按钮之间
    {
        const int w = quad ? kQuadW : kWndW;
        int row = 0;
        auto place = [&](const wchar_t* name, const std::wstring& text,
                         bool on, bool enabled) {
            CControlUI* c = m_PaintManager.FindControl(name);
            if (!c) return;
            RECT r = { 24, MessageBottom(lines) + 8 + row * kOptH, w - 28,
                       MessageBottom(lines) + 8 + row * kOptH + kOptH - 2 };
            c->SetPos(r);
            c->SetText(text.c_str());
            c->SetVisible(true);
            c->SetEnabled(enabled);
            COptionUI* o = static_cast<COptionUI*>(c);
            o->Selected(on, false);
            ++row;
        };
        if (m_opt.showReuse)
            place(_T("ChkReuse"), m_opt.reuseLabel, m_opt.reusePrepared,
                  m_opt.reuseEnabled);
        if (m_opt.showOldReminder)
            place(_T("ChkOldReminder"), Tr(L"保留旧系统，以后不再提示（可从工具箱返回）"),
                  m_opt.oldNeverPrompt, true);
        if (m_opt.showFormatSwap) {
            // A 引擎（先解压再重启）：格式化发生在解压**之前**，标签不能写成
            // 「先解压再重启：先格式化」那种自相矛盾的顺序。
            std::wstring t = Tr(L"先格式化目标分区（不勾选则保留文件系统、只清空内容）");
            if (!m_opt.formatSwapEnabled)
                t += Tr(L"（目标正在使用，无法格式化）");
            place(_T("ChkFmtA"), t, m_opt.formatSwap,
                  m_opt.formatSwapEnabled);
        }
        if (m_opt.showFormatBlock) {
            std::wstring t = m_opt.formatBlockLabel.empty()
                                 ? Tr(L"选择重启后清空恢复时，先格式化目标分区")
                                 : m_opt.formatBlockLabel;
            if (!m_opt.formatBlockEnabled) t += Tr(L"（必须）");
            place(_T("ChkFmtB"), t, m_opt.formatBlock,
                  m_opt.formatBlockEnabled);
        }
        if (m_opt.showPreserveOld) {
            std::wstring t = m_opt.preserveOldLabel.empty()
                                 ? Tr(L"保留旧系统（移到 ~old，可返回旧系统）")
                                 : m_opt.preserveOldLabel;
            place(_T("ChkKeepOld"), t, m_opt.preserveOld,
                  m_opt.preserveOldEnabled);
            // 关键短语（「以前的旧系统」）用红色（用户 2026-11-14 第 7 条：
            // 只加红色，**不加粗**）：这条勾选决定哪套旧系统留下。
            if (!m_opt.preserveOldHighlight.empty()) {
                if (CControlUI* c = m_PaintManager.FindControl(_T("ChkKeepOld")))
                    static_cast<CGlyphCheckBoxUI*>(c)->SetHighlight(
                        m_opt.preserveOldHighlight);
            }
        }
        if (m_opt.showRename)
            place(_T("ChkRename"),
                  m_opt.renameLabel.empty()
                      ? Tr(L"还原后修改计算机名")
                      : m_opt.renameLabel,
                  m_opt.rename, true);
        if (m_opt.showDeleteBootMenu)
            place(_T("ChkDelBootMenu"), Tr(L"删除引导菜单"),
                  m_opt.deleteBootMenu, m_opt.deleteBootMenuEnabled);
        if (m_opt.showDeleteOldSystem)
            place(_T("ChkDelOldSystem"),
                  Tr(L"删除后备恢复系统（保留的旧系统）"),
                  m_opt.deleteOldSystem, m_opt.deleteOldSystemEnabled);
    }
    const wchar_t* names[12] = {_T("DlgMsg1"), _T("DlgMsg2"), _T("DlgMsg3"),
        _T("DlgMsg4"), _T("DlgMsg5"), _T("DlgMsg6"), _T("DlgMsg7"), _T("DlgMsg8"),
        _T("DlgMsg9"), _T("DlgMsg10"), _T("DlgMsg11"), _T("DlgMsg12")};
    const int width=quad?kQuadW:kWndW;
    auto place = [&](const wchar_t* id, RECT r) {
        if (auto* c=m_PaintManager.FindControl(id)) c->SetPos(r);
    };
    place(L"TopBarBg",{0,0,width-4,54});
    place(L"ButtonArea",{0,buttonTop-15,width-4,WindowHeight(lines,m_optRows)-4});
    place(L"DlgClose",{width-54,4,width-12,40});
    place(L"DlgTitle",{24,14,width-62,48});
    for (int i=0;i<12;++i) place(names[i],{24,60+i*kLineH,width-28,84+i*kLineH});
    if (bm && three) { bm->SetText(m_midText.c_str()); bm->SetVisible(true); }
    if (b4 && quad) { b4->SetText(m_moreText.c_str()); b4->SetVisible(true); }
    if (bm) bm->SetEnabled(!m_midDisabled);
    if (b2) b2->SetEnabled(!m_rightDisabled);
    int count=quad?4:three?3:2;
    CControlUI* buttons[]={b1,three?bm:b2,b2,b4};
    int buttonWidth=three?(width-52-10*(count-1))/count:156;
    int left=width-28-buttonWidth*count-10*(count-1);
    for(int index=0;index<count;++index) {
        if (!buttons[index]) continue;
        const int x=left+(buttonWidth+10)*index;
        buttons[index]->SetPos({x,buttonTop,x+buttonWidth,buttonTop+kButtonH});
        buttons[index]->SetAttribute(L"role",index==m_defaultIdx ? L"primary" : L"standard");
    }
    const std::wstring hl =
        m_hl.empty() ? seedrecover::PickDangerHighlight(m_msg) : m_hl;
    size_t start = 0;
    for (int i = 0; i < 12; ++i) {
        CControlUI* lbl = m_PaintManager.FindControl(names[i]);
        if (!lbl)
            continue;
        size_t nl = m_msg.find(L'\n', start);
        std::wstring line = (nl == std::wstring::npos)
                                ? m_msg.substr(start)
                                : m_msg.substr(start, nl - start);
        lbl->SetText(line.c_str());
        lbl->SetToolTip(m_fullMsg.c_str());
        lbl->SetVisible(i < lines);
        // 行内高亮（“丢失！”/“会被格式化”等）：只对包含 hl 子串的那一行生效。
        if (!hl.empty() && line.find(hl) != std::wstring::npos) {
            CSkinLabelUI* sl = static_cast<CSkinLabelUI*>(lbl);
            sl->SetHighlight(hl);
        }
        if (nl == std::wstring::npos)
            break;
        start = nl + 1;
    }
    // Long combined summaries remain readable/copyable, not tooltip-only.
    if (m_scroll) {
        std::wstring content;
        for (auto ch:m_fullMsg) {
            if (ch==L'\r') continue;
            if (ch==L'\n') content+=L'\r';
            content+=ch;
        }
        HWND edit = CreateWindowExW(0, L"EDIT", content.c_str(), WS_CHILD | WS_VISIBLE |
            ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | WS_VSCROLL,
            (int)lround(24 * m_scale), (int)lround(60 * m_scale),
            (int)lround((width - 52) * m_scale),
            (int)lround(lines * kLineH * m_scale),
            m_hWnd, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (edit) {
            for (auto name : names)
                if (auto* label = m_PaintManager.FindControl(name)) label->SetVisible(false);
            ::SendMessageW(edit, WM_SETFONT,
                           (WPARAM)ui_skin::GetFontHandle(
                               (int)lround(14 * m_scale), false), TRUE);
        } else {
            // Never allow a decision on a truncated warning if the scroll control fails.
            m_result=m_escIdx;
            ::PostMessageW(m_hWnd,WM_CLOSE,0,0);
        }
    }
    RefreshPreparationChoices();
    // ⚠️ 2026-10-28 实测（PIT-186）：`WindowImplBase::OnCreate` 会按**皮肤 XML 的
    // `<Window size="420,196">` 把窗口重设回 420x196** —— 于是 RunModal 传进去的
    // 加高尺寸（5/6 行消息）被 XML 覆盖，按钮下半截被裁掉（4/5/6 行都中招，
    // 3 行时恰好等于 196 所以以前没暴露）。这里在控件排完后再按行数**重设尺寸**。
    {
        // 先在 96-DPI 基准坐标下完成所有动态排版，再整体缩放控件位置/字号；
        // 这样原先的换行、按钮排布和皮肤坐标只维护一份。
        ScaleDialogControlTree(m_PaintManager.GetRoot(), m_scale);
        const int w = (int)lround((quad ? kQuadW : kWndW) * m_scale);
        const int h = (int)lround(WindowHeight(lines, m_optRows) * m_scale);
        ::SetWindowPos(m_hWnd, nullptr, 0, 0, w, h,
                       SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        seedrecover::LogInfo("confirm dlg scale=" +
                             std::to_string(m_scale) + " window=" +
                             std::to_string(w) + "x" + std::to_string(h));
    }
}

void CConfirmDlg::ReadOptions(ConfirmOptions& out) {
    // 回填勾选状态（PIT-211）：无论点按钮、回车还是 ESC，都以界面上的真实状态为准。
    {
        if (m_opt.showOldReminder) {
            CControlUI* c = m_PaintManager.FindControl(_T("ChkOldReminder"));
            out.oldNeverPrompt = c && static_cast<COptionUI*>(c)->IsSelected();
        }
        if (m_opt.showReuse) {
            CControlUI* c = m_PaintManager.FindControl(_T("ChkReuse"));
            out.reusePrepared = c && m_opt.reuseEnabled &&
                static_cast<COptionUI*>(c)->IsSelected();
        }
        if (m_opt.showFormatSwap) {
            CControlUI* c = m_PaintManager.FindControl(_T("ChkFmtA"));
            out.formatSwap =
                c && m_opt.formatSwapEnabled &&
                static_cast<COptionUI*>(c)->IsSelected();
        }
        if (m_opt.showFormatBlock) {
            CControlUI* c = m_PaintManager.FindControl(_T("ChkFmtB"));
            out.formatBlock =
                c && m_opt.formatBlockEnabled &&
                static_cast<COptionUI*>(c)->IsSelected();
        }
        if (m_opt.showPreserveOld) {
            CControlUI* c = m_PaintManager.FindControl(_T("ChkKeepOld"));
            out.preserveOld =
                c && m_opt.preserveOldEnabled &&
                static_cast<COptionUI*>(c)->IsSelected();
        }
        if (m_opt.showRename) {
            CControlUI* c = m_PaintManager.FindControl(_T("ChkRename"));
            out.rename = c && static_cast<COptionUI*>(c)->IsSelected();
        }
        if (m_opt.showDeleteBootMenu) {
            CControlUI* c = m_PaintManager.FindControl(_T("ChkDelBootMenu"));
            out.deleteBootMenu = c && m_opt.deleteBootMenuEnabled &&
                                 static_cast<COptionUI*>(c)->IsSelected();
        }
        if (m_opt.showDeleteOldSystem) {
            CControlUI* c = m_PaintManager.FindControl(_T("ChkDelOldSystem"));
            out.deleteOldSystem = c && m_opt.deleteOldSystemEnabled &&
                                  static_cast<COptionUI*>(c)->IsSelected();
        }
    }
}

void CConfirmDlg::RefreshPreparationChoices() {
    if (!m_opt.preparationCheck) return;
    ReadOptions(m_opt);
    const auto availability = m_opt.preparationCheck(m_opt);
    m_opt.reuseEnabled = availability.reusable && availability.reuseEnough;
    if (auto* c = m_PaintManager.FindControl(_T("ChkReuse"))) {
        c->SetEnabled(m_opt.reuseEnabled);
        if (!m_opt.reuseEnabled) {
            static_cast<COptionUI*>(c)->Selected(false, false);
            m_opt.reusePrepared = false;
        }
    }
    m_midDisabled = !seedrecover::CanPrepareSwap(availability, m_opt.reusePrepared);
    if (m_midDisabled && m_defaultIdx == 1) m_defaultIdx = 0;
    if (auto* c = m_PaintManager.FindControl(_T("BtnMid"))) {
        c->SetEnabled(!m_midDisabled);
        c->SetText(m_midDisabled ? Tr(L"空间不足") : m_midText.c_str());
        c->SetAttribute(L"role",m_defaultIdx==1 ? L"primary" : L"standard");
    }
    if (auto* c = m_PaintManager.FindControl(L"BtnExit"))
        c->SetAttribute(L"role",m_defaultIdx==0 ? L"primary" : L"standard");
}

void CConfirmDlg::Finish(int result) {
    if (seedrecover::ConfirmationNeedsPreparationCheck(result, m_escIdx)) RefreshPreparationChoices();
    const bool three = !m_midText.empty();
    if ((three && result == 1 && m_midDisabled) ||
        ((three ? result == 2 : result == 1) && m_rightDisabled)) return;
    m_result = result;
    if (m_optOut) ReadOptions(*m_optOut);
    m_finishing = true;
    Close();  // → WM_CLOSE → DestroyWindow → WM_DESTROY 置 m_alive=false
}

void CConfirmDlg::Notify(TNotifyUI& msg) {
    if (msg.sType != DUI_MSGTYPE_CLICK && msg.sType != DUI_MSGTYPE_SELECTCHANGED)
        return;
    CDuiString name = msg.pSender->GetName();
    // 勾选框点击：只是切换状态，不关闭对话框；灰色项直接忽略。
    if (name == _T("ChkReuse") || name == _T("ChkFmtA") || name == _T("ChkFmtB") ||
        name == _T("ChkKeepOld") || name == _T("ChkRename") ||
        name == _T("ChkOldReminder") || name == _T("ChkDelBootMenu") ||
        name == _T("ChkDelOldSystem")) {
        if (name == _T("ChkFmtA") && !m_opt.formatSwapEnabled) return;
        if (name == _T("ChkFmtB") && !m_opt.formatBlockEnabled) return;
        if (name == _T("ChkKeepOld") && !m_opt.preserveOldEnabled) return;
        if (name == _T("ChkDelBootMenu") && !m_opt.deleteBootMenuEnabled) return;
        if (name == _T("ChkDelOldSystem") && !m_opt.deleteOldSystemEnabled) return;
        // 用户 2026-11-15：就地还原里“格式化目标分区”与“保留旧系统”互斥——
        // 勾了格式化就把保留取消，勾了保留就取消格式化（以前两者能同时勾上，
        // 结果保留了 ~OLD 却又是格式化路径，语义自相矛盾）。
        if (msg.sType == DUI_MSGTYPE_SELECTCHANGED || msg.sType == DUI_MSGTYPE_CLICK) {
            const bool on = static_cast<COptionUI*>(msg.pSender)->IsSelected();
            if (on && name == _T("ChkFmtB")) {
                if (CControlUI* k = m_PaintManager.FindControl(_T("ChkKeepOld")))
                    static_cast<COptionUI*>(k)->Selected(false);
            } else if (on && name == _T("ChkKeepOld")) {
                if (CControlUI* f = m_PaintManager.FindControl(_T("ChkFmtB")))
                    static_cast<COptionUI*>(f)->Selected(false);
            }
        }
        RefreshPreparationChoices();
        return;
    }
    if (msg.sType != DUI_MSGTYPE_CLICK) return;
    const bool three = !m_midText.empty();
    const bool quad = !m_moreText.empty();
    if (name == _T("BtnExit"))        Finish(kExit);
    else if (name == _T("BtnMid")) {
        if (!m_midDisabled)           // 禁用态：忽略点击（红「空间不足」）
            Finish(three ? 1 : kExit);
    }
    else if (name == _T("BtnReboot")) {
        if (m_rightDisabled) return;  // 「异机还原」时不可选
        Finish(three || quad ? 2 : kExitReboot);
    }
    else if (name == _T("BtnMore"))   Finish(quad ? 3 : kExit);
    else if (name == _T("DlgClose"))  Finish(m_escIdx);  // old-system choices distinguish cancel from keep
}

LRESULT CConfirmDlg::HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam) {
    // 键盘兜底：ESC = m_escIdx（默认左按钮 = 安全项）；回车 = 默认项（m_defaultIdx）。
    if (msg == WM_CTLCOLORSTATIC) {
        HDC dc=reinterpret_cast<HDC>(wParam);
        SetBkColor(dc,RGB(255,255,255));
        SetTextColor(dc,RGB(34,51,72));
        return reinterpret_cast<LRESULT>(GetStockObject(WHITE_BRUSH));
    }
    if (msg == WM_KEYDOWN) {
        if (wParam == VK_ESCAPE) { Finish(m_escIdx); return 0; }
        if (wParam == VK_RETURN) {
            Finish(m_defaultIdx);
            return 0;
        }
    }
    // 2026-12-05 用户反馈：右上角 X 点不动，只能点“取消”。这里做两道兜底：
    //   ① 标题栏右上角 58×48 区域直接按 ESC/安全项关闭（即使 WinBtn 的
    //      圆角裁剪/命中测试在个别 DPI 下失效）；
    //   ② 原生 WM_CLOSE（Alt+F4/系统菜单）也回填取消结果，不再无响应。
    if (msg == WM_LBUTTONUP) {
        const int x = static_cast<short>(LOWORD(lParam));
        const int y = static_cast<short>(HIWORD(lParam));
        RECT rc{};
        GetClientRect(m_hWnd, &rc);
        if (x >= rc.right - (int)lround(58 * m_scale) &&
            y <= (int)lround(48 * m_scale)) {
            Finish(m_escIdx);
            return 0;
        }
    }
    if (msg == WM_CLOSE) {
        // Finish() 自己触发的 Close 不得覆盖已选结果（否则“开始还原”会变取消）；
        // 只有外部 Alt+F4/系统菜单的 WM_CLOSE 才按取消处理。
        if (m_alive && !m_finishing) {
            m_result = m_escIdx;
            if (m_optOut) ReadOptions(*m_optOut);
        }
        return WindowImplBase::HandleMessage(msg, wParam, lParam);
    }
    if (msg == WM_DESTROY)
        m_alive = false;
    return WindowImplBase::HandleMessage(msg, wParam, lParam);
}

int CConfirmDlg::Ask(HWND owner, const std::wstring& title,
                     const std::wstring& msg) {
    return Ask2(owner, title, msg, std::wstring(), std::wstring(),
                /*defaultIsRight=*/true);
}

int CConfirmDlg::Ask2(HWND owner, const std::wstring& title,
                      const std::wstring& msg, const std::wstring& leftText,
                      const std::wstring& rightText, bool defaultIsRight,
                      const std::wstring& hl, ConfirmOptions* opts) {
    CConfirmDlg* dlg = new CConfirmDlg();
    if (opts) {
        dlg->m_opt = *opts;
        dlg->m_optOut = opts;
    }
    dlg->m_optRows = (dlg->m_opt.showReuse ? 1 : 0) +
                     (dlg->m_opt.showFormatSwap ? 1 : 0) +
                     (dlg->m_opt.showFormatBlock ? 1 : 0) +
                     (dlg->m_opt.showPreserveOld ? 1 : 0) +
                     (dlg->m_opt.showRename ? 1 : 0) +
                     (dlg->m_opt.showDeleteBootMenu ? 1 : 0) +
                     (dlg->m_opt.showDeleteOldSystem ? 1 : 0);
    dlg->m_title = title;
    dlg->m_msg = msg;
    dlg->m_leftText = leftText;
    dlg->m_rightText = rightText;
    dlg->m_defaultRight = defaultIsRight;
    dlg->m_defaultIdx = defaultIsRight ? 1 : 0;  // 回车落点与高亮同一来源
    dlg->m_hl = hl;
    return RunModal(owner, dlg);
}

int CConfirmDlg::Ask3(HWND owner, const std::wstring& title,
                      const std::wstring& msg, const std::wstring& leftText,
                      const std::wstring& midText, const std::wstring& rightText,
                      int defaultIdx, bool midDisabled, int escIdx,
                      bool centerTitle, bool rightDisabled,
                      ConfirmOptions* opts) {
    CConfirmDlg* dlg = new CConfirmDlg();
    if (opts) {
        dlg->m_opt = *opts;
        dlg->m_optOut = opts;
    }
    dlg->m_optRows = (dlg->m_opt.showReuse ? 1 : 0) +
                     (dlg->m_opt.showPreserveOld ? 1 : 0) +
                     (dlg->m_opt.showFormatSwap ? 1 : 0) +
                     (dlg->m_opt.showFormatBlock ? 1 : 0) +
                     (dlg->m_opt.showRename ? 1 : 0);
    dlg->m_title = title;
    dlg->m_centerTitle = centerTitle;
    dlg->m_rightDisabled = rightDisabled;
    dlg->m_msg = msg;
    dlg->m_leftText = leftText;
    dlg->m_midText = midText;
    dlg->m_rightText = rightText;
    dlg->m_midDisabled = midDisabled;
    if (midDisabled && defaultIdx == 1) defaultIdx = 0;  // 回车不能落在禁用项
    if (rightDisabled && defaultIdx == 2) defaultIdx = 1;  // 同上（右按钮）
    if (defaultIdx < 0) defaultIdx = 0;
    if (defaultIdx > 2) defaultIdx = 2;
    dlg->m_defaultIdx = defaultIdx;
    dlg->m_defaultRight = (defaultIdx == 2);  // 三选高亮走 m_defaultIdx 分支
    // ESC 落点（2026-10-28）：默认 0（左=历史安全项）；「安装到启动」传 2（取消）。
    if (escIdx < 0 || escIdx > 2 || (midDisabled && escIdx == 1) ||
        (rightDisabled && escIdx == 2))
        escIdx = 0;
    dlg->m_escIdx = escIdx;
    return RunModal(owner, dlg);
}

int CConfirmDlg::Ask4(HWND owner, const std::wstring& title,
                      const std::wstring& msg, const std::wstring& leftText,
                      const std::wstring& midText, const std::wstring& rightText,
                      const std::wstring& moreText, int defaultIdx,
                      ConfirmOptions* opts, bool midDisabled, bool distinctCancel) {
    CConfirmDlg* dlg = new CConfirmDlg();
    if (opts) { dlg->m_opt = *opts; dlg->m_optOut = opts; }
    dlg->m_optRows = dlg->m_opt.showOldReminder ? 1 : 0;
    dlg->m_midDisabled = midDisabled;
    if (distinctCancel) { dlg->m_escIdx = -1; dlg->m_result = -1; }
    dlg->m_title = title;
    dlg->m_msg = msg;
    dlg->m_leftText = leftText;
    dlg->m_midText = midText;
    dlg->m_rightText = rightText;
    dlg->m_moreText = moreText;
    if (defaultIdx < 0) defaultIdx = 0;
    if (defaultIdx > 3) defaultIdx = 3;
    if (midDisabled && defaultIdx == 1) defaultIdx = 0;
    dlg->m_defaultIdx = defaultIdx;
    dlg->m_defaultRight = (defaultIdx == 2);
    return RunModal(owner, dlg);
}

int CConfirmDlg::RunModal(HWND owner, CConfirmDlg* dlg) {
    // 无系统外框（WS_POPUP）+ 不进任务栏；owner = 主窗口（模态禁用）。
    // 消息行数自适应：窗口高度永远包含按钮底部 + 底留白；四选 → 加宽到 520。
    // Move multiline titles into the body. Long messages keep the full, scrollable text.
    NormalizeTitleAndMsg(dlg->m_title, dlg->m_msg);
    dlg->m_fullMsg = dlg->m_msg;
    dlg->m_scale = FitDialogScale(owner,DialogScale(owner),
        !dlg->m_moreText.empty()?kQuadW:kWndW,WindowHeight(5,dlg->m_optRows));
    const bool quad = !dlg->m_moreText.empty();
    int lines=0;
    // Re-wrap using the actual font, since GDI advances are integral at every scale.
    for (int pass=0;pass<3;++pass) {
        HDC dc = GetDC(nullptr);
        dlg->m_msg=dlg->m_fullMsg;
        if (dc) {
            int px=(int)lround(14*dlg->m_scale);
            int width=(int)lround(((quad?kQuadW:kWndW)-56)*dlg->m_scale);
            dlg->m_msg = seedrecover::WrapDialogText(dlg->m_fullMsg, width,
                [dc,px](const std::wstring& line) { return ui_skin::TextW(dc,line.c_str(),px,false); });
            ReleaseDC(nullptr,dc);
        }
        lines=MsgLineCount(dlg->m_msg);
        double fit=FitDialogScale(owner,dlg->m_scale,quad?kQuadW:kWndW,WindowHeight(lines,dlg->m_optRows));
        if (fit>=dlg->m_scale-0.001 || pass==2) break;
        dlg->m_scale=fit;
    }
    // Let the scrollable text control display the original, complete message.
    dlg->m_scroll=lines>=12;
    const int w = (int)lround((quad ? kQuadW : kWndW) * dlg->m_scale);
    const int hgt = (int)lround(WindowHeight(lines, dlg->m_optRows) * dlg->m_scale);
    seedrecover::LogInfo("confirm dlg: lines=" + std::to_string(lines) +
                        " h=" + std::to_string(hgt) + " msgLen=" +
                        std::to_string(dlg->m_msg.size()));
    HWND h = dlg->Create(owner, Tr(L"芥子还原"),
                         WS_POPUP | WS_CLIPSIBLINGS | WS_CLIPCHILDREN,
                         WS_EX_TOOLWINDOW, 0, 0, w, hgt);
    if (!h) {
        int cancel=dlg->m_escIdx;
        delete dlg;
        return cancel;
    }
    // 圆角：roundcorner 只在 WM_SIZE 生效，而 XML 是 WM_CREATE 期解析的，
    // 建窗后手动补一次，幂等（同 instance_dlg.cpp）。
    const int corner = (int)lround(kCorner * dlg->m_scale);
    HRGN hRgn = ::CreateRoundRectRgn(0, 0, w + 1, hgt + 1, corner, corner);
    if (::SetWindowRgn(h, hRgn, TRUE) == 0)
        ::DeleteObject(hRgn);

    if (owner)
        ::EnableWindow(owner, FALSE);
    dlg->CenterWindow();
    dlg->ShowWindow(true);
    ::SetForegroundWindow(h);
    // PIT-140（用户 2026-10-13）：启动期的 owner 一度传 nullptr，导致对话框与
    // 主窗口是两个互不相关的顶层窗口 → 藏在主界面背后、且主界面仍可点。
    // owner 正确时 Win32 保证被拥有窗口在 owner 之上；这里再显式提到 Z 序最前，
    // 防 SetForegroundWindow 在前台锁下失效（只改 Z 序/激活，不移动不改尺寸）。
    ::SetWindowPos(h, HWND_TOP, 0, 0, 0, 0,
                   SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);

    // 局部模态消息循环：owner 已禁用，故本线程消息只服务于本对话框。
    MSG m;
    while (dlg->m_alive && ::GetMessageW(&m, nullptr, 0, 0)) {
        if (m.message==WM_KEYDOWN && (m.wParam==VK_ESCAPE || m.wParam==VK_RETURN) &&
            IsChild(h,m.hwnd)) { ::SendMessage(h,WM_KEYDOWN,m.wParam,m.lParam); continue; }
        ::TranslateMessage(&m);
        ::DispatchMessageW(&m);
    }
    if (owner) {
        ::EnableWindow(owner, TRUE);
        // N19（2026-11-07）：前台锁下 SetForegroundWindow 会失败且原来没人看返回值，
        // 主窗就会偶尔被压在别的窗口后面。统一走带兜底与日志的实现。
        seedrecover::RestoreForeground(owner);
    }
    int r = dlg->m_result;
    delete dlg;
    return r;
}
