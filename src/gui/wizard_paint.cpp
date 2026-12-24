// Vector artwork is drawn at the final physical size. No symbol font or OS-specific asset required.
#include <windows.h>
#include <gdiplus.h>
#include <algorithm>
#include <cmath>
#include "common/i18n.h"
#include "wizard_view.h"

using namespace ui_skin;
namespace {
int sx(int n) { return int(std::lround(main_skin::Scale().x * n)); }
int fs(int n) { return int(std::lround(main_skin::Scale().font * n)); }
constexpr DWORD blue = 0xFF075FBB;

void glyph(HDC dc, const std::wstring& name, int cx, int cy, int size, DWORD ink) {
    using namespace Gdiplus;
    EnsureGdiplus();
    Graphics g(dc);
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.TranslateTransform(cx-size*.5f, cy-size*.5f);
    g.ScaleTransform(size/32.f, size/32.f);
    Pen pen(Color(ink), size < 23 ? 2.1f : 1.8f);
    pen.SetLineCap(LineCapRound, LineCapRound, DashCapRound);
    pen.SetLineJoin(LineJoinRound);
    SolidBrush fill{Color(ink)};
    auto line = [&](int x, int y, int u, int v) { g.DrawLine(&pen, x, y, u, v); };
    auto box = [&](int x, int y, int w, int h, int r) {
        GraphicsPath path;
        int d = 2*r;
        path.AddArc(x, y, d, d, 180, 90);
        path.AddArc(x+w-d, y, d, d, 270, 90);
        path.AddArc(x+w-d, y+h-d, d, d, 0, 90);
        path.AddArc(x, y+h-d, d, d, 90, 90);
        path.CloseFigure();
        g.DrawPath(&pen, &path);
    };
    if (name == L"brand") {
        // Seed and leaf mark, kept legible in minimal PE installations.
        SolidBrush core{Color(0xFFF8A427)}, gold{Color(0xFFFFCB43)}, white{Color(0xFFFFFFFF)};
        g.FillEllipse(&core, 1, 1, 30, 30);
        g.FillPie(&gold, 1, 1, 30, 30, 166, 173);
        GraphicsPath leaf;
        leaf.AddBezier(9, 23, 8, 13, 17, 10, 24, 8);
        leaf.AddBezier(24, 8, 24, 17, 21, 25, 9, 23);
        g.FillPath(&white, &leaf);
        Pen p(Color(0xFFF8A427), 1.7f);
        g.DrawBezier(&p, 8, 25, 11, 21, 15, 18, 19, 14);
    } else if (name == L"home") {
        line(3,15,16,4); line(16,4,29,15);
        line(6,13,6,27); line(6,27,13,27); line(13,27,13,18);
        line(13,18,19,18); line(19,18,19,27); line(19,27,26,27); line(26,27,26,13);
    } else if (name == L"back") {
        line(4,16,28,16); line(4,16,14,6); line(4,16,14,26);
    } else if (name == L"tool") {
        box(3,10,26,17,3); box(11,5,10,5,2); line(3,17,29,17);
        line(10,15,10,20); line(22,15,22,20);
    } else if (name == L"help" || name == L"info") {
        g.DrawEllipse(&pen,3,3,26,26);
        if (name == L"info") { g.FillEllipse(&fill,14,8,4,4); line(16,15,16,23); }
        else { g.DrawArc(&pen,11,8,10,9,190,240); line(18,17,16,18); line(16,18,16,19); g.FillEllipse(&fill,14,22,4,4); }
    } else if (name == L"install" || name == L"screen") {
        box(2,4,28,20,3); line(16,24,16,28); line(10,28,22,28);
        if (name == L"install") {
            for (int y : {9,15}) for (int x : {11,17}) g.FillRectangle(&fill,x,y,5,5);
        }
    } else if (name == L"restore" || name == L"old") {
        g.DrawArc(&pen,4,4,24,24,222,298);
        line(3,5,3,13); line(3,13,11,13); line(16,10,16,17); line(16,17,21,20);
    } else if (name == L"backup") {
        box(3,19,26,10,3); line(8,24,11,24); g.FillEllipse(&fill,22,22,4,4);
        line(16,3,16,15); line(10,9,16,3); line(16,3,22,9);
    } else if (name == L"boot") {
        g.DrawArc(&pen,4,5,24,24,-60,300); line(16,2,16,15);
    } else if (name == L"delete") {
        line(4,8,28,8); line(11,4,21,4); line(7,8,9,28); line(9,28,23,28); line(23,28,25,8);
        line(13,13,14,23); line(19,13,18,23);
    } else if (name == L"file") {
        line(7,3,19,3); line(19,3,26,10); line(26,10,26,29); line(26,29,7,29); line(7,29,7,3);
        line(19,3,19,10); line(19,10,26,10); line(12,16,21,16); line(12,22,18,22);
    } else if (name == L"shield") {
        line(4,8,16,3); line(16,3,28,8);
        g.DrawBezier(&pen,4,8,4,21,9,25,16,29); g.DrawBezier(&pen,28,8,28,21,23,25,16,29);
        line(11,15,15,19); line(15,19,22,12);
    } else if (name == L"folder") {
        line(3,6,12,6); line(12,6,16,10); line(16,10,29,10);
        line(29,10,29,26); line(3,26,29,26); line(3,6,3,26); line(3,14,29,14);
    } else if (name == L"drive") {
        box(3,15,26,12,3); line(3,18,8,5); line(8,5,24,5); line(24,5,29,18);
        line(8,21,12,21); g.FillEllipse(&fill,21,19,4,4);
    } else if (name == L"arrow") {
        line(11,6,21,16); line(21,16,11,26);
    } else {
        box(4,4,24,24,5); line(10,11,22,11); line(10,16,22,16); line(10,21,17,21);
    }
}
void fit(HDC dc, const wchar_t* text, RECT r, int size, DWORD color, bool bold = false) {
    if (!text || !*text) return;
    const int saved = SaveDC(dc);
    SelectObject(dc, GetFontHandle(size, bold));
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, ToRef(color));
    SetTextAlign(dc, TA_LEFT | TA_TOP);
    DrawTextW(dc, text, -1, &r, DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS | DT_VCENTER);
    RestoreDC(dc, saved);
}
}
void CWizardIconUI::SetAttribute(LPCTSTR name, LPCTSTR value) {
    if (!_tcscmp(name,L"icon")) icon_ = value;
    else CControlUI::SetAttribute(name,value);
}
bool CWizardIconUI::DoPaint(HDC dc, const RECT&, CControlUI*) {
    if (!IsVisible()) return true;
    const RECT r = m_rcItem;
    int cx = (r.left+r.right)/2, cy = (r.top+r.bottom)/2;
    if (icon_ == L"steps") {
        int step = _ttoi(GetText().GetData());
        int rad = sx(23), space = (r.bottom-r.top)*102/263;
        for (int i=1; i<=3; ++i) {
            int y = cy + (i-2)*space;
            RECT bubble{cx-rad,y-rad,cx+rad,y+rad};
            if (i<3) Line(dc,cx,y+rad+2,cx,y+space-rad-2,1.4f,i<step?blue:0xFFBECDDD);
            FillEll(dc,bubble,i == step ? blue : (i<step ? 0xFFD2E5FC : 0xFFDFE7F2));
            if (i < step) {
                POINT pts[]={{cx-rad/2,y},{cx-rad/8,y+rad/3},{cx+rad/2,y-rad/3}};
                Poly(dc,pts,3,2.f,blue);
            } else TextIn(dc,std::to_wstring(i).c_str(),bubble,fs(22),i==step ? 0xFFFFFFFF:0xFF50627C,1,true);
        }
    } else glyph(dc,icon_,cx,cy,(std::min)(r.right-r.left,r.bottom-r.top),0xFF536984);
    return true;
}
void CWizardRowUI::SetAttribute(LPCTSTR name, LPCTSTR value) {
    if (!_tcscmp(name,L"kind")) kind_ = value;
    else if (!_tcscmp(name,L"icon")) icon_ = value;
    else CButtonUI::SetAttribute(name,value);
}
void CWizardRowUI::Content(const wchar_t* icon, const wchar_t* title, const wchar_t* note,
                           bool active, bool warning, bool informational) {
    informational_=informational;
    icon_ = icon; note_ = note; active_ = active; warning_ = warning;
    SetText(title);
    if (kind_ != L"nav") SetToolTip(note);
    Invalidate();
}
bool CWizardRowUI::DoPaint(HDC dc, const RECT&, CControlUI*) {
    if (!IsVisible()) return true;
    bool nav = kind_ == L"nav", tool = kind_ == L"tool", en = IsEnabled();
    bool readable=en || informational_;
    bool hot = en && (m_uButtonState & UISTATE_HOT), press = en && (m_uButtonState & UISTATE_PUSHED);
    const RECT r = m_rcItem;
    int cy = (r.top+r.bottom)/2;
    const int radius = sx(nav?12:17);
    if (nav) {
        if (active_ || hot || press)
            FillRound(dc,r,radius,press?0xFFC6DBF6:active_?0xFFD5E6FB:0xFFE0E9F5);
        DWORD fg = en ? (active_ ? 0xFF064D9A : 0xFF29394F) : 0xFF677790;
        glyph(dc,icon_,r.left+sx(44),cy,sx(36),fg);
        fit(dc,GetText(),{r.left+sx(87),r.top,r.right-sx(6),r.bottom},fs(25),fg,active_);
    } else {
        FillRound(dc,r,radius,press?0xFFE8F1FC:hot?0xFFF1F7FE:0xFFFFFFFF);
        StrokeRound(dc,r,radius,1.f,hot ? 0xFF98BBEA : 0xFFD9E1EB);
        const bool green = icon_ == L"backup" || icon_ == L"shield";
        const bool indigo = icon_ == L"restore" || icon_ == L"old";
        DWORD ink = !readable?0xFF748397:warning_?0xFFB02930:green?0xFF087366:indigo?0xFF6350B5:blue;
        DWORD tint = !readable?0xFFEEF0F3:warning_?0xFFFDEBEA:green?0xFFE0F5EF:indigo?0xFFEFECFD:0xFFE5F1FF;
        int x = r.left+sx(tool?69:91), side = sx(tool?32:49);
        FillRound(dc,{x-side,cy-side,x+side,cy+side},sx(tool?14:22),tint);
        glyph(dc,icon_,x,cy,sx(tool?38:56),ink);
        int l = r.left+sx(tool?127:178), rr = r.right-sx(informational_?27:75);
        fit(dc,GetText(),{l,cy-fs(tool?38:50),rr,cy+fs(tool?1:3)},fs(tool?24:30),
            !readable?0xFF617084:warning_?0xFF9E282C:0xFF152237,true);
        fit(dc,note_.c_str(),{l,cy+fs(tool?3:8),rr,cy+fs(tool?42:47)},fs(tool?21:23),
            readable?0xFF536277:0xFF657488);
        if (en) glyph(dc,L"arrow",r.right-sx(45),cy,sx(29),hot ? blue : 0xFF607087);
    }
    if (IsFocused() && en) {
        RECT focus = r; ::InflateRect(&focus,-2,-2);
        StrokeRound(dc,focus,radius-1,1.65f,blue);
    }
    return true;
}
