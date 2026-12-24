#pragma once
// 经典 Duilib 自绘控件层；主界面装饰图层缺失时仍可完整绘制。
//
// 背景：经典 Duilib 的 Button / Option / CheckBox / Combo / Progress 全部走
// 「状态图链」，没有图片就什么都不画（UIButton.cpp PaintStatusImage、
// UIProgress.cpp 无 foreimage 直接返回）；且控件级圆角只有 borderround 一个
// 属性。老 C#（WPF）界面的圆角/图标/自绘行无法用纯 XML 表达，故这里用
// GDI/GDI+ 自绘，经 WindowImplBase::CreateControl 注入（标签名必须新，
// 内建名在 UIDlgBuilder.cpp:292-352 已被拦截，不会回调到 CreateControl）。
//
// 注意：所有 C++ 标准头必须在 StdAfx.h 之前（PIT-012）。
#include <map>
#include <string>
#include <cmath>

#include "StdAfx.h"

#include "../common/version.h"  // SEEDRECOVER_VERSION_W（标题栏副标题的唯一来源）
#include "main_skin_metrics.h"

using namespace DuiLib;

namespace ui_skin {

// ── GDI+ 生命周期（进程内一次） ─────────────────────────────
void EnsureGdiplus();

// 面向用户的版本显示名（只用 version.h 的内部串派生，不另写一份数字）：
//   1.0.0-beta.1 → 「1.0.0 测试版」（英文 Beta）
//   1.0.0-rc.2   → 「1.0.0 RC」
//   1.0.0        → 「1.0.0」
CDuiString VersionDisplay();

// ── 颜色 ────────────────────────────────────────────────────
COLORREF ToRef(DWORD argb);

// ── 文本：GDI ExtTextOut + TA_BASELINE ──────────────────────
// 字号 px 即「逻辑像素高」；老界面的 CJK 字形视觉中心 ≈ 基线 - 0.43*px，
// 所以垂直居中一律用 BaselineOf() 反推基线，逐字对位才准。
int  BaselineOf(int centerY, int px);
int  TextW(HDC hdc, const wchar_t* s, int px, bool bold = false);
void TextAt(HDC hdc, const wchar_t* s, int x, int baselineY, int px,
            DWORD argb, bool bold = false);
// 取（并缓存）HFONT 句柄，px = 像素高。给原生 EDIT 子窗口 WM_SETFONT 用。
HFONT GetFontHandle(int px, bool bold = false);
// 在 rc 内水平对齐（0=左 1=中 2=右）+ 垂直居中
void TextIn(HDC hdc, const wchar_t* s, const RECT& rc, int px, DWORD argb,
            int halign = 0, bool bold = false);

// ── 图形：GDI+（抗锯齿）────────────────────────────────────
void FillRound(HDC hdc, const RECT& rc, int radius, DWORD argb);
void FillRound2(HDC hdc, int l, int t, int r, int b, int radius, DWORD argb);
void StrokeRound(HDC hdc, const RECT& rc, int radius, float width, DWORD argb);
void FillEll(HDC hdc, const RECT& rc, DWORD argb);
void Line(HDC hdc, int x1, int y1, int x2, int y2, float width, DWORD argb);
void Poly(HDC hdc, const POINT* pts, int n, float width, DWORD argb, bool close = false);
// GDI 实心矩形（画 1px 直线/方块用，不抗锯齿 → 硬边与原图一致）
void SolidRect(HDC hdc, const RECT& rc, DWORD argb);

// ── Color tokens（docs/ui-design.md §5，勿自创）─────────────
const DWORD C_TEXT      = 0xFF1B2432;
const DWORD C_SECOND    = 0xFF5F6C80;
const DWORD C_ACCENT    = 0xFF2B6CB0;  // 链接蓝（定稿钢蓝/湖青口径）
const DWORD C_DISABLED  = 0xFFE2E6EE;
const DWORD C_DIS_TEXT  = 0xFF5F6D80;
const DWORD C_STEP      = 0xFF55A3C5;  // 第一步/二步/三步徽标
const DWORD C_PROGRESS  = 0xFF106AC9;
const DWORD C_TRACK     = 0xFFE8EDF1;
const DWORD C_GREEN     = 0xFF1F9D57;

// ── 实测补充 token（来源：界面1.png 逐像素，见 docs/ui-design.md §6）──
const DWORD C_BORDER    = 0xFFDFE5EE;  // 面板 / 卡片 1px 边框
const DWORD C_EDIT_BD   = 0xFFC9D6F2;  // 输入框 / 组合框边框
const DWORD C_BTN_BD    = 0xFFE4E8EF;  // 白底次要按钮边框（实测比 C_BORDER 略深）
const DWORD C_BAR       = 0xFF106AC9;  // 分区行迷你用量条填充
const DWORD C_TOPBAR    = 0xFFBDDCEC;  // 定稿浅湖蓝顶栏
const DWORD C_PANEL_BG  = 0xFFE9EDF5;  // 面板留白底（卡片浮在其上）
const DWORD C_BLUE_CARD = 0xFFFBFBFB;  // 卡片白底
const DWORD C_BAND      = 0xFFDFEBEF;  // 第二步表头条带
const DWORD C_BAND_BG   = 0xFFEFF3F7;  // 回纹装饰带底
const DWORD C_STATUS    = 0xFFE3EBEF;  // 定稿状态栏底
const DWORD C_GLYPH     = 0xFF697588;  // 窗口按钮字形
const DWORD C_CHECK_BD  = 0xFF5A7180;  // 勾选框边框（钢蓝灰）
const DWORD C_CHECK_MK  = 0xFF242C3A;  // 对勾
const DWORD C_CHECK_TX  = 0xFF080808;  // 静默模式文字（比 C_TEXT 更黑）
const DWORD C_CHEV      = 0xFF98A2B3;  // 组合框右侧箭头

// ── 定稿国风补充 token（2026-11-29，1.0.1.8 界面）─────────────
const DWORD C_SEAL      = 0xFFB23A2E;  // 朱红印章
const DWORD C_ECHO      = 0xFFC06158;  // 呼应印章的上下红线（低饱和）
const DWORD C_TABBG     = 0xFFCFDFE8;  // 分段滑块容器底
const DWORD C_CHIP1_BG  = 0xFFE6EDF1;  // 芯片：分区表（MBR/GPT）
const DWORD C_CHIP1_TX  = 0xFF2B3A44;
const DWORD C_CHIP2_BG  = 0xFFDCEEF0;  // 芯片：文件系统（NTFS）
const DWORD C_CHIP2_TX  = 0xFF24505A;
const DWORD C_CHIP3_BG  = 0xFFE2EBEF;  // 芯片：当前系统
const DWORD C_CHIP3_TX  = 0xFF265E70;

// ── 浅湖蓝顶栏：分段滑块 + 白底选中贴片，深墨字 ─────────────────
const DWORD C_TOP_L     = 0xFFBDDCEC;  // 顶栏渐变左端
const DWORD C_TOP_R     = 0xFFB7D5E8;  // 顶栏渐变右端
const DWORD C_TAB_SEL   = 0xFFFFFFFF;  // 选中 Tab 白色贴片
const DWORD C_TAB_ON    = 0xFF22303C;  // 选中 Tab 文字/图标（深墨）
const DWORD C_TAB_OFF   = 0xFF5A7180;  // 未选中 Tab 文字/图标（蓝灰）
const DWORD C_TITLE_FG  = 0xFF22303C;  // 标题文字
const DWORD C_TITLE_SUB = 0xFF5F7480;  // 副标题版本号
const DWORD C_GLYPH_LT  = 0xFF5A7180;  // 窗口按钮字形

// 解析 "#RRGGBB" / "#AARRGGBB" / "0xAARRGGBB"（供控件 color 属性用）
DWORD ParseColor(LPCTSTR s);

}  // namespace ui_skin

