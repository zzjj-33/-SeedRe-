// 拆分自 src/gui/main_form.cpp（按职责）：备份流程（UI 校验 + worker 线程热备）。
// 注意：所有 C++ 标准头已通过 main_form.h 在 StdAfx.h 之前 include（PIT-012）。
#include "common/i18n.h"
#include "main_form.h"
#include "worker_cancel.h"

#include <shobjidl.h>
#include <shellapi.h>

#include "gui/ui_skin.h"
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
#include "boot/task.h"
#include "boot/uefi.h"
#include "common/bioskey.h"
#include "common/cpucap.h"
#include "common/logger.h"
#include "common/process.h"
#include "common/relocate.h"  // PathOnSystemDrive()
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
#include "wim/exclude.h"
#include "wim/wim.h"

using namespace seedrecover;

// ────────────────── 备份（UI 校验 + worker 线程热备） ──────────────────

void CMainForm::StartBackup() {
    if (m_busy || !m_backupMode) return;
    const std::wstring source = BackupSourceRoot(m_parts, m_selPart);
    if (source.empty()) {
        UpdateMainAction();
        const wchar_t* msg = m_selPart < 0 || m_selPart >= (int)m_parts.size()
            ? Tr(L"请先选择要备份的分区")
            : Tr(L"所选源分区没有可用盘符，请先分配盘符再备份");
        SetStatus(msg);
        MessageBoxW(m_hWnd, msg, Tr(L"确认备份"), MB_OK | MB_ICONWARNING);
        return;
    }
    if (m_backupCold && !IsWinPE() && PathOnSystemDrive(source)) {
        const wchar_t* msg = Tr(
            L"「离线备份」只适用于 PE、离线分区或挂载 VHD；正在运行的系统盘请用热备份，"
            L"或使用「高级选项 → 备份方式 → 重启后备份当前系统」执行离线备份。");
        SetStatus(msg);
        MessageBoxW(m_hWnd, msg, Tr(L"备份不重启"), MB_OK | MB_ICONWARNING);
        return;
    }
    // 云同步目录整目录排除（PIT-164/314）。必须在开始前明确告知用户：
    // 仅在线文件不会进镜像，退出 OneDrive 客户端也不会自动下载。
    const std::vector<std::wstring> cloudDirs =
        FindPresentCloudFolders(source);
    if (!cloudDirs.empty()) {
        std::wstring root = source;
        while (!root.empty() && (root.back() == L'/' || root.back() == L'\\'))
            root.pop_back();
        std::wstring list;
        for (const std::wstring& d : cloudDirs)
            list += L"\n  " + root + L"\\" + d;
        std::wstring msg =
            Tr(L"检测到云同步目录，以下目录不会写入备份镜像：");
        msg += list;
        msg += Tr(L"\n\n仅在线（未下载）的文件无法备份。退出 OneDrive 等客户端"
                  L"本身不会把文件下载到本地；如需完整备份，请先在对应软件中"
                  L"选择“始终保留在此设备上”并等待下载完成，或把这些文件"
                  L"复制到普通目录后再备份。\n\n仍要继续备份吗？");
        if (MessageBoxW(m_hWnd, msg.c_str(), Tr(L"云同步目录"),
                        MB_OKCANCEL | MB_ICONWARNING | MB_DEFBUTTON2) != IDOK) {
            LogInfo("GUI backup cancelled at cloud-folder notice");
            return;
        }
        LogWarn("GUI backup continues with cloud folders excluded (" +
                std::to_string(cloudDirs.size()) + ")");
    }
    int fmt = BackupFmt();
    const char* compress = fmt == 0 ? "recovery" : (fmt == 1 ? "maximum" : "fast");
    // 目标路径
    std::wstring dest = m_backupPath;
    if (dest.empty()) {
        std::wstring dataDrive = FindDataDrive();
        if (dataDrive.empty()) {
            SetStatus(Tr(L"未找到数据盘，请用浏览指定保存位置")); return;
        }
        std::wstring dir = dataDrive + kRecoveryDir;
        CreateDirectoryW(dir.c_str(), nullptr);
        dest = dir + L"\\" + TimestampDate() +
               (m_sysDesc.shortTag.empty() ? TimestampName()
                                           : m_sysDesc.shortTag) +
               Tr(L"备份") +
               (fmt == 0 ? L".esd" : L".wim");
    }
    // 「ESP」勾选（备份专属）：只读状态，起线程前定格到 m_workerEsp
    // 加密备份（docs/30）：口令非空 → 输出改成 .zje（容器），落盘后不留明文。
    const std::wstring pwd = m_backupPassword;
    dest = wizard::outputPath(dest,!pwd.empty(),fmt);
    bool esp = IsEspChecked();
    if (GetFileAttributesW(dest.c_str()) != INVALID_FILE_ATTRIBUTES) {
        std::wstring msg = Tr(L"这个位置已有备份，是否替换原文件？\n\n") + dest;
        if (CConfirmDlg::Ask2(m_hWnd,Tr(L"确认替换备份"),msg,Tr(L"取消"),Tr(L"替换文件"),false)!=1)
            return;
    }
    // 子镜像名
    std::wstring name = L"Backup";
    CControlUI* pNote = m_PaintManager.FindControl(_T("NoteInput"));
    if (pNote) {
        CDuiString txt = pNote->GetText();
        if (!txt.IsEmpty()) name = txt.GetData();
    }
    m_skippedFiles.clear();
    m_unreadableFiles.clear();
    m_backupSkipPaths.clear();
    m_backupRetryCount = 0;
    m_busy = true;
    UpdateMainAction();
    SetStatus(Tr(L"正在备份..."));
    SetProgress(0);
    m_start = std::chrono::steady_clock::now();
    SetTimer(m_hWnd, 1, 1000, nullptr);
    LogInfo(std::string("GUI backup start: ") + W2U(dest));    if (m_worker.joinable()) { m_worker.join(); }
    m_cancel = false;
    BeginBackupWorker(source, dest, compress, name, esp, /*append=*/false, pwd,
                      m_backupCold);
}

