// 拆分自 src/gui/main_form.cpp（按职责）：模式切换 / 可用态 / UI 辅助 / 重启。
// 注意：所有 C++ 标准头已通过 main_form.h 在 StdAfx.h 之前 include（PIT-012）。
#include "common/i18n.h"
#include "main_form.h"

#include <shobjidl.h>
#include <shellapi.h>

#include "gui/ui_skin.h"
#include "gui/wizard_view.h"
#include "gui/confirm_dlg.h"
#include "gui/passwd_dlg.h"
#include "gui/imgsearch.h"
#include "app/ops.h"
#include "app/imgsrc.h"
#include "app/universal.h"
#include "app/request_precheck.h"
#include "app/safety.h"
#include "app/selfdiag.h"
#include "app/swapleft.h"
#include "app/pending_task.h"
#include "boot/bcd.h"
#include "boot/grub.h"
#include "boot/uefi.h"
#include "common/bioskey.h"
#include "common/cpucap.h"
#include "common/logger.h"
#include "common/process.h"
#include "common/relocate.h"
#include "common/pathutil.h"  // DriversRoot()
#include "common/selfarch.h"
#include "disk/disk.h"  // IsWinPE()（PIT-214：PE 重启要靠 wpeutil）
#include "common/bioskey.h"   // 厂家名（PIT-211 改机器名）
#include "common/compname.h"  // MakeComputerName / WindowsMajorOfDir  // AppDir()（导出驱动目录用）
#include "common/sysinfo.h"
#include "common/progress.h"
#include "common/units.h"
#include "disk/disk.h"
#include "disk/partinit.h"
#include "gui/initdisk_dlg.h"
#include "wim/wim.h"

using namespace seedrecover;

// ────────────────── 模式切换 / 可用态 ──────────────────

void CMainForm::SetImagePathEdit(const std::wstring& p) {
    CControlUI* pEdit = m_PaintManager.FindControl(_T("ImagePath"));
    if (pEdit) pEdit->SetText(p.c_str());
}

using wizard::Page;
using wizard::Task;

void CMainForm::ClearReview() {
    m_flow.checked = false;
    m_reviewed.clear();
    wizard::check(m_PaintManager,L"Acknowledge",false);
}

void CMainForm::UpdateDefaultNote() {
    auto* note=m_PaintManager.FindControl(L"NoteInput");
    if (!m_backupMode || !note || m_selPart<0 || m_selPart>=(int)m_parts.size()) return;
    if (note->GetText()!=m_defaultNote.c_str()) return;
    const auto& part=m_parts[m_selPart];
    auto title=TimestampDate()+L" ";
    if (!m_pe && part.isSystem && !m_sysDesc.full.empty()) title+=m_sysDesc.full;
    else {
        if (!part.letter.empty()) title+=part.letter+L": ";
        title+=part.label;
    }
    m_defaultNote=title+Tr(L" 备份");
    note->SetText(m_defaultNote.c_str());
}

void CMainForm::OpenTask(Task task) {
    if (m_busy || m_cancelling) return;
    ClearReview();
    m_flow.busy=false;
    m_staged=false;
    m_partial=false;
    m_resultPath.clear();
    m_flow.open(task);
    if (m_defaultPart>=0) {
        wizard::select(m_PaintManager,L"PartitionBox",m_defaultPart);
        m_selPart=wizard::selection(m_PaintManager,L"PartitionBox");
    }
    m_backupMode = task==Task::Backup;
    m_backupCold = m_backupMode && m_pe;
    m_restoreVerifyImage = false;
    m_backupPassword.clear();
    m_searchHits.clear();
    m_backupPath.clear();
    m_wimPath.clear();
    m_cpuCap = 0;
    for (auto id : {L"Silent",L"Universal",L"BootCheck",L"VerifyCheck",L"EspChk"})
        wizard::check(m_PaintManager,id,false);
    wizard::select(m_PaintManager,L"MethodBox",m_backupCold ? 1 : 0);
    wizard::select(m_PaintManager,L"FormatBox",0);
    wizard::select(m_PaintManager,L"CpuCapBox",0);
    InvalidateImageSelection();
    m_defaultNote.clear();
    if (auto* note=m_PaintManager.FindControl(L"NoteInput")) note->SetText(L"");
    UpdateDefaultNote();
    ApplyModeUi();
}

