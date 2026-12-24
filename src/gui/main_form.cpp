// 主窗口实现。Phase 5：CLI 逻辑经 app/ops 共享层桥接到 GUI。
// 注意：所有 C++ 标准头已通过 main_form.h 在 StdAfx.h 之前 include（PIT-012）。
#include "common/i18n.h"
#include "main_form.h"
#include "worker_cancel.h"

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
#include "app/shortcut.h"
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
#include "common/update.h"
#include "common/vss.h"
#include "disk/disk.h"
#include "disk/partinit.h"
#include "gui/initdisk_dlg.h"
#include "gui/dialog_text.h"
#include "gui/iso_progress_dlg.h"
#include "gui/main_skin_metrics.h"
#include "wim/wim.h"

#include <cmath>
#include <cstdlib>
#include <cwctype>

using namespace seedrecover;


// 下列小工具被拆分后的多个 TU 共用，故为 CMainForm 的 class static
// （定义留在本文件，声明在 main_form.h）。其余只用单文件的小工具留在各分段内。

// 分区行容量列用整数 GB（老界面观感："28 / 89 GB"、"可用 61 GB"）
std::wstring CMainForm::FormatGb(uint64_t bytes) {
    wchar_t buf[48];
    swprintf(buf, 48, L"%.0f GB", (double)bytes / kGiB);
    return buf;
}

std::wstring CMainForm::TimestampName() {
    SYSTEMTIME st;
    GetLocalTime(&st);
    wchar_t buf[40];
    swprintf(buf, 40, L"%04u%02u%02u-%02u%02u%02u", st.wYear, st.wMonth,
             st.wDay, st.wHour, st.wMinute, st.wSecond);
    return buf;
}

// 只有日期：YYYYMMDD（备份的镜像信息与默认文件名用，用户规格 2026-09-21）。
std::wstring CMainForm::TimestampDate() {
    SYSTEMTIME st;
    GetLocalTime(&st);
    wchar_t buf[16];
    swprintf(buf, 16, L"%04u%02u%02u", st.wYear, st.wMonth, st.wDay);
    return buf;
}

// ────────────────── 基础 ──────────────────

CMainForm::CMainForm() : m_lastProgressPost(std::chrono::steady_clock::now()) {}
CMainForm::~CMainForm() {
    if (m_tipHwnd) { ::DestroyWindow(m_tipHwnd); m_tipHwnd = NULL; }
    if (m_worker.joinable()) {
        m_cancel = true;
        m_worker.join();
    }
    // 停止镜像子列表后台线程；若它正阻塞在网络文件上，这里最多等该一次读取结束。
    {
        std::lock_guard<std::mutex> lk(m_wimListMu);
        m_wimListStop = true;
        m_wimListPendingPath.clear();
    }
    m_wimListCv.notify_all();
    if (m_wimListWorker.joinable()) m_wimListWorker.join();
    if (m_bootStatusWorker.joinable()) m_bootStatusWorker.join();
    if (m_isoProgress) {
        CloseIsoExtractProgress(m_isoProgress);
        m_isoProgress = nullptr;
    }
    // 启动后置工作线程（问题 2）：它只做 diag/收集/枚举，无取消位，等它收手
    //（正常毫秒级；插了慢速 USB2 盘时最坏等于原来 InitWindow 阻塞的那段）。
    if (m_startWorker.joinable()) m_startWorker.join();
}

CDuiString CMainForm::GetSkinFolder() { return _T("skin\\"); }
CDuiString CMainForm::GetSkinFile()  {
    // 交给 builder 的是**已按词典翻译的整段 XML**（builder 认 "<" 开头的字符串，
    // 见 UIDlgBuilder.cpp）；读不到/无译文时回退原文件名，行为与改动前一致。
    std::wstring xml = seedrecover::LoadSkinXml(L"main.xml");
    if (!xml.empty()) {
        const main_skin::Scale3 s = main_skin::Scale();
        xml = main_skin::ScaleSkinXml(xml, s.x, s.y, s.font);
        return CDuiString(xml.c_str());
    }
    return _T("main.xml");
}
LPCTSTR CMainForm::GetWindowClassName() const { return _T("SeedRecoverUI"); }

void CMainForm::InitWindow() {
    // 日志根（PIT-104/105）：一般=程序目录；软件在系统盘时=<数据盘>\SeedRecover
    //（还原/重装系统盘后日志仍留存）。LogInit 必须在第一条 StartupPhase 之前
    //（阶段耗时日志靠它落盘）。
    std::wstring logsDir = seedrecover::LogBaseDir() + L"\\logs";
    CreateDirectoryW(logsDir.c_str(), nullptr);
    LogInit(logsDir);
    ProgressInit(logsDir);
    // 日志归纳已移到界面显示后的 StartupLazyWork（2026-11-30）：旧版本/
    // 救援层留下的日志可能很多，不能在首次出界面前同步搬。收集器依赖它先跑，
    // 因此仍放在 lazy 线程的最前面。
    seedrecover::StartupPhase("InitWindow");
    LogInfo("GUI InitWindow");
    {
        // 单文件外层刚刚的缓存命中方式（reuse-quick/reuse-verify/extract）。
        // 只读环境变量，不做任何额外探测；非单文件启动时不存在此行。
        wchar_t cacheDiag[512] = {};
        if (::GetEnvironmentVariableW(L"ZJ_PORTABLE_CACHE", cacheDiag, 512) > 0)
            LogInfo("portable cache: " + seedrecover::W2U(cacheDiag));
    }
    {
        // 单文件从外层进程启动到 GUI 建立窗口的墙钟时间（含解包/校验/杀软扫描）。
        wchar_t t0[32] = {};
        if (::GetEnvironmentVariableW(L"ZJ_PORTABLE_T0", t0, 32) > 0) {
            const unsigned long long start = _wcstoui64(t0, nullptr, 10);
            const unsigned long long now = GetTickCount64();
            if (start && now >= start)
                LogInfo("portable first-frame: " +
                        std::to_string(now - start) + " ms since container start");
        }
    }
    {
        const main_skin::Scale3 s = main_skin::Scale();
        LogInfo("GUI ui-scale x=" + std::to_string(s.x) + " y=" +
                std::to_string(s.y) + " font=" + std::to_string(s.font) +
                " window=" + std::to_string(main_skin::W()) + "x" +
                std::to_string(main_skin::H()));
    }
    {
        RECT wr{}, cr{};
        ::GetWindowRect(m_hWnd, &wr);
        ::GetClientRect(m_hWnd, &cr);
        HDC dc = ::GetDC(m_hWnd);
        const int dpi = dc ? ::GetDeviceCaps(dc, LOGPIXELSX) : 0;
        if (dc) ::ReleaseDC(m_hWnd, dc);
        LogInfo("GUI actual-window=" + std::to_string(wr.right - wr.left) + "x" +
                std::to_string(wr.bottom - wr.top) + " client=" +
                std::to_string(cr.right - cr.left) + "x" +
                std::to_string(cr.bottom - cr.top) +
                " dpi=" + std::to_string(dpi));
    }
    // 支持把 .esd/.wim 直接拖进窗口（第一步的输入框）。原生 EDIT 子窗口由
    // CSkinEditUI 转投到这里（见 ui_skin.cpp::EnsureDropTarget），窗口空白处
    // 则由本窗口直接接收。
    ::DragAcceptFiles(m_hWnd, TRUE);
    // 本 exe 是 requireAdministrator（高完整性），而拖放源「资源管理器」是
    // 普通权限 → UIPI 会拦下拖放相关消息，表现为「拖进去没反应」。按微软
    // 官方做法放行这三个消息（0x0049 = WM_COPYGLOBALDATA，OLE 拖放用）。
    ::ChangeWindowMessageFilterEx(m_hWnd, WM_DROPFILES, MSGFLT_ALLOW, nullptr);
    ::ChangeWindowMessageFilterEx(m_hWnd, WM_COPYDATA, MSGFLT_ALLOW, nullptr);
    ::ChangeWindowMessageFilterEx(m_hWnd, 0x0049, MSGFLT_ALLOW, nullptr);
    m_sysDesc = seedrecover::DescribeRunningSystem();  // 备份信息/默认文件名要用
    // ⚠️ 问题 2（用户 2026-10-12 规格："插了 USB2 盘要等 20 秒才出界面，
    // 检查请挪到界面显示之后"）：**这里不再做任何可能被慢盘卡住的事** ——
    // 写 diag/list、收部署痕迹、清理散件、枚举磁盘全部搬到界面显示之后的
    // 后台线程（WM_STARTUP_LAZY），只留"立即出界面"必需的初始化。
    // 分区下拉在后台枚举完成前显示占位文案（下面 WM_PARTS_READY 回填）。
    m_pe=seedrecover::IsWinPE();
    m_portable=seedrecover::IsPortableRuntime();
    ApplyModeUi();
    // RefreshBootMenuBtn 会查固件/BCD，挪到界面显示后的 WM_STARTUP_LAZY
    // （2026-11-30）：不要在首帧之前阻塞。
    SetTimer(m_hWnd, 2, 500, nullptr);  // 路径输入兜底同步（见 WM_TIMER/wParam==2）
    m_tipHwnd = ::CreateWindowEx(0, TOOLTIPS_CLASS, NULL,
        WS_POPUP | TTS_NOPREFIX | TTS_ALWAYSTIP,
        CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT,
        m_hWnd, NULL, ::GetModuleHandle(NULL), NULL);
    if (m_tipHwnd) {
        // cbSize 必须用 V1 尺寸：本 exe 无 comctl32 v6 清单（PIT-018）→ 跑 v5，
        // 而 MinGW 的 TOOLINFOW 多带一个 v6 才有的 void* lpReserved（sizeof=72），
        // v5 只认 V1/V2 尺寸 → 传 sizeof(TOOLINFO) 会被拒，TTM_ADDTOOL 返回 FALSE。
        m_tipInfo.cbSize = TTTOOLINFO_V1_SIZE;
        m_tipInfo.uFlags = 0;
        m_tipInfo.hwnd = m_hWnd;
        m_tipInfo.uId = 1;
        m_tipInfo.lpszText = const_cast<LPTSTR>(_T(""));
        m_tipInfo.rect = {0, 0, 0, 0};
        ::SendMessage(m_tipHwnd, TTM_ADDTOOL, 0, (LPARAM)&m_tipInfo);
        ::SendMessage(m_tipHwnd, TTM_SETMAXTIPWIDTH, 0, 300);
    }
    // 救援层失败回执检查（用户 2026-10-04 规格 2）：**等后台收集跑完再查**
    //（它要扫 logs\collected 里的回执，早了会漏）—— 见 StartupLazyWork 末尾。
    seedrecover::StartupPhase("InitWindow-ui");
    ::PostMessage(m_hWnd, WM_STARTUP_LAZY, 0, 0);
}