// ────────────────────────────────────────────────────────────
// 顶栏渐变（左浅右深，2026-09-16 改版）。经典 CControlUI 只支持纯色
// bkcolor，渐变必须自绘。属性：left / right（#RRGGBB / #AARRGGBB）。
// ────────────────────────────────────────────────────────────
class CTopBarUI : public CControlUI {
public:
    CTopBarUI() : m_left(ui_skin::C_TOP_L), m_right(ui_skin::C_TOP_R) {}

    LPCTSTR GetClass() const override { return _T("TopBar"); }
    void SetAttribute(LPCTSTR pstrName, LPCTSTR pstrValue) override;
    bool DoPaint(HDC hDC, const RECT& rcPaint, CControlUI* pStopControl) override;

private:
    DWORD m_left, m_right;
};

// 用户 2026-12-01 定稿：顶部直接使用提供的无字顶栏图（100% 用 876×70，
// 200% 用 1500×110），缩放绘制；交互页签/版本号/窗口按钮仍由控件叠加。
class CTopArtUI : public CControlUI {
public:
    CTopArtUI() = default;
    LPCTSTR GetClass() const override { return _T("TopArt"); }
    bool DoPaint(HDC hDC, const RECT& rcPaint, CControlUI* pStopControl) override;
};

// 第三步下方、状态栏上方的装饰隔离条（用户提供图，2026-12-02 换成 30px 版本）。
class CBottomArtUI : public CControlUI {
public:
    CBottomArtUI() = default;
    LPCTSTR GetClass() const override { return _T("BottomArt"); }
    bool DoPaint(HDC hDC, const RECT& rcPaint, CControlUI* pStopControl) override;
};