void CMainForm::ShowResult(bool partial,bool staged,const std::wstring& path) {
    if (m_busy || m_cancelling || !m_flow.inTask()) return;
    ClearReview();
    m_flow.busy=false;
    m_flow.visit(Page::Result);
    m_partial=partial;
    m_staged=staged;
    m_resultPath=path;
    UpdateMainAction();
}

void CMainForm::ChangePage(Page page) {
    if (m_busy || m_cancelling) return;
    ClearReview();
    m_flow.busy=false;
    m_flow.visit(page);
    if (!m_flow.inTask()) {
        // Discard outstanding requests and sensitive, task-specific settings.
        m_backupMode=false;
        m_backupCold=false;
        if (m_showUsb) {
            m_showUsb=false;
            PopulatePartitions(m_diskSnapshot);
        }
        m_restoreVerifyImage=false;
        m_backupPassword.clear();
        m_searchHits.clear();
        m_wimPath.clear();
        m_backupPath.clear();
        for (auto id : {L"Silent",L"Universal",L"BootCheck",L"VerifyCheck",L"EspChk"})
            wizard::check(m_PaintManager,id,false);
        InvalidateImageSelection();
    }
    ApplyModeUi();
}

void CMainForm::ApplyModeUi() {
    wizard::init(m_PaintManager);
    if (m_flow.page==Page::File) {
        SetImagePathEdit(ActivePath());
        if (!m_backupMode && !m_wimPath.empty() && m_imageOk && !m_wimListLoading &&
            m_lastLoadedWim!=m_wimPath) LoadWimImages(m_wimPath,m_selImageIndex);
    }
    if (auto* link=m_PaintManager.FindControl(L"SiteLink")) link->SetToolTip(FeedbackUrl());
    UpdateMainAction();
    SetIdleStatus();
    m_PaintManager.Invalidate();
}