// 跨 DPI 显示器移动：经典 Duilib 没有自动重排，皮肤 XML 在加载时就按比例
// 固化了坐标/字号。这里按新 DPI 重新构建控件树；CMainForm 的业务成员不随
// 控件销毁，重建后把用户可见的输入/选择恢复回去。只在空闲时执行。
void CMainForm::ReloadSkinForDpi(int dpi, const RECT& suggested) {
    if (m_busy || m_cancelling || !::IsWindowEnabled(m_hWnd))
        return;
    const bool backup = m_backupMode;
    const bool silent = IsSilent();
    const bool esp = IsEspChecked();
    const bool universal = IsUniversalChecked();
    const bool boot = wizard::checked(m_PaintManager,L"BootCheck");
    const int method = wizard::selection(m_PaintManager,L"MethodBox");
    const int fmt = backup ? BackupFmt() : 1;
    const int cpu = [this]() {
        CComboUI* p = static_cast<CComboUI*>(
            m_PaintManager.FindControl(_T("CpuCapBox")));
        return p ? p->GetCurSel() : -1;
    }();
    std::wstring note, status;
    if (CControlUI* p = m_PaintManager.FindControl(_T("NoteInput")))
        note = p->GetText().GetData();
    if (CControlUI* p = m_PaintManager.FindControl(_T("StatusText")))
        status = p->GetText().GetData();
    const std::wstring active = ActivePath();
    const bool imageOk = m_imageOk;
    int imageIndex = m_selImageIndex;
    uint32_t selDisk = 0, selPart = 0;
    bool hasSel = false;
    if (m_selPart >= 0 && (size_t)m_selPart < m_parts.size()) {
        selDisk = m_parts[(size_t)m_selPart].diskIndex;
        selPart = m_parts[(size_t)m_selPart].partNumber;
        hasSel = true;
    }

    main_skin::Scale3 scale = main_skin::ScaleForDpi(dpi);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (::GetMonitorInfoW(::MonitorFromWindow(m_hWnd, MONITOR_DEFAULTTONEAREST),
                          &mi)) {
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
    main_skin::SetScale(scale);

    // 清掉旧 DPI 的字体/图片缓存；控件树的删除由 AttachDialog 延迟处理。
    // 先清空旧控件名字：延迟删除时 ReapObjects 会按名字从 name hash 移除，
    // 若新旧控件同名，会把刚注册的新控件删掉（实测分区下拉/主按钮失效）。
    std::function<void(CControlUI*)> clearNames = [&](CControlUI* c) {
        if (!c) return;
        if (auto* container = dynamic_cast<CContainerUI*>(c)) {
            for (int i = 0; i < container->GetCount(); ++i)
                clearNames(container->GetItemAt(i));
        }
        c->SetName(_T(""));
    };
    clearNames(m_PaintManager.GetRoot());
    m_PaintManager.RemoveAllFonts();
    m_PaintManager.RemoveAllImages();
    m_PaintManager.RemoveAllDefaultAttributeList();
    m_PaintManager.RemoveAllWindowCustomAttribute();
    m_PaintManager.RemoveAllOptionGroups();

    CDialogBuilder builder;
    CControlUI* root = builder.Create(GetSkinFile().GetData(), 0, this,
                                      &m_PaintManager);
    if (!root) {
        LogError("DPI reload: skin build failed; keeping window size");
        return;
    }
    m_PaintManager.AttachDialog(root);
    // AttachDialog 把 name hash 重置为 0 桶；必须恢复后重新登记控件名。
    m_PaintManager.RefreshControlNames();
    // 新皮肤 XML 默认选中还原页，会触发 SELECTCHANGED 把模式改回 restore；
    // 显式恢复用户原来的页签，再按该模式绑定控件。
    m_backupMode = backup;
    ClearReview();
    if (m_flow.page==wizard::Page::Review || m_flow.page==wizard::Page::Advanced)
        m_flow.visit(wizard::Page::Partition);
    const int w = main_skin::W(), h = main_skin::H();
    RECT target = suggested;
    if (target.right - target.left <= 0 || target.bottom - target.top <= 0)
        target = {suggested.left, suggested.top, suggested.left + w,
                  suggested.top + h};
    ::SetWindowPos(m_hWnd, nullptr, target.left, target.top, w, h,
                   SWP_NOZORDER | SWP_NOACTIVATE);
    HRGN rgn = ::CreateRoundRectRgn(0, 0, w + 1, h + 1,
                                    main_skin::CornerDiameter(),
                                    main_skin::CornerDiameter());
    if (::SetWindowRgn(m_hWnd, rgn, TRUE) == 0)
        ::DeleteObject(rgn);

    ApplyModeUi();
    if (!active.empty())
        SetImagePathEdit(active);
    if (!backup && imageOk && !active.empty() && m_flow.page!=wizard::Page::Result)
        LoadWimImages(active, imageIndex);
    if (!m_partsScanning) PopulatePartitions(m_diskSnapshot);
    if (hasSel) {
        if (auto* pCombo = static_cast<CPartitionComboUI*>(
                m_PaintManager.FindControl(_T("PartitionBox")))) {
            for (size_t i = 0; i < m_parts.size(); ++i) {
                if (m_parts[i].diskIndex == selDisk &&
                    m_parts[i].partNumber == selPart) {
                    wizard::select(m_PaintManager,L"PartitionBox",static_cast<int>(i));
                    m_selPart = pCombo->GetCurSel();
                    break;
                }
            }
        }
    }
    wizard::check(m_PaintManager,L"Silent",silent);
    wizard::check(m_PaintManager,L"Universal",universal);
    wizard::check(m_PaintManager,L"BootCheck",boot);
    wizard::check(m_PaintManager,L"VerifyCheck",m_restoreVerifyImage);
    if (backup) {
        wizard::check(m_PaintManager,L"EspChk",esp);
        wizard::select(m_PaintManager,L"FormatBox",fmt);
        wizard::select(m_PaintManager,L"CpuCapBox",cpu);
        wizard::select(m_PaintManager,L"MethodBox",method);
        if (CControlUI* p = m_PaintManager.FindControl(L"NoteInput")) p->SetText(note.c_str());
    }
    UpdateMainAction();
    if (!status.empty() && (!m_flow.inTask() || m_flow.page==wizard::Page::Result)) SetStatus(status);
    else SetIdleStatus();
    LogInfo("DPI reload: dpi=" + std::to_string(dpi) +
            " size=" + std::to_string(w) + "x" + std::to_string(h) +
            " mode=" + (backup ? "backup" : "restore"));
}

void CMainForm::RunTask(const std::wstring& status, bool indeterminate,
                        TaskWorkFn work, std::function<void(int)> done) {
    if (m_busy) return;
    m_busy = true;
    m_cancel = false;
    m_taskDone = std::move(done);
    m_lastStage = status;
    m_start = std::chrono::steady_clock::now();
    SetStatus(status);
    if (indeterminate) {
        ShowProgress(false);
        ShowPostProgress(true);
    } else {
        ShowPostProgress(false);
        SetProgress(0);
        ShowProgress(true);
    }
    SetTimer(m_hWnd, 1, 1000, nullptr);
    UpdateMainAction();
    if (m_worker.joinable()) m_worker.join();
    try {
        m_worker = std::thread([this, work = std::move(work)] {
            auto progress = [this](int pct, const std::wstring& text) -> bool {
                if (m_cancel.load()) return false;
                auto* p = new (std::nothrow) std::wstring(text);
                if (!p) return !m_cancel.load();
                const UINT msg = pct >= 0 ? WM_PROGRESS_UPDATE : WM_TASK_STATUS;
                if (!::PostMessageW(m_hWnd, msg,
                                    pct >= 0 ? (WPARAM)pct : (WPARAM)0,
                                    (LPARAM)p)) {
                    delete p;
                    return false;
                }
                return !m_cancel.load();
            };
            int rc = 1;
            try {
                rc = work(progress);
            } catch (...) {
                rc = 1;
            }
            ::PostMessageW(m_hWnd, WM_GENERIC_DONE, (WPARAM)rc, 0);
        });
    } catch (...) {
        LogError("GUI: unable to create generic task worker");
        // Keep the same completion path so the page-specific callbacks also
        // clear pending flags (e.g. partition enumeration).
        OnGenericTaskDone(1);
        if (!m_busy) SetStatus(Tr(L"线程创建失败"));
    }
}

LRESULT CMainForm::OnGenericTaskDone(WPARAM wParam) {
    if (m_worker.joinable()) m_worker.join();
    m_busy = false;
    KillTimer(m_hWnd, 1);
    ShowProgress(false);
    ShowPostProgress(false);
    UpdateMainAction();
    if (!m_cancelling) SetIdleStatus();
    auto done = std::move(m_taskDone);
    m_taskDone = {};
    if (done) done((int)wParam);
    return 0;
}

// ────────────────── 启动后置工作（问题 2，2026-10-12）──────────────────
// 用户规格：插着 USB2 盘时启动要等 20 秒才出界面 → 把 diag/list 写入、部署
// 痕迹收集、散件清理、磁盘枚举**全部挪到界面显示之后**，且在后台线程做。
// 界面侧只做"必须立刻有"的事；分区下拉期间显示 PartLoadingText 占位。
void CMainForm::StartupLazyWork(bool showUsb, unsigned gen) {
    const std::wstring logsDir = seedrecover::LogBaseDir() + L"\\logs";
    // 上次进程被强杀时可能留下 WMI 卷影；没有标记时只做一次文件存在性检查。
    vss::CleanupPendingWmiSnapshot();
    // 先把旧日志/救援层日志归纳到统一日志家（PIT-156）。它可能扫多个分区，
    // 但这里已经是后台线程；必须早于 diag/collect，否则收集器会先清源目录。
    {
        const std::string mig = seedrecover::MigrateLogsToLogHome();
        if (!mig.empty()) seedrecover::LogInfo(mig);
    }
    // 磁盘表**只枚举一次**，diag/list/收集/填下拉共用 —— 一次枚举要对每个
    // PhysicalDriveN 开句柄发 IOCTL，慢盘上每次都能卡几秒，过去这里
    // diag(1) + list(1) + 收集(每盘符 1) + 填下拉(1) 各来一遍。
    seedrecover::StartupPhase("lazy-start");
    std::vector<DiskInfo> disks = seedrecover::EnumerateDisks(showUsb);
    seedrecover::StartupPhase("enumerate-disks");  // 问题 2 的关键计时点
    seedrecover::WriteDiagFiles(logsDir, &disks);
    seedrecover::CollectDeployArtifacts(logsDir + L"\\collected", 0, &disks);
    seedrecover::StartupPhase("diag+collect");
    // PIT-137（用户 2026-10-08 规格）：每次运行"收完即清"——黑匣子已进
    // logs\collected，各盘根的散件立即清掉。契约/引导文件不动。
    seedrecover::CleanupStrayLogs();
    seedrecover::StartupPhase("cleanup-stray");
    // beta.14（PIT-241）：旧版装过菜单的机器，启动时把 menu.lst 标题/内核参数与
    // BCD 描述自愈成当前文案（"SeedRecovery Environment" → SeedRecover），避免
    // 旧条目一直留着或与新版并存。没装过则完全不写盘。
    for (const std::wstring& drv :
         {seedrecover::SystemDrive(), seedrecover::FindDataDrive()}) {
        std::string rlog;
        seedrecover::RefreshBootLayerNames(drv, seedrecover::ExeDir(), rlog);
        if (!rlog.empty()) seedrecover::LogInfo("boot-name refresh: " + rlog);
    }
    seedrecover::StartupPhase("boot-name-refresh");
    // PIT-258（现场 2026-11-10）：Win11 覆盖成 Win10 后，BCD 菜单仍显示旧版本名
    // （还原时 BCD "已有效"就跳过 bcdboot，description 留旧值）。这里在还原后的
    // 系统上自愈：只改"版本词写错"的条目，用户自定义名字不动。
    {
        std::string olog;
        seedrecover::BcdSyncOsDescription(olog);
        if (!olog.empty()) seedrecover::LogInfo("os-name sync: " + olog);
    }
    // beta.14（PIT-243）：还原会把 C:\ 的启动载荷与 \Boot\BCD 里的启动项一起覆盖。
    // 救援层已把载荷写回新系统根并留 bcd=pending 标记，这里补建 BCD 条目；
    // 成功改 bcd=done、失败保留 pending（下次启动重试，日志留痕）。
    {
        std::string mlog;
        if (!seedrecover::EnsureMenuAfterRestore(mlog) && !mlog.empty())
            mlog += "menu-redeploy: result FAILED (retry next start)\n";
        if (!mlog.empty()) seedrecover::LogInfo("menu-redeploy: " + mlog);
    }
    seedrecover::StartupPhase("menu-redeploy");
    // 回主线程填分区下拉（lParam 所有权交给 handler，由它 delete）。
    auto* out = new std::vector<DiskInfo>(std::move(disks));
    if (!::PostMessage(m_hWnd, WM_PARTS_READY, (WPARAM)gen, (LPARAM)out)) {
        delete out;
        return;
    }
    // 收集完成后再查救援层失败回执（依赖 logs\collected）。
    ::PostMessage(m_hWnd, WM_CHECK_RESCUE, 0, 0);
    // Single-file update check runs after the first frame and after the normal
    // startup diagnostics; it never blocks the UI and never starts a download.
    CheckUpdatesInBackground();
}

// ────────────────── pre-message filter：Ctrl+Tab 切模式 ──────────────────
// WindowImplBase::OnCreate 已把 this 注册为 pre-message filter
//（WinImplBase.cpp:275），虚分派先到本覆写；这里只新增拦 Ctrl+Tab，
// 其余原样转交基类（保持 ESC 关窗等既有行为）。
// 裸 Tab 不拦（保持焦点循环）；忙碌时只吞不切 —— Notify 对忙时
// SELECTCHANGED 早退（main_form.cpp:737），切了会造成「Tab 变了、模式没变」。
LRESULT CMainForm::MessageHandler(UINT uMsg, WPARAM wParam, LPARAM lParam,
                                  bool& bHandled) {
    bHandled = false;
    if (uMsg==WM_KEYDOWN && wParam==VK_RETURN &&
        m_PaintManager.GetFocus()==m_PaintManager.FindControl(L"MainAction")) {
        bHandled=true;
        return 0;
    }
    if (uMsg == WM_KEYDOWN && wParam == VK_TAB &&
        (::GetKeyState(VK_CONTROL) & 0x8000)) {
        bHandled = true;  // 吞掉 → PreMessageHandler 提前返回，不再 SetNextTabControl
        if (!m_busy) ChangePage(wizard::Page::Home);
        return 0;
    }
    return WindowImplBase::MessageHandler(uMsg, wParam, lParam, bHandled);
}

// ────────────────── HandleMessage（worker 线程安全回调） ──────────────────

LRESULT CMainForm::HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam) {
    if ((msg == WM_MEASUREITEM || msg == WM_DRAWITEM) &&
        HandleMenuMessage(msg, wParam, lParam))
        return TRUE;
    // Starting work requires the explicit review checkbox and action button.
    if (msg == WM_KEYDOWN && wParam == VK_RETURN) {
        CControlUI* pFocus = m_PaintManager.GetFocus();
        if (pFocus && _tcscmp(pFocus->GetName(), _T("MainAction")) == 0)
            return 0;
    }
    if (msg == WM_MOUSELEAVE || msg == WM_MOUSEMOVE)
        HandleTooltipMessage(msg, wParam, lParam);  // 不消费，仍交基类
    if ((msg == WM_COMMAND && HIWORD(wParam) == EN_SETFOCUS) ||
        msg == WM_OPEN_PICK_MENU ||
        (msg == WM_COMMAND && HIWORD(wParam) == EN_CHANGE))
        return HandleImagePathEditMessage(msg, wParam);
    if (msg == WM_TIMER && wParam == 4) {
        DispatchWimListRequest();
        return 0;
    }
    if (msg == WM_TIMER && wParam >= 1 && wParam <= 3)
        return HandleTimerMessage(wParam);
    if (msg == WM_TASK_STATUS) {
        if (lParam) {
            m_lastStage = *reinterpret_cast<std::wstring*>(lParam);
            delete reinterpret_cast<std::wstring*>(lParam);
            SetStatus(m_lastStage);
        }
        return 0;
    }
    if (msg == WM_GENERIC_DONE) return OnGenericTaskDone(wParam);
    if (msg == WM_PROGRESS_UPDATE) {
        // 防御（PIT-096）：lParam 是 worker new 的 std::wstring*，正常永不为 0；
        // 为 0 = 消息撞车/异常投递，必须丢弃 —— 解引用空指针就是 2026-09-30
        // 用户实测的崩溃点（read address 0x8）。已另有消息重编号根治撞车。
        if (lParam) {
            OnProgressUpdate((int)wParam, *reinterpret_cast<std::wstring*>(lParam));
            delete reinterpret_cast<std::wstring*>(lParam);
        } else {
            LogWarn("progress msg with null lParam ignored (msg=" +
                    std::to_string((unsigned)msg) + " wParam=" +
                    std::to_string((unsigned long long)wParam) + ")");
        }
        return 0;
    }
    if (msg == WM_IMAGE_PATH_UPD) {
        // 复制镜像完成 → worker 交回副本路径（所有权随消息转移，PIT-096 同款防御）。
        if (lParam) {
            OnImagePathUpdated(*reinterpret_cast<std::wstring*>(lParam));
            delete reinterpret_cast<std::wstring*>(lParam);
        }
        return 0;
    }
    if (msg == WM_TASK_COMPLETE) {
        OnTaskComplete((int)wParam);
        return 0;
    }
    if (msg == WM_SUPPORT_DONE) {
        OnSupportDone(reinterpret_cast<seedrecover::SupportBundle*>(lParam));
    }
    if (msg == WM_CHECK_RESCUE) {
        ShowRescueFailureNotice();
        ShowMenuRescueNotice();
        ShowSafeBootExitNotice();
        ShowPendingTaskNotice();
    }
    if (msg == WM_UPDATE_AVAILABLE) return OnUpdateAvailable(wParam, lParam);
    if (msg == WM_STARTUP_LAZY) {
        // 界面已显示：先刷新「安装到启动」状态（走后台快照，不再同步查 BCD），
        // 再起后台线程做 diag/收集/清理/枚举（见 StartupLazyWork）。
        RefreshBootMenuBtn();
        // 2026-12-05：修复被旧镜像/旧版本写错的桌面快捷方式目标（例如
        // x86 系统还原 x64 后误指 Program Files (x86)）。只处理已安装在
        // Program Files\SeedRecover 的现有快捷方式，不新建、不碰其他程序。
        {
            std::string slog;
            const std::wstring uiExe =
                seedrecover::ExeDir() + L"\\SeedRecoverUI.exe";
            const int fixed = RepairDesktopShortcuts(uiExe, seedrecover::ExeDir(), slog);
            if (fixed > 0 || !slog.empty()) {
                LogInfo("shortcut repair: fixed=" + std::to_string(fixed) +
                        (slog.empty() ? std::string() : "\n" + slog));
            }
        }
        if (!m_startWorker.joinable()) {
            const bool showUsb = m_showUsb;
            const unsigned gen = ++m_partsGen;
            m_startWorker =
                std::thread([this, showUsb, gen] { StartupLazyWork(showUsb, gen); });
        }
        return 0;
    }
    if (msg == WM_BOOT_STATUS_READY) {
        ApplyBootMenuStatus(
            reinterpret_cast<seedrecover::BootMenuUiSnapshot*>(lParam));
        return 0;
    }
    if (msg == WM_WIM_LIST_DONE) {
        ApplyWimListResult(reinterpret_cast<seedrecover::WimListResult*>(lParam),
                           (unsigned)wParam);
        return 0;
    }
    if (msg == WM_PARTS_READY) {
        // 后台枚举完成 → 回主线程填分区下拉（handler 接管指针所有权）。
        auto* disks = reinterpret_cast<std::vector<DiskInfo>*>(lParam);
        if (disks) {
            if ((unsigned)wParam == m_partsGen) {
                PopulatePartitions(*disks);
                RefreshBootMenuBtn();  // 分区表已就绪，更新「已安装」提示里的目标盘
            } else {
                LogInfo("GUI: stale disk enumeration ignored");
            }
            delete disks;
        }
        return 0;
    }
    if (msg == WM_RETRY_DONE) return OnRetryDone(wParam, lParam);
    if (msg == WM_MENU_DONE) {
        // 装/删菜单 worker 完成（2026-10-18）：wParam=rc, lParam=install(0/1)。
        OnMenuDone((int)wParam, lParam != 0);
        return 0;
    }
    if (msg == WM_MENU_SCAN_DONE) {
        // 「安装到启动」扫描完成（2026-10-28）：wParam=1 表示可在救援层直接还原。
        OnMenuScanDone(wParam != 0);
        return 0;
    }
    if (msg == WM_SKIN_EMPTY_PARTITION) {
        // 分区下拉为空时被点击（2026-10-20）：直接打开发分区向导。
        if (!m_busy && !m_backupMode && !WizardView().bootOnly && !m_partsScanning && m_parts.empty() &&
            m_flow.page==wizard::Page::Partition) OpenInitDiskWizard();
        return 0;
    }
    if (msg == WM_PART_INIT_DONE) return OnInitPartDone(wParam);
    if (msg == WM_FIXBOOT_DONE) return OnFixBootDone(wParam);
    if (msg == WM_CONSOLIDATE_DONE) { OnConsolidateDone((int)wParam); return 0; }
    if (msg == WM_ISO_EXTRACT_DONE)
        return OnIsoExtractDone(wParam, lParam);
    if (msg == WM_VERIFY_DONE) return OnVerifyDone(wParam);
    if (msg == WM_PENDING_CHECKED) { OnPendingTaskChecked((int)wParam); return 0; }
    if (msg == WM_PENDING_ARMED) { OnPendingTaskArmed((int)wParam); return 0; }
    if (msg == WM_RESTORE_PREFLIGHT) { OnRestorePreflight(); return 0; }
    if (msg == WM_FIXBOOT_TARGETS_READY) { OnFixBootTargetsReady(); return 0; }
    if (msg == WM_CLEANUP_STATUS) {
        auto* note = reinterpret_cast<std::wstring*>(lParam);
        if (note) { SetStatus(*note); delete note; }
        return 0;
    }
    if (msg == WM_SR_QUERY_BUSY) {
        // 新实例问「你在忙吗」——忙则不让它关掉本进程（见 instance_dlg.cpp）。
        return m_busy ? 1 : 0;
    }
    if (msg == WM_DROPFILES) {
        HandleDroppedFiles(wParam);
        return 0;
    }
    if (msg == WM_DESTROY) {
        // 关键：经典 Duilib 的 WindowImplBase 销毁窗口后**不会**结束消息循环
        // （它只做 m_pm 的清理），必须自己 PostQuitMessage，否则
        // CPaintManagerUI::MessageLoop() 永不返回 → 进程变成「没有窗口但还活着」
        // 的僵尸：任务栏看不见、但单实例互斥量仍被占用，于是下次启动只会走到
        // 「已有程序在运行」流程，且等满 WaitForSingleObject 的 5s 超时才继续。
        // 修复前实测：PostMessage(WM_CLOSE) 后窗口立刻消失、进程 6s 后仍在。
        ::PostQuitMessage(0);
    }
    if (msg == WM_CLOSE && m_busy) {
        // 关闭请求来自别处（新实例的 PostMessage(WM_CLOSE)、Alt+F4、任务栏菜单等）。
        // 任务执行中直接销毁窗口会连 worker 一起杀掉，留下半成品镜像 / 中断的暂存
        // → 不能默默关，也不能只会拒绝：问一次，允许「终止并退出」。
        // ISO 提取有自己的进度窗和取消按钮；这里只请求取消，避免在顶层进度窗
        // 之上再弹一个可能被挡住、反而卡住关闭流程的确认框。
        if (m_isoProgress && IsWindow(m_isoProgress)) {
            m_cancel = true;
            return 0;
        }
        if (m_cancelling)
            return 0;
        if (!AskBusyClose())
            return 0;            // 「继续等待」：不关窗，任务继续
        CancelAndExit();         // 「终止并退出」：中止 + 清理 + 关窗
        return 0;
    }
    if (msg == WM_DPICHANGED) {
        // 2026-12-02：跨不同 DPI 显示器时按新比例重建控件树；忙碌/模态时
        // 保持当前物理尺寸，避免在写盘或确认流程中拆控件。
        const int dpi = HIWORD(wParam) ? (int)HIWORD(wParam) : (int)LOWORD(wParam);
        RECT suggested = *reinterpret_cast<RECT*>(lParam);
        ReloadSkinForDpi(dpi, suggested);
        return 0;
    }
    if (msg == WM_NCHITTEST) {
        // 无系统外框的自绘窗口：顶栏空白处必须
        // 能拖动，而按钮 / Tab / 勾选框 / 下拉 / 输入框必须拿到鼠标消息。
        // 基类 OnNcHitTest 只看 caption 高度，分不清这两者，故在此自行判定：
        // 先看命中的控件是否「可交互」，是 → HTCLIENT；否则落在顶栏 → HTCAPTION。
        POINT pt = {(short)LOWORD(lParam), (short)HIWORD(lParam)};
        ::ScreenToClient(m_hWnd, &pt);
        for (CControlUI* q = m_PaintManager.FindControl(pt); q; q = q->GetParent()) {
            LPCTSTR cls = q->GetClass();
            if (_tcscmp(cls, _T("WinBtn")) == 0 || _tcscmp(cls, _T("TabOption")) == 0 ||
                _tcscmp(cls, _T("GlyphCheck")) == 0 || _tcscmp(cls, _T("Combo")) == 0 ||
                _tcscmp(cls, _T("Edit")) == 0 || _tcscmp(cls, _T("Button")) == 0 ||
                _tcscmp(cls, _T("SkinButton")) == 0 || _tcscmp(cls, _T("SkinEdit")) == 0 ||
                _tcscmp(cls, _T("PartItem")) == 0 || _tcscmp(cls, _T("TextItem")) == 0 ||
                _tcscmp(cls, _T("ListContainerElement")) == 0)
                return HTCLIENT;
        }
        if (pt.y >= 0 && pt.y < main_skin::CaptionHeight()) return HTCAPTION;
        return HTCLIENT;
    }
    return WindowImplBase::HandleMessage(msg, wParam, lParam);
}