// 顶栏底部、内容上方的装饰隔离条：与下方是同一张图翻转 180° 的版本。
class CTopBandUI : public CControlUI {
public:
    CTopBandUI() = default;
    LPCTSTR GetClass() const override { return _T("TopBand"); }
    bool DoPaint(HDC hDC, const RECT& rcPaint, CControlUI* pStopControl) override;
};

// ────────────────────────────────────────────────────────────
// 模式 Tab（还原 / 备份）：图标 + 文字，选中时白色圆角贴片。
// 继承 COptionUI → group/selected/SELECTCHANGED 通知全部沿用，Notify 不改。
// ────────────────────────────────────────────────────────────
class CTabOptionUI : public COptionUI {
public:
    CTabOptionUI() : m_icon(0), m_bold(false), m_px(15), m_iconSize(16), m_textOffset(30) {}

    LPCTSTR GetClass() const override { return _T("TabOption"); }
    void SetAttribute(LPCTSTR pstrName, LPCTSTR pstrValue) override;
    bool DoPaint(HDC hDC, const RECT& rcPaint, CControlUI* pStopControl) override;

private:
    void DrawIcon(HDC hDC, int x, int y, int size, DWORD argb);
    int  m_icon;  // 1=还原 2=备份
    bool m_bold;
    int  m_px;
    int  m_iconSize;
    int  m_textOffset;
};

// ────────────────────────────────────────────────────────────
// 复选框：白底灰框 + 深色对勾，文字字号可由皮肤指定。
// ────────────────────────────────────────────────────────────
class CGlyphCheckBoxUI : public COptionUI {
public:
    CGlyphCheckBoxUI() : m_px(13) {}

    LPCTSTR GetClass() const override { return _T("GlyphCheck"); }
    void SetAttribute(LPCTSTR pstrName, LPCTSTR pstrValue) override;
    // 行内高亮：文本中等于 m_hl 的子串用警示红+粗体画（确认框「以前的旧系统」
    // 等关键短语）。与 CSkinLabelUI::SetHighlight 同规则；找不到子串时原样单色。
    void SetHighlight(const std::wstring& hl) { m_hl = hl; }
    bool DoPaint(HDC hDC, const RECT& rcPaint, CControlUI* pStopControl) override;
    void ScaleFont(double s) {
        if (s <= 0) return;
        m_px = (int)lround(m_px * s);
        if (m_px < 8) m_px = 8;
        m_boxSize = (int)lround(m_boxSize * s);
        if (m_boxSize < 14) m_boxSize = 14;
    }

private:
    std::wstring m_hl;
    int m_px;
    int m_boxSize = 14;  // 主界面放大，确认框仍用原尺寸
};