wizard::View CMainForm::WizardView() {
    wizard::View v;
    v.pe=m_pe;
    v.portable=m_portable;
    v.loading=m_wimListLoading;
    v.scanning=m_partsScanning;
    v.usb=m_showUsb;
    v.empty=m_parts.empty();
    v.silent=IsSilent();
    v.encrypted=!m_backupPassword.empty();
    v.esp=IsEspChecked();
    v.verify=m_restoreVerifyImage;
    v.universal=IsUniversalChecked();
    v.bootOnly=m_flow.inTask() && (m_flow.task==Task::Boot ||
        (!m_backupMode && wizard::checked(m_PaintManager,L"BootCheck")));
    if (m_backupMode) v.saveProblem=wizard::checkSavePath(
        m_backupPath,BackupSourceRoot(m_parts,m_selPart),v.encrypted);
    v.bootKnown=m_bootUi.valid;
    v.installed=m_bootUi.installed;
    v.canReturn=m_bootUi.valid && m_bootUi.returnOldReady;
    v.retained=m_bootUi.valid && m_bootUi.hasOldSystems;
    v.format=BackupFmt();
    v.method=m_backupMode ? wizard::selection(m_PaintManager,L"MethodBox") : 0;
    v.cap=m_cpuCap;
    v.path=m_backupMode ? wizard::outputPath(m_backupPath,v.encrypted,v.format) : m_wimPath;
    v.completed=m_flow.page==Page::Result;
    v.partial=m_partial;
    v.staged=m_staged;
    if (m_flow.page==Page::Result && !m_resultPath.empty()) v.path=m_resultPath;
    v.status=m_lastStatus;
    if (auto* n=m_PaintManager.FindControl(L"NoteInput")) v.note=n->GetText().GetData();
    if (v.note.empty()) v.note=L"Backup";
    if (const auto* img=SelectedImageDesc())
        v.image=std::to_wstring(m_selImageIndex)+Tr(L" · ")+img->name;
    if (m_selPart>=0 && m_selPart<(int)m_parts.size()) {
        const auto& p=m_parts[m_selPart];
        v.usbSelected=m_selPart<(int)m_partUsb.size() && m_partUsb[m_selPart];
        v.sourceMissing=m_backupMode && BackupSourceRoot(m_parts,m_selPart).empty();
        v.part=v.usbSelected ? L"USB  " : L"";
        v.part+=p.letter.empty() ? Tr(L"无盘符") : p.letter+L":";
        v.part+=std::wstring(Tr(L"  ·  "))+Tr(L"磁盘 ")+std::to_wstring(p.diskIndex)+
            Tr(L" / 分区 ")+std::to_wstring(p.displayNo?p.displayNo:p.partNumber)+
            Tr(L"  ·  ")+FormatGb(p.sizeBytes);
        if (!p.label.empty()) v.part+=Tr(L"  ·  ")+p.label;
        if (m_selPart<(int)m_partModels.size()) v.partDetail=m_partModels[m_selPart];
        if (m_selPart<(int)m_partStyles.size())
            v.partDetail+=Tr(L"  ·  ")+U2W(StyleName(m_partStyles[m_selPart]));
        if (!p.fs.empty()) v.partDetail+=Tr(L"  ·  ")+p.fs;
        if (p.isSystem) v.partDetail+=std::wstring(Tr(L"  ·  "))+Tr(L"当前系统");
    }
    return v;
}

void CMainForm::SetIdleStatus() {
    if (!m_busy && m_flow.page!=Page::Result) SetStatus(wizard::hint(m_flow,WizardView()));
}

void CMainForm::SyncWizardState() {
    m_flow.busy=m_busy.load() || m_cancelling.load();
    const int part=wizard::selection(m_PaintManager,L"PartitionBox");
    const int image=wizard::selection(m_PaintManager,L"ImageIndexBox");
    m_flow.partition=!m_partsScanning && part>=0 && part==m_selPart &&
        part<(int)m_parts.size() && (!m_backupMode || !BackupSourceRoot(m_parts,part).empty());
    m_flow.file=!m_wimListLoading && !ActivePath().empty() &&
        (m_backupMode ? (wizard::checkSavePath(m_backupPath,BackupSourceRoot(m_parts,part),
                        !m_backupPassword.empty())==wizard::SaveProblem::None) : (m_imageOk && m_lastLoadedWim == m_wimPath && SelectedImageDesc() &&
            image>=0 && image<(int)m_imgIdx.size() && m_imgIdx[image]==m_selImageIndex));
    const bool boot=m_flow.task==Task::Boot || wizard::checked(m_PaintManager,L"BootCheck");
    if (m_flow.checked && (m_flow.busy || (boot && (!m_bootUi.valid || m_bootUi.installed)) || m_flow.page!=Page::Review || !m_flow.file ||
        !m_flow.partition || !wizard::checked(m_PaintManager,L"Acknowledge") ||
        m_reviewed!=WizardView().details(m_flow.task))) ClearReview();
}

bool CMainForm::ValidateOptions() {
    auto v=WizardView();
    const wchar_t* error=nullptr;
    if (v.bootOnly && (!v.bootKnown || v.installed))
        error=Tr(L"开机恢复入口已存在或仍在检查，请取消该选项并重新核对。");
    if (m_backupMode && (v.append() || v.reboot()) && (v.encrypted || v.esp))
        error=Tr(L"这种备份方式不支持密码保护和 ESP，请先关闭这两项。");
    if (m_backupMode && v.reboot() && (m_pe || !m_flow.partition || !m_parts[m_selPart].isSystem))
        error=Tr(L"重启后备份只适用于正在运行的 Windows 系统分区。请改选备份方式或来源。");
    if (!error) return true;
    SetStatus(error);
    MessageBoxW(m_hWnd,error,Tr(L"请检查高级选项"),MB_OK|MB_ICONWARNING);
    return false;
}

