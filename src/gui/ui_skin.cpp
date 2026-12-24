// Flat wizard controls and DPI-aware drawing helpers.
// 注意：<gdiplus.h> 必须在 StdAfx.h 之前（duilib 的 StdAfx 把 min/max 定义成
// 函数宏，会污染 GDI+ 头）。
#include "common/i18n.h"
#include "common/logger.h"
#include "common/selfarch.h"
#include "common/version.h"
#include <windows.h>
#include <commctrl.h>
#include <gdiplus.h>
#include <math.h>
#include <cmath>
#include <cstring>
#include <stdlib.h>
#include <string.h>
#include <tchar.h>
#include <wchar.h>
#include <wctype.h>  // towupper（快捷键字母绘制）
#include <string>  // std::wstring（SyncTextFromNative 用；标准头须在 StdAfx.h 之前，PIT-012）
#include <memory>

using seedrecover::Tr;
#include "ui_skin.h"
#include "wizard_view.h"
#include "UIVerticalLayout.h"
using main_skin::X;
using main_skin::Y;
using main_skin::AX;
using main_skin::AY;

namespace main_skin {
namespace {
Scale3 g_scale;
}  // namespace

void SetScale(const Scale3& scale) {
    g_scale = scale;
    if (g_scale.x < kMinScale) g_scale.x = kMinScale;
    if (g_scale.y < kMinScale) g_scale.y = kMinScale;
    if (g_scale.font < kMinScale) g_scale.font = kMinScale;
    if (g_scale.x > kMaxScale) g_scale.x = kMaxScale;
    if (g_scale.y > kMaxScale) g_scale.y = kMaxScale;
    if (g_scale.font > kMaxScale) g_scale.font = kMaxScale;
}

Scale3 Scale() { return g_scale; }

int W() { return (int)lround(kWidth * g_scale.x); }
int H() { return (int)lround(kWindowHeight * g_scale.y); }
int CaptionHeight() { return (int)lround(kCaptionHeightDesign * g_scale.y); }
int CornerDiameter() { return (int)lround(kCornerDiameterDesign * g_scale.x); }

int X(int px) {
    return (int)lround((double)px * kWidth / 1024.0 * g_scale.x);
}
int Y(int px) {
    return (int)lround((double)px * kHeight / 576.0 * g_scale.y);
}

namespace {

bool IsScalableSkinAttr(const std::wstring& name) {
    static const wchar_t* kNames[] = {
        L"pos", L"size", L"mininfo", L"caption", L"borderround",
        L"roundcorner", L"bordersize", L"boxsize", L"fontsize",
        L"subfontsize", L"iconsize", L"textoffset", L"textpadding",
        L"inset", L"height", L"width", L"padding"};
    for (const wchar_t* n : kNames)
        if (name == n) return true;
    return false;
}

// mode: 0=x, 1=y, 2=xy alternating, 3=font
bool ScaleNumberList(const std::wstring& value, double sx, double sy, double sf,
                     int mode, std::wstring& out) {
    out.clear();
    size_t pos = 0;
    int index = 0;
    while (pos <= value.size()) {
        const size_t comma = value.find(L',', pos);
        std::wstring token = value.substr(
            pos, comma == std::wstring::npos ? std::wstring::npos : comma - pos);
        size_t b = 0, e = token.size();
        while (b < e && iswspace(token[b])) ++b;
        while (e > b && iswspace(token[e - 1])) --e;
        if (b == e) return false;
        token = token.substr(b, e - b);
        wchar_t* end = nullptr;
        const long n = wcstol(token.c_str(), &end, 10);
        if (!end || *end != L'\0') return false;
        double factor = (mode == 1) ? sy : (mode == 3 ? sf : sx);
        if (mode == 2) factor = (index % 2 == 0) ? sx : sy;
        if (!out.empty()) out += L',';
        out += std::to_wstring((long)lround((double)n * factor));
        ++index;
        if (comma == std::wstring::npos) break;
        pos = comma + 1;
    }
    return !out.empty();
}

std::wstring ScaleSkinTag(const std::wstring& tag, double sx, double sy,
                          double sf) {
    if (tag.rfind(L"<!--", 0) == 0 || tag.rfind(L"<?", 0) == 0)
        return tag;
    const bool fontTag = tag.rfind(L"<Font", 0) == 0;
    std::wstring out;
    out.reserve(tag.size() + 16);
    size_t i = 0;
    while (i < tag.size()) {
        const wchar_t c = tag[i];
        if (iswalpha(c) || c == L'_') {
            const size_t nameStart = i++;
            while (i < tag.size() &&
                   (iswalnum(tag[i]) || tag[i] == L'_' || tag[i] == L'-'))
                ++i;
            const std::wstring name = tag.substr(nameStart, i - nameStart);
            out += name;
            size_t j = i;
            while (j < tag.size() && iswspace(tag[j])) out += tag[j++];
            if (j < tag.size() && tag[j] == L'=') {
                out += tag[j++];
                while (j < tag.size() && iswspace(tag[j])) out += tag[j++];
                if (j < tag.size() && (tag[j] == L'"' || tag[j] == L'\'')) {
                    const wchar_t quote = tag[j];
                    out += quote;
                    ++j;
                    const size_t end = tag.find(quote, j);
                    if (end == std::wstring::npos) {
                        out += tag.substr(j);
                        return out;
                    }
                    const std::wstring value = tag.substr(j, end - j);
                    std::wstring scaled;
                    int mode = -1;
                    if (IsScalableSkinAttr(name)) {
                        if (name == L"fontsize" || name == L"subfontsize" ||
                            name == L"iconsize" || name == L"boxsize" ||
                            name == L"textoffset" || name == L"bordersize")
                            mode = 3;
                        else if (name == L"height")
                            mode = 1;
                        else if (name == L"width")
                            mode = 0;
                        else if (name == L"size")
                            mode = fontTag ? 3 : 2;
                        else
                            mode = 2;
                    }
                    if (mode >= 0 &&
                        ScaleNumberList(value, sx, sy, sf, mode, scaled))
                        out += scaled;
                    else
                        out += value;
                    out += quote;
                    i = end + 1;
                    continue;
                }
            }
            i = j;
            continue;
        }
        out += c;
        ++i;
    }
    return out;
}

}  // namespace

std::wstring ScaleSkinXml(const std::wstring& xml, double sx, double sy,
                          double sf) {
    if (sx == 1.0 && sy == 1.0 && sf == 1.0) return xml;
    std::wstring out;
    out.reserve(xml.size() + 64);
    size_t i = 0;
    while (i < xml.size()) {
        if (xml[i] != L'<') {
            out += xml[i++];
            continue;
        }
        if (xml.compare(i, 4, L"<!--") == 0) {
            const size_t end = xml.find(L"-->", i + 4);
            if (end == std::wstring::npos) {
                out += xml.substr(i);
                break;
            }
            out += xml.substr(i, end + 3 - i);
            i = end + 3;
            continue;
        }
        // 找标签结尾时必须跳过引号内的 '>'（如 text="文件>系统"、
        // "更多功能M>>"），否则后续 fontsize/textoffset 等属性不会被缩放。
        size_t end = i + 1;
        wchar_t quote = 0;
        for (; end < xml.size(); ++end) {
            const wchar_t c = xml[end];
            if (quote) {
                if (c == quote) quote = 0;
            } else if (c == L'"' || c == L'\'') {
                quote = c;
            } else if (c == L'>') {
                break;
            }
        }
        if (end >= xml.size()) {
            out += xml.substr(i);
            break;
        }
        out += ScaleSkinTag(xml.substr(i, end - i + 1), sx, sy, sf);
        i = end + 1;
    }
    return out;
}
}  // namespace main_skin