// ── 增量备份（追加到当前镜像，2026-10-28 用户规格 / docs/31）──────────────
// WIM/ESD 的多子镜像 = **文件级去重快照**：未变更的文件在各时间点之间共享，
// 改动过的文件整份重存；旧时间点保留（只增不减）。入口按用户要求放「更多功能>>」。
void CMainForm::StartIncrementalBackup() {
    if (m_busy) return;
    if (!m_backupMode) {
        SetStatus(Tr(L"追加时间点请先在首页选择「备份系统」。"));
        return;
    }
    const std::wstring source = BackupSourceRoot(m_parts, m_selPart);
    if (source.empty()) {
        UpdateMainAction();
        const wchar_t* msg = m_selPart < 0 || m_selPart >= (int)m_parts.size()
            ? Tr(L"请先选择要备份的分区")
            : Tr(L"所选源分区没有可用盘符，请先分配盘符再备份");
        SetStatus(msg);
        MessageBoxW(m_hWnd, msg, Tr(L"增量备份"), MB_OK | MB_ICONWARNING);
        return;
    }
    if (m_backupCold && !IsWinPE() && PathOnSystemDrive(source)) {
        const wchar_t* msg = Tr(
            L"「离线备份」只适用于 PE、离线分区或挂载 VHD；正在运行的系统盘不能直接追加。");
        SetStatus(msg);
        MessageBoxW(m_hWnd, msg, Tr(L"增量备份"), MB_OK | MB_ICONWARNING);
        return;
    }
    const std::wstring dest = m_backupPath;
    if (dest.empty()) {
        SetStatus(Tr(L"请先选择已存在的镜像文件"));
        return;
    }
    if (GetFileAttributesW(dest.c_str()) == INVALID_FILE_ATTRIBUTES) {
        SetStatus(Tr(L"增量备份需要一个已存在的镜像文件"));
        MessageBoxW(m_hWnd, Tr(L"增量备份需要一个已存在的镜像文件。\n请先把「保存位置」指向已备份过的 .wim/.esd。"),
                    Tr(L"增量备份"), MB_OK | MB_ICONINFORMATION);
        return;
    }
    const wchar_t* dot = wcsrchr(dest.c_str(), L'.');
    if (!dot || (_wcsicmp(dot, L".wim") != 0 && _wcsicmp(dot, L".esd") != 0)) {
        SetStatus(Tr(L"增量备份只支持 .wim / .esd 镜像"));
        return;
    }
    // 秒级快检 + 现有时间点数（只读元数据、不解压数据）
    seedrecover::WimEngine eng;
    std::wstring why;
    std::vector<seedrecover::ImageDesc> imgs;
    if (!eng.ok() || eng.Probe(dest, why) != 0 ||
        eng.ListImages(dest, imgs) != 0 || imgs.empty()) {
        std::wstring msg = Tr(L"该文件不是可用的镜像：") +
                           (why.empty() ? dest : why);
        SetStatus(msg);
        MessageBoxW(m_hWnd, msg.c_str(), Tr(L"增量备份"),
                    MB_OK | MB_ICONERROR);
        return;
    }
    const int n = static_cast<int>(imgs.size());
    // 单个时间点的含义必须先讲清（避免用户以为"只存差异块"）。
    wchar_t head[768] = {};
    swprintf(head, 768,
             Tr(L"将把当前分区的新状态作为第 %d 个时间点追加到：\n%ls\n\n"
                L"未变更的文件不重复占空间；改动过的文件会整份重存。\n"
                L"旧时间点全部保留（镜像只增不减），还原时可选任一版本。\n\n"
                L"确定开始追加吗？"),
             n + 1, dest.c_str());
    if (CConfirmDlg::Ask2(m_hWnd, Tr(L"增量备份"), head, Tr(L"取消"),
                          Tr(L"开始追加"), /*defaultIsRight=*/false) != 1)
        return;

    const char* compress =
        BackupFmt() == 0 ? "recovery" : (BackupFmt() == 1 ? "maximum" : "fast");
    // 子镜像名沿用 "Backup"（wimlib 自动去重为 "Backup (N)"）。
    std::wstring name = L"Backup";
    CControlUI* pNote = m_PaintManager.FindControl(_T("NoteInput"));
    if (pNote) {
        CDuiString txt = pNote->GetText();
        if (!txt.IsEmpty()) name = txt.GetData();
    }
    m_skippedFiles.clear();
    m_unreadableFiles.clear();
    m_backupSkipPaths.clear();
    m_backupRetryCount = 0;
    m_busy = true;
    UpdateMainAction();
    SetStatus(Tr(L"正在追加时间点..."));
    SetProgress(0);
    m_start = std::chrono::steady_clock::now();
    SetTimer(m_hWnd, 1, 1000, nullptr);
    LogInfo(std::string("GUI incremental backup start: ") + W2U(dest) +
            " (timepoint " + std::to_string(n + 1) + ")");
    if (m_worker.joinable()) m_worker.join();
    m_cancel = false;
    // ESP 子镜像不参与增量（每次追加会再塞一个 ESP 子镜像，把 esp_index 弄乱）。
    BeginBackupWorker(source, dest, compress, name, /*esp=*/false,
                      /*append=*/true, std::wstring(), m_backupCold);
}