void CMainForm::UpdateMainAction() {
    if (m_rendering) return;
    m_rendering=true;
    if (!m_flow.busy && m_busy) m_start=std::chrono::steady_clock::now();
    SyncWizardState();
    auto view=WizardView();
    wizard::render(m_PaintManager,m_flow,view);
    m_PaintManager.Invalidate();
    m_rendering=false;
}

// ────────────────── UI 辅助 ──────────────────

// 从界面回读镜像路径（原生 EDIT 才是"真身"，见 PIT-077），同步状态并刷新按钮。
void CMainForm::InvalidateImageSelection() {
    m_imageOk = false;
    m_lastLoadedWim.clear();
    ++m_wimListGen;
    m_wimListLoading = false;
    m_wimRestoreIndex = -1;
    {
        std::lock_guard<std::mutex> lk(m_wimListMu);
        m_wimListDebouncePath.clear();
    }
    ::KillTimer(m_hWnd, 4);
    m_imgIdx.clear();
    m_imgDesc.clear();
    m_selImageIndex = 1;
    if (CComboUI* pCombo = static_cast<CComboUI*>(
            m_PaintManager.FindControl(_T("ImageIndexBox")))) {
        pCombo->RemoveAll();
        pCombo->SetVisible(false);
    }
    if (CControlUI* pNote = m_PaintManager.FindControl(_T("NoteText"))) {
        pNote->SetVisible(true);
        pNote->SetText(Tr(L"（加载镜像后显示）"));
    }
    UpdateMainAction();
}

void CMainForm::SyncImagePathFromUi() {
    if (m_flow.page != Page::File || m_busy || m_rendering) return;
    CControlUI* pEdit = m_PaintManager.FindControl(_T("ImagePath"));
    if (!pEdit)
        return;
    std::wstring p;
    HWND hNative = static_cast<CSkinEditUI*>(pEdit)->GetNativeEditHWND();
    if (hNative) {
        int n = ::GetWindowTextLengthW(hNative);
        if (n > 0) {
            std::wstring buf(static_cast<size_t>(n) + 1, L'\0');
            ::GetWindowTextW(hNative, &buf[0], n + 1);
            buf.resize(static_cast<size_t>(n));
            p = buf;
        }
    }
    if (!hNative) p = pEdit->GetText().GetData();
    std::wstring& active = ActivePath();
    if (p == active)
        return;
    if (p.size()>=2 && p.front()==L'"' && p.back()==L'"') p=p.substr(1,p.size()-2);
    if (p==active) return;
    active = p;
    ClearReview();
    InvalidateImageSelection();
    if (!m_backupMode && !active.empty() && active != m_lastLoadedWim && !wizard::hasExt(active,L".iso") &&
        ImagePathReady(active)) {
        m_lastLoadedWim = active;
        LoadWimImages(active);
        return;  // 已刷新按钮与状态，避免再用通用提示覆盖具体的读取错误。
    }
    SyncFormatFromPath();  // 备份：路径带 .wim/.esd 时自动定格
    UpdateMainAction();
    SetIdleStatus();
}