namespace {

// Combo / TextItem 内文字的左缩进（px）：越小，左侧标签与下拉框越贴合。
// 必须运行时取值：X() 会随 DPI 缩放，不能做成静态 constexpr。

int ItemFont() { return int(lround(23 * main_skin::Scale().font)); }

// ───────────────────────── 字体缓存 ─────────────────────────

struct FontKey {
    int  px;
    bool bold;
    bool operator<(const FontKey& o) const {
        if (px != o.px) return px < o.px;
        return bold < o.bold;
    }
};

std::map<FontKey, HFONT>& FontCache() {
    static std::map<FontKey, HFONT> s;
    return s;
}

// 老程序用「微软雅黑」；Win8+ 有 UI 变体，退回普通雅黑（PE 里可能都没有，
// 那就交给 GDI 字体链接）。字体名只探一次。
const wchar_t* FaceName() {
    static const wchar_t* s_face = nullptr;
    if (s_face) return s_face;
    HDC hdc = ::GetDC(nullptr);
    HFONT f = ::CreateFontW(-14, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET,
                            OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                            DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");
    HGDIOBJ old = ::SelectObject(hdc, f);
    wchar_t got[LF_FACESIZE] = {0};
    ::GetTextFaceW(hdc, LF_FACESIZE, got);
    s_face = (_wcsicmp(got, L"Microsoft YaHei UI") == 0) ? L"Microsoft YaHei UI"
                                                         : L"Microsoft YaHei";
    ::SelectObject(hdc, old);
    ::DeleteObject(f);
    ::ReleaseDC(nullptr, hdc);
    return s_face;
}

HFONT GetFont(int px, bool bold) {
    FontKey k{px, bold};
    auto it = FontCache().find(k);
    if (it != FontCache().end()) return it->second;
    // ClearType：实测灰度抗锯齿（ANTIALIASED_QUALITY）的墨迹覆盖率明显偏低
    // （表头 460px vs 老界面 558px、分区行 215px vs 452px），观感「发虚、不清晰」。
    // 老界面虽是无边框透明窗口（WPF 灰度渲染），但笔画更实，用 ClearType 更接近。
    HFONT f = ::CreateFontW(-px, 0, 0, 0, bold ? FW_BOLD : FW_NORMAL, 0, 0, 0,
                            DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
                            CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, FaceName());
    FontCache()[k] = f;
    return f;
}

std::map<FontKey, HFONT>& SerifCache() {
    static std::map<FontKey, HFONT> s;
    return s;
}

// 标题专用宋体衬线：定稿「芥子还原」是宋/楷笔意，雅黑黑体偏现代。
HFONT GetSerifFont(int px, bool bold) {
    FontKey k{px, bold};
    auto it = SerifCache().find(k);
    if (it != SerifCache().end()) return it->second;
    HFONT f = ::CreateFontW(-px, 0, 0, 0, bold ? FW_BOLD : FW_NORMAL, 0, 0, 0,
                            DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
                            CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"SimSun");
    SerifCache()[k] = f;
    return f;
}

Gdiplus::RectF RcF(const RECT& rc) {
    return Gdiplus::RectF((Gdiplus::REAL)rc.left, (Gdiplus::REAL)rc.top,
                          (Gdiplus::REAL)(rc.right - rc.left),
                          (Gdiplus::REAL)(rc.bottom - rc.top));
}

void AddRound(Gdiplus::GraphicsPath& path, const Gdiplus::RectF& r, float rad) {
    float d = rad * 2.0f;
    if (d > r.Width) d = r.Width;
    if (d > r.Height) d = r.Height;
    if (d <= 0.0f) {
        path.AddRectangle(r);
        return;
    }
    path.StartFigure();
    path.AddArc(r.X, r.Y, d, d, 180.0f, 90.0f);
    path.AddArc(r.X + r.Width - d, r.Y, d, d, 270.0f, 90.0f);
    path.AddArc(r.X + r.Width - d, r.Y + r.Height - d, d, d, 0.0f, 90.0f);
    path.AddArc(r.X, r.Y + r.Height - d, d, d, 90.0f, 90.0f);
    path.CloseFigure();
}

}  // namespace

namespace ui_skin {

// 版本显示名：只从 version.h 派生，避免界面里再抄一份版本号。
// 0.9.97（内部 0.9.97.0）→ 界面显示「0.9.97」；第三位是发布号，每版 +1。
CDuiString VersionDisplay() {
    return CDuiString(SEEDRECOVER_DISPLAY_W);
}

void EnsureGdiplus() {
    static ULONG_PTR s_token = 0;
    if (s_token == 0) {
        Gdiplus::GdiplusStartupInput in;
        Gdiplus::GdiplusStartup(&s_token, &in, nullptr);
    }
}

COLORREF ToRef(DWORD argb) {
    return RGB((argb >> 16) & 0xFF, (argb >> 8) & 0xFF, argb & 0xFF);
}

int BaselineOf(int centerY, int px) {
    // 实测：雅黑 CJK 字形墨迹 ≈ [基线-0.86px, 基线+0.13px]，视觉中心 = 基线-0.43px
    return centerY + (int)(px * 0.43f + 0.5f);
}

int TextW(HDC hdc, const wchar_t* s, int px, bool bold) {
    if (!s || !*s) return 0;
    HGDIOBJ old = ::SelectObject(hdc, GetFont(px, bold));
    SIZE sz = {0, 0};
    ::GetTextExtentPoint32W(hdc, s, (int)wcslen(s), &sz);
    ::SelectObject(hdc, old);
    return sz.cx;
}

void TextAt(HDC hdc, const wchar_t* s, int x, int baselineY, int px, DWORD argb, bool bold) {
    if (!s || !*s) return;
    HGDIOBJ old = ::SelectObject(hdc, GetFont(px, bold));
    ::SetBkMode(hdc, TRANSPARENT);
    ::SetTextColor(hdc, ToRef(argb));
    ::SetTextAlign(hdc, TA_LEFT | TA_BASELINE);
    ::ExtTextOutW(hdc, x, baselineY, 0, nullptr, s, (UINT)wcslen(s), nullptr);
    ::SelectObject(hdc, old);
}

int TextWSerif(HDC hdc, const wchar_t* s, int px, bool bold) {
    if (!s || !*s) return 0;
    HGDIOBJ old = ::SelectObject(hdc, GetSerifFont(px, bold));
    SIZE sz = {0, 0};
    ::GetTextExtentPoint32W(hdc, s, (int)wcslen(s), &sz);
    ::SelectObject(hdc, old);
    return sz.cx;
}

void TextAtSerif(HDC hdc, const wchar_t* s, int x, int baselineY, int px, DWORD argb, bool bold) {
    if (!s || !*s) return;
    HGDIOBJ old = ::SelectObject(hdc, GetSerifFont(px, bold));
    ::SetBkMode(hdc, TRANSPARENT);
    ::SetTextColor(hdc, ToRef(argb));
    ::SetTextAlign(hdc, TA_LEFT | TA_BASELINE);
    ::ExtTextOutW(hdc, x, baselineY, 0, nullptr, s, (UINT)wcslen(s), nullptr);
    ::SelectObject(hdc, old);
}

void TextIn(HDC hdc, const wchar_t* s, const RECT& rc, int px, DWORD argb, int halign, bool bold) {
    if (!s || !*s) return;
    int w = TextW(hdc, s, px, bold);
    int x = rc.left;
    if (halign == 1) x = rc.left + (rc.right - rc.left - w) / 2;
    else if (halign == 2) x = rc.right - w;
    int cy = (rc.top + rc.bottom) / 2;
    TextAt(hdc, s, x, BaselineOf(cy, px), px, argb, bold);
}

HFONT GetFontHandle(int px, bool bold) {
    return GetFont(px, bold);
}

DWORD ParseColor(LPCTSTR s) {
    if (!s) return 0;
    while (*s == L'#' || *s == L' ' || *s == L'\t') ++s;
    if (s[0] == L'0' && (s[1] == L'x' || s[1] == L'X')) s += 2;
    DWORD v = (DWORD)wcstoul(s, nullptr, 16);
    if (v <= 0x00FFFFFF) v |= 0xFF000000;  // 无 alpha 段视为不透明
    return v;
}

void FillRound(HDC hdc, const RECT& rc, int radius, DWORD argb) {
    FillRound2(hdc, rc.left, rc.top, rc.right, rc.bottom, radius, argb);
}

void FillRound2(HDC hdc, int l, int t, int r, int b, int radius, DWORD argb) {
    if (r <= l || b <= t) return;
    EnsureGdiplus();
    Gdiplus::Graphics g(hdc);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    Gdiplus::GraphicsPath path;
    RECT rc = {l, t, r, b};
    AddRound(path, RcF(rc), (float)radius);
    Gdiplus::SolidBrush brush{Gdiplus::Color(argb)};
    g.FillPath(&brush, &path);
}

void StrokeRound(HDC hdc, const RECT& rc, int radius, float width, DWORD argb) {
    if (rc.right <= rc.left || rc.bottom <= rc.top) return;
    if (width <= 1.5f) {
        // 1px 描边必须走 GDI：GDI+ 的抗锯齿会把 1px 线摊成 2px 半透明
        // （实测：#C9D6F2 的边框被渲染成 #E4EAF8，正是 50% 混白的结果），
        // 而老界面（WPF）直线段是纯色。做法与 Duilib CRenderEngine::DrawRoundRect
        // 一致（UIRender.cpp:1270）：PS_INSIDEFRAME + HOLLOW_BRUSH，线全部压在 rc 内。
        HPEN pen = ::CreatePen(PS_SOLID | PS_INSIDEFRAME, 1, ToRef(argb));
        HGDIOBJ oldPen = ::SelectObject(hdc, pen);
        HGDIOBJ oldBrush = ::SelectObject(hdc, ::GetStockObject(HOLLOW_BRUSH));
        const int d = radius > 0 ? radius * 2 : 0;  // RoundRect 收「椭圆宽高」= 直径
        ::RoundRect(hdc, rc.left, rc.top, rc.right, rc.bottom, d, d);
        ::SelectObject(hdc, oldBrush);
        ::SelectObject(hdc, oldPen);
        ::DeleteObject(pen);
        return;
    }
    EnsureGdiplus();
    Gdiplus::Graphics g(hdc);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    // 0.5px 内缩，让 1px 描边压在矩形边线上（与 WPF 1px Border 观感一致）
    Gdiplus::RectF r = RcF(rc);
    r.X += width / 2.0f;
    r.Y += width / 2.0f;
    r.Width -= width;
    r.Height -= width;
    Gdiplus::GraphicsPath path;
    AddRound(path, r, (float)radius);
    Gdiplus::Pen pen{Gdiplus::Color(argb), width};
    g.DrawPath(&pen, &path);
}

void FillEll(HDC hdc, const RECT& rc, DWORD argb) {
    if (rc.right <= rc.left || rc.bottom <= rc.top) return;
    EnsureGdiplus();
    Gdiplus::Graphics g(hdc);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    Gdiplus::SolidBrush brush{Gdiplus::Color(argb)};
    g.FillEllipse(&brush, RcF(rc));
}

void Line(HDC hdc, int x1, int y1, int x2, int y2, float width, DWORD argb) {
    EnsureGdiplus();
    Gdiplus::Graphics g(hdc);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    Gdiplus::Pen pen{Gdiplus::Color(argb), width};
    g.DrawLine(&pen, x1, y1, x2, y2);
}

void Poly(HDC hdc, const POINT* pts, int n, float width, DWORD argb, bool close) {
    if (!pts || n < 2) return;
    EnsureGdiplus();
    Gdiplus::Graphics g(hdc);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    Gdiplus::Pen pen{Gdiplus::Color(argb), width};
    pen.SetLineJoin(Gdiplus::LineJoinRound);
    if (close) {
        g.DrawPolygon(&pen, reinterpret_cast<const Gdiplus::Point*>(pts), n);
    } else {
        g.DrawLines(&pen, reinterpret_cast<const Gdiplus::Point*>(pts), n);
    }
}

void SolidRect(HDC hdc, const RECT& rc, DWORD argb) {
    if (rc.right <= rc.left || rc.bottom <= rc.top) return;
    HBRUSH br = ::CreateSolidBrush(ToRef(argb));
    ::FillRect(hdc, &rc, br);
    ::DeleteObject(br);
}

}  // namespace ui_skin

using namespace ui_skin;

// Main-window surfaces. Dither is fixed in client coordinates: repainting a
// strip never invents a new pattern, and no image or font needs to be shipped.
static void PaintSurface(HDC dc, const RECT& rc, int radius, DWORD top, DWORD bottom,
                         bool paper = false,
                         Gdiplus::LinearGradientMode axis = Gdiplus::LinearGradientModeVertical) {
    if (rc.right <= rc.left || rc.bottom <= rc.top) return;
    EnsureGdiplus();
    Gdiplus::Graphics g(dc);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    Gdiplus::GraphicsPath shape;
    AddRound(shape, RcF(rc), static_cast<float>(radius));
    Gdiplus::LinearGradientBrush fill(RcF(rc), Gdiplus::Color(top), Gdiplus::Color(bottom), axis);
    g.FillPath(&fill, &shape);
    if (paper) {
        constexpr int tileSize = 64;
        static Gdiplus::Bitmap tile(tileSize, tileSize, PixelFormat32bppARGB);
        static const bool ready = [] {
            if (tile.GetLastStatus() != Gdiplus::Ok) return false;
            DWORD seed = 0xe501bc71u;
            for (int y = 0; y < tileSize; ++y) {
                for (int x = 0; x < tileSize; ++x) {
                    seed = 1664525u * seed + 1013904223u;
                    const BYTE light = (seed & 0x80000000u) ? 255 : 58;
                    tile.SetPixel(x, y, Gdiplus::Color((seed >> 26) % 6, light, light, light));
                }
            }
            return true;
        }();
        if (ready) {
            Gdiplus::TextureBrush grain(&tile, Gdiplus::WrapModeTile);
            g.FillPath(&grain, &shape);
        }
    }
}

static void SoftShadow(HDC dc, const RECT& rc, int radius, int spread, int down,
                       int strength) {
    EnsureGdiplus();
    Gdiplus::Graphics g(dc);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    for (int n = spread; n >= 0; --n) {
        const RECT r = {rc.left - n, rc.top + down - n, rc.right + n, rc.bottom + down + n};
        Gdiplus::GraphicsPath shape;
        AddRound(shape, RcF(r), static_cast<float>(radius + n));
        const BYTE alpha = static_cast<BYTE>(1 + strength * (spread - n) / spread);
        Gdiplus::SolidBrush ink{Gdiplus::Color(alpha, 46, 70, 84)};
        g.FillPath(&ink, &shape);
    }
}

// 内阴影：只沿圆角容器的上沿向下渐隐，用来表现“向内凹陷”的托盘。
// 与 SoftShadow 的区别是裁剪在容器内部，不会在外部留下投影。
static void InnerTopShade(HDC dc, const RECT& rc, int radius, int depth,
                          int strength) {
    if (depth <= 0 || rc.right <= rc.left || rc.bottom <= rc.top) return;
    EnsureGdiplus();
    Gdiplus::Graphics g(dc);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    Gdiplus::GraphicsPath clip;
    AddRound(clip, RcF(rc), static_cast<float>(radius));
    g.SetClip(&clip);
    RECT band = {rc.left, rc.top, rc.right, rc.top + depth};
    Gdiplus::LinearGradientBrush shade(
        RcF(band), Gdiplus::Color((BYTE)strength, 0x24, 0x3B, 0x49),
        Gdiplus::Color((BYTE)0, 0x24, 0x3B, 0x49),
        Gdiplus::LinearGradientModeVertical);
    g.FillRectangle(&shade, RcF(band));
}

// Exact decorative plates from the approved 1500×844 design. The extra rows
// hold the alternate mode header and the Chinese brand artwork, not UI state.
// Missing or wrong-size skin images leave the original vector fallback alive.
static Gdiplus::Bitmap* ReferenceArt() {
    static const auto atlas = []() -> std::unique_ptr<Gdiplus::Bitmap> {
        EnsureGdiplus();
        auto image = std::make_unique<Gdiplus::Bitmap>(
            (seedrecover::AppDir() + L"\\skin\\main-chrome.png").c_str());
        if (image->GetLastStatus() != Gdiplus::Ok || image->GetWidth() != main_skin::kWidth ||
            image->GetHeight() != main_skin::kAtlasHeight) return nullptr;
        return image;
    }();
    return atlas.get();
}

// Calligraphic brand plate, background keyed out so it sits cleanly on the
// vector top bar. Generated by tools/ui/main_chrome.py.
static Gdiplus::Bitmap* TitleArt() {
    static const auto logo = []() -> std::unique_ptr<Gdiplus::Bitmap> {
        EnsureGdiplus();
        auto image = std::make_unique<Gdiplus::Bitmap>(
            (seedrecover::AppDir() + L"\\skin\\title-logo.png").c_str());
        if (image->GetLastStatus() != Gdiplus::Ok) return nullptr;
        return image;
    }();
    return logo.get();
}

static void DrawReference(HDC dc, Gdiplus::Bitmap& atlas, int x, int y,
                          int sx, int sy, int srcW, int srcH,
                          int dstW, int dstH) {
    Gdiplus::Graphics g(dc);
    // 200% 时 1:1 取图；100%/缩放档下必须重采样，否则图集会出现锯齿。
    const main_skin::Scale3 s = main_skin::Scale();
    g.SetInterpolationMode(s.x == 1.0 && s.y == 1.0
                               ? Gdiplus::InterpolationModeNearestNeighbor
                               : Gdiplus::InterpolationModeHighQualityBilinear);
    g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
    g.DrawImage(&atlas, Gdiplus::Rect(x, y, dstW, dstH), sx, sy, srcW, srcH,
                Gdiplus::UnitPixel);
}

class CReferenceFrameUI : public CVerticalLayoutUI {
public:
    // The live surface is drawn by the vector fallback below. The former
    // monolithic screenshot atlas baked every plate and label into one
    // bitmap; narrowing the window then left grey capsule/edge residue.
    void PaintBkColor(HDC dc) override { CVerticalLayoutUI::PaintBkColor(dc); }