void CMainForm::HandleTooltipMessage(UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_MOUSELEAVE) {
        ::SendMessage(m_tipHwnd, TTM_POP, 0, 0);
    }
    if (msg == WM_MOUSEMOVE) {
        POINT pt = {(short)LOWORD(lParam), (short)HIWORD(lParam)};
        CControlUI* pControl = m_PaintManager.FindControl(pt);
        if (pControl && !pControl->GetToolTip().IsEmpty()) {
            m_tipText = pControl->GetToolTip().GetData();
            m_tipInfo.rect = pControl->GetPos();
            m_tipInfo.lpszText = const_cast<LPTSTR>(m_tipText.c_str());
            ::SendMessage(m_tipHwnd, TTM_SETTOOLINFO, 0, (LPARAM)&m_tipInfo);
        } else {
            // 移到无说明区域：清空矩形并收起，避免 TTM_RELAYEVENT 沿用旧矩形再弹。
            m_tipInfo.rect = {0, 0, 0, 0};
            m_tipInfo.lpszText = const_cast<LPTSTR>(_T(""));
            ::SendMessage(m_tipHwnd, TTM_SETTOOLINFO, 0, (LPARAM)&m_tipInfo);
            ::SendMessage(m_tipHwnd, TTM_POP, 0, 0);
        }
        MSG msgStruct = {};
        msgStruct.hwnd = m_hWnd;
        msgStruct.message = msg;
        msgStruct.wParam = wParam;
        msgStruct.lParam = lParam;
        msgStruct.time = ::GetTickCount();
        msgStruct.pt = pt;
        ::SendMessage(m_tipHwnd, TTM_RELAYEVENT, 0, (LPARAM)&msgStruct);
    }
}