bool CMainForm::RebootNow() {
    // PIT-214（用户 2026-11-03 实测）：**WinPE 里 ExitWindowsEx 经常"返回成功但不重启"**。
    // PE 优先 wpeutil reboot（官方命令）；正常系统仍走 ExitWindowsEx（不弹"一分钟"提示）；
    // 都不行再 shutdown /r /t 0 /f。全失败时**必须让用户看见**，不能像以前那样静默。
    bool ok = false;
    std::string detail;
    if (seedrecover::IsWinPE()) {
        std::string out;
        const int rc = RunProcess(SysToolPath(L"wpeutil.exe"), L"reboot", out);
        detail += "wpeutil rc=" + std::to_string(rc) + " (" + out + "); ";
        ok = (rc == 0);
    }
    if (!ok) {
        // 正常系统（或 PE 里 wpeutil 不可用）：ExitWindowsEx
        HANDLE hToken = nullptr;
        if (::OpenProcessToken(::GetCurrentProcess(),
                               TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &hToken)) {
            TOKEN_PRIVILEGES tp = {};
            tp.PrivilegeCount = 1;
            if (::LookupPrivilegeValueW(nullptr, SE_SHUTDOWN_NAME,
                                        &tp.Privileges[0].Luid)) {
                tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
                ::AdjustTokenPrivileges(hToken, FALSE, &tp, 0, nullptr, nullptr);
            }
            ::CloseHandle(hToken);
        }
        ::SetLastError(0);
        const BOOL ewe = ::ExitWindowsEx(EWX_REBOOT | EWX_FORCEIFHUNG,
                                         SHTDN_REASON_MAJOR_APPLICATION |
                                             SHTDN_REASON_MINOR_MAINTENANCE |
                                             SHTDN_REASON_FLAG_PLANNED);
        detail += "ExitWindowsEx=" + std::to_string((int)ewe) +
                  " err=" + std::to_string(::GetLastError()) + "; ";
        ok = ewe != FALSE;
    }
    if (!ok) {
        std::string out;
        const int rc = RunProcess(SysToolPath(L"shutdown.exe"),
                                  L"/r /t 0 /f", out);
        detail += "shutdown rc=" + std::to_string(rc) + " (" + out + ")";
        ok = (rc == 0);
    }
    if (ok) {
        LogInfo("reboot: initiated; " + detail);
        return true;
    }
    LogError("reboot: ALL METHODS FAILED; " + detail);
    SetStatus(Tr(L"自动重启没有成功，请手动重启电脑。"));
    MessageBoxW(m_hWnd,
                Tr(L"自动重启没有成功。\n请手动重启电脑（开始菜单 → 重启）。"),
                Tr(L"需要重启"), MB_OK | MB_ICONWARNING);
    return false;
}

bool CMainForm::IsSilent() {
    COptionUI* p =
        static_cast<COptionUI*>(m_PaintManager.FindControl(_T("Silent")));
    return p && p->IsSelected();
}

bool CMainForm::IsEspChecked() {
    COptionUI* p =
        static_cast<COptionUI*>(m_PaintManager.FindControl(_T("EspChk")));
    return p && p->IsSelected();
}

// Progress is in the content area. The whole status line is available on every page.
static std::wstring FitStatusLine(CPaintManagerUI& pm, const std::wstring& s) {
    CControlUI* pStatus = pm.FindControl(_T("StatusText"));
    if (!pStatus) return s;
    RECT rc = pStatus->GetPos();
    int right = rc.right;
    int avail = right - rc.left;
    if (avail <= 16) return s;
    const int px = static_cast<const CSkinLabelUI*>(pStatus)->FontSize();
    HDC hdc = ::GetDC(nullptr);
    if (!hdc) return s;
    std::wstring out = s;
    if (ui_skin::TextW(hdc, s.c_str(), px, false) > avail) {
        const std::wstring ell = L"\x2026";  // …
        const size_t n = s.size();
        const size_t tailLen = (n > 8) ? 8 : 0;
        const std::wstring tail = s.substr(n - tailLen);
        size_t lo = 0, hi = n - tailLen;
        while (lo < hi) {  // 二分：前缀 + … + 尾部 尽量长
            size_t mid = (lo + hi + 1) / 2;
            std::wstring cand = s.substr(0, mid) + ell + tail;
            if (ui_skin::TextW(hdc, cand.c_str(), px, false) <= avail) lo = mid;
            else hi = mid - 1;
        }
        out = s.substr(0, lo) + ell + tail;
        if (ui_skin::TextW(hdc, out.c_str(), px, false) > avail) {  // 尾部本身就放不下
            out = ell;
            for (wchar_t c : s) {
                std::wstring t = out + c;
                if (ui_skin::TextW(hdc, t.c_str(), px, false) > avail) break;
                out.swap(t);
            }
        }
    }
    ::ReleaseDC(nullptr, hdc);
    return out;
}