    bool DoPaint(HDC dc, const RECT& rc, CControlUI* stop) override {
        const bool painted = CVerticalLayoutUI::DoPaint(dc, rc, stop);
        if (!IsVisible()) return painted;
        StrokeRound(dc, m_rcItem, main_skin::CornerDiameter()/2, 1.f, 0xFF9BAABC);
        return painted;
    }
};

class CReferenceFallbackUI : public CVerticalLayoutUI {
public:
    bool DoPaint(HDC dc, const RECT& rc, CControlUI* stop) override {
        return CVerticalLayoutUI::DoPaint(dc, rc, stop);
    }
};

// ═════════════════════════ CTabOptionUI ═════════════════════════

// ═════════════════════════ CTopBarUI ═════════════════════════

void CTopBarUI::SetAttribute(LPCTSTR pstrName, LPCTSTR pstrValue) {
    if (_tcscmp(pstrName, _T("left")) == 0) {
        m_left = ParseColor(pstrValue);
        return;
    }
    if (_tcscmp(pstrName, _T("right")) == 0) {
        m_right = ParseColor(pstrValue);
        return;
    }
    CControlUI::SetAttribute(pstrName, pstrValue);
}

bool CTopBarUI::DoPaint(HDC hDC, const RECT& rcPaint, CControlUI* pStopControl) {
    (void)rcPaint;
    (void)pStopControl;
    if (!IsVisible()) return true;
    PaintSurface(hDC, m_rcItem, 0, m_left, m_right, true,
                 Gdiplus::LinearGradientModeHorizontal);
    return true;
}

// ── 顶栏/底栏位图（用户 2026-12-01 提供）────────────────────────
// 100% 用 876×70 原尺寸图，避免缩小发虚；>100% 用 1500×110 原图按控件拉伸。
static Gdiplus::Bitmap* LoadSkinBitmap(const wchar_t* name) {
    ui_skin::EnsureGdiplus();
    auto* image = new Gdiplus::Bitmap(
        (seedrecover::AppDir() + L"\\skin\\" + name).c_str());
    if (image->GetLastStatus() != Gdiplus::Ok) {
        delete image;
        return nullptr;
    }
    return image;
}

static Gdiplus::Bitmap* TopArtBitmap() {
    static Gdiplus::Bitmap* wide = LoadSkinBitmap(L"top-200.png");
    static Gdiplus::Bitmap* small = LoadSkinBitmap(L"top-100.png");
    return main_skin::Scale().font < 0.70 ? (small ? small : wide)
                                          : (wide ? wide : small);
}

// 2026-12-09 用户修正：顶图的书法/朱印已按 100%/200% 最终高度单独重绘。
// fixed 资产是**已展开到装饰条顶部（128 设计）**的整条顶图，必须 1:1 使用，
// 不能再纵向拉伸；旧 top-100/top-200 只作缺图兜底。
static Gdiplus::Bitmap* TopFixedBitmap() {
    static Gdiplus::Bitmap* wide = LoadSkinBitmap(L"top-fixed-200.png");
    static Gdiplus::Bitmap* small = LoadSkinBitmap(L"top-fixed-100.png");
    return main_skin::Scale().font < 0.70 ? (small ? small : wide)
                                          : (wide ? wide : small);
}

static Gdiplus::Bitmap* BottomArtBitmap() {
    static Gdiplus::Bitmap* image = LoadSkinBitmap(L"bottom-band.png");
    return image;
}

static Gdiplus::Bitmap* TopBandBitmap() {
    static Gdiplus::Bitmap* image = LoadSkinBitmap(L"top-band.png");
    return image;
}

static void DrawBitmapStretch(HDC hDC, const RECT& rc, Gdiplus::Bitmap* image) {
    if (!image) return;
    Gdiplus::Graphics g(hDC);
    g.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);
    g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
    g.DrawImage(image,
                Gdiplus::Rect(rc.left, rc.top, rc.right - rc.left,
                              rc.bottom - rc.top),
                0, 0, static_cast<INT>(image->GetWidth()),
                static_cast<INT>(image->GetHeight()), Gdiplus::UnitPixel);
}

bool CTopArtUI::DoPaint(HDC hDC, const RECT& rcPaint, CControlUI* pStopControl) {
    (void)rcPaint;
    (void)pStopControl;
    if (!IsVisible()) return true;
    if (auto* fixed = TopFixedBitmap()) {
        // 用户已把书法/朱印按最终比例画进 fixed 顶图：按 1:1 画到装饰条顶部，
        // 不再裁源图行数或纵向拉伸，避免内容元素变形。
        const RECT& rc = m_rcItem;
        const main_skin::Scale3 s = main_skin::Scale();
        const int bandTop = (int)lround(128.0 * s.y);
        const int destH = bandTop - rc.top;
        if (destH > 0 && bandTop <= rc.bottom) {
            Gdiplus::Graphics g(hDC);
            g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
            g.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBilinear);
            g.DrawImage(fixed,
                        Gdiplus::Rect(rc.left, rc.top, rc.right - rc.left, destH),
                        0, 0, fixed->GetWidth(), fixed->GetHeight(),
                        Gdiplus::UnitPixel);
            if (bandTop < rc.bottom) {
                g.SetInterpolationMode(Gdiplus::InterpolationModeNearestNeighbor);
                g.DrawImage(fixed,
                            Gdiplus::Rect(rc.left, bandTop, rc.right - rc.left,
                                          rc.bottom - bandTop),
                            0, fixed->GetHeight() - 1, fixed->GetWidth(), 1,
                            Gdiplus::UnitPixel);
            }
            return true;
        }
    }
    if (auto* image = TopArtBitmap()) {
        // 2026-12-09 用户定稿（第二次）：顶图必须只有一个顶。
        // top-100/top-200 底部自带半截回纹，回纹由 TopBand（y=128..158）
        // 单独绘制。这里把回纹以上的渐变从窗口最顶部直接拉伸到装饰条顶部，
        // 不再把整张顶图下移后另补一段渐变，否则接缝处会出现第二个顶端。
        const int sw = static_cast<int>(image->GetWidth());
        const int sh = static_cast<int>(image->GetHeight());
        const int artH = (sh * 791) / 1000;  // 回纹起点：87/110 ≈ 55/70
        const RECT& rc = m_rcItem;
        const main_skin::Scale3 s = main_skin::Scale();
        const int bandTop = (int)lround(128.0 * s.y);
        const int destH = bandTop - rc.top;
        if (artH > 0 && artH < sh && destH > 0 && bandTop <= rc.bottom) {
            Gdiplus::Graphics g(hDC);
            // 顶边像素必须与源图第一行对齐；Half 偏移会在最上方产生
            // 一圈发白的插值光晕，看起来仍像多出一个浅色顶。
            g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeNone);
            // 第一行单独用源图第 0 行原样画，避免双线性在最上方混出
            // 浅色光晕；其余渐变仍用双线性拉伸。
            g.SetInterpolationMode(Gdiplus::InterpolationModeNearestNeighbor);
            g.DrawImage(image,
                        Gdiplus::Rect(rc.left, rc.top, rc.right - rc.left, 1),
                        0, 0, sw, 1, Gdiplus::UnitPixel);
            g.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBilinear);
            g.DrawImage(image,
                        Gdiplus::Rect(rc.left, rc.top + 1, rc.right - rc.left,
                                      destH - 1),
                        0, 1, sw, artH - 1, Gdiplus::UnitPixel);
            // 装饰条以下到 TopArt 底边仍用渐变末行垫底；TopBand 会盖住
            // 这一小段，保留它是为了缺图/半透明时不会露出白底。
            if (bandTop < rc.bottom) {
                g.SetInterpolationMode(Gdiplus::InterpolationModeNearestNeighbor);
                g.DrawImage(image,
                            Gdiplus::Rect(rc.left, bandTop, rc.right - rc.left,
                                          rc.bottom - bandTop),
                            0, artH - 1, sw, 1, Gdiplus::UnitPixel);
            }
            return true;
        }
        DrawBitmapStretch(hDC, m_rcItem, image);
        return true;
    }
    // 图缺失时保留旧渐变兜底，不影响交互。
    CRenderEngine::DrawGradient(hDC, m_rcItem, 0xFFC0DFEA, 0xFFB0D2E4, true,
                                16);
    return true;
}

bool CBottomArtUI::DoPaint(HDC hDC, const RECT& rcPaint, CControlUI* pStopControl) {
    (void)rcPaint;
    (void)pStopControl;
    if (!IsVisible()) return true;
    if (auto* image = BottomArtBitmap()) {
        DrawBitmapStretch(hDC, m_rcItem, image);
        return true;
    }
    ui_skin::SolidRect(hDC, m_rcItem, 0xFFE7EEF1);
    return true;
}

bool CTopBandUI::DoPaint(HDC hDC, const RECT& rcPaint, CControlUI* pStopControl) {
    (void)rcPaint;
    (void)pStopControl;
    if (!IsVisible()) return true;
    if (auto* image = TopBandBitmap()) {
        DrawBitmapStretch(hDC, m_rcItem, image);
        return true;
    }
    // Missing asset: leave the old top-art strip visible underneath.
    return true;
}

// ═════════════════════════ CTabOptionUI ═════════════════════════

void CTabOptionUI::SetAttribute(LPCTSTR pstrName, LPCTSTR pstrValue) {
    if (_tcscmp(pstrName, _T("icon")) == 0) {
        m_icon = (_tcscmp(pstrValue, _T("backup")) == 0) ? 2 : 1;
        return;
    }
    if (_tcscmp(pstrName, _T("bold")) == 0) {
        m_bold = (_tcscmp(pstrValue, _T("true")) == 0 || _tcscmp(pstrValue, _T("1")) == 0);
        return;
    }
    if (_tcscmp(pstrName, _T("fontsize")) == 0) {
        m_px = _ttoi(pstrValue);
        return;
    }
    if (_tcscmp(pstrName, _T("iconsize")) == 0) {
        m_iconSize = _ttoi(pstrValue);
        return;
    }
    if (_tcscmp(pstrName, _T("textoffset")) == 0) {
        m_textOffset = _ttoi(pstrValue);
        return;
    }
    COptionUI::SetAttribute(pstrName, pstrValue);
}

