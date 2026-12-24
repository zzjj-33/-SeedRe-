#pragma once
#include <string>
#include "wizard.h"
#include "ui_skin.h"

class CWizardRowUI : public CButtonUI {
public:
    LPCTSTR GetClass() const override { return _T("WizardRow"); }
    void SetAttribute(LPCTSTR name, LPCTSTR value) override;
    bool DoPaint(HDC dc, const RECT& paint, CControlUI* stop) override;
    void Content(const wchar_t* icon, const wchar_t* title,
                 const wchar_t* note, bool active = false, bool warning = false, bool informational = false);
private:
    std::wstring kind_, icon_, note_;
    bool active_ = false, warning_ = false, informational_ = false;
};

class CWizardIconUI : public CControlUI {
public:
    void SetAttribute(LPCTSTR name, LPCTSTR value) override;
    bool DoPaint(HDC dc, const RECT& paint, CControlUI* stop) override;
private:
    std::wstring icon_;
};

namespace wizard {
struct View {
    bool partial = false, staged = false, completed = false;
    bool pe = false, demo = false, loading = false, scanning = false;
    bool usb = false, empty = false, sourceMissing = false, usbSelected = false;
    bool silent = false, encrypted = false, esp = false, verify = false, universal = false;
    bool bootOnly = false, bootKnown = false, installed = false;
    bool canReturn = false, retained = false, portable = false;
    int method = 0, format = 0, cap = 0;
    SaveProblem saveProblem=SaveProblem::None;
    std::wstring path, image, part, partDetail, note, status;
    bool append() const { return method == 3 || method == 4; }
    bool reboot() const { return method == 2; }
    std::wstring settings(Task t) const;
    std::wstring details(Task t) const;
};
struct Item {
    int action;
    const wchar_t* icon;
    const wchar_t* title;
    const wchar_t* note;
    bool enabled = true;
    bool danger = false;
};
const wchar_t* taskTitle(Task t);
Item row(const State& state, const View& view, int index);
void render(CPaintManagerUI& pm, const State& state, const View& view);
std::wstring hint(const State& state, const View& view);
void select(CPaintManagerUI& pm, const wchar_t* name, int choice);
int selection(CPaintManagerUI& pm, const wchar_t* name);
bool checked(CPaintManagerUI& pm, const wchar_t* name);
void check(CPaintManagerUI& pm, const wchar_t* name, bool selected);
void init(CPaintManagerUI& pm);
} // namespace wizard