LRESULT CMainForm::HandleImagePathEditMessage(UINT msg, WPARAM wParam) {
    if (m_busy || m_rendering || m_flow.page!=wizard::Page::File) return 0;
    if (msg == WM_COMMAND && HIWORD(wParam) == EN_SETFOCUS) {
        // 点击/Tab 进入镜像输入框（还原模式）→ 若上次「搜索」有结果，在输入框
        // 下方弹下拉列表供选择（用户 2026-09-30 规格：点输入框可下拉选择某一个）。
        // 只认 ImagePath 的原生 EDIT：NoteInput 等其它 EDIT 也发 EN_SETFOCUS，
        // 用 GetFocus() 精确比对目标子窗口。
        // ⚠️ 不能在这里直接开菜单（PIT-097）：EN_SETFOCUS 是在原生 EDIT 的
        // WM_LBUTTONDOWN 处理链里同步发出的，紧接着 TrackPopupMenu 会捕获鼠标、
        // 吃掉这次点击的 WM_LBUTTONUP → EDIT 内部卡在"左键按住"状态，表现为
        // "选完镜像文字跟着鼠标拖选、必须再点一下才恢复"。改为投递延迟消息，
        // 在编辑框这次点击完整结束（左键抬起）后再开菜单。
        if (!m_backupMode && !m_busy && !m_pickGuard && !m_searchHits.empty()) {
            CControlUI* pCtl = m_PaintManager.FindControl(_T("ImagePath"));
            HWND hNative =
                pCtl ? static_cast<CSkinEditUI*>(pCtl)->GetNativeEditHWND() : NULL;
            if (hNative && ::GetFocus() == hNative)
                ::PostMessage(m_hWnd, WM_OPEN_PICK_MENU, 0, 0);
        }
        return 0;
    }
    if (msg == WM_OPEN_PICK_MENU) {
        // 「点输入框弹搜索结果下拉」的延迟执行（PIT-097）：必须等这次点击的
        // 左键抬起再开菜单，否则模态菜单吃掉 EDIT 的 WM_LBUTTONUP，EDIT 会
        // 永远停在"按住拖选"状态。等不到就 15ms 后再投一次（菜单打开期间
        // 用户不会一直按着左键，通常一两次就过）。
        if (::GetAsyncKeyState(VK_LBUTTON) & 0x8000) {
            ::Sleep(15);
            ::PostMessage(m_hWnd, WM_OPEN_PICK_MENU, 0, 0);
            return 0;
        }
        if (!m_backupMode && !m_busy && !m_searchHits.empty()) {
            CControlUI* pCtl = m_PaintManager.FindControl(_T("ImagePath"));
            HWND hEdit =
                pCtl ? static_cast<CSkinEditUI*>(pCtl)->GetNativeEditHWND() : NULL;
            // 焦点已移走（用户这会儿点了别处）就不再弹了
            if (hEdit && ::GetFocus() == hEdit) ShowImagePickMenu();
        }
        return 0;
    }
    if (msg == WM_COMMAND && HIWORD(wParam) == EN_CHANGE) SyncImagePathFromUi();
    return 0;
}