// 16x16 矢量图标：1=还原（顺时针圆箭头）2=备份（盒子+盖线）
void CTabOptionUI::DrawIcon(HDC hDC, int x, int y, int size, DWORD argb) {
    const float w = 2.0f;
    if (m_icon == 2) {
        RECT box = {x, y + Y(3), x + size, y + size};
        StrokeRound(hDC, box, X(2), w, argb);
        Line(hDC, x + 1, y + Y(7), x + size - 1, y + Y(7), w, argb);
    } else {
        int cx = x + size / 2;
        int cy = y + size / 2 + 1;
        int r = size / 2 - 1;
        RECT arc = {cx - r, cy - r, cx + r, cy + r};
        EnsureGdiplus();
        {
            Gdiplus::Graphics g(hDC);
            g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
            Gdiplus::Pen pen{Gdiplus::Color(argb), w};
            g.DrawArc(&pen, RcF(arc), 45.0f, 275.0f);
            // 箭头（圆弧终点 320° 处的切向三角）
            double a = 320.0 * 3.14159265358979 / 180.0;
            int px = cx + (int)(r * cos(a));
            int py = cy + (int)(r * sin(a));
            Gdiplus::Point tri[3] = {Gdiplus::Point(px + X(3), py + Y(2)),
                                     Gdiplus::Point(px - 1, py + Y(3)),
                                     Gdiplus::Point(px + 1, py - Y(2))};
            Gdiplus::SolidBrush br{Gdiplus::Color(argb)};
            g.FillPolygon(&br, tri, 3);
        }
    }
}

bool CTabOptionUI::DoPaint(HDC hDC, const RECT& rcPaint, CControlUI* pStopControl) {
    (void)rcPaint;
    (void)pStopControl;
    if (!IsVisible()) return true;
    const RECT rc = m_rcItem;
    const bool sel = IsSelected();
    const DWORD col = sel ? 0xFF21596E : C_TAB_OFF;
    const int cy = (rc.top + rc.bottom) / 2;

    // 定稿分段滑块：整段灰色椭圆底由 SegHost 在下面画；选中项再盖白色
    // 圆角贴片 + 轻投影。未选中项本身不画底色（2026-12-02 用户更正：
    // 灰色椭圆要同时包住两枚 Tab，而不是每枚各一个）。
    if (sel) {
        // 2026-12-06 用户更正：立体效果属于两枚 Tab 背后的分段底，不属于
        // 前面的「文件>系统 / 系统>文件」本身。Tab 选中贴片保持 1.0.1.48
        // 的原尺寸/原文字位置，只保留原来的轻投影，不再额外加描边/高光。
        RECT pill = {rc.left, rc.top + 1, rc.right, rc.bottom - 1};
        SoftShadow(hDC, pill, X(18), X(4), Y(2), 6);
        PaintSurface(hDC, pill, X(18), C_TAB_SEL, 0xFFF7F9FA);
    }
    // 2026-12-10 用户定稿（参考 界面设计\备份和恢复居中.png）：
    // 图标 + 文字作为一个整体在页签内居中；文字加粗，字间距 +4 设计像素。
    const wchar_t* text = GetText();
    const int len = text ? (int)wcslen(text) : 0;
    const int spacing = X(4);
    const int textW = TextW(hDC, text, m_px, m_bold) +
                      (len > 1 ? (len - 1) * spacing : 0);
    int gap = m_textOffset - X(14) - m_iconSize;
    if (gap < X(8)) gap = X(8);
    const int totalW = m_iconSize + gap + textW;
    int x = rc.left + ((rc.right - rc.left) - totalW) / 2;
    if (x < rc.left + X(4)) x = rc.left + X(4);
    DrawIcon(hDC, x, cy - m_iconSize / 2, m_iconSize, col);
    const int oldExtra = ::SetTextCharacterExtra(hDC, spacing);
    TextAt(hDC, text, x + m_iconSize + gap, BaselineOf(cy, m_px),
           m_px, col, m_bold);
    ::SetTextCharacterExtra(hDC, oldExtra);
    return true;
}

// ═════════════════════════ 加速键词内画线（共用）═════════════════════════
// 2026-10-11 二轮规格（GlyphCheck / SkinButton / TextItem 收起态三处共用）：
// 规则 = 标签里存在快捷键字母（不分大小写）→ 线画在**词内首次出现**处、
// 不追加尾随字母（「ESP」+P → E S P̲；「Clear」+C → C̲lear；「CPU 50%」+C → C̲PU 50%）；
// 一个都没有 → 维持「文字 + 0px（紧贴） + 尾随字母」（中文标签都走这条，如「不限速 C」「类型 T」）。

// 返回词内首次命中位置（let 须已 towupper），未命中返回 nullptr。
void CGlyphCheckBoxUI::SetAttribute(LPCTSTR pstrName, LPCTSTR pstrValue) {
    if (_tcscmp(pstrName, _T("fontsize")) == 0) {
        m_px = _ttoi(pstrValue);
        return;
    }
    if (_tcscmp(pstrName, _T("boxsize")) == 0) {
        m_boxSize = _ttoi(pstrValue);
        if (m_boxSize < 14 || m_boxSize > X(24)) m_boxSize = 14;
        return;
    }
    COptionUI::SetAttribute(pstrName, pstrValue);
}

bool CGlyphCheckBoxUI::DoPaint(HDC hDC, const RECT& rcPaint, CControlUI* pStopControl) {
    (void)rcPaint;
    (void)pStopControl;
    if (!IsVisible()) return true;
    const RECT rc = m_rcItem;
    const int cy = (rc.top + rc.bottom) / 2;

    // 实测：14x14 方框（y307..320），1px #787878 边框，勾为深色
    // （WPF 默认 CheckBox 观感：白底灰框黑勾，不是蓝底白勾）
    const int b = m_boxSize;
    RECT box{rc.left+2,cy-b/2,rc.left+2+b,cy-b/2+b};
    const DWORD ink = !IsEnabled() ? 0xFF9AA7B4 : IsSelected() || IsFocused() ||
        (m_uButtonState & UISTATE_HOT) ? 0xFF075EB5 : 0xFF68788B;
    FillRound(hDC,box,b/5,IsSelected() ? ink : 0xFFFFFFFF);
    StrokeRound(hDC,box,b/5,1.15f,ink);
    if (IsSelected()) {
        POINT chk[3]={{box.left+b/5,cy},{box.left+b*2/5,cy+b/5},{box.right-b/6,cy-b/4}};
        Poly(hDC,chk,3,(std::max)(1.5f,b/9.0f),0xFFFFFFFF);
    }
    if (IsFocused()) {
        RECT focus=box;
        ::InflateRect(&focus,2,2);
        StrokeRound(hDC,focus,b/5+1,1.f,0xFF075EB5);
    }
    const int tx = box.right + (std::max)(6,b/2);
    const DWORD txColor = IsEnabled() ? C_TEXT : C_DIS_TEXT;
    const std::wstring text(GetText().GetData());
    const wchar_t* txt = text.c_str();
    // 行内高亮（2026-11-14）：与 CSkinLabelUI 同规则，把文本拆成前段/高亮段/
    // 后段逐段画；高亮段用警示红、**不加粗**（用户第 7 条）。没命中子串就按原
    // 来的单色绘制。
    const size_t hlPos =
        !m_hl.empty() ? text.find(m_hl) : std::wstring::npos;
    const bool hasHl = hlPos != std::wstring::npos;
    const std::wstring segA = hasHl ? text.substr(0, hlPos) : text;
    const std::wstring segB = hasHl ? text.substr(hlPos, m_hl.size())
                                    : std::wstring();
    const std::wstring segC = hasHl ? text.substr(hlPos + m_hl.size())
                                    : std::wstring();
    // 文字放不下时逐级缩小，避免尾巴被裁
    // （用户 2026-11-14：「以前的旧系统…」这条长选项必须完整显示）。
    const int avail = rc.right - tx;
    auto textWidth = [&](int px) {
        int w = TextW(hDC, segA.c_str(), px);
        if (hasHl)
            w += TextW(hDC, segB.c_str(), px) +
                 TextW(hDC, segC.c_str(), px);
        return w;
    };
    int px = m_px;
    while (px > 10 && textWidth(px) > avail) --px;
    const int by = BaselineOf(cy, px);
    if (hasHl) {
        const DWORD hlColor = 0xFFD9302C;  // 警示红（与 CSkinLabelUI 一致）
        const int wa = TextW(hDC, segA.c_str(), px);
        const int wb = TextW(hDC, segB.c_str(), px);
        const int wc = TextW(hDC, segC.c_str(), px);
        int x = tx;
        if (!segA.empty()) TextAt(hDC, segA.c_str(), x, by, px, txColor);
        x += wa;
        TextAt(hDC, segB.c_str(), x, by, px, hlColor);
        x += wb;
        if (!segC.empty()) TextAt(hDC, segC.c_str(), x, by, px, txColor);
        (void)wc;
    } else {
        TextAt(hDC, txt, tx, by, px, txColor);
    }
    return true;
}

void CRoundProgressUI::SetAttribute(LPCTSTR pstrName, LPCTSTR pstrValue) {
    if (_tcscmp(pstrName, _T("value")) == 0) {
        SetValue(_ttoi(pstrValue));
        return;
    }
    CControlUI::SetAttribute(pstrName, pstrValue);
}

void CRoundProgressUI::SetValue(int v) {
    if (v < 0) v = 0;
    if (v > 100) v = 100;
    if (v == m_value) return;
    m_value = v;
    Invalidate();
}

bool CRoundProgressUI::DoPaint(HDC hDC, const RECT& rcPaint, CControlUI* pStopControl) {
    (void)rcPaint;
    (void)pStopControl;
    if (!IsVisible()) return true;
    const RECT rc = m_rcItem;
    const int h = rc.bottom - rc.top;
    const int radius = h / 2;
    FillRound(hDC, rc, radius, C_TRACK);
    if (m_value > 0) {
        int w = (rc.right - rc.left) * m_value / 100;
        if (w < h) w = h;  // 极小进度也画成圆头，避免出现方角
        FillRound2(hDC, rc.left, rc.top, rc.left + w, rc.bottom, radius, C_PROGRESS);
    }
    return true;
}

// ═════════════════════════ CPartItemUI ═════════════════════════

void CPartItemUI::SetPart(const wchar_t* letter, const wchar_t* ptype, const wchar_t* fs,
                          bool isSystem, const wchar_t* disk, const wchar_t* sub,
                          const wchar_t* partNo, const wchar_t* capText,
                          const wchar_t* freeText, int usedPct) {
    m_letter = letter ? letter : L"";
    m_ptype  = ptype ? ptype : L"";
    m_fs     = fs ? fs : L"";
    m_sys    = isSystem;
    m_disk   = disk ? disk : L"";
    m_sub    = sub ? sub : L"";
    m_partNo = partNo ? partNo : L"";
    m_cap    = capText ? capText : L"";
    m_free   = freeText ? freeText : L"";
    m_pct    = usedPct < 0 ? 0 : (usedPct > 100 ? 100 : usedPct);
    // 角色标签：系统分区绿字，其余用普通蓝（老项目 TypeBrush；当前只区分系统/非系统）
    m_tag = isSystem ? Tr(L"当前系统") : L"";
}

static void RowText(HDC dc, const wchar_t* text, int left, int right, int cy,
                    int px, DWORD color, bool bold = false) {
    if (!text || !*text || right <= left) return;
    if (TextW(dc, text, px, bold) <= right - left) {
        TextAt(dc, text, left, BaselineOf(cy, px), px, color, bold);
        return;
    }
    RECT area{left, cy - px, right, cy + px};
    const auto font = ::SelectObject(dc, GetFontHandle(px, bold));
    const auto oldColor = ::SetTextColor(dc, RGB((color >> 16) & 255, (color >> 8) & 255, color & 255));
    const auto oldMode = ::SetBkMode(dc, TRANSPARENT);
    const auto oldAlign = ::SetTextAlign(dc, TA_LEFT | TA_TOP);
    const bool path=wcslen(text)>2 && ((text[1]==L':' && (text[2]==L'\\' || text[2]==L'/')) ||
                                     (text[0]==L'\\' && text[1]==L'\\'));
    ::DrawTextW(dc, text, -1, &area, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS |
                (path ? DT_PATH_ELLIPSIS : 0) | DT_NOPREFIX);
    ::SetTextAlign(dc, oldAlign);
    ::SetBkMode(dc, oldMode);
    ::SetTextColor(dc, oldColor);
    ::SelectObject(dc, font);
}