// ────────────────────────────────────────────────────────────
// 圆角进度条（老界面：轨道 #E8EDF5，前景 #6A5CE0，全圆角）
// ────────────────────────────────────────────────────────────
class CRoundProgressUI : public CControlUI {
public:
    CRoundProgressUI() : m_value(0) {}

    LPCTSTR GetClass() const override { return _T("RoundProgress"); }
    void SetAttribute(LPCTSTR pstrName, LPCTSTR pstrValue) override;
    bool DoPaint(HDC hDC, const RECT& rcPaint, CControlUI* pStopControl) override;

    void SetValue(int v);
    int  GetValue() const { return m_value; }

private:
    int m_value;  // 0..100
};

// ────────────────────────────────────────────────────────────
// 分区行（四列自绘，对齐老项目 PartitionRow.cs）
// 必须同时重写 DoPaint（下拉列表内）与 DrawItemText（Combo 收起框，
// 见 UICombo.cpp:1243 → IListItemUI::DrawItemText，基类是空实现）。
// ────────────────────────────────────────────────────────────
class CPartItemUI : public CListContainerElementUI {
public:
    CPartItemUI() : m_sys(false), m_pct(0) {}

    LPCTSTR GetClass() const override { return _T("PartItem"); }
    bool DoPaint(HDC hDC, const RECT& rcPaint, CControlUI* pStopControl) override;
    void DrawItemText(HDC hDC, const RECT& rcItem) override;

    // 由 PopulatePartitions() 填充（字符串已格式化好）
    void SetPart(const wchar_t* letter, const wchar_t* ptype, const wchar_t* fs,
                 bool isSystem, const wchar_t* disk, const wchar_t* sub,
                 const wchar_t* partNo, const wchar_t* capText, const wchar_t* freeText,
                 int usedPct);

private:
    void PaintRow(HDC hDC, const RECT& rc, bool collapsed);

    CDuiString m_letter, m_ptype, m_fs, m_tag;   // 盘符 / MBR·GPT / 文件系统 / 角色标签
    CDuiString m_disk, m_sub, m_partNo, m_cap, m_free;
    bool m_sys;
    int  m_pct;
};

// ────────────────────────────────────────────────────────────
// 纯文字条目（子镜像下拉 / 保存格式下拉）
// 同样必须重写 DrawItemText，否则 Combo 收起框空白。
// ────────────────────────────────────────────────────────────
class CTextItemUI : public CListContainerElementUI {
public:
    LPCTSTR GetClass() const override { return _T("TextItem"); }
    void SetAttribute(LPCTSTR pstrName, LPCTSTR pstrValue) override;
    bool DoPaint(HDC hDC, const RECT& rcPaint, CControlUI* pStopControl) override;
    void DrawItemText(HDC hDC, const RECT& rcItem) override;
private:
    int FontPx() const;      // fontsize= 已由 ScaleSkinXml 缩放为物理像素
    bool m_center = false;  // align="center"：仅 Combo 收起框（按钮态）文字居中，
                            // 下拉列表行（DoPaint）仍左对齐，与原生 Combo 一致
    CDuiString m_collapsed; // collapsedtext="类型"：Combo 收起框固定显示这段文字
                            // （下拉列表里仍显示本项 text）——用于「类型」这种
                            //  收起时显示短标签、展开时显示三个长选项的下拉。
    int m_px = 0;           // 0 = 沿用历史默认 X(13)
    DWORD m_color = ui_skin::C_TEXT;  // textcolor=；默认与正文同色
};