void CMainForm::SetStatus(const std::wstring& text) {
    // StatusText 是自绘的 CSkinLabelUI（不是 CLabelUI）
    m_lastStatus = text;
    if (m_busy) m_lastStage=text;
    CControlUI* p = m_PaintManager.FindControl(_T("StatusText"));
    if (p) {
        p->SetText(FitStatusLine(m_PaintManager, text).c_str());
        p->SetToolTip(text.c_str());
    }
    if (m_busy) {
        if (m_flow.busy) UpdateElapsedTime();
        if (auto* title=m_PaintManager.FindControl(L"RunningTitle")) {
            title->SetText(text.c_str());
            title->SetToolTip(text.c_str());
        }
    }
    LogInfo(std::string("GUI status: ") + W2U(text));
}

void CMainForm::UpdateElapsedTime() {
    if (!m_busy) return;
    if (auto* status=m_PaintManager.FindControl(L"StatusText")) {
        const auto value=Tr(L"已用时间 ")+ElapsedText();
        status->SetText(value.c_str());
        status->SetToolTip(m_lastStatus.c_str());
    }
}

void CMainForm::ShowProgress(bool show) {
    if (!show) ShowPostProgress(false);
    for (const TCHAR* name : {_T("Progress"), _T("PercentText")}) {
        CControlUI* p = m_PaintManager.FindControl(name);
        if (p && p->IsVisible() != show) p->SetVisible(show);
    }
    // 进度条显隐会改变状态文字的可用宽度 → 把已显示的那条按新宽度重新收放
    if (m_busy) UpdateElapsedTime();
    else if (!m_lastStatus.empty()) {
        CControlUI* p = m_PaintManager.FindControl(_T("StatusText"));
        if (p) p->SetText(FitStatusLine(m_PaintManager, m_lastStatus).c_str());
    }
}

void CMainForm::ShowPostProgress(bool show) {
    CRoundProgressUI* p = static_cast<CRoundProgressUI*>(
        m_PaintManager.FindControl(_T("PostProgress")));
    if (p && p->IsVisible() != show) p->SetVisible(show);
    m_postBusy = show;
    if (show) {
        m_postPulse = 0;
        if (p) p->SetValue(0);
        SetTimer(m_hWnd, 3, 120, nullptr);
    } else {
        KillTimer(m_hWnd, 3);
        if (p) p->SetValue(0);
    }
}

void CMainForm::SetProgress(int pct) {
    CRoundProgressUI* p =
        static_cast<CRoundProgressUI*>(m_PaintManager.FindControl(_T("Progress")));
    if (p) p->SetValue(pct);
    // 百分比文字一起更新 —— 用户 2026-09-23 反馈："跑的过程中少了百分比" ✓。
    // 以前只有 OnTaskComplete 里写 PercentText（所以完成时 100% 正常、中途是空的），
    // 而且上一轮的 100% 会残留下来（看着像进度条旁边一个奇怪的字符）。
    // 0 → 清空，任务一开始就把旧值抹掉。
    CControlUI* pPct = m_PaintManager.FindControl(_T("PercentText"));
    if (pPct)
        pPct->SetText(pct > 0 ? (std::to_wstring(pct) + L"%").c_str() : L"");
}