bool CPartItemUI::DoPaint(HDC hDC, const RECT& rcPaint, CControlUI* pStopControl) {
    (void)rcPaint;
    (void)pStopControl;
    if (!IsVisible()) return true;
    // 下拉列表里的行：选中/悬停底色
    if (IsSelected()) {
        FillRound(hDC, m_rcItem, 6, 0xFFEDF2FF);
    } else if ((m_uButtonState & UISTATE_HOT) != 0) {
        FillRound(hDC, m_rcItem, 6, 0xFFF7F9FC);
    }
    PaintRow(hDC, m_rcItem, /*collapsed=*/false);
    return true;
}

void CPartItemUI::DrawItemText(HDC hDC, const RECT& rcItem) {
    // Combo 收起框：底色由 Combo 自己画，这里只画行内容 + 右侧 chevron
    PaintRow(hDC, rcItem, /*collapsed=*/true);
}

void CPartItemUI::PaintRow(HDC hDC, const RECT& rc, bool collapsed) {
    // Offsets within the inset partition row; align with the tray headers.
    const int w = rc.right-rc.left, cy = (rc.top+rc.bottom)/2;
    const int pad = X(14), gap = Y(14), small = int(lround(20 * main_skin::Scale().font));
    const int title = int(lround(24 * main_skin::Scale().font));
    int x1 = rc.left + pad, x2 = rc.left + w*29/100, x3 = rc.left + w*65/100;
    int end = rc.right - (collapsed ? X(42) : pad);
    std::wstring id = m_letter.GetData();
    if (id.size()==1 && iswalpha(id[0])) id += L":";
    id += std::wstring(L"  ")+m_sub.GetData();
    std::wstring type = std::wstring(m_ptype.GetData()) + L"  " + m_fs.GetData();
    if (m_sys) type = std::wstring(m_tag.GetData()) + L"  " + type;
    RowText(hDC,id.c_str(),x1,x2-pad,cy-gap,title,C_TEXT,true);
    RowText(hDC,type.c_str(),x1,x2-pad,cy+gap,small,0xFF53647A);
    RowText(hDC,m_partNo,x2,x3-pad,cy-gap,small,C_TEXT);
    RowText(hDC,m_disk,x2,x3-pad,cy+gap,small,0xFF53647A);
    RowText(hDC,m_cap,x3,end,cy-gap,small,C_TEXT,true);
    RowText(hDC,m_free,x3,end,cy+gap,small,0xFF53647A);
    int y = rc.bottom - Y(8), h = (std::max)(2,Y(3));
    FillRound2(hDC,x3,y,end,y+h,h/2,0xFFE0E7F0);
    if (m_pct>0) FillRound2(hDC,x3,y,x3+(end-x3)*m_pct/100,y+h,h/2,m_pct>90?0xFFB15707:0xFF1873D1);
}

int CTextItemUI::FontPx() const { return m_px > 0 ? m_px : ItemFont(); }

void CTextItemUI::SetAttribute(LPCTSTR pstrName, LPCTSTR pstrValue) {
    if (_tcscmp(pstrName, _T("text")) == 0) {
        SetText(pstrValue);
        return;
    }
    if (_tcscmp(pstrName, _T("fontsize")) == 0) {
        // 与 SkinLabel 一致：XML 里的 fontsize 已由 ScaleSkinXml 缩放。
        m_px = _ttoi(pstrValue);
        return;
    }
    if (_tcscmp(pstrName, _T("textcolor")) == 0) {
        m_color = ParseColor(pstrValue);
        return;
    }
    if (_tcscmp(pstrName, _T("collapsedtext")) == 0) {
        // 收起框固定文字（用户规格 2026-09-30）：下拉展开仍显示本项 text
        m_collapsed = pstrValue;
        return;
    }
    if (_tcscmp(pstrName, _T("align")) == 0) {
        // 本类自己拦下 align（不传基类）：只管收起框文字对齐，别让
        // CLabelUI 的文本样式位影响 DoPaint 里我们自己的画法。
        m_center = (_tcscmp(pstrValue, _T("center")) == 0);
        return;
    }
    CListContainerElementUI::SetAttribute(pstrName, pstrValue);
}

bool CTextItemUI::DoPaint(HDC hDC, const RECT& rcPaint, CControlUI* pStopControl) {
    (void)rcPaint;
    (void)pStopControl;
    if (!IsVisible()) return true;
    if (IsSelected()) {
        FillRound(hDC, m_rcItem, 6, 0xFFEDF2FF);
    } else if ((m_uButtonState & UISTATE_HOT) != 0) {
        FillRound(hDC, m_rcItem, 6, 0xFFF7F9FC);
    }
    const RECT rc = m_rcItem;
    const int px = FontPx();
    RowText(hDC,GetText(),rc.left+X(11),rc.right-X(9),(rc.top+rc.bottom)/2,px,m_color);
    return true;
}

void CTextItemUI::DrawItemText(HDC hDC, const RECT& rc) {
    const auto text = m_collapsed.IsEmpty() ? GetText() : m_collapsed;
    RowText(hDC,text,rc.left+X(13),rc.right-X(39),(rc.top+rc.bottom)/2,FontPx(),m_color);
}

void CTitleLabelUI::SetAttribute(LPCTSTR pstrName, LPCTSTR pstrValue) {
    if (_tcscmp(pstrName, _T("sub")) == 0) {
        m_sub = pstrValue;
        return;
    }
    if (_tcscmp(pstrName, _T("fontsize")) == 0) {
        m_px = _ttoi(pstrValue);
        return;
    }
    if (_tcscmp(pstrName, _T("subfontsize")) == 0) {
        m_subPx = _ttoi(pstrValue);
        return;
    }
    CLabelUI::SetAttribute(pstrName, pstrValue);
}

void CTitleLabelUI::PaintText(HDC hDC) {
    if (!IsVisible()) return;
    const RECT rc = m_rcItem;
    const int cy = (rc.top + rc.bottom) / 2;
    const int base = BaselineOf(cy, m_px);  // 标题与副标题同基线（实测对齐）
    const CDuiString title = GetText();
    const wchar_t* sub = m_sub.GetData();

    if (auto* logo = TitleArt();
        logo && seedrecover::IsSourceLang() && title == Tr(L"芥子还原")) {
        // 印章/书法都来自原图，背景已扣成透明；按字体比例缩放，避免旧图集
        // 整体压扁后标题左侧留下白色页签残边（用户 2026-11-30 第十一条）。
        const main_skin::Scale3 s = main_skin::Scale();
        const int lw = (int)lround(logo->GetWidth() * s.font);
        const int lh = (int)lround(logo->GetHeight() * s.font);
        const int lx = rc.left + (int)lround(65.0 * s.x);
        const int ly = rc.top + (int)lround(22.0 * s.y);
        DrawReference(hDC, *logo, lx, ly, 0, 0, logo->GetWidth(),
                      logo->GetHeight(), lw, lh);
        const int vx = rc.left + (int)lround(372.0 * s.x);
        const int vy = rc.top + (int)lround(78.0 * s.y);
        TextAt(hDC, sub, vx, vy, m_subPx, C_TITLE_FG);
        const int ux = rc.left + (int)lround(292.0 * s.x);
        const int uy = rc.top + (int)lround(86.0 * s.y);
        const int uw = (int)lround(178.0 * s.x);
        SolidRect(hDC, {ux, uy, ux + uw, uy + 1}, C_TITLE_SUB);
        SolidRect(hDC, {ux + uw - 1, uy, ux + uw, uy + (int)lround(11.0 * s.y)},
                  C_TITLE_SUB);
        return;
    }

    int w1 = TextWSerif(hDC, title, m_px, true);
    int w2 = (sub && *sub) ? TextW(hDC, sub, m_subPx, false) : 0;
    const int sealW = X(20);     // 朱红竖印
    const int sealH = Y(34);
    const int gapS = X(22);       // 标题 ↔ 印章
    const int gap = (w2 > 0) ? X(13) : 0;
    const int total = w1 + gapS + sealW + gap + w2;
    int x = rc.left + (rc.right - rc.left - total) / 2;

    TextAtSerif(hDC, title, x, base, m_px, C_TITLE_FG, true);
    // 朱红方印：内白字「归」，夹在标题与版本号之间
    const int sealCy = cy + Y(5);
    RECT sr = {x + w1 + gapS, sealCy - sealH / 2,
               x + w1 + gapS + sealW, sealCy - sealH / 2 + sealH};
    FillRound(hDC, sr, X(6), C_SEAL);
    const wchar_t* sealGlyph = SEEDRECOVER_SEAL;
    const int sealPx = X(15);
    int gw = TextW(hDC, sealGlyph, sealPx, true);
    TextAt(hDC, sealGlyph, sr.left + (sealW - gw) / 2, BaselineOf(sealCy, sealPx), sealPx,
           0xFFFFFFFF, true);
    if (w2 > 0) {
        TextAt(hDC, sub, sr.right + gap, base, m_subPx, C_TITLE_SUB);
        // 版本号下方的细回应线
        SolidRect(hDC, {sr.right + gap, cy + 18, sr.right + gap + 54, cy + 19},
                  C_TITLE_SUB);
        SolidRect(hDC, {sr.right + gap + 53, cy + 18, sr.right + gap + 54, cy + 25},
                  C_TITLE_SUB);
    }
}

// ═════════════════════════ CSkinLabelUI ═════════════════════════

void CSkinLabelUI::SetAttribute(LPCTSTR pstrName, LPCTSTR pstrValue) {
    if (_tcscmp(pstrName, _T("referenceplate")) == 0) {
        m_referencePlate = _tcscmp(pstrValue, _T("true")) == 0;
        return;
    }
    if (_tcscmp(pstrName, _T("fontsize")) == 0) {
        m_px = _ttoi(pstrValue);
        return;
    }
    if (_tcscmp(pstrName, _T("color")) == 0) {
        m_color = ParseColor(pstrValue);
        return;
    }
    if (_tcscmp(pstrName, _T("endcolor")) == 0) {
        m_endColor = ParseColor(pstrValue);
        return;
    }
    if (_tcscmp(pstrName, _T("bold")) == 0) {
        m_bold = (_tcscmp(pstrValue, _T("true")) == 0 || _tcscmp(pstrValue, _T("1")) == 0);
        return;
    }
    if (_tcscmp(pstrName, _T("align")) == 0) {
        if (_tcscmp(pstrValue, _T("center")) == 0) m_align = 1;
        else if (_tcscmp(pstrValue, _T("right")) == 0) m_align = 2;
        else m_align = 0;
        return;
    }
    CControlUI::SetAttribute(pstrName, pstrValue);
}