// ────────────────────────────────────────────────────────────
// 标题「芥子还原 v0.1」：老界面里两者同基线，标题 19px 粗体。
// 用自带 HFONT 绕开 Duilib 的 <Font> 粗体 bug（UIManager.cpp:2363 的
// lfWeight += FW_BOLD 叠在 400 上 = 1100，非法权重）。
// ────────────────────────────────────────────────────────────
class CTitleLabelUI : public CLabelUI {
public:
    // 初始化顺序必须与成员声明顺序一致（m_sub → m_px → m_subPx），否则 -Wreorder 报错。
    CTitleLabelUI() : m_sub(ui_skin::VersionDisplay()), m_px(19), m_subPx(13) {}

    LPCTSTR GetClass() const override { return _T("TitleLabel"); }
    void SetAttribute(LPCTSTR pstrName, LPCTSTR pstrValue) override;
    void PaintText(HDC hDC) override;

private:
    CDuiString m_sub;  // 副标题（v0.1）
    int m_px, m_subPx;
};

// ────────────────────────────────────────────────────────────
// 自绘按钮：文字完全由 ui_skin 画（不走 Duilib 的 <Font>/font=N 体系）。
// 为什么必须自绘：经典 CButtonUI::PaintText 走 CRenderEngine::DrawText +
// CPaintManagerUI 字体表，且 PaintText 是在 borderround 的圆角裁剪区**内**
// 被调用的 —— 实测结果是字体回退成默认宋体、字号偏小、文字贴顶（详见
// docs/25-PIT坑位册.md）。本类改为「底色 + 边框 + GDI 文字」全部自己画，字号/
// 粗细/颜色/垂直居中才可控。
// 属性：text / fontsize / bold / bkcolor / textcolor / bordercolor / borderround
// ────────────────────────────────────────────────────────────
class CSkinButtonUI : public CButtonUI {
public:
    CSkinButtonUI() : m_px(14), m_bold(false), m_shadow(false) {}

    LPCTSTR GetClass() const override { return _T("SkinButton"); }
    void SetAttribute(LPCTSTR pstrName, LPCTSTR pstrValue) override;
    bool DoPaint(HDC hDC, const RECT& rcPaint, CControlUI* pStopControl) override;
    void ScaleFont(double s) {
        if (s <= 0) return;
        m_px = (int)lround(m_px * s);
        if (m_px < 8) m_px = 8;
    }

private:
    enum class Role { Standard, Primary, Link };
    int  m_px;
    bool m_bold;
    bool m_shadow;  // 白底实体按钮软投影
    bool m_referencePlate = false;
    int  m_textDy = 0;  // 文字基线微调（设计像素；正=下移）
    Role m_role = Role::Standard;
};

// ────────────────────────────────────────────────────────────
// 自绘输入框：底/边/文字自绘，同时把字号同步给原生 EDIT 子窗口（WM_SETFONT），
// 这样「有焦点（原生窗口显示）」和「无焦点（自绘文本）」两种状态字号一致。
// 属性：同 CSkinButtonUI，另沿用基类的 textpadding / nativebkcolor 等。
// ────────────────────────────────────────────────────────────
class CSkinEditUI : public CEditUI {
public:
    CSkinEditUI()
        : m_px(14), m_bold(false), m_fontApplied(false), m_bUnderline(false),
          m_dropHooked(false), m_dwLineColor(0xFFC9D6F2) {}