LRESULT CMainForm::HandleTimerMessage(WPARAM wParam) {
    if (wParam == 2) {
        // 兜底同步：不管路径是手打/粘贴/拖入/浏览进来的，每 500ms 回读一次原生 EDIT，
        // 有变化就更新 m_wimPath、必要时解析镜像、刷新主按钮。只靠 EN_CHANGE 不够稳
        // （焦点/时序/事件路径都可能漏，用户 2026-09-23 实测按钮仍不亮）。
        // 评审 R4（2026-11-10）：任务执行中禁止回读 —— 否则 worker 刚把 m_wimPath
        // 换成镜像副本路径，这里会用界面里的旧源路径把它冲掉（光盘拔了就再也找不到）。
        if (m_busy)
            return 0;
        SyncImagePathFromUi();
        return 0;
    }
    if (wParam == 1) {
        if (m_busy)
            UpdateElapsedTime();
        return 0;
    }
    if (wParam == 3) {
        if (m_postBusy) {
            m_postPulse = (m_postPulse + 5) % 100;
            CRoundProgressUI* p = static_cast<CRoundProgressUI*>(
                m_PaintManager.FindControl(_T("PostProgress")));
            if (p) p->SetValue(m_postPulse);
        }
        return 0;
    }
    return 0;
}