bool CSkinLabelUI::DoPaint(HDC hDC, const RECT& rcPaint, CControlUI* pStopControl) {
    (void)rcPaint;
    (void)pStopControl;
    if (!IsVisible()) return true;
    const RECT rc = m_rcItem;
    // 带底色/圆角的标签（如「第一步」徽标）自己画底和边；纯文字标签不画任何
    // 底边（老界面的「镜像说明：」「备份备注：」就是无边框标签）
    if ((m_dwBackColor != 0 || m_cxyBorderRound.cx > 0) &&
        !(m_referencePlate && ReferenceArt())) {
        const int radius = m_cxyBorderRound.cx > 0 ? m_cxyBorderRound.cx / 2 : 0;
        if (m_endColor && m_dwBackColor) {
            SoftShadow(hDC, rc, radius, 4, 2, 5);
            PaintSurface(hDC, rc, radius, m_dwBackColor, m_endColor);
        } else if (m_dwBackColor != 0) {
            FillRound(hDC, rc, radius, m_dwBackColor);
        }
        if (m_dwBorderColor != 0) StrokeRound(hDC, rc, radius, 1.0f, m_dwBorderColor);
    }
    const std::wstring text(GetText() ? GetText() : L"");
    // 行内高亮（确认框「丢失！/保留！」）：把文本拆成
    // 前段 / 高亮段 / 后段，各测宽再按基线逐段画（对齐按三段总宽）。
    // 用户 2026-11-14 第 7 条：只加红色，**不加粗**。
    if (!m_hl.empty()) {
        size_t p = text.find(m_hl);
        if (p != std::wstring::npos) {
            const std::wstring a = text.substr(0, p);
            const std::wstring b = text.substr(p, m_hl.size());
            const std::wstring c = text.substr(p + m_hl.size());
            const DWORD hlColor = 0xFFD9302C;  // 警示红（Material Red 600）
            int wa = TextW(hDC, a.c_str(), m_px, m_bold);
            int wb = TextW(hDC, b.c_str(), m_px, m_bold);
            int wc = TextW(hDC, c.c_str(), m_px, m_bold);
            int total = wa + wb + wc;
            int x = rc.left;
            if (m_align == 1) x = rc.left + (rc.right - rc.left - total) / 2;
            else if (m_align == 2) x = rc.right - total;
            int base = BaselineOf((rc.top + rc.bottom) / 2, m_px);
            if (!a.empty()) TextAt(hDC, a.c_str(), x, base, m_px, m_color, m_bold);
            x += wa;
            TextAt(hDC, b.c_str(), x, base, m_px, hlColor, m_bold);
            x += wb;
            if (!c.empty()) TextAt(hDC, c.c_str(), x, base, m_px, m_color, m_bold);
            return true;
        }
    }
    if (m_align == 0)
        RowText(hDC, GetText(), rc.left, rc.right, (rc.top+rc.bottom)/2, m_px, m_color, m_bold);
    else
        TextIn(hDC, GetText(), rc, m_px, m_color, m_align, m_bold);
    return true;
}

// ═════════════════════════ CWindowBtnUI ═════════════════════════

void CWindowBtnUI::SetAttribute(LPCTSTR pstrName, LPCTSTR pstrValue) {
    if (_tcscmp(pstrName, _T("large")) == 0) {
        m_large = (_tcscmp(pstrValue, _T("true")) == 0 || _tcscmp(pstrValue, _T("1")) == 0);
        return;
    }
    if (_tcscmp(pstrName, _T("glyph")) == 0) {
        if (_tcscmp(pstrValue, _T("max")) == 0) m_glyph = 1;
        else if (_tcscmp(pstrValue, _T("close")) == 0) m_glyph = 2;
        else m_glyph = 0;
        return;
    }
    CButtonUI::SetAttribute(pstrName, pstrValue);
}

bool CWindowBtnUI::DoPaint(HDC hDC, const RECT& rcPaint, CControlUI* pStopControl) {
    (void)rcPaint;
    (void)pStopControl;
    if (!IsVisible()) return true;
    const RECT rc = m_rcItem;
    const int cx = (rc.left + rc.right) / 2;
    const int cy = (rc.top + rc.bottom) / 2;
    const bool hot = (m_uButtonState & UISTATE_HOT) != 0;

    DWORD col = 0xFF354253;
    if (m_glyph == 2 && hot) {
        FillRound2(hDC, rc.left, rc.top, rc.right, rc.bottom, 0, 0xFFE81123);
        col = 0xFFFFFFFF;
    } else if (hot) {
        // 蓝色顶栏上的 hover：半透明白微微提亮
        FillRound2(hDC, rc.left, rc.top, rc.right, rc.bottom, 0, 0xFFE3EAF3);
    }

    if (m_glyph == 2) {
        const int r = m_large ? X(6) : 5;
        int y0 = cy - r, y1 = cy + r;
        const float stroke = m_large ? 1.6f : 1.35f;
        Line(hDC, cx - r, y0, cx + r + 1, y1, stroke, col);
        Line(hDC, cx + r + 1, y0, cx - r, y1, stroke, col);
    } else if (m_glyph == 1) {
        RECT box = m_large ? RECT{cx - X(7), cy - Y(7), cx + X(7), cy + Y(7)}
                           : RECT{cx - 4, cy - 2, cx + 5, cy + 7};
        StrokeRound(hDC, box, 0, 1.0f, col);
    } else {
        const int half = m_large ? X(7) : 7;
        RECT bar = {cx - half, cy + 1, cx + half + 1, cy + (m_large ? 3 : 2)};
        SolidRect(hDC, bar, col);
    }
    return true;
}

// ═════════════════════════ CSkinButtonUI ═════════════════════════

// 每个通道加 delta（用于 hover/pushed 的轻微加深）
void CSkinButtonUI::SetAttribute(LPCTSTR pstrName, LPCTSTR pstrValue) {
    if (_tcscmp(pstrName, _T("referenceplate")) == 0) {
        m_referencePlate = _tcscmp(pstrValue, _T("true")) == 0;
        return;
    }
    if (_tcscmp(pstrName, _T("role")) == 0) {
        if (_tcscmp(pstrValue, _T("primary")) == 0) m_role = Role::Primary;
        else if (_tcscmp(pstrValue, _T("link")) == 0) m_role = Role::Link;
        else m_role = Role::Standard;
        return;
    }
    if (_tcscmp(pstrName, _T("fontsize")) == 0) {
        m_px = _ttoi(pstrValue);
        return;
    }
    if (_tcscmp(pstrName, _T("bold")) == 0) {
        m_bold = (_tcscmp(pstrValue, _T("true")) == 0 || _tcscmp(pstrValue, _T("1")) == 0);
        return;
    }
    if (_tcscmp(pstrName, _T("shadow")) == 0) {
        m_shadow = (_tcscmp(pstrValue, _T("true")) == 0 || _tcscmp(pstrValue, _T("1")) == 0);
        return;
    }
    if (_tcscmp(pstrName, _T("textdy")) == 0) {
        m_textDy = _ttoi(pstrValue);
        return;
    }
    CButtonUI::SetAttribute(pstrName, pstrValue);
}

bool CSkinButtonUI::DoPaint(HDC dc, const RECT&, CControlUI*) {
    if (!IsVisible()) return true;
    const RECT r = m_rcItem;
    const int radius = (std::max)(3,m_px/3);
    const bool en=IsEnabled(), hot=en && (m_uButtonState & UISTATE_HOT),
               press=en && (m_uButtonState & UISTATE_PUSHED);
    const bool primary=m_role==Role::Primary, link=m_role==Role::Link;
    DWORD ink = en ? (primary ? 0xFFFFFFFF : link ? 0xFF075DB5 : C_TEXT) : 0xFF5A687A;
    DWORD fill = primary ? (press ? 0xFF064A91 : hot ? 0xFF0457AC : 0xFF0865C7)
                         : (press ? 0xFFD7E6F7 : hot ? 0xFFECF4FD : 0xFFFFFFFF);
    if (!en) fill = 0xFFE4E9F0;
    if (!link || hot || press) FillRound(dc,r,radius,fill);
    if (!link && !primary && en) StrokeRound(dc,r,radius,1.f,hot ? 0xFF7EACDE : 0xFFC6D0DD);
    if (IsFocused() && en) {
        RECT edge=r;
        ::InflateRect(&edge,-2,-2);
        StrokeRound(dc,edge,radius-1,1.6f,primary ? 0xFFFFFFFF : 0xFF1065BC);
    }
    int px=m_px;
    while (px > 10 && TextW(dc,GetText(),px,m_bold) > r.right-r.left-10) --px;
    TextIn(dc,GetText(),r,px,ink,1,m_bold);
    return true;
}

void CSkinEditUI::SetAttribute(LPCTSTR pstrName, LPCTSTR pstrValue) {
    if (_tcscmp(pstrName, _T("insetedge")) == 0) {
        m_insetEdge = _tcscmp(pstrValue, _T("true")) == 0;
        return;
    }
    if (_tcscmp(pstrName, _T("fontsize")) == 0) {
        m_px = _ttoi(pstrValue);
        return;
    }
    if (_tcscmp(pstrName, _T("bold")) == 0) {
        m_bold = (_tcscmp(pstrValue, _T("true")) == 0 || _tcscmp(pstrValue, _T("1")) == 0);
        return;
    }
    if (_tcscmp(pstrName, _T("underline")) == 0) {
        m_bUnderline = (_tcscmp(pstrValue, _T("true")) == 0 || _tcscmp(pstrValue, _T("1")) == 0);
        return;
    }
    if (_tcscmp(pstrName, _T("placeholder")) == 0) {
        SetPlaceholder(pstrValue);
        return;
    }
    CEditUI::SetAttribute(pstrName, pstrValue);
}

void CSkinEditUI::ApplyNativeFont() {
    if (m_fontApplied) return;
    HWND hEdit = GetNativeEditHWND();  // 原生 EDIT 子窗口（UIEdit.h:36）
    if (!hEdit) return;                // 还没创建 → 下次 SetPos/DoPaint 再试
    ::SendMessageW(hEdit, WM_SETFONT, (WPARAM)GetFontHandle(m_px, m_bold), TRUE);
    m_fontApplied = true;
}

void CSkinEditUI::SetPos(RECT rc, bool bNeedInvalidate) {
    CEditUI::SetPos(rc, bNeedInvalidate);
    ApplyNativeFont();
}

void CSkinEditUI::DoEvent(TEventUI& event) {
    // The native EDIT child may be created again on the next focus/click.
    if (!GetNativeEditHWND()) m_fontApplied = false;
    CEditUI::DoEvent(event);
    ApplyNativeFont();
    // 原生 EDIT 子窗口是「获得焦点/点击时才创建」的（UIEdit.cpp:301/317），
    // 所以每次事件后兜一次：它一出现就登记为拖放目标并挂子类过程。
    EnsureDropTarget();
    // 关键（用户 2026-09-23 反馈"手动输入后鼠标一移开字符就消失"）：
    // 失焦后文本由**控件自绘**（见 DoPaint 的 `!IsFocused()` 分支），用的是控件的
    // GetText()；而手动输入/粘贴进的是**原生 EDIT 子窗口** —— 不同步回来，自绘就画
    // 出空的（视觉上"字符消失"），按钮那边也拿不到路径。
    // ⚠️ 2026-10-21：**聚焦时绝不能同步** —— SetText 会走 Edit_SetText 把原生
    // 光标重置到 0；用户在 UNC 路径后输入汉字时，字符会全部插到最前面
    // （实测 `\\192.168.110.236\d\我的备份` → `份备的我\\192...`）。
    // 只在失焦（或已经不在焦点）时同步，供自绘使用。
    if (event.Type == UIEVENT_KILLFOCUS) {
        SyncTextFromNative();
        if (m_pManager)
            m_pManager->SendNotify(this, DUI_MSGTYPE_TEXTCHANGED);
    } else if (!IsFocused()) {
        SyncTextFromNative();
    }
}

void CSkinEditUI::SetText(LPCTSTR pstrText) {
    CEditUI::SetText(pstrText);
    // CEditUI::SetText 内部 Edit_SetText 会把光标放到 0；程序化更新路径
    // （浏览/搜索/格式后缀）后，用户继续输入会插到最前面。统一放到末尾。
    HWND h = GetNativeEditHWND();
    if (h) {
        int n = ::GetWindowTextLengthW(h);
        ::SendMessageW(h, EM_SETSEL, (WPARAM)n, (LPARAM)n);
    }
}

void CSkinEditUI::SyncTextFromNative() {
    HWND h = GetNativeEditHWND();
    if (!h) return;
    int n = ::GetWindowTextLengthW(h);
    if (n < 0) return;
    std::wstring buf(static_cast<size_t>(n) + 1, L'\0');
    ::GetWindowTextW(h, &buf[0], n + 1);
    buf.resize(static_cast<size_t>(n));
    if (GetText() != CDuiString(buf.c_str()))
        SetText(buf.c_str());
}