// 重启后备份：当前系统盘不能被 VSS 之外的方式在线抓取，因此把源卷身份
// 和目标镜像身份冻结进契约，重启进内置 Linux 救援层只读采集。
// 返回 true = 任务已暂存并会重启；false = 校验未通过或用户取消。
bool CMainForm::StartColdBootBackup(bool skipConfirm) {
    if (m_busy || !m_backupMode) return false;
    if (IsWinPE()) {
        MessageBoxW(m_hWnd,
            Tr(L"PE 环境请用「高级选项 → 备份方式 → 离线备份」直接备份；"
               L"「重启后备份」只用于运行中的 Windows。"),
            Tr(L"重启后备份"), MB_OK | MB_ICONINFORMATION);
        return false;
    }
    // 2026-12-04 用户要求：备份页「更多功能」里的冷备份要能直接点。
    // 冷备份只支持“当前运行的系统盘”，因此源分区不是系统盘时自动切到系统盘；
    // 目标为空时下面已有 FindDataDrive 自动生成，不再要求先手动配置。
    // Never silently substitute a different partition after the review.
    const std::wstring source = BackupSourceRoot(m_parts, m_selPart);
    if (source.empty() || !PathOnSystemDrive(source)) {
        MessageBoxW(m_hWnd,
            Tr(L"「重启后备份」的源必须是当前正在运行的系统分区。"),
            Tr(L"重启后备份"), MB_OK | MB_ICONWARNING);
        return false;
    }
    if (!m_backupPassword.empty()) {
        MessageBoxW(m_hWnd,
            Tr(L"「重启后备份」暂不支持加密镜像（.zje）；请先关闭备份加密。"),
            Tr(L"重启后备份"), MB_OK | MB_ICONWARNING);
        return false;
    }
    if (IsEspChecked()) {
        MessageBoxW(m_hWnd,
            Tr(L"「重启后备份」暂不合并 ESP；请先取消 ESP 勾选。"),
            Tr(L"重启后备份"), MB_OK | MB_ICONWARNING);
        return false;
    }
    std::wstring dest = m_backupPath;
    const int fmt = BackupFmt();
    if (dest.empty()) {
        std::wstring dataDrive = FindDataDrive(source[0]);
        if (dataDrive.empty()) {
            SetStatus(Tr(L"未找到数据盘，请用浏览指定保存位置"));
            return false;
        }
        const std::wstring dir = dataDrive + kRecoveryDir;
        CreateDirectoryW(dir.c_str(), nullptr);
        dest = dir + L"\\" + TimestampDate() +
               (m_sysDesc.shortTag.empty() ? TimestampName() : m_sysDesc.shortTag) +
               Tr(L"备份") + (fmt == 0 ? L".esd" : L".wim");
        m_backupPath = dest;
        SetImagePathEdit(dest);
    }
    if (dest.size() < 4 || dest[1] != L':' ||
        !(_wcsicmp(dest.c_str() + dest.size() - 4, L".wim") == 0 ||
          _wcsicmp(dest.c_str() + dest.size() - 4, L".esd") == 0)) {
        MessageBoxW(m_hWnd, Tr(L"「重启后备份」的目标必须是 .wim 或 .esd 文件。"),
                    Tr(L"重启后备份"), MB_OK | MB_ICONWARNING);
        return false;
    }
    if (PathOnSystemDrive(dest)) {
        MessageBoxW(m_hWnd,
            Tr(L"镜像不能放在准备备份的系统分区；请选择另一个本地分区。"),
            Tr(L"重启后备份"), MB_OK | MB_ICONWARNING);
        return false;
    }
    std::wstring msg =
        Tr(L"将把当前系统盘备份到：\n") + dest +
        Tr(L"\n\n程序会重启进入恢复环境，离线读取系统盘并写入镜像，"
           L"完成后自动返回 Windows。\n\n期间不要断电或强制关机。"
           L"确定开始吗？");
    const DWORD destAttr = GetFileAttributesW(dest.c_str());
    const bool destExists = destAttr != INVALID_FILE_ATTRIBUTES;
    if (destExists && (destAttr & FILE_ATTRIBUTE_DIRECTORY)) {
        MessageBoxW(m_hWnd, Tr(L"「重启后备份」的目标已存在且是文件夹，请换一个文件名。"),
                    Tr(L"重启后备份"), MB_OK | MB_ICONWARNING);
        return false;
    }
    if (destExists)
        msg += Tr(L"\n\n注意：该位置已有同名镜像。继续后，旧镜像会保留到"
                   L"新镜像采集成功，再被替换；采集失败不会覆盖旧镜像。");
    // 2026-12-06 用户定稿：C 盘还有待执行任务/旧契约时不再硬拒绝。
    // 在同一个确认框里给「取消 / 强行继续」，由用户决定是否清掉旧任务；
    // 只有用户明确点「强行继续」才把 forceStrayContracts 传给 worker。
    bool forceStray = false;
    {
        std::wstring stray;
        if (HasStrayContracts(&stray)) {
            forceStray = true;
            msg += Tr(L"\n\n检测到已有待执行任务或旧契约：\n") + stray +
                   Tr(L"\n\n继续会先清除这些旧任务，再开始本次「重启后备份」。\n"
                      L"如果这些文件只是残留日志、没有下一步计划，"
                      L"可以选择「强行继续」。");
        }
    }
    const std::wstring rightText =
        forceStray ? Tr(L"强行继续") : Tr(L"开始重启");
    if ((!skipConfirm || forceStray) &&
        CConfirmDlg::Ask2(m_hWnd, Tr(L"重启后备份"), msg,
                          Tr(L"取消"), rightText,
                          /*defaultIsRight=*/false) != 1)
        return false;
    m_workerColdForceStray = forceStray;
    m_workerColdOverwrite = destExists;
    const char* compress = fmt == 0 ? "recovery" : (fmt == 1 ? "maximum" : "fast");
    std::wstring name = L"Backup";
    CControlUI* pNote = m_PaintManager.FindControl(_T("NoteInput"));
    if (pNote) {
        CDuiString txt = pNote->GetText();
        if (!txt.IsEmpty()) name = txt.GetData();
    }
    m_workerSource = source;
    m_workerDest = dest;
    m_workerDisk = m_parts[m_selPart].diskIndex;
    m_workerPart = m_parts[m_selPart].partNumber;
    m_workerCompress = compress;
    m_workerName = name;
    m_workerPassword.clear();
    m_workerEsp = false;
    m_workerAppend = false;
    m_workerNoSnapshot = true;
    m_workerCpuCap = m_cpuCap;
    m_coldReboot = false;
    m_coldTaskRetained = false;
    m_needReboot = false;
    m_busy = true;
    m_stagingWorkerActive = true;
    UpdateMainAction();
    SetStatus(Tr(L"正在准备「重启后备份」任务..."));
    SetProgress(0);
    ShowProgress(true);
    m_start = std::chrono::steady_clock::now();
    SetTimer(m_hWnd, 1, 1000, nullptr);
    if (m_worker.joinable()) m_worker.join();
    try {
        m_worker = std::thread(&CMainForm::StartColdBootBackupAsync, this);
    } catch (...) {
        m_busy = false;
        m_stagingWorkerActive = false;
        UpdateMainAction();
        MessageBoxW(m_hWnd, Tr(L"无法创建工作线程，请重试"), Tr(L"错误"),
                    MB_OK | MB_ICONERROR);
        return false;
    }
    return true;
}