    LPCTSTR GetClass() const override { return _T("SkinEdit"); }
    void SetAttribute(LPCTSTR pstrName, LPCTSTR pstrValue) override;
    // 程序化改文本后把光标放到末尾（CEditUI::SetText → Edit_SetText 会回到 0，
    // 导致用户接着输入时字符插到最前面 — 2026-10-21 VM 实测）。
    void SetText(LPCTSTR pstrText) override;
    void SetPlaceholder(LPCTSTR text) { m_ph = text; Invalidate(); }
    void SetPos(RECT rc, bool bNeedInvalidate = true) override;
    void ScaleFont(double s) {
        if (s > 0) {
            m_px = (int)lround(m_px * s);
            if (m_px < 8) m_px = 8;
            m_fontApplied = false;
        }
    }
    bool DoPaint(HDC hDC, const RECT& rcPaint, CControlUI* pStopControl) override;
    void DoEvent(TEventUI& event) override;

private:
    void ApplyNativeFont();
    // 把原生 EDIT 子窗口里的文本同步回控件（失焦后是控件自绘，见 DoPaint）
    void SyncTextFromNative();
    // 原生 EDIT 子窗口只接受文件拖放还不够（默认 WndProc 会吞掉 WM_DROPFILES），
    // 这里给它挂一个子类过程，把 WM_DROPFILES 原样转投给顶层窗口统一处理。
    void EnsureDropTarget();
    static LRESULT CALLBACK DropSubclassProc(HWND hWnd, UINT uMsg, WPARAM wParam,
                                             LPARAM lParam, UINT_PTR uIdSubclass,
                                             DWORD_PTR dwRefData);

    int   m_px;
    bool  m_bold;
    bool  m_fontApplied;
    bool  m_bUnderline;      // 只画最下方一根横线（无外框）
    bool  m_dropHooked;      // 原生 EDIT 已登记为拖放目标并挂好子类
    bool  m_insetEdge = false;
    DWORD m_dwLineColor;     // 下划线颜色
    CDuiString m_ph;         // 空态占位提示
};

// ────────────────────────────────────────────────────────────
// 窗口按钮（— □ ✕）：老界面无系统外框，全部自绘；关闭 hover 红底白字。
// 继承 CButtonUI → 点击通知仍走 Notify 里的 CLICK("MinBtn"/"CloseBtn")。
// ────────────────────────────────────────────────────────────
class CWindowBtnUI : public CButtonUI {
public:
    CWindowBtnUI() : m_glyph(0), m_large(false) {}

    LPCTSTR GetClass() const override { return _T("WinBtn"); }
    void SetAttribute(LPCTSTR pstrName, LPCTSTR pstrValue) override;
    bool DoPaint(HDC hDC, const RECT& rcPaint, CControlUI* pStopControl) override;

private:
    int m_glyph;  // 0=最小化 1=最大化 2=关闭
    bool m_large;
};

// ────────────────────────────────────────────────────────────
// 静态文字：一律走这个类，不走 Duilib 的 <Font>/font=N 体系。
// 原因：Duilib 的粗体是 lfWeight += FW_BOLD 叠在 400 上（UIManager.cpp:2363
// 附近），得到非法权重；而本类直接用自带 HFONT 缓存，字号/颜色/对齐全可控。
// 同时负责画 bkcolor/border（经典 Duilib 的 CLabelUI::DoPaint 不画底色，
// 所以表头条带 #E8EFFB 这类底色必须自己兜）。
// 属性：text / fontsize / color / align(left|center|right) / bold
// ────────────────────────────────────────────────────────────
class CSkinLabelUI : public CControlUI {
public:
    CSkinLabelUI() : m_px(13), m_align(0), m_bold(false), m_color(ui_skin::C_TEXT) {}

    LPCTSTR GetClass() const override { return _T("SkinLabel"); }
    int FontSize() const { return m_px; }
    void Ink(DWORD color) { if (m_color != color) { m_color = color; Invalidate(); } }
    void SetFontPx(int px) { if (px > 0) m_px = px; }
    void ScaleFont(double s) {
        if (s <= 0) return;
        m_px = (int)lround(m_px * s);
        if (m_px < 8) m_px = 8;
    }
    void SetAttribute(LPCTSTR pstrName, LPCTSTR pstrValue) override;
    bool DoPaint(HDC hDC, const RECT& rcPaint, CControlUI* pStopControl) override;