LRESULT CMainForm::OnRetryDone(WPARAM wParam, LPARAM lParam) {
    m_stagingWorkerActive = false;
    // P3（PIT-148）一键重试完成：成功且需重启 → 自动 shutdown（与正常
    // 还原暂存一致，PIT-110）；失败 → 弹错误（静默模式也弹，fail-safe）。
    m_busy = false;
    KillTimer(m_hWnd, 1);
    ShowProgress(false);
    UpdateMainAction();
    if (m_worker.joinable()) m_worker.join();
    if (!seedrecover::CompletionMayAct(m_cancel.load())) {
        m_stoppedCompletion = seedrecover::CompletionAfterStop((int)wParam, false, lParam != 0);
        LogInfo("GUI retry ended while cancelling; no popup or reboot"); return 0;
    }
    int rc = (int)wParam;
    bool reboot = lParam != 0;
    if (rc == 0) {
        SetStatus(reboot ? Tr(L"重试暂存完成，正在重启...")
                         : Tr(L"重试完成，无需重启"));
        if (reboot)
            RebootNow();
        else
            MessageBoxW(m_hWnd, Tr(L"重试完成。重启后即可进入还原后的系统。"),
                        Tr(L"一键重试"), MB_OK | MB_ICONINFORMATION);
    } else {
        const bool applied = RestoreFilesApplied(rc);
        std::wstring e = m_retryErr.empty() ? Tr(L"重试失败（详见日志）")
                                            : U2W(m_retryErr);
        if (applied)
            e += Tr(L"\n系统文件已经写入。请先处理以上错误，不要直接重新还原。");
        SetStatus(applied ? RestoreFailureTitle(rc) : Tr(L"重试失败"));
        MessageBoxW(m_hWnd, e.c_str(), applied ? RestoreFailureTitle(rc) : Tr(L"一键重试"),
                    MB_OK | (applied ? MB_ICONWARNING : MB_ICONERROR));
    }
    return 0;
}

LRESULT CMainForm::OnInitPartDone(WPARAM wParam) {
    m_busy = false;
    KillTimer(m_hWnd, 1);
    ShowProgress(false);
    if (m_worker.joinable()) m_worker.join();
    if (!seedrecover::CompletionMayAct(m_cancel.load())) {
        LogInfo("GUI partition operation ended while cancelling; completed steps retained");
        UpdateMainAction(); return 0;
    }
    const int rc = (int)wParam;
    if (rc == 0) {
        PopulatePartitions(EnumerateDisks(m_showUsb));
        SetStatus(Tr(L"分区已创建，请核对新的目标分区。"));
        MessageBoxW(m_hWnd,
                    Tr(L"分区已创建完成。\n请选择刚创建的系统分区，核对后再继续。"),
                    Tr(L"创建分区"), MB_OK | MB_ICONINFORMATION);
    } else {
        SetStatus(Tr(L"创建分区失败"));
        MessageBoxW(m_hWnd,
                    m_initErr.empty() ? Tr(L"创建分区失败，请打开日志查看详情。")
                                      : m_initErr.c_str(),
                    Tr(L"创建分区"), MB_OK | MB_ICONERROR);
    }
    UpdateMainAction();
    return 0;
}

LRESULT CMainForm::OnFixBootDone(WPARAM wParam) {
    m_busy = false;
    KillTimer(m_hWnd, 1);
    ShowProgress(false);
    ShowPostProgress(false);
    if (m_worker.joinable()) m_worker.join();
    if (!seedrecover::CompletionMayAct(m_cancel.load())) {
        LogInfo("GUI boot repair ended while cancelling: " + m_fixMsg);
        UpdateMainAction(); return 0;
    }
    const int rc = (int)wParam;
    LogInfo("GUI repair-boot done rc=" + std::to_string(rc) + " / " + m_fixMsg);
    SetStatus(rc == 0 ? Tr(L"引导已修复") : Tr(L"修复引导未完全成功"));
    if (m_fixBlocked) {
        MessageBoxW(m_hWnd,
            Tr(L"启动设置写入被拦截，操作已停止。\n请保持安全防护开启，查看安全记录，核实程序来源和目标分区后再决定是否重新操作。"),
            Tr(L"修复引导未完成"), MB_OK | MB_ICONWARNING);
        UpdateMainAction();
        return 0;
    }
    std::wstring text = m_fixMsg.empty() ? Tr(L"修复引导失败，请打开日志查看详情。")
                                         : U2W(m_fixMsg);
    MessageBoxW(m_hWnd, text.c_str(), Tr(L"修复引导"),
                rc == 0 ? (MB_OK | MB_ICONINFORMATION)
                        : (MB_OK | MB_ICONWARNING));
    UpdateMainAction();
    return 0;
}

LRESULT CMainForm::OnVerifyDone(WPARAM wParam) {
    // 「镜像检查」worker 完成（2026-10-27）：wParam=rc(0=通过)。
    m_busy = false;
    KillTimer(m_hWnd, 1);
    ShowProgress(false);
    if (m_worker.joinable()) m_worker.join();
    const int rc = (int)wParam;
    if (m_cancel) {
        SetStatus(Tr(L"镜像检查已取消"));
        UpdateMainAction();
        return 0;
    }
    if (rc == 0) {
        SetStatus(Tr(L"镜像校验通过"));
        MessageBoxW(m_hWnd, Tr(L"镜像完整性检查通过。恢复前仍需核对镜像来源和目标分区。"),
                    Tr(L"镜像检查"), MB_OK | MB_ICONINFORMATION);
    } else {
        SetStatus(Tr(L"镜像校验失败"));
        std::wstring e = m_verifyMsg.empty() ? Tr(L"镜像校验失败，请打开日志查看详情。")
                                             : U2W(m_verifyMsg);
        MessageBoxW(m_hWnd, e.c_str(), Tr(L"镜像检查"),
                    MB_OK | MB_ICONERROR);
    }
    UpdateMainAction();
    return 0;
}

// 自绘控件注入点：未知 UIClass 由 UIDlgBuilder 回调到这里（见 ui_skin.h 头部注释）
CControlUI* CMainForm::CreateControl(LPCTSTR pstrClass) {
    return CreateSkinControl(pstrClass);
}