void CSkinEditUI::EnsureDropTarget() {
    if (IsPasswordMode() || m_dropHooked) return;
    HWND hEdit = GetNativeEditHWND();
    if (!hEdit) return;
    ::SetWindowSubclass(hEdit, &CSkinEditUI::DropSubclassProc, (UINT_PTR)this,
                        (DWORD_PTR)this);
    ::DragAcceptFiles(hEdit, TRUE);
    // 本进程是管理员权限（高完整性），源（资源管理器）是普通权限 → 必须给
    // 这个原生子窗口也放行拖放消息，否则 UIPI 直接拦下，拖上去没反应。
    ::ChangeWindowMessageFilterEx(hEdit, WM_DROPFILES, MSGFLT_ALLOW, nullptr);
    ::ChangeWindowMessageFilterEx(hEdit, WM_COPYDATA, MSGFLT_ALLOW, nullptr);
    ::ChangeWindowMessageFilterEx(hEdit, 0x0049, MSGFLT_ALLOW, nullptr);
    m_dropHooked = true;
}

LRESULT CALLBACK CSkinEditUI::DropSubclassProc(HWND hWnd, UINT uMsg,
                                               WPARAM wParam, LPARAM lParam,
                                               UINT_PTR uIdSubclass,
                                               DWORD_PTR dwRefData) {
    if (uMsg == WM_DROPFILES) {
        // 不在原生 EDIT 里处理：原样转投给顶层窗口（CMainForm 统一处理，
        // 由它 DragQueryFile + DragFinish 释放这个 HDROP）。
        HWND hTop = hWnd;
        while (::GetParent(hTop)) hTop = ::GetParent(hTop);
        ::PostMessageW(hTop, WM_DROPFILES, wParam, 0);
        return 0;
    }
    if (uMsg == WM_NCDESTROY) {
        ::RemoveWindowSubclass(hWnd, &CSkinEditUI::DropSubclassProc, uIdSubclass);
        CSkinEditUI* self = reinterpret_cast<CSkinEditUI*>(dwRefData);
        if (self) self->m_dropHooked = false;
    }
    return ::DefSubclassProc(hWnd, uMsg, wParam, lParam);
}

bool CSkinEditUI::DoPaint(HDC hDC, const RECT& rcPaint, CControlUI* pStopControl) {
    (void)rcPaint;
    (void)pStopControl;
    if (!IsVisible()) return true;
    ApplyNativeFont();

    const RECT rc = m_rcItem;
    const int radius = m_cxyBorderRound.cx > 0 ? m_cxyBorderRound.cx / 2 : 0;
    if (m_bUnderline) {
        // 下划线式输入框：外框「大多数地方不可见，只显示最下方一行」
        // （与上一行的圆角框区分开，避免抢主题）
        const DWORD line = m_dwBorderColor ? m_dwBorderColor : m_dwLineColor;
        RECT ln = { rc.left, rc.bottom - 1, rc.right, rc.bottom };
        SolidRect(hDC, ln, line);
    } else if (m_insetEdge) {
        PaintSurface(hDC, rc, radius, 0xFFE9EBED, m_dwBackColor);
        RECT inset{rc.left + 2, rc.top + 3, rc.right - 2, rc.bottom - 1};
        PaintSurface(hDC, inset, radius - 1, 0xFFF6F5F4, m_dwBackColor);
        StrokeRound(hDC, rc, radius, 1.0f, IsFocused() ? 0xFF709BAB : m_dwBorderColor);
    } else {
        if (m_dwBackColor != 0) FillRound(hDC, rc, radius, m_dwBackColor);
        if (m_dwBorderColor != 0) StrokeRound(hDC, rc, radius, 1.0f, m_dwBorderColor);
    }

    // 有焦点时文本由原生 EDIT 子窗口显示（字体已 WM_SETFONT 同步）；无焦点时自绘
    if (IsFocused()) StrokeRound(hDC, rc, radius, 2.0f, 0xFF106AC9);
    if (!IsFocused()) {
        RECT tr = rc;
        tr.left  += m_rcTextPadding.left;
        tr.right -= m_rcTextPadding.right;
        tr.top   += m_rcTextPadding.top;
        tr.bottom -= m_rcTextPadding.bottom;
        // GetText() 返回副本，绘制完成前要保留它，不能只取临时对象的指针。
        const CDuiString text = GetText();
        if (!text.IsEmpty()) {
            std::wstring masked;
            if (IsPasswordMode()) masked.assign(text.GetLength(),L'\x25CF');
            RowText(hDC, IsPasswordMode()?masked.c_str():text.GetData(), tr.left, tr.right, (tr.top + tr.bottom) / 2, m_px,
                    m_dwTextColor ? m_dwTextColor : C_TEXT, m_bold);
        } else if (!m_ph.IsEmpty()) {
            TextIn(hDC, m_ph.GetData(), tr, m_px, m_insetEdge ? 0xFF7B7D86 : C_SECOND,
                   /*halign=*/0, m_bold);
        }
    }
    return true;
}

// ── 分区下拉：空列表时点击 = 请求打开"新硬盘分区"向导；收起画提示 ──
void CPartitionComboUI::DoEvent(TEventUI& event) {
    if (event.Type == UIEVENT_BUTTONDOWN && IsEnabled() && GetCount() == 0) {
        if (m_pManager)
            ::PostMessage(m_pManager->GetPaintWindow(), WM_SKIN_EMPTY_PARTITION,
                          0, 0);
        return;
    }
    CComboUI::DoEvent(event);
}

void CPartitionComboUI::PaintText(HDC hDC) {
    // 展开态：弹层与控件自身区域重叠，控件里的选中文本会与弹层首项叠成
    // "两个 C:"。纯渲染修复——展开期间不画自身选中行（布局/交互不变）。
    if (m_pWindow != nullptr) return;
    if (GetCount() == 0) {
        if (m_hint.empty())
            return;
        RECT rc = m_rcItem;
        rc.left += X(12);
        rc.right -= X(30);  // 给下拉箭头留位置
        TextIn(hDC, m_hint.c_str(), rc, X(15), 0xFF5F6C80, 0, false);
        return;
    }
    CComboUI::PaintText(hDC);
}

bool CPartitionComboUI::DoPaint(HDC dc, const RECT& r, CControlUI* stop) {
    return CWizardComboUI::DoPaint(dc,r,stop);
}
bool CWizardComboUI::DoPaint(HDC dc, const RECT&, CControlUI*) {
    if (!IsVisible()) return true;
    const RECT rc=m_rcItem;
    bool focus=IsEnabled() && IsFocused(), hot=IsEnabled() && (m_uButtonState&UISTATE_HOT);
    FillRound(dc,rc,X(5),IsEnabled()?0xFFFFFFFF:0xFFE8EEF4);
    StrokeRound(dc,rc,X(5),focus?1.8f:1.f,focus?0xFF106AC9:hot?0xFF769BC5:0xFFB4C0CD);
    PaintText(dc);
    int x=rc.right-X(21), y=(rc.top+rc.bottom)/2;
    POINT pts[]={{x-X(6),y-Y(3)},{x,y+Y(3)},{x+X(6),y-Y(3)}};
    Poly(dc,pts,3,1.65f,0xFF39526C);
    return true;
}

bool CSegHostUI::DoPaint(HDC hDC, const RECT& rcPaint, CControlUI* pStopControl) {
    (void)rcPaint;
    (void)pStopControl;
    if (!IsVisible()) return true;
    // 2026-12-02 用户更正：这是一枚包住两枚 Tab 的整段灰色椭圆，
    // 不是每个未选中 Tab 各一枚小底；高度约 63px，宽度约 474px。
    const RECT rc = m_rcItem;
    const int radius = (rc.bottom - rc.top) / 2;
    // 2026-12-06 第二轮用户反馈：外框阴影范围太大、过渡太远，不像透明底。
    // 对齐「界面设计/SeedRe改完最终.png」：底色是浅半透明灰蓝，不再是整块
    // 深色内凹渐变；外阴影只留 1–2px 紧贴边缘，顶部内阴影也只压 2px。
    SoftShadow(hDC, rc, radius, X(3), Y(1), 16);
    PaintSurface(hDC, rc, radius, 0xE6C9DCE5, 0xE6DDE9EE);
    InnerTopShade(hDC, rc, radius, 2, 30);
    // 底部内侧 1px 高光（避开两端圆角），只做很轻的透明提亮。
    RECT hi = {rc.left + radius, rc.bottom - 2, rc.right - radius,
               rc.bottom - 1};
    SolidRect(hDC, hi, 0x66FFFFFF);
    StrokeRound(hDC, rc, radius, 1.0f, 0x99C8D6DE);
    return true;
}

// ═════════════════════════ CBandUI ═════════════════════════

void CBandUI::SetAttribute(LPCTSTR pstrName, LPCTSTR pstrValue) {
    if (_tcscmp(pstrName, _T("edge")) == 0) {
        m_edge = (_tcscmp(pstrValue, _T("top")) == 0) ? 1 : 0;
        return;
    }
    if (_tcscmp(pstrName, _T("bgcolor")) == 0) {
        m_bg = ParseColor(pstrValue);
        return;
    }
    CControlUI::SetAttribute(pstrName, pstrValue);
}

bool CBandUI::DoPaint(HDC hDC, const RECT& rcPaint, CControlUI* pStopControl) {
    (void)rcPaint;
    (void)pStopControl;
    if (!IsVisible()) return true;
    const RECT rc = m_rcItem;
    SolidRect(hDC, rc, m_bg);
    // 细密回纹：每格一条折返的方形螺旋。
    EnsureGdiplus();
    Gdiplus::Graphics g(hDC);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    Gdiplus::Pen pen{Gdiplus::Color(0xFFCBD9DF), 1.0f};
    const int cy = (rc.top + rc.bottom) / 2;
    const int y0 = cy - 4, y1 = cy + 4;
    g.DrawLine(&pen, (Gdiplus::REAL)rc.left, (Gdiplus::REAL)(y0 - 1),
               (Gdiplus::REAL)rc.right, (Gdiplus::REAL)(y0 - 1));
    g.DrawLine(&pen, (Gdiplus::REAL)rc.left, (Gdiplus::REAL)(y1 + 1),
               (Gdiplus::REAL)rc.right, (Gdiplus::REAL)(y1 + 1));
    for (int x = rc.left + 5; x + 11 < rc.right; x += 14) {
        g.DrawLine(&pen, (Gdiplus::REAL)x, (Gdiplus::REAL)y0,
                   (Gdiplus::REAL)(x + 10), (Gdiplus::REAL)y0);
        g.DrawLine(&pen, (Gdiplus::REAL)(x + 10), (Gdiplus::REAL)y0,
                   (Gdiplus::REAL)(x + 10), (Gdiplus::REAL)y1);
        g.DrawLine(&pen, (Gdiplus::REAL)(x + 10), (Gdiplus::REAL)y1,
                   (Gdiplus::REAL)(x + 3), (Gdiplus::REAL)y1);
        g.DrawLine(&pen, (Gdiplus::REAL)(x + 3), (Gdiplus::REAL)y1,
                   (Gdiplus::REAL)(x + 3), (Gdiplus::REAL)(y0 + 3));
        g.DrawLine(&pen, (Gdiplus::REAL)(x + 3), (Gdiplus::REAL)(y0 + 3),
                   (Gdiplus::REAL)(x + 7), (Gdiplus::REAL)(y0 + 3));
        g.DrawLine(&pen, (Gdiplus::REAL)(x + 7), (Gdiplus::REAL)(y0 + 3),
                   (Gdiplus::REAL)(x + 7), (Gdiplus::REAL)(y1 - 3));
    }
    // 朱红呼应线（顶栏下方在带底，状态栏上方在带顶）
    RECT ln = (m_edge == 1)
                  ? RECT{rc.left, rc.top, rc.right, rc.top + 1}
                  : RECT{rc.left, rc.bottom - 1, rc.right, rc.bottom};
    SolidRect(hDC, ln, C_ECHO);
    return true;
}

// ═════════════════════════ CStatusDotUI ═════════════════════════