    // 行内高亮：文本中等于 m_hl 的子串用红色+粗体画（确认框「丢失！」/「保留！」）。
    // 高亮串必须已包含在 SetText 的文本里；找不到则整行按普通样式画。
    void SetHighlight(const std::wstring& hl) { m_hl = hl; }

private:
    int   m_px;
    int   m_align;  // 0=左 1=中 2=右
    bool  m_bold;
    DWORD m_color;
    DWORD m_endColor = 0;
    bool m_referencePlate = false;
    std::wstring m_hl;
};

// ── 分区下拉（2026-10-20）：列表为空（新硬盘没有任何分区）时，点击**不再展开
//    空下拉**，而是给主窗口发 WM_SKIN_EMPTY_PARTITION → 直接打开"为新硬盘创建
//    分区"向导（用户规格：不增加额外按钮、不多一步）。收起状态画一行提示，
//    避免看起来像坏控件。 ───────────────────────────────────────────
#define WM_SKIN_EMPTY_PARTITION (WM_APP + 22)
class CWizardComboUI : public CComboUI {
public:
    bool DoPaint(HDC dc, const RECT&, CControlUI*) override;
};

class CPartitionComboUI : public CWizardComboUI {
public:
    void SetEmptyHint(const wchar_t* s) { m_hint = s ? s : L""; }
    void DoEvent(TEventUI& event) override;
    bool DoPaint(HDC hDC, const RECT& rcPaint, CControlUI* pStopControl) override;
    void PaintText(HDC hDC) override;

private:
    std::wstring m_hint;
};

// ── 分段滑块容器：两枚模式 Tab 背后的整段圆角浅蓝灰底 ──────────
class CSegHostUI : public CControlUI {
public:
    LPCTSTR GetClass() const override { return _T("SegHost"); }
    bool DoPaint(HDC hDC, const RECT& rcPaint, CControlUI* pStopControl) override;
};

// ── 回纹装饰带：上下两条通栏，浅底 + 简化回纹 + 1px 朱红呼应线 ──
// 属性 edge="bottom"（红线在带底，顶栏下方）/ "top"（红线在带顶，状态栏上方）
class CBandUI : public CControlUI {
public:
    CBandUI() : m_edge(0), m_bg(ui_skin::C_BAND_BG) {}
    LPCTSTR GetClass() const override { return _T("Band"); }
    void SetAttribute(LPCTSTR pstrName, LPCTSTR pstrValue) override;
    bool DoPaint(HDC hDC, const RECT& rcPaint, CControlUI* pStopControl) override;
private:
    int m_edge;  // 0=bottom 1=top
    DWORD m_bg;
};

// ── 状态栏左侧空心圆点（状态提示前缀）─────────────────────────
class CStatusDotUI : public CControlUI {
public:
    LPCTSTR GetClass() const override { return _T("StatusDot"); }
    bool DoPaint(HDC hDC, const RECT& rcPaint, CControlUI* pStopControl) override;
};

// 2026-12-06：弹窗/对话框 DPI 适配。DialogScale = 当前显示器 DPI/96；
// Duilib 对话框在 InitWindow 末尾调用 ScaleDialogControlTree，把控件坐标和
// 自绘字号统一放大；原生 Win32 对话框用 ScaleNativeDialog 缩放子窗口和字体。
int DpiForWindow(HWND wnd);
double DialogScale(HWND wnd);
double FitDialogScale(HWND owner,double scale,int width,int height);
void ScaleDialogControlTree(CControlUI* root, double scale);
// 缩放原生 Win32 对话框的子窗口坐标/字体；baseFont 为空时取窗口字体。
// 返回新建的字体（调用方负责 DeleteObject）；scale≈1 或失败返回 nullptr。
HFONT ScaleNativeDialog(HWND hwnd, double scale, HFONT baseFont = nullptr);

// 在 CMainForm::CreateControl 里注册以上标签
CControlUI* CreateSkinControl(LPCTSTR pstrClass);