// wimlib 阶段名 → 中文（进度条左侧显示，用户要求别出现英文 "write"）
// 拆分后 image 段也要用，故改为 class static（声明在 main_form.h）。
std::wstring CMainForm::StageCn(const std::wstring& s) {
    if (s.compare(0, 5, L"write") == 0) return Tr(L"写入");
    if (s.compare(0, 7, L"extract") == 0) return Tr(L"写入");
    if (s.compare(0, 4, L"scan") == 0)
        return s.size() > 5 ? Tr(L"扫描 ") + s.substr(5) : Tr(L"扫描");
    // 收官阶段（PIT-098）：100% 后的静默期靠这些名字在状态栏"报活"。
    // 都按前缀匹配 —— 带速度后缀（"  42.3 MB/s  ETA 1:23"）也能命中。
    if (s.compare(0, 6, L"backup") == 0) {
        if (s.find(L"boot") != std::wstring::npos) return Tr(L"写入引导文件");
        if (s.find(L"staged") != std::wstring::npos) return Tr(L"重启后备份任务已准备好");
        return Tr(L"正在准备重启后备份");
    }
    if (s.compare(0, 3, L"esp") == 0) return Tr(L"备份ESP");
    if (s.compare(0, 6, L"verify") == 0) return Tr(L"校验镜像");
    if (s.compare(0, 5, L"probe") == 0) return Tr(L"完整性检查");
    if (s.compare(0, 7, L"ea-scan") == 0) return Tr(L"文件属性检查");
    // 需求 2（2026-11-09）：镜像从光盘/U盘/网络复制到本地盘。
    if (s.compare(0, 10, L"image-copy") == 0) return Tr(L"复制镜像到本地盘");
    // 异机还原（0.9.33）：apply 100% 后的驱动注入阶段，状态栏必须继续报活。
    if (s.compare(0, 9, L"universal") == 0) {
        if (s.find(L"inbox-done") != std::wstring::npos)
            return Tr(L"内置驱动已启用");
        if (s.find(L"inbox") != std::wstring::npos)
            return Tr(L"正在启用内置存储驱动");
        if (s.find(L"drivers") != std::wstring::npos)
            return Tr(L"正在注入驱动包");
        if (s.find(L"done") != std::wstring::npos)
            return Tr(L"驱动注入完成");
        return Tr(L"正在准备异机还原");
    }
    // 引导层部署（2026-10-18）：ops 在 apply 后上报的收官阶段（暂存与菜单
    // 安装都经过；菜单安装的"无响应窗"正是发生在这里的 28MB 载荷写入）。
    if (s.compare(0, 4, L"boot") == 0) return Tr(L"写入引导文件");
    // 新硬盘分区向导（2026-10-27 用户规格：每一步都要看得见，不能只写一句
    // "正在创建分区"——diskpart 建分区+格式化能跑几十秒）。阶段名来自
    // partscript.cpp：每一步**一次独立 diskpart 调用**，见 BuildDiskpartSteps。
    // 状态栏可用宽度只有约 179px（进度条一出现就收窄），所以每条压到 6~8 字。
    if (s.compare(0, 8, L"partinit") == 0) {
        if (s.find(L"letters") != std::wstring::npos) return Tr(L"正在分配盘符");
        if (s.find(L"script") != std::wstring::npos) return Tr(L"正在生成脚本");
        if (s.find(L"clean") != std::wstring::npos) return Tr(L"正在清除旧分区");
        if (s.find(L"convert") != std::wstring::npos) return Tr(L"正在转换分区表");
        if (s.find(L"esp") != std::wstring::npos) return Tr(L"正在创建ESP");
        if (s.find(L"msr") != std::wstring::npos) return Tr(L"正在创建MSR");
        if (s.find(L"system") != std::wstring::npos) return Tr(L"正在创建系统盘");
        if (s.find(L"data") != std::wstring::npos) return Tr(L"正在创建数据盘");
        if (s.find(L"bootsect") != std::wstring::npos) return Tr(L"正在写入引导代码");
        if (s.find(L"verify") != std::wstring::npos) return Tr(L"正在校验分区");
        if (s.find(L"done") != std::wstring::npos) return Tr(L"分区创建完成");
        return Tr(L"正在创建分区");
    }
    return s;
}

// 复制镜像完成后，worker 经 WM_IMAGE_PATH_UPD 交回副本路径（评审 R4）。
// 必须在 UI 线程写 m_wimPath：跨线程写 std::wstring 是 UB；且 500ms 兜底同步
// 已按 m_busy 短路，不会再把副本路径冲回源路径。
void CMainForm::OnImagePathUpdated(const std::wstring& p) {
    if (p.empty())
        return;
    m_wimPath = p;
    // The worker supplied a relocated source. Require a fresh read before reuse.
    SetImagePathEdit(m_wimPath);
    ClearReview();
}

void CMainForm::OnProgressUpdate(int pct, const std::wstring& stage) {
    // 进度条随**第一条进度**出现（不是点按钮那一刻）：校验/暂存阶段没有进度，
    // 整行状态栏留给状态文字；真开始跑进度了，文字才收在进度条左边。
    ShowProgress(true);
    const bool universal =
        stage.compare(0, 9, L"universal") == 0;
    if (universal) {
        // 主进度已走完（100%），这里不再把它打回 0；驱动注入耗时另用
        // PostProgress 小进度条循环提示"仍在工作"。
        SetProgress(100);
        const bool done = stage.find(L"done") != std::wstring::npos;
        ShowPostProgress(!done);
    } else {
        ShowPostProgress(false);
        SetProgress(pct);
    }
    SetStatus(StageCn(stage));
    CControlUI* pPct = m_PaintManager.FindControl(_T("PercentText"));
    if (pPct) {
        wchar_t b[16];
        swprintf(b, 16, L"%d%%", universal ? 100 : pct);
        pPct->SetText(b);
    }
}

std::wstring CMainForm::ElapsedText() const {
    auto s = std::chrono::duration_cast<std::chrono::seconds>(
                 std::chrono::steady_clock::now() - m_start)
                 .count();
    wchar_t b[40];
    if (s >= 3600)
        swprintf(b, 40, L"%lld:%02lld:%02lld", (long long)(s / 3600),
                 (long long)((s % 3600) / 60), (long long)(s % 60));
    else
        swprintf(b, 40, L"%02lld:%02lld", (long long)(s / 60),
                 (long long)(s % 60));
    return b;
}