void CMainForm::StartColdBootBackupAsync() {
    ::SetThreadPriority(::GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    ColdBackupRequest req;
    req.disk = m_workerDisk;
    req.part = m_workerPart;
    req.dest = m_workerDest;
    req.compress = m_workerCompress;
    req.name = m_workerName;
    req.esp = false;
    req.overwrite = m_workerColdOverwrite;
    req.forceStrayContracts = m_workerColdForceStray;
    req.cancelled = [this]() { return m_cancel.load(); };
    bool needReboot = false;
    std::string err;
    int rc = StageColdBackup(
        req, err, &needReboot,
        [this](int pct, const std::string& stage) {
            auto* s = new std::wstring(U2W(stage));
            if (!::PostMessageW(m_hWnd, WM_PROGRESS_UPDATE, (WPARAM)pct,
                                (LPARAM)s)) {
                delete s;
                return false;
            }
            return !m_cancel.load();
        },
        &last_adv_);
    last_err_ = err;
    m_needReboot = needReboot;
    m_coldReboot = (rc == 0 && needReboot);
    PostMessage(WM_TASK_COMPLETE, (WPARAM)rc, 0);
}

// 备份/增量共用：起线程前把参数定格到成员（busy 期间 UI 已锁，防漂移）。
void CMainForm::BeginBackupWorker(const std::wstring& source,
                                  const std::wstring& dest,
                                  const std::string& compress,
                                  const std::wstring& name, bool esp,
                                  bool append, const std::wstring& password,
                                  bool noSnapshot) {
    m_workerSource = source;
    m_atomicBackupCancel = seedrecover::CanHardCancelBackup(append, esp, !password.empty());
    m_workerDest = dest;
    m_workerCompress = compress;
    m_workerName = name;
    m_workerPassword = password;
    m_workerCpuCap = m_cpuCap;  // 起线程前定格（备份中再改走 SetCpuCap 直接生效）
    m_workerEsp = esp;
    m_workerAppend = append;
    m_workerNoSnapshot = noSnapshot;
    m_lastProgressPost = std::chrono::steady_clock::now();
    m_lastStageRaw.clear();
    m_backupTimepoints = 0;
    m_backupTotalBytes = 0;
    try {
        m_worker = std::thread(&CMainForm::StartBackupAsync, this);
    } catch (...) {
        LogError("GUI: unable to create backup worker thread");
        m_atomicBackupCancel = false;
        m_workerDest.clear();
        m_busy = false;
        UpdateMainAction();
        SetStatus(Tr(L"线程创建失败"));
        MessageBoxW(m_hWnd, Tr(L"无法创建工作线程，请重试"), Tr(L"错误"), MB_OK | MB_ICONERROR);
    }
}

void CMainForm::StartBackupAsync() {
    // 同 StartRestoreAsync：备份线程降到 BELOW_NORMAL，保证界面点击/弹框跟手。
    ::SetThreadPriority(::GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    BackupRequest req;
    req.source  = m_workerSource;
    req.dest    = m_workerDest;
    req.compress = m_workerCompress;
    req.name    = m_workerName;
    req.append  = m_workerAppend;
    req.cpuCap  = m_workerCpuCap;
    req.esp     = m_workerEsp;
    req.noSnapshot = m_workerNoSnapshot;
    req.password = m_workerPassword;
    req.excludeExtra = m_backupSkipPaths;
    req.unreadableOut = &m_unreadableFiles;
    // VSS 建快照早于 wimlib 进度回调；「终止并退出」也必须能在重试组合之间生效。
    req.cancelled = [this]() { return m_cancel.load(); };
    auto progressFn = [this](int pct, const std::string& stage) -> bool {
        if (m_cancel) return true;  // 取消信号
        auto now = std::chrono::steady_clock::now();
        auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(now - m_lastProgressPost).count();
        // 阶段名一变就发（不受 100ms 节流），理由见还原侧同款注释（PIT-098）。
        bool stageChanged = stage != m_lastStageRaw;
        if (elapsed < kProgressThrottleMs && pct < 100 && !stageChanged) return false;
        m_lastProgressPost = now;
        m_lastStageRaw = stage;
        std::wstring* pStage = new std::wstring(U2W(stage));
        PostMessage(WM_PROGRESS_UPDATE, (WPARAM)pct, (LPARAM)pStage);
        return false;
    };
    std::string err;
    std::vector<std::wstring> skipped;
    int rc = RunBackup(req, progressFn, err, &last_adv_, &skipped);
    m_skippedFiles = skipped;
    last_err_ = err;
    // 加密备份成功后把口令登记到进程表：切到还原页即可直接列出子镜像。
    if (rc == 0 && !m_workerPassword.empty())
        seedrecover::SetImagePassword(m_workerDest, m_workerPassword);
    // 增量完成后回主线程显示"第 N 个时间点 / 合计 X"（只读元数据，秒级）。
    if (rc == 0 && m_workerAppend) {
        seedrecover::WimEngine eng;
        std::vector<seedrecover::ImageDesc> imgs;
        if (eng.ok() && eng.ListImages(m_workerDest, imgs) == 0)
            m_backupTimepoints = static_cast<int>(imgs.size());
        WIN32_FILE_ATTRIBUTE_DATA fad = {};
        if (GetFileAttributesExW(m_workerDest.c_str(), GetFileExInfoStandard,
                                 &fad))
            m_backupTotalBytes =
                (static_cast<unsigned long long>(fad.nFileSizeHigh) << 32) |
                fad.nFileSizeLow;
    }
    PostMessage(WM_TASK_COMPLETE, (WPARAM)rc, 0);
}

// 热备份在开始阶段（VSS 服务/快照创建）就失败时，按源分区自动改用冷备份：
//   · 运行中的系统盘 → 「重启后备份」：暂存任务、重启进恢复环境离线采集；
//   · PE / 离线分区 / 挂载 VHD → 「备份不重启」：本次直接跳过 VSS 读取。
// 返回 true 表示这次失败已被接管（已重试或已暂存重启），不要重复报「备份失败」。
bool CMainForm::TryColdFallbackAfterSnapshotFailure() {
    const char* skip = nullptr;
    if (!m_backupMode) skip = "not backup mode";
    else if (m_workerNoSnapshot) skip = "already cold backup";
    else if (m_cancel) skip = "user cancelled";
    else if (last_adv_ != seedrecover::ADV_VSS) skip = "advice is not VSS";
    else if (m_workerSource.empty() || m_workerDest.empty())
        skip = "missing worker source/dest";
    if (skip) {
        LogInfo(std::string("cold fallback not applicable: ") + skip);
        return false;
    }
    const bool runningSystem = !IsWinPE() && PathOnSystemDrive(m_workerSource);
    LogWarn("cold fallback trigger: " + last_err_);
    LogInfo(std::string("cold fallback decision: runningSystem=") +
            (runningSystem ? "yes" : "no") +
            " source=" + W2U(m_workerSource) + " dest=" + W2U(m_workerDest) +
            " append=" + (m_workerAppend ? "yes" : "no"));
    if (runningSystem) {
        // 增量备份的目标是已有的多时间点镜像；重启冷备会生成一个全新镜像并
        // 覆盖它，等于丢掉旧时间点，因此只报错让用户自己选，不自动转向。
        if (m_workerAppend) {
            LogWarn("cold fallback skipped: incremental image cannot be replaced by a full cold backup");
            return false;
        }
        // 失败后用户可能改过分区选择；重启类备份必须仍指向刚才失败的那个源卷，
        // 不能静默换成另一块盘。
        const std::wstring cur = BackupSourceRoot(m_parts, m_selPart);
        if (cur.empty() || _wcsicmp(cur.c_str(), m_workerSource.c_str()) != 0) {
            LogWarn("cold fallback skipped: partition selection changed cur=" +
                    W2U(cur) + " was=" + W2U(m_workerSource));
            return false;
        }
        // 重启是破坏性节奏，先讲清原因和后果；隐藏完成提示不等于同意重启。
        std::wstring msg =
            Tr(L"热备份在创建卷影快照时失败：\n") + U2W(last_err_) +
            Tr(L"\n\n是否改用「重启后备份」？\n"
               L"程序会保存本次备份设置并重启，进入恢复环境离线备份当前系统，"
               L"完成后自动返回 Windows。");
        if (CConfirmDlg::Ask2(m_hWnd, Tr(L"重启后备份"), msg, Tr(L"取消"),
                              Tr(L"开始重启"), /*defaultIsRight=*/false) != 1) {
            LogInfo("hot backup failed at snapshot; reboot cold backup declined");
            return false;
        }
        LogInfo("hot backup failed at snapshot; switching to reboot cold backup");
        const bool ok = StartColdBootBackup(/*skipConfirm=*/true);
        if (!ok)
            LogWarn("reboot cold backup arm failed; leaving original error visible");
        return ok;
    }
    // 离线源：同一次备份直接改成「备份不重启」，不需要重启。
    LogInfo("hot backup failed at snapshot; retrying without VSS (offline source)");
    SetStatus(Tr(L"无法创建卷影快照，已自动改用「备份不重启」继续..."));
    m_skippedFiles.clear();
    m_busy = true;
    UpdateMainAction();
    SetProgress(0);
    ShowProgress(true);
    m_start = std::chrono::steady_clock::now();
    SetTimer(m_hWnd, 1, 1000, nullptr);
    m_cancel = false;
    BeginBackupWorker(m_workerSource, m_workerDest, m_workerCompress,
                      m_workerName, m_workerEsp, /*append=*/m_workerAppend,
                      m_workerPassword, /*noSnapshot=*/true);
    return true;
}