bool CStatusDotUI::DoPaint(HDC hDC, const RECT& rcPaint, CControlUI* pStopControl) {
    (void)rcPaint;
    (void)pStopControl;
    if (!IsVisible()) return true;
    const RECT rc = m_rcItem;
    const int cx = (rc.left + rc.right) / 2;
    const int cy = (rc.top + rc.bottom) / 2;
    const int r = 4;
    RECT d = {cx - r, cy - r, cx + r, cy + r};
    FillEll(hDC, d, 0xFFC3DCE5);
    StrokeRound(hDC, d, r, 1.0f, 0xFF648A9A);
    return true;
}

// ═════════════════════════ CCardUI（白卡 + 柔和下沉投影） ═════════════════════════

class CCardUI : public CVerticalLayoutUI {
public:
    LPCTSTR GetClass() const override { return _T("Card"); }

    bool DoPaint(HDC hDC, const RECT&, CControlUI*) override {
        if (!IsVisible()) return true;
        const RECT rc = m_rcItem;
        const int radius = m_cxyBorderRound.cx / 2;
        SoftShadow(hDC, rc, radius, 9, 5, 3);
        PaintSurface(hDC, rc, radius, m_dwBackColor, 0xFFF8F8F8, true);
        if (m_dwBorderColor) StrokeRound(hDC, rc, radius, 1.0f, m_dwBorderColor);
        return true;
    }
};

// Decorative-only backgrounds. They never own the live input or table row.
class CPaperUI : public CControlUI {
public:
    void SetAttribute(LPCTSTR name, LPCTSTR value) override {
        if (_tcscmp(name, _T("endcolor")) == 0) end_ = ParseColor(value);
        else CControlUI::SetAttribute(name, value);
    }
    bool DoPaint(HDC dc, const RECT&, CControlUI*) override {
        if (IsVisible())
            PaintSurface(dc, m_rcItem, m_cxyBorderRound.cx / 2, m_dwBackColor, end_, true);
        return true;
    }
private:
    DWORD end_ = 0;
};

// ═════════════════════════ 工厂 ═════════════════════════

CControlUI* CreateSkinControl(LPCTSTR pstrClass) {
    if (!_tcscmp(pstrClass,L"WizardRow")) return new CWizardRowUI;
    if (!_tcscmp(pstrClass,L"WizardIcon")) return new CWizardIconUI;
    if (!_tcscmp(pstrClass,L"WizardCombo")) return new CWizardComboUI;
    if (_tcscmp(pstrClass, _T("ReferenceFrame")) == 0) return new CReferenceFrameUI;
    if (_tcscmp(pstrClass, _T("ReferenceFallback")) == 0) return new CReferenceFallbackUI;
    if (_tcscmp(pstrClass, _T("TopBar")) == 0)      return new CTopBarUI;
    if (_tcscmp(pstrClass, _T("TopArt")) == 0)      return new CTopArtUI;
    if (_tcscmp(pstrClass, _T("BottomArt")) == 0)   return new CBottomArtUI;
    if (_tcscmp(pstrClass, _T("TopBand")) == 0)     return new CTopBandUI;
    if (_tcscmp(pstrClass, _T("TabOption")) == 0)   return new CTabOptionUI;
    if (_tcscmp(pstrClass, _T("GlyphCheck")) == 0)  return new CGlyphCheckBoxUI;
    if (_tcscmp(pstrClass, _T("RoundProgress")) == 0) return new CRoundProgressUI;
    if (_tcscmp(pstrClass, _T("PartItem")) == 0)    return new CPartItemUI;
    if (_tcscmp(pstrClass, _T("TextItem")) == 0)    return new CTextItemUI;
    if (_tcscmp(pstrClass, _T("TitleLabel")) == 0)  return new CTitleLabelUI;
    if (_tcscmp(pstrClass, _T("SkinLabel")) == 0)   return new CSkinLabelUI;
    if (_tcscmp(pstrClass, _T("SkinButton")) == 0)  return new CSkinButtonUI;
    if (_tcscmp(pstrClass, _T("SkinEdit")) == 0)    return new CSkinEditUI;
    if (_tcscmp(pstrClass, _T("WinBtn")) == 0)      return new CWindowBtnUI;
    if (_tcscmp(pstrClass, _T("SegHost")) == 0)     return new CSegHostUI;
    if (_tcscmp(pstrClass, _T("Band")) == 0)        return new CBandUI;
    if (_tcscmp(pstrClass, _T("StatusDot")) == 0)    return new CStatusDotUI;
    if (_tcscmp(pstrClass, _T("Card")) == 0)         return new CCardUI;
    if (_tcscmp(pstrClass, _T("Paper")) == 0)        return new CPaperUI;
    if (_tcscmp(pstrClass, _T("PartitionCombo")) == 0)
        return new CPartitionComboUI;
    return nullptr;
}

int DpiForWindow(HWND wnd) {
    using Fn = UINT(WINAPI*)(HWND);
    static Fn fn = [] {
        Fn f = nullptr;
        FARPROC proc =
            GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow");
        if (proc) std::memcpy(&f, &proc, sizeof(f));
        return f;
    }();
    if (fn && wnd) {
        const UINT dpi = fn(wnd);
        if (dpi >= 72 && dpi <= 480) return (int)dpi;
    }
    // owner 为空（单实例框、启动期弹窗）时按光标所在显示器取 DPI；
    // 否则在 100% 主屏 + 200% 副屏的多屏环境里会误用主屏 DPI。
    HMONITOR mon = nullptr;
    if (wnd) {
        mon = MonitorFromWindow(wnd, MONITOR_DEFAULTTONEAREST);
    } else {
        POINT pt{};
        if (GetCursorPos(&pt))
            mon = MonitorFromPoint(pt, MONITOR_DEFAULTTOPRIMARY);
    }
    using GetDpiForMonitorFn = HRESULT(WINAPI*)(HMONITOR, int, UINT*, UINT*);
    if (HMODULE shcore = LoadLibraryW(L"Shcore.dll")) {
        FARPROC proc = GetProcAddress(shcore, "GetDpiForMonitor");
        GetDpiForMonitorFn monFn = nullptr;
        if (proc) std::memcpy(&monFn, &proc, sizeof(monFn));
        if (monFn && mon) {
            UINT dx = 0, dy = 0;
            const HRESULT hr = monFn(mon, 0 /* MDT_EFFECTIVE_DPI */, &dx, &dy);
            FreeLibrary(shcore);
            if (SUCCEEDED(hr) && dx >= 72 && dx <= 480) return (int)dx;
        } else {
            FreeLibrary(shcore);
        }
    }
    HDC dc = GetDC(wnd);
    const int dpi = dc ? GetDeviceCaps(dc, LOGPIXELSX) : 96;
    if (dc) ReleaseDC(wnd, dc);
    return dpi > 0 ? dpi : 96;
}

double FitDialogScale(HWND owner,double scale,int width,int height) {
    MONITORINFO mi{};
    mi.cbSize=sizeof(mi);
    if (::GetMonitorInfoW(::MonitorFromWindow(owner,MONITOR_DEFAULTTONEAREST),&mi)) {
        auto r=mi.rcWork;
        if (width>0) scale=(std::min)(scale,(r.right-r.left-28.0)/width);
        if (height>0) scale=(std::min)(scale,(r.bottom-r.top-32.0)/height);
    }
    return (std::max)(0.60,scale);
}
double DialogScale(HWND wnd) {
    // 诊断/截图用：在 96 DPI 开发机上模拟其它 DPI，不参与产品逻辑。
    // 未设置时行为与以前完全一致。
    if (const wchar_t* ov = _wgetenv(L"SEEDRECOVER_TEST_DIALOG_SCALE")) {
        const double v = wcstod(ov, nullptr);
        if (v >= 0.75 && v <= 2.0) return v;
    }
    double s = DpiForWindow(wnd) / 96.0;
    if (s < 0.75) s = 0.75;
    if (s > 2.0) s = 2.0;
    return s;
}

namespace {
void ScaleControlOne(CControlUI* c, double s) {
    if (!c) return;
    if (auto* box = dynamic_cast<CContainerUI*>(c)) {
        for (int i = 0; i < box->GetCount(); ++i)
            ScaleControlOne(box->GetItemAt(i), s);
    }
    if (auto* l = dynamic_cast<CSkinLabelUI*>(c)) l->ScaleFont(s);
    else if (auto* b = dynamic_cast<CSkinButtonUI*>(c)) b->ScaleFont(s);
    else if (auto* g = dynamic_cast<CGlyphCheckBoxUI*>(c)) g->ScaleFont(s);
    else if (auto* e = dynamic_cast<CSkinEditUI*>(c)) e->ScaleFont(s);
    // 2026-12-06 用户现场（120 DPI）：确认框只剩勾选项和按钮，标题/正文全空。
    // 根因：float 控件在首次布局前 GetPos() 仍是 0,0,0,0；用绝对 GetPos 乘
    // 缩放系数会把 XML 里的 pos/size 覆盖成 0。float 控件必须缩放相对锚点
    // （GetFixedXY/GetFixedWidth/GetFixedHeight），首次布局后再由 SetFloatPos
    // 按父容器位置还原。非 float 控件的位置由父布局计算，这里只缩放它显式
    // 指定的固定宽高；不能用 GetPos()（首次布局前同样是 0）。
    if (c->IsFloat()) {
        const SIZE xy = c->GetFixedXY();
        c->SetFixedXY({(LONG)lround(xy.cx * s), (LONG)lround(xy.cy * s)});
    }
    if (c->GetFixedWidth() > 0)
        c->SetFixedWidth((int)lround(c->GetFixedWidth() * s));
    if (c->GetFixedHeight() > 0)
        c->SetFixedHeight((int)lround(c->GetFixedHeight() * s));
}
}  // namespace

void ScaleDialogControlTree(CControlUI* root, double s) {
    if (!root || s <= 0 || std::abs(s - 1.0) < 0.01) return;
    if (auto* box = dynamic_cast<CContainerUI*>(root)) {
        for (int i = 0; i < box->GetCount(); ++i)
            ScaleControlOne(box->GetItemAt(i), s);
    }
}

namespace {
struct NativeScaleCtx {
    double s;
    HFONT font;
};

BOOL CALLBACK ScaleNativeChildProc(HWND child, LPARAM lp) {
    auto* c = reinterpret_cast<NativeScaleCtx*>(lp);
    RECT r{};
    if (!GetWindowRect(child, &r)) return TRUE;
    MapWindowPoints(HWND_DESKTOP, GetParent(child),
                    reinterpret_cast<POINT*>(&r), 2);
    r.left = (LONG)lround(r.left * c->s);
    r.top = (LONG)lround(r.top * c->s);
    r.right = (LONG)lround(r.right * c->s);
    r.bottom = (LONG)lround(r.bottom * c->s);
    SetWindowPos(child, nullptr, r.left, r.top, r.right - r.left,
                 r.bottom - r.top, SWP_NOZORDER | SWP_NOACTIVATE);
    if (c->font) SendMessageW(child, WM_SETFONT, (WPARAM)c->font, TRUE);
    return TRUE;
}
}  // namespace

HFONT ScaleNativeDialog(HWND hwnd, double s, HFONT baseFont) {
    if (!hwnd || s <= 0 || std::abs(s - 1.0) < 0.01) return nullptr;
    HFONT src = baseFont;
    if (!src) src = (HFONT)SendMessageW(hwnd, WM_GETFONT, 0, 0);
    LOGFONTW lf{};
    if (src) GetObjectW(src, sizeof(lf), &lf);
    else GetObjectW(GetStockObject(DEFAULT_GUI_FONT), sizeof(lf), &lf);
    if (lf.lfHeight == 0) lf.lfHeight = -16;
    lf.lfHeight = (LONG)lround(lf.lfHeight * s);
    HFONT scaled = CreateFontIndirectW(&lf);
    NativeScaleCtx ctx{s, scaled};
    EnumChildWindows(hwnd, ScaleNativeChildProc,
                     reinterpret_cast<LPARAM>(&ctx));
    if (scaled) SendMessageW(hwnd, WM_SETFONT, (WPARAM)scaled, TRUE);
    return scaled;
}