void CMainForm::OnTaskComplete(int rc) {
    if (m_worker.joinable()) m_worker.join();
    m_stagingWorkerActive = false;
    m_atomicBackupCancel = false;
    KillTimer(m_hWnd, 1);
    m_busy = false;
    m_coldTaskRetained = false;
    if (m_cancel) {
        // 用户选了「终止并退出」：不要再弹任何"失败"提示（窗口马上要关掉），
        // 只留一条日志；半成品镜像由 CancelAndExit → CleanupIncompleteOutput 清。
        if (m_coldReboot) {
            // 冷备份已经武装启动入口；取消只能停止自动重启，不能假装撤销任务。
            m_coldReboot = false;
            m_coldTaskRetained = true;
            m_stoppedCompletion =
                seedrecover::ColdBackupCompletionAfterStop(rc, /*armed=*/true);
        } else {
            m_stoppedCompletion = seedrecover::CompletionAfterStop(
                rc, m_backupMode, m_needReboot);
        }
        LogInfo(m_stoppedCompletion == seedrecover::StoppedCompletion::StagedTaskRetained
            ? "user stopped UI follow-up after task committed; pending retained, no automatic reboot"
            : m_stoppedCompletion == seedrecover::StoppedCompletion::AppliedUnfinished
                ? "user stopped after files applied; boot/preparation unfinished, not rolled back"
                : rc == 0 ? "operation finished before stop; completed output retained"
                          : "task stopped by user; completed steps retained");
        ShowProgress(false);  // 收起进度条，状态栏回到整行可用
        return;
    }
    // 任务结束立刻收起进度条：完成/失败消息（英文可达 453px）需要整行，
    // 而进度条一在，状态文字就被卡在 179px 里。
    ShowProgress(false);
    const bool applied = RestoreFilesApplied(rc);
    SetProgress(rc == 0 || applied ? 100 : 0);
    CControlUI* pPct = m_PaintManager.FindControl(_T("PercentText"));
    if (pPct) pPct->SetText(rc == 0 || applied ? _T("100%") : _T(""));
    UpdateMainAction();
    // 快照失败转向必须在 TakeCompletedBackupOutput 之前判断：这里还要用
    // m_workerSource / m_workerDest 重新起一次不依赖 VSS 的备份。
    if (rc != 0 && rc != 4 && TryColdFallbackAfterSnapshotFailure()) {
        // 热备份在快照阶段失败但源分区可以冷备：已经转成「重启后备份」或
        // 「备份不重启」，这里不再弹一次「备份失败」。
        LogInfo("backup failed at snapshot; cold fallback accepted");
        return;
    }
    // No later non-backup operation owns this finished backup's temporary paths.
    const auto backupOutput = seedrecover::TakeCompletedBackupOutput(m_workerDest);
    if (rc == 4) {
        SetStatus(U2W(last_err_));
        MessageBoxW(m_hWnd, U2W(last_err_).c_str(), Tr(L"安全门禁拒绝"), MB_OK | MB_ICONERROR);
    } else if (m_backupMode && rc == 50 && !m_unreadableFiles.empty()) {
        // 写流阶段读不到文件：不要只报 rc=50。列出具体路径，让用户选择
        // 退出，或把这些问题文件（夹）排除后重新备份（PIT-316）。
        const int n = static_cast<int>(m_unreadableFiles.size());
        std::wstring msg =
            Tr(L"备份遇到无法读取的文件（夹），未写入镜像：\n\n");
        const int shown = n < 20 ? n : 20;
        for (int i = 0; i < shown; ++i) {
            msg += m_unreadableFiles[static_cast<size_t>(i)];
            msg += L"\n";
        }
        if (n > shown) {
            wchar_t more[256] = {};
            swprintf(more, 256,
                     Tr(L"\n… 另有 %d 个文件，完整清单见日志：\n"),
                     n - shown);
            msg += more;
        }
        msg += LogBaseDir() + L"\\logs";
        msg += Tr(L"\n\n是否跳过这些文件（夹）并重新备份？\n"
                  L"「跳过并重试」会重新扫描并写入，镜像不会包含以上内容；"
                  L"「取消」将停止备份。");
        SetStatus(Tr(L"备份遇到无法读取的文件"));
        const int choice = CConfirmDlg::Ask2(
            m_hWnd, Tr(L"文件无法读取"), msg, Tr(L"取消"),
            Tr(L"跳过并重试"), /*defaultIsRight=*/false);
        if (choice != 1) {
            SetStatus(Tr(L"已取消"));
            return;
        }
        if (m_backupRetryCount >= 8) {
            MessageBoxW(m_hWnd,
                        Tr(L"已连续跳过重试 8 次，仍有文件无法读取。"
                           L"请关闭占用文件的程序/清理工具后重试，"
                           L"或检查磁盘后重新备份。"),
                        Tr(L"备份失败"), MB_OK | MB_ICONERROR);
            return;
        }
        ++m_backupRetryCount;
        m_backupSkipPaths.insert(m_backupSkipPaths.end(),
                                 m_unreadableFiles.begin(),
                                 m_unreadableFiles.end());
        m_unreadableFiles.clear();
        m_busy = true;
        m_cancel = false;
        UpdateMainAction();
        SetStatus(Tr(L"正在跳过无法读取的文件并重试备份..."));
        SetProgress(0);
        m_start = std::chrono::steady_clock::now();
        SetTimer(m_hWnd, 1, 1000, nullptr);
        BeginBackupWorker(m_workerSource, m_workerDest, m_workerCompress,
                          m_workerName, m_workerEsp, m_workerAppend,
                          m_workerPassword, m_workerNoSnapshot);
        return;
    } else if (last_adv_ == seedrecover::ADV_ESP_SPACE) {
        // 2026-12-06 用户定稿：ESP 空间不足不能只报错。程序已自动清理旧版
        // 救援载荷/旧日志；仍不足时给出「取消 / 重试」，让用户清完再试。
        SetStatus(U2W(last_err_));
        std::wstring box =
            Tr(L"ESP 空间不足，救援载荷无法写入。\n"
               L"程序已尝试自动清理旧版救援载荷和旧日志。\n"
               L"如果仍不足，请清理 ESP 上的其它文件后点「重试」。\n\n") +
            U2W(seedrecover::ErrorAdvice(rc, last_adv_));
        const int choice = CConfirmDlg::Ask2(
            m_hWnd, Tr(L"ESP 空间不足"), box, Tr(L"取消"), Tr(L"重试"),
            /*defaultIsRight=*/false);
        if (choice == 1) {
            if (m_backupMode)
                StartColdBootBackup(/*skipConfirm=*/true);
            else
                StartRestore();
        }
        return;
    } else if (rc != 0) {
        // P8：把"下一步怎么办"一起给用户（空间不足/坏镜像等都有对应建议）。
        // M1（PLAN §14）：按**建议码**取词，不再匹配消息文本（消息一翻译关键词就失配）。
        std::string advice = seedrecover::ErrorAdvice(rc, last_adv_);
        std::wstring box = U2W(last_err_) + U2W(advice);
        if (applied)
            box += Tr(L"\n系统文件已经写入。请先处理以上错误，不要直接重新还原。");
        SetStatus(U2W(last_err_));
        MessageBoxW(m_hWnd, box.c_str(),
                    m_backupMode ? Tr(L"备份失败") : RestoreFailureTitle(rc),
                    MB_OK | (applied ? MB_ICONWARNING : MB_ICONERROR));
    } else if (m_coldReboot) {
        m_coldReboot = false;
        SetStatus(Tr(L"重启后备份任务已准备好，正在重启进入恢复环境..."));
        ShowResult(false,true);
        LogInfo("cold backup staged; rebooting to rescue layer");
        RebootNow();
        return;
    } else if (m_backupMode) {
        m_imageOk = false;  // A later restore must load its own image and metadata.
        // 增量备份：补一句"现在是第 N 个时间点，合计 X"（用户 2026-10-28 规格）。
        std::wstring tp;
        if (m_workerAppend && m_backupTimepoints > 0) {
            wchar_t buf[256] = {};
            swprintf(buf, 256,
                     Tr(L"\n现在是第 %d 个时间点，合计 %.1f GB。"),
                     m_backupTimepoints,
                     static_cast<double>(m_backupTotalBytes) / kGiB);
            tp = buf;
        }
        if (!m_skippedFiles.empty()) {
            const int n = static_cast<int>(m_skippedFiles.size());
            wchar_t head[256];
            swprintf(head, 256,
                     Tr(L"备份已完成，但有 %d 个文件未能读取，未写入镜像：\n\n"),
                     n);
            std::wstring msg = head;
            const int shown = n < 20 ? n : 20;
            for (int i = 0; i < shown; ++i) {
                msg += m_skippedFiles[static_cast<size_t>(i)];
                msg += L"\n";
            }
            if (n > shown) {
                wchar_t more[256];
                swprintf(more, 256,
                         Tr(L"\n… 另有 %d 个文件，完整清单见日志：\n"),
                         n - shown);
                msg += more;
            } else {
                msg += Tr(L"\n完整清单见日志：\n");
            }
            msg += LogBaseDir() + L"\\logs";
            // L1：固定文本 + 数值拼接（不再把译文当格式串）。
            const std::wstring status =
                Tr(L"备份完成，但有 ") + std::to_wstring(n) +
                Tr(L" 个文件未备份");
            SetStatus(status + tp);
            ShowResult(true,false,backupOutput);
            MessageBoxW(m_hWnd, (msg + tp).c_str(), Tr(L"备份不完整"),
                        MB_OK | MB_ICONWARNING);
        } else {
            SetStatus(Tr(L"备份完成，用时 ") + ElapsedText() + Tr(L"。"));
            ShowResult(false,false,backupOutput);
            if (!IsSilent())
                ShowBackupCompleted(Tr(L"系统备份已完成。\n用时 ") + ElapsedText() + tp, backupOutput);
        }
    } else if (m_needReboot) {
        // 需要重启（还原运行中的系统盘）：静默或用户已选「退出并重启」→ 直接重启
        SetStatus(Tr(L"暂存完成（用时 ") + ElapsedText() + Tr(L"），正在重启..."));
        ShowResult(false,true);
        RebootNow();
    } else {
        // 就地还原完成（PE 里 / 还原到非系统盘）：不重启，直接报完成。
        // ⚠️ 文案（用户 2026-09-23 反馈）：原来写"无需重启"，用户会理解成
        // "现在就能用还原好的系统了" ✗ —— 其实必须**重启**才能进入还原的系统
        // （我们只是没有自动重启而已）。所以明确写"重启后即可进入"。
        SetStatus(Tr(L"还原完成（用时 ") + ElapsedText() + Tr(L"）"));
        ShowResult();
        // 用户 2026-11-02 规格：完成要给一个「确定 / 立即重启」；**静默**
        //（含还原中途才勾上的）→ 直接自动重启，不再多问一句。
        if (IsSilent()) {
            LogInfo("restore done: silent -> auto reboot");
            SetStatus(Tr(L"还原完成，正在重启..."));
            RebootNow();
        } else {
            std::wstring doneMsg =
                Tr(L"系统还原已完成，用时 ") + ElapsedText() +
                Tr(L"。\n重启后即可进入还原后的系统。");
            // H4（1.0）：全量校验默认关闭 —— 结果页必须明示"镜像未校验"。
            if (!m_restoreVerifyImage)
                doneMsg += Tr(L"\n本次未对镜像做全量校验（仅做了毫秒级结构预检）。");
            // 左=确定（安全项，回车/ESC 都落这里）、右=立即重启
            if (CConfirmDlg::Ask2(m_hWnd, Tr(L"还原成功"), doneMsg,
                                  Tr(L"确定"), Tr(L"立即重启"),
                                  /*defaultIsRight=*/false) == 1) {
                LogInfo("restore done: user chose reboot now");
                RebootNow();
            }
        }
        // Q1 settle 警告（2026-10-18）：程序目录在目标盘上但没找到安全分区
        // → 还原后程序可能被格式化掉。弹框让用户知道（fail-safe，静默模式也弹）。
        {
            const auto& sr = seedrecover::LastSettleResult();
            if (sr.noSafeDrive)
                MessageBoxW(m_hWnd,
                            Tr(L"警告：程序目录在目标盘上且无法安全搬迁——还原后程序可能丢失。"),
                            Tr(L"警告"), MB_OK | MB_ICONWARNING);
        }
    }
}
