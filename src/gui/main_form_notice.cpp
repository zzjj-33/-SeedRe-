// 拆分自 src/gui/main_form.cpp（按职责）：提示 / 确认 / 支持包与事件路由（Notify）。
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
#include "app/swapleft.h"
#include "app/pending_task.h"
#include "app/staged_identity.h"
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

void CMainForm::ShowBackupCompleted(const std::wstring& message, const std::wstring& output) {
    const auto name = output.substr(output.find_last_of(L"\\/") + 1);
    // 用户 2026-12-01 定稿：备份完成只保留「确定 / 打开镜像位置」。
    // 刚备份完马上又还原是多此一举；需要还原时用户可自行切到还原页选镜像。
    const int choice = CConfirmDlg::Ask2(m_hWnd, Tr(L"备份成功"), message + L"\n" + name,
        Tr(L"确定"), Tr(L"打开镜像位置"), /*defaultIsRight=*/false);
    LogInfo("backup completed dialog: choice=" + std::to_string(choice) +
            " output=" + W2U(output));
    if (choice != 1) return;
    if (output.empty()) {
        LogWarn("backup completed: open-location but output path is empty");
        MessageBoxW(m_hWnd,
                    Tr(L"没有拿到刚完成备份的镜像路径，请到保存位置查看。"),
                    Tr(L"打开镜像位置"), MB_OK | MB_ICONWARNING);
        return;
    }
    const auto folder = output.substr(0, output.find_last_of(L"\\/"));
    ShellExecuteW(m_hWnd, L"open", folder.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

void CMainForm::CheckPendingTaskFlow() {
    if (m_busy) return;
    if (m_worker.joinable()) m_worker.join();
    m_busy = true; m_cancel = false;
    m_workerDest.clear();
    UpdateMainAction();
    SetStatus(Tr(L"正在检查待执行任务，原任务不会被替换或删除…"));
    try {
        m_worker = std::thread([this] {
            std::string detail;
            const auto state = CheckStagedTaskState(&detail);
            m_pendingError = detail;
            m_pendingSummary.clear();
            std::string marker, time, drive, readError;
            if (ReadStagedTextFile(LogBaseDir() + L"\\logs\\pending-restore.txt", marker, readError) &&
                ReadUniqueStagedValue(marker, "time", time) &&
                ReadUniqueStagedValue(marker, "target", drive)) {
                m_pendingSummary = Tr(L"暂存时间：") + U2W(time) + L"\n" + Tr(L"目标：") + U2W(drive);
            }
            PostMessage(WM_PENDING_CHECKED, (WPARAM)state, 0);
        });
    } catch (...) {
        LogError("GUI: unable to create pending-task check worker thread");
        m_busy = false; UpdateMainAction(); SetStatus(Tr(L"线程创建失败"));
    }
}

void CMainForm::OnPendingTaskChecked(int stateValue) {
    if (m_worker.joinable()) m_worker.join();
    m_busy = false; UpdateMainAction();
    if (m_cancel) return;
    const auto state = static_cast<StagedTaskState>(stateValue);
    if (state == StagedTaskState::None) {
        SetStatus(Tr(L"没有待执行的重启任务"));
        MessageBoxW(m_hWnd, Tr(L"没有待执行的重启任务"), Tr(L"待执行任务"), MB_OK | MB_ICONINFORMATION);
        return;
    }
    const bool ready = state == StagedTaskState::Ok;
    std::wstring msg = m_pendingSummary + L"\n" + (ready
        ? Tr(L"任务通过自检。继续将执行原任务，不重新解压镜像。")
        : Tr(L"任务未通过自检，已保留全部数据；请先查看日志。"));
    const int choice = CConfirmDlg::Ask3(m_hWnd, Tr(L"待执行任务"), msg,
        Tr(L"暂不执行"), Tr(L"打开日志"), Tr(L"继续并重启"), 0,
        false, 0, false, !ready);
    if (choice == 1) {
        const auto logs = LogBaseDir() + L"\\logs";
        ShellExecuteW(m_hWnd, L"open", logs.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        LogInfo("pending task check: " + m_pendingError);
        return;
    }
    if (choice != 2 || !ready) return;
    m_busy = true; UpdateMainAction();
    m_pendingArming = true;
    SetStatus(Tr(L"正在重新核对任务并设置单次启动…"));
    try {
        m_worker = std::thread([this] {
            int rc = ArmExistingStagedTask(m_pendingError, m_pendingBootBefore,
                                           [this] { return m_cancel.load(); });
            PostMessage(WM_PENDING_ARMED, (WPARAM)rc, 0);
        });
    } catch (...) {
        LogError("GUI: unable to create pending-task arming worker thread");
        m_pendingArming = false;
        m_busy = false; UpdateMainAction(); SetStatus(Tr(L"线程创建失败"));
    }
}

void CMainForm::OnPendingTaskArmed(int rc) {
    if (m_worker.joinable()) m_worker.join();
    m_pendingArming = false;
    m_busy = false; UpdateMainAction();
    if (m_cancel) {
        if (!UndoExistingStagedArm(m_pendingBootBefore, m_pendingError))
            MessageBoxW(m_hWnd, U2W(m_pendingError).c_str(), Tr(L"待执行任务"), MB_OK | MB_ICONERROR);
        return;
    }
    if (rc != 0) {
        MessageBoxW(m_hWnd, U2W(m_pendingError).c_str(), Tr(L"待执行任务"), MB_OK | MB_ICONERROR);
        return;
    }
    SetStatus(Tr(L"原任务已就绪，正在重启…"));
    RebootNow();
}

namespace {

// 未写完的备份产物路径 —— 必须与 wim.cpp::Capture 的原子写一致
// （它先写 `<目标>.tmp`，成功后 MoveFileEx 改名；中途失败自己会删 tmp）。
// 备份走的是 Capture（req.append=false），所以"半成品"永远是这一个 `.tmp`；
// 最终路径上的文件要么是旧的有效镜像、要么是刚改名完成的成品，**都不能删**。
// 方案 C（ESP 并入）另有中转文件 `<目标>.stage` / `.stage.tmp`（见
// ops.cpp::RunBackup 的 stage 流程），删除白名单见 CleanupIncompleteOutput。
std::wstring IncompletePath(const std::wstring& dest) {
    return dest.empty() ? std::wstring() : dest + L".tmp";
}

// 文件被 worker 持有（或删除失败）时，登记为"下次开机删除"——需要管理员权限，
// 本程序已提权。用于「终止任务并退出」时清掉当下删不掉的半成品镜像。
void RegisterPendingDelete(const std::wstring& path) {
    if (path.empty())
        return;
    ::MoveFileExW(path.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
}

// 「反馈」链接（用户规格 2026-09-23；2026-11-18 由「讨论」改为「反馈」）。
// 初期指向无忧论坛的这个帖子；成熟后换成我们自己的站点 + 报错上报（用网站收集日志）。
// **只改这一处**：GUI 的按钮 tooltip 通过 seedrecover::FeedbackUrl() 取这里的值。
const wchar_t* kSiteUrl =
    L"https://bbs.wuyou.net/forum.php?mod=viewthread&tid=454827";

}  // namespace

namespace seedrecover {
const wchar_t* FeedbackUrl() { return kSiteUrl; }
}  // namespace seedrecover

// ── 「日志」按钮：一键取证（支持包） ─────────────────────────────────────
// 用户规格（2026-10-03）：把"让用户做的事"全部自动化 —— 收集各盘日志 + 抓
// explorer 转储 + 导出事件日志 → 打包到桌面；结果框里再提供"重启进入安全模式"。
void CMainForm::ExportSupportFlow() {
    if (m_busy)
        return;
    m_busy = true;
    m_lastStage = Tr(L"正在收集日志与诊断信息…");
    SetStatus(m_lastStage);
    ShowPostProgress(true);  // 收集/打包可能几十秒，给出持续运行提示
    UpdateMainAction();
    if (m_worker.joinable())
        m_worker.join();
    m_worker = std::thread([this] {
        auto* r = new seedrecover::SupportBundle(
            seedrecover::BuildSupportBundle(std::wstring()));
        ::PostMessage(m_hWnd, WM_SUPPORT_DONE, 0, (LPARAM)r);
    });
}

void CMainForm::OnSupportDone(seedrecover::SupportBundle* rp) {
    seedrecover::SupportBundle r = rp ? *rp : seedrecover::SupportBundle();
    delete rp;
    if (m_worker.joinable())
        m_worker.join();
    m_busy = false;
    ShowPostProgress(false);
    UpdateMainAction();
    if (r.zipPath.empty()) {
        std::wstring msg = Tr(L"导出诊断包失败：") + r.error;
        SetStatus(msg);
        MessageBoxW(m_hWnd, msg.c_str(), Tr(L"日志"), MB_OK | MB_ICONERROR);
        return;
    }
    size_t pos = r.zipPath.find_last_of(L'\\');
    std::wstring file =
        pos == std::wstring::npos ? r.zipPath : r.zipPath.substr(pos + 1);
    SetStatus(Tr(L"诊断包已导出：") + file);
    LogInfo("support bundle exported: " + W2U(r.zipPath) + " (dumps=" +
            std::to_string(r.dumps) + ", events=" + std::to_string(r.eventFiles) +
            ")");
    // 2026-12-06 用户要求：取消「重启进安全模式再测」按钮。旧入口写的是
    // safeboot 持续值，自动清除任务失败时会把用户永久锁在安全模式；这里
    // 只保留导出结果和打开日志目录，不再从日志流程改 BCD。
    // ⚠️ CConfirmDlg 的正文按 '\n' 分行（≤6 行）且单行有宽度上限——
    // 文案必须压成短句；文件名靠「完成」后的资源管理器选中来展示。
    std::wstring msg = std::wstring(Tr(L"诊断包已导出到桌面。\n")) +
                       Tr(L"请把这个文件发给技术支持，并说明出问题的步骤和现象。\n") +
                       Tr(L"压缩包内有系统日志和转储，发送前可以先自行查看。");
    const int choice = CConfirmDlg::Ask2(
        m_hWnd, Tr(L"日志"), msg, Tr(L"完成"), Tr(L"打开日志文件夹"),
        /*defaultIsRight=*/false);
    if (choice == 1) {
        const std::wstring dir = seedrecover::LogBaseDir() + L"\\logs\\collected";
        ::ShellExecuteW(m_hWnd, L"open", dir.c_str(), nullptr, nullptr,
                        SW_SHOWNORMAL);
    } else {
        // 「完成」：在资源管理器里选中刚导出的包，方便用户直接拖进聊天窗口。
        std::wstring args = L"/select,\"" + r.zipPath + L"\"";
        // N19：以主窗为 owner（错误提示有归属）；这是用户显式选择的「完成」，抢前台是预期的。
        ::ShellExecuteW(m_hWnd, L"open", L"explorer.exe", args.c_str(), nullptr,
                        SW_SHOWNORMAL);
    }
}

// 启动检查：救援层失败回执（黑匣子，用户 2026-10-04 规格 2）。任何失败都要
// "开机即报"，而不是让用户回忆/录像。回执由救援层写到每个分区根/ESP，启动
// 收集时已收进 logs\collected；同一回执只提示一次（去重在 CheckLastRescueFailure）。
// P3（PIT-148，用户 2026-10-14）：A/B 类失败（未动目标/引导未验证）→ 三选框
// 「知道了 / 打开日志 / 一键重试」；C 类（已动盘）保持原二选框（只给日志路径）。
void CMainForm::ShowRescueFailureNotice() {
    RescueNotice n = CheckLastRescueFailure();
    if (n.msg.empty())
        return;
    // N20 ③：失败提示统一附上求助渠道（救援层首屏、docs/33 三处一致）。
    n.msg += L"\n\n";
    n.msg += Tr(L"多次失败请把日志发给我们分析：QQ 群 1128237828 / 邮箱 ms_w@qq.com");
    size_t nl = n.msg.find(L'\n');
    SetStatus(nl == std::wstring::npos ? n.msg : n.msg.substr(0, nl));
    int choice;
    if (n.retryable) {
        // 左=知道了（安全默认）、中=打开日志、右=一键重试；回车/ESC 落"知道了"
        //（Ask3 的 defaultIdx=0 = 左按钮，见 confirm_dlg.h）。
        choice = CConfirmDlg::Ask3(
            m_hWnd, Tr(L"还原结果"), n.msg, Tr(L"知道了"), Tr(L"打开日志"),
            Tr(L"一键重试"), /*defaultIdx=*/0);
    } else {
        choice = CConfirmDlg::Ask2(m_hWnd, Tr(L"还原结果"), n.msg,
                                   Tr(L"知道了"), Tr(L"打开日志文件夹"),
                                   /*defaultIsRight=*/false);
        if (choice == 1) {
            std::wstring dir = LogBaseDir() + L"\\logs\\collected";
            ::ShellExecuteW(m_hWnd, L"open", dir.c_str(), nullptr, nullptr,
                            SW_SHOWNORMAL);
        }
        return;
    }
    if (choice == 1) {  // 打开日志
        std::wstring dir = LogBaseDir() + L"\\logs\\collected";
        ::ShellExecuteW(m_hWnd, L"open", dir.c_str(), nullptr, nullptr,
                        SW_SHOWNORMAL);
    } else if (choice == 2) {  // 一键重试
        // 二次确认（fail-safe）：重试会重新暂存 + 可能重启。
        std::wstring cfm = std::wstring(
                               Tr(L"将使用上次的镜像、目标及准备选项重新还原。重试不保留旧系统；需要保留时，请取消并从正常还原流程重新选择。\n")) +
                           Tr(L"确认继续？");
        int r = CConfirmDlg::Ask2(m_hWnd, Tr(L"一键重试"), cfm, Tr(L"取消"),
                                  Tr(L"立即重试"),
                                  /*defaultIsRight=*/false);  // 默认取消=安全
        if (r == 1)
            StartRetryStagedRestore();
    }
}

// N20 批2（④）：救援层回滚成功后，在旧系统 ProgramData\SeedRecover 写下一行
// "上次任务未完成"标记。这里**读到即删**（先删再提示，避免二次打扰），提示里给
// 求助渠道；只碰这一个文件，不写注册表/启动项/服务。
void CMainForm::ShowPendingTaskNotice() {
    wchar_t pd[MAX_PATH] = {};
    if (!::GetEnvironmentVariableW(L"ProgramData", pd, MAX_PATH) || !pd[0]) return;
    std::wstring content;
    if (!seedrecover::TakePendingTaskMarker(pd, content)) return;
    LogInfo("pending-task marker consumed (self-deleted)");
    std::wstring msg = Tr(L"上次还原任务未完成：系统已回滚到原来的系统。");
    // 标记里的 when= 行帮用户对上时间；没有就不显示这一行。
    size_t wp = content.find(L"when=");
    if (wp != std::wstring::npos) {
        size_t e = content.find(L'\n', wp);
        std::wstring when = content.substr(
            wp + 5, (e == std::wstring::npos ? content.size() : e) - wp - 5);
        if (!when.empty()) msg += std::wstring(L"\n") + Tr(L"记录时间：") + when;
    }
    msg += L"\n\n";
    msg += Tr(L"请确认系统是否正常；如需要分析，请把日志发给我们：QQ 群 1128237828 / 邮箱 ms_w@qq.com");
    SetStatus(Tr(L"上次还原任务未完成"));
    MessageBoxW(m_hWnd, msg.c_str(), Tr(L"还原结果"), MB_OK | MB_ICONWARNING);
}

// 菜单模式自证（2026-11-06）：装了常驻菜单 ≠ 救援层跑过。判据 = 本次开机晚于
// 安装时刻、但 collected 里没有任何晚于安装时刻的新回执。命中就明确提示，
// 不再"默认已安装即成功"。提示看过后写 .menu-ack，下次启动才允许清掉现场。
void CMainForm::ShowMenuRescueNotice() {
    std::string installTime, detail;
    seedrecover::MenuRescueState st =
        seedrecover::CheckMenuRescueExecution(installTime, detail);
    if (st != seedrecover::MenuRescueState::NeverExecuted)
        return;
    LogWarn("menu rescue never executed: " + detail);
    std::wstring msg = Tr(L"已安装的还原菜单没有被引导执行。\n");
    msg += Tr(L"安装时间 ") + U2W(installTime) +
           Tr(L"，之后没有新的救援回执。\n");
    // 2026-11-06 用户确认“确实按了 F10 并选了 SeedRecover 仍回到 Windows”，
    // 不能再把“无救援回执”直接归因于没选：固件跳过失效/非首位启动项同样会静默回落。
    msg += Tr(L"可能原因：选了 SeedRecover 但固件跳过了该启动项（BootOrder 前面有失效条目时常见），或救援层没有启动。\n");
    // 2026-11-06 P0-2：热键原来在本条提示里写死成 F10；本机（Gigabyte/AMI）实际识别到的是 F12，
    // 用户照 F10 按自然没反应。改为运行时取本机识别的键。
    // beta.8：VMware 客户机没有"开机按键窗口"—— 改走电源菜单「打开电源时进入固件」。
    // beta.9（测试台）：文案里不再保留 "F10" 字面量 —— 热键是运行时值，
    // lang/en.lang 里出现 F10 就说明有人又把键写死了（改为 %ls 占位）。
    std::wstring step;
    if (IsVmwareGuest()) {
        step = Tr(L"正确操作：关机，然后用「电源 → 打开电源时进入固件」选 SeedRecover。\n");
    } else {
        wchar_t stepBuf[512] = {};
        swprintf(stepBuf, 512,
                 Tr(L"正确操作：开机时按 %ls（该机型也可能是 F12/Esc；BIOS 机器则连续按 ↑/↓）→ 选 SeedRecover。\n"),
                 BootMenuKeyHint().c_str());
        step = stepBuf;
    }
    msg += step;
    if (IsVmwareGuest())
        msg += Tr(L"若启动菜单未出现：关机后「电源 → 打开电源时进入固件」，在 Boot 页把 SeedRecover 调到首位再试。\n");
    else
        msg += Tr(L"若按该键无反应：重启进入固件设置（Windows 设置→恢复→高级启动→立即重启→疑难解答→UEFI 固件设置），在启动项里直接选 SeedRecover。\n");
    msg += Tr(L"若确认已选仍回到 Windows，请把 logs\\collected 发给技术支持；启动项丢失时重新运行本程序安装菜单。");
    MessageBoxW(m_hWnd, msg.c_str(), Tr(L"还原菜单未执行"),
                MB_OK | MB_ICONWARNING);
    seedrecover::AcknowledgeMenuRescue();
}

// 启动兜底（2026-11-06）：safeboot 仍被置位。正常情况下「日志」入口设置时会
// 武装"下一次登录自动清除"；这里兜两种情况：用户手动塞了 safeboot、自动退出
// 任务被安全软件拦住、或旧版本留下的设置。提示必须明确，不能默认成功。
void CMainForm::ShowSafeBootExitNotice() {
    std::string log;
    seedrecover::SafeBootState st = seedrecover::BcdGetSafeBootState(log);
    if (st == seedrecover::SafeBootState::None) return;
    LogWarn(std::string("startup: safeboot state=") +
            (st == seedrecover::SafeBootState::Minimal ? "minimal" : "unknown") +
            " | " + log);
    if (st == seedrecover::SafeBootState::Unknown) return;  // 判定不了就别乱弹
    const bool inSafe = ::GetSystemMetrics(SM_CLEANBOOT) != 0;
    std::wstring msg =
        inSafe ? Tr(L"当前处于安全模式（safeboot 仍被置位）。\n")
               : Tr(L"BCD 里仍开着安全模式，下次启动会进入安全模式。\n");
    msg += Tr(L"双系统下 {current} 可能是另一个系统；\n");
    msg += Tr(L"BitLocker 机器重启可能要求恢复密钥。\n");
    msg += Tr(L"是否现在退出安全模式并重启？");
    int choice = CConfirmDlg::Ask2(m_hWnd, Tr(L"安全模式"), msg,
                                   Tr(L"暂时保留"), Tr(L"退出并重启"),
                                   /*defaultIsRight=*/false);
    if (choice != 1) {
        LogInfo("safe boot exit declined by user");
        return;
    }
    std::string slog;
    bool ok = seedrecover::BcdSetSafeBootOnce(false, slog);
    LogInfo("safe boot exit: " + slog);
    if (!ok) {
        MessageBoxW(m_hWnd, (Tr(L"退出安全模式失败：") + U2W(slog)).c_str(),
                    Tr(L"安全模式"), MB_OK | MB_ICONERROR);
        return;
    }
    RebootNow();
}

// 一键重试（P3 / PIT-148）：读 conf → StageRestore；成功后若需重启则自动
// shutdown /r（与正常还原暂存一致）。worker 用 BELOW_NORMAL，与既有 worker
// 同款（PIT-071：别把 UI 饿死）。
void CMainForm::StartRetryStagedRestore() {
    if (m_busy)
        return;
    m_busy = true;
    UpdateMainAction();
    SetStatus(Tr(L"正在重试..."));
    SetProgress(0);
    ShowProgress(true);
    m_start = std::chrono::steady_clock::now();
    SetTimer(m_hWnd, 1, 1000, nullptr);
    LogInfo("GUI retry start");
    if (m_worker.joinable())
        m_worker.join();
    m_cancel = false;
    m_retryErr.clear();
    m_stagingWorkerActive = true;
    try { m_worker = std::thread([this] {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        bool reboot = false;
        std::string err;
        int rc = RetryStagedRestore(
            err, &reboot, [this] { return m_cancel.load(); },
            [this](int pct, const std::string& stage) {
                auto* s = new std::wstring(U2W(stage));
                if (!::PostMessageW(m_hWnd, WM_PROGRESS_UPDATE, (WPARAM)pct,
                                    (LPARAM)s)) {
                    delete s;
                    return false;
                }
                return !m_cancel.load();
            });
        m_retryErr = err;
        last_err_ = err;
        PostMessage(WM_RETRY_DONE, (WPARAM)rc, (LPARAM)(reboot ? 1 : 0));
    }); } catch (...) {
        LogError("GUI: unable to create retry worker thread");
        m_stagingWorkerActive = false;
        m_busy = false;
        KillTimer(m_hWnd, 1); ShowProgress(false); UpdateMainAction();
        SetStatus(Tr(L"线程创建失败"));
        MessageBoxW(m_hWnd, Tr(L"无法创建工作线程，请重试"), Tr(L"错误"), MB_OK | MB_ICONERROR);
    }
}

// ────────────────── 忙时关闭 / 终止并退出（2026-09-20 用户规格） ──────────────────
//
// 以前：任务执行中点关闭**完全没有反应**（Notify 的 m_busy 早退把点击吞了），
// 唯一出路是干等任务跑完。现在：默认「继续等待」，也可选「终止并退出」——
// 立即中止任务并删除未写完的镜像。
// 中止走既有取消链路：m_cancel=true → 进度回调返回 ABORT（wim.cpp:109）→
// wimlib 在**下一次进度回调**就收手（实测亚秒级），不会留下"写入中"的坏镜像。

bool CMainForm::AskBusyClose() {
    if (!m_busy)
        return true;
    std::wstring msg = Tr(L"任务正在执行中（已用 ") + ElapsedText() + Tr(L"）。\n" L"选择「继续等待」：任务照常进行，不受影响。\n" L"选择「终止并退出」：停止后续操作，等当前步骤安全结束后退出。\n" L"已完成的步骤保留；未完成的临时镜像会清理，不删除已有镜像。");
    if (m_stagingWorkerActive || m_pendingArming)
        msg += Tr(L"\n若重启任务已提交，会保留任务并停止自动重启；下次手动重启仍可能执行任务。");
    // 默认项 = 左按钮 =「继续等待」：回车/ESC 都落在安全项上，防误取消。
    int r = CConfirmDlg::Ask2(m_hWnd, Tr(L"任务执行中"), msg, Tr(L"继续等待"),
                              Tr(L"终止并退出"), /*defaultIsRight=*/false);
    return r != 0;  // 0 = 继续等待
}

// BitLocker 提醒（用户规格 2026-09-23）：有加密卷时提醒"没密钥则数据无法恢复"，
// 用户可选继续/退出（默认**退出**=安全项）。返回 true = 继续。
// 静默模式跳过弹框（无人值守），但仍写一条日志。
bool CMainForm::AskBitLockerWarning(const std::vector<std::wstring>& vols) {
    if (vols.empty())
        return true;
    std::wstring list;
    for (size_t i = 0; i < vols.size(); ++i) {
        if (i)
            list += Tr(L"、");
        list += vols[i];
    }
    LogInfo("BitLocker volumes detected: " + W2U(list));
    if (IsSilent())
        return true;
    // 文案按用户 2026-09-23 的反馈断行（原第 2 行太长被右边裁掉）：
    // 在"这些卷的数据在还原后"处加逗号换行，末尾挪到下一行。
    std::wstring msg = Tr(L"检测到本机有 BitLocker 加密的卷：") + list + Tr(L"\n" L"如果你没有对应的密码 / 恢复密钥，这些卷的数据在还原后，\n" L"将无法恢复。是否继续还原？");
    return CConfirmDlg::Ask2(m_hWnd, Tr(L"BitLocker 提醒"), msg, Tr(L"退出"), Tr(L"继续"),
                             /*defaultIsRight=*/false) == 1;
}

// 目标盘健康警告（PIT-086，用户 2026-09-26）：还原要格式化目标分区，若目标盘已现坏道，
// 还原完系统照样可能起不来 —— 先警告，让用户决定要不要先换盘。返回 true = 继续。
// 静默模式跳过弹框（无人值守），但仍写一条日志。
bool CMainForm::AskDiskHealthWarning(int diskIndex) {
    std::string hw = seedrecover::CheckDiskHealth(diskIndex);
    if (hw.empty())
        return true;  // 健康 或 取不到 SMART（NVMe/RAID/USB）→ 放行
    LogInfo("target disk health warning: " + hw);
    if (IsSilent())
        return true;
    std::wstring msg = U2W(hw) + Tr(L"\n\n是否仍要继续还原？");
    return CConfirmDlg::Ask2(m_hWnd, Tr(L"磁盘健康警告"), msg, Tr(L"取消"), Tr(L"仍然继续"),
                             /*defaultIsRight=*/false) == 1;
}

void CMainForm::CancelAndExit() {
    if (m_cancelling)
        return;
    m_cancelling = true;
    m_stoppedCompletion = seedrecover::StoppedCompletion::Stopped;
    LogInfo("GUI: user chose cancel-and-exit while busy");
    m_cancel = true;  // → 进度回调返回 true → wimlib ABORT
    SetStatus(Tr(L"正在停止任务；等待当前步骤安全结束后退出…"));

    // 等 worker 收手（正常 <1s）。期间保持消息泵活着，否则窗口白屏卡住。
    ::EnableWindow(m_hWnd, FALSE);
    const auto t0 = std::chrono::steady_clock::now();
    while (m_busy) {
        MSG m;
        while (::PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
            ::TranslateMessage(&m);
            ::DispatchMessageW(&m);
        }
        if (!m_busy)
            break;
        if (seedrecover::BusyCancelTimeout(m_atomicBackupCancel, m_pendingArming,
                std::chrono::duration_cast<std::chrono::seconds>(
                    std::chrono::steady_clock::now() - t0).count()))
            break;
        ::Sleep(20);
    }
    if (m_busy) {
        // 兜底：优雅取消没生效（例如卡在不可中断的 IO/驱动阶段）→ 直接杀进程。
        // 此刻临时文件仍被 worker 持有，删不掉 → 登记"下次开机删除"。
        LogInfo("GUI: worker still busy after 10s -> hard kill");
        if (!m_workerDest.empty()) for (const auto& p : {IncompletePath(m_workerDest),
                              m_workerDest + L".stage",
                              m_workerDest + L".stage.tmp",
                              // 加密备份的明文中转（绝不能留下明文）
                              m_workerDest + L".plain.tmp",
                              m_workerDest + L".plain.tmp.stage",
                              m_workerDest + L".plain.tmp.stage.tmp"})
            RegisterPendingDelete(p);
        ::TerminateProcess(::GetCurrentProcess(), 0);
        return;
    }
    if (m_worker.joinable())
        m_worker.join();  // 已自然结束，立即返回
    CleanupIncompleteOutput();
    ::EnableWindow(m_hWnd, TRUE);
    // Only the late-commit case needs an outcome notice. Do not delete a
    // successful pending marker or silently claim the armed task was undone.
    if (m_stoppedCompletion == seedrecover::StoppedCompletion::StagedTaskRetained) {
        if (m_coldTaskRetained)
            MessageBoxW(m_hWnd,
                Tr(L"「重启后备份」任务已准备完成，已停止本程序的自动重启，但任务没有撤销。\n下次手动重启仍可能进入恢复环境执行备份。需要撤销时，请重新打开本程序，从「工具箱 → 开机与修复」移除开机恢复入口；这类任务不会出现在「待执行任务」列表。"),
                Tr(L"任务已保留，未自动重启"), MB_OK | MB_ICONINFORMATION);
        else
            MessageBoxW(m_hWnd,
                Tr(L"待执行任务已准备完成，已停止本程序的自动重启，但任务没有撤销。\n下次手动重启仍可能执行备份或还原。需要撤销时，请重新打开本程序，从「工具箱 → 开机与修复」移除开机恢复入口；需要继续时查看「待执行任务」。"),
                Tr(L"任务已保留，未自动重启"), MB_OK | MB_ICONINFORMATION);
    }
    else if (m_stoppedCompletion == seedrecover::StoppedCompletion::AppliedUnfinished)
        MessageBoxW(m_hWnd,
            Tr(L"系统文件已经写入，不能把本次终止当成撤销还原。\n引导或后续准备尚未完成，请保留日志并处理未完成步骤，不要直接重复还原。"),
            Tr(L"已写入系统，后续步骤未完成"), MB_OK | MB_ICONWARNING);
    else if (m_stoppedCompletion == seedrecover::StoppedCompletion::RestoreFinished)
        MessageBoxW(m_hWnd,
            Tr(L"还原在终止请求生效前已经完成，已停止自动重启。\n已写入的系统会保留，退出程序不会撤销还原。"),
            Tr(L"还原已完成，未自动重启"), MB_OK | MB_ICONINFORMATION);
    Close();  // → WM_CLOSE（m_busy 已清）→ 正常关窗
}

void CMainForm::CleanupIncompleteOutput() {
    // 只删**本次正在写的半成品**（见 wim.cpp::Capture 的原子写与 ops.cpp::RunBackup
    // 的 stage 流程）：`<目标>.tmp`（Capture）、`<目标>.stage` + `<目标>.stage.tmp`
    // （ESP 并入中转）。**绝不能删最终路径** —— 那里可能是用户之前就存在的
    // 有效镜像，或 ESP 并入失败时已 rename 交付的主镜像。
    if (m_workerDest.empty())
        return;
    for (const auto& tmp : {IncompletePath(m_workerDest),
                            m_workerDest + L".stage",
                            m_workerDest + L".stage.tmp",
                            // 加密备份的明文中转（绝不能留下明文）
                            m_workerDest + L".plain.tmp",
                            m_workerDest + L".plain.tmp.stage",
                            m_workerDest + L".plain.tmp.stage.tmp"}) {
        if (::GetFileAttributesW(tmp.c_str()) == INVALID_FILE_ATTRIBUTES)
            continue;  // 正常取消时 Capture/RunBackup 已经删过了，这里是兜底
        ::SetFileAttributesW(tmp.c_str(), FILE_ATTRIBUTE_NORMAL);
        if (::DeleteFileW(tmp.c_str())) {
            LogInfo("cancel: removed incomplete temp " + W2U(tmp));
        } else {
            LogError("cancel: cannot remove incomplete temp (err=" +
                     std::to_string(::GetLastError()) +
                     "), scheduled at reboot");
            RegisterPendingDelete(tmp);
        }
    }
    m_workerDest.clear();
}

// ────────────────── 事件路由 ──────────────────

void CMainForm::Notify(TNotifyUI& msg) {
    // 关闭按钮必须**先于** m_busy 早退处理：原来那句 `if (m_busy) return;` 把
    // 关闭点击也一起吞掉了，于是下面那段按 m_busy 分流的关闭分支成了**死代码**，
    // 表现为「任务执行中点右上角叉叉完全没反应」（用户 2026-09-20 实测吐槽）。
    if (msg.sType == DUI_MSGTYPE_CLICK &&
        msg.pSender->GetName() == CDuiString(_T("CloseBtn"))) {
        if (m_cancelling)
            return;
        if (!m_busy) {
            Close();
            return;
        }
        if (AskBusyClose())
            CancelAndExit();  // 选了「继续等待」则什么都不做（任务继续）
        return;
    }
    using wizard::Page;
    using wizard::Task;
    if (m_rendering || !msg.pSender || m_cancelling) return;
    const CDuiString id=msg.pSender->GetName();
    auto& pm=m_PaintManager;
    const bool click=msg.sType==DUI_MSGTYPE_CLICK;
    const bool select=msg.sType==DUI_MSGTYPE_ITEMSELECT;
    if (click && id==L"MinBtn") { SendMessage(WM_SYSCOMMAND,SC_MINIMIZE,0); return; }
    if (!msg.pSender->IsVisible() || !msg.pSender->IsEnabled()) return;
    if (select && id==L"CpuCapBox" && m_backupMode) { ApplyCpuCapFromUi(); return; }
    if (m_busy) return;
    const auto page=m_flow.page;
    if (click) {
        if (id==L"HomeBtn" || (id==L"FinishBtn" && page==Page::Result)) { ChangePage(Page::Home); return; }
        if (id==L"MoreBtn") { ChangePage(Page::Tools); return; }
        if (id==L"HelpBtn") { ChangePage(Page::Help); return; }
        if (id==L"SiteLink" && page==Page::Help) {
            ::ShellExecuteW(m_hWnd,L"open",kSiteUrl,nullptr,nullptr,SW_SHOWNORMAL);
            return;
        }
        if (page==Page::Home) {
            if (id==L"InstallTask") OpenTask(Task::Install);
            if (id==L"RestoreTask") OpenTask(Task::Restore);
            if (id==L"BackupTask") OpenTask(Task::Backup);
            return;
        }
        if (id==L"BackBtn") {
            if (m_flow.back()) ChangePage(m_flow.page);
            return;
        }
        if (page==Page::Tools || page==Page::Group) {
            if (wcsncmp(id.GetData(),L"Row",3)==0)
                OnWizardRow(_wtoi(id.GetData()+3)-1,msg.pSender->GetPos());
            return;
        }
        if (id==L"NextBtn") {
            if (page==Page::File) SyncImagePathFromUi();
            SyncWizardState();
            if (m_flow.next()) ChangePage(m_flow.page);
            else { UpdateMainAction(); SetIdleStatus(); }
            return;
        }
        if (page==Page::File) {
            if (id==L"BrowseBtn") {
                if (m_backupMode) BrowseSaveFile(); else BrowseWimFile();
            } else if (!m_backupMode) {
                if (id==L"SearchBtn") OnSearchImages();
                if (id==L"IsoBtn") {
                    SyncImagePathFromUi();
                    ExtractIsoFlow(wizard::hasExt(m_wimPath,L".iso") ? m_wimPath : std::wstring());
                }
                if (id==L"VerifyBtn" || id==L"CheckOnlyBtn") {
                    SyncImagePathFromUi();
                    SyncWizardState();
                    if (m_flow.file) RunToolCommand(4);
                }
            }
            return;
        }
        if (id==L"RefreshBtn" && page==Page::Partition) { RunToolCommand(26); return; }
        if (page==Page::Advanced) {
            if (id==L"DoneBtn") {
                SyncWizardState();
                if (ValidateOptions()) ChangePage(Page::Review);
            } else if (id==L"EncryptBtn" && m_backupMode) {
                RunToolCommand(6);
                UpdateMainAction();
            }
            return;
        }
        if (page!=Page::Review && page!=Page::Result) return;
        if (id==L"AdvancedBtn") {
            SyncWizardState();
            m_flow.advanced();
            if (m_flow.page==Page::Advanced) {
                RefreshBootMenuBtn();
                ChangePage(Page::Advanced);
            }
        } else if (id==L"DetailsBtn") {
            MessageBoxW(m_hWnd,WizardView().details(m_flow.task).c_str(),Tr(L"查看完整信息"),
                        MB_OK|MB_ICONINFORMATION);
        } else if (id==L"MainAction") {
            // Never infer consent from button colour, a shortcut or a cached selection.
            SyncWizardState();
            if (!m_flow.canRun() || !ValidateOptions()) {
                ClearReview(); UpdateMainAction(); return;
            }
            const auto v=WizardView();
            ClearReview();
            UpdateMainAction();
            if (m_backupMode && v.append()) RunToolCommand(5);
            else if (m_backupMode && v.reboot()) RunToolCommand(20);
            else if (m_backupMode) StartBackup();
            else if (v.bootOnly) RunToolCommand(23);
            else StartRestore();
            if (!m_busy) UpdateMainAction();
        }
        return;
    }
    if (msg.sType==DUI_MSGTYPE_SELECTCHANGED) {
        if (id==L"Acknowledge" && page==Page::Review) {
            m_flow.checked=wizard::checked(pm,L"Acknowledge");
            m_reviewed=m_flow.checked?WizardView().details(m_flow.task):std::wstring();
            UpdateMainAction();
        } else if (id==L"UsbCheck" && page==Page::Partition) RunToolCommand(11);
        else if (page==Page::Advanced) {
            if (id==L"VerifyCheck") m_restoreVerifyImage=wizard::checked(pm,L"VerifyCheck");
            if (id==L"BootCheck" && wizard::checked(pm,L"BootCheck")) {
                for (auto other:{L"Silent",L"Universal",L"VerifyCheck"}) wizard::check(pm,other,false);
                m_restoreVerifyImage=false;
            }
            UpdateMainAction();
        }
    } else if (select) {
        if (id==L"PartitionBox" && page==Page::Partition) {
            m_selPart=wizard::selection(pm,L"PartitionBox");
            UpdateDefaultNote();
            ClearReview();
            UpdateMainAction();
            SetIdleStatus();
        } else if (id==L"ImageIndexBox" && page==Page::File) {
            const int i=wizard::selection(pm,L"ImageIndexBox");
            if (i>=0 && i<(int)m_imgIdx.size()) m_selImageIndex=m_imgIdx[i];
            ClearReview();
            UpdateMainAction();
        } else if (id==L"FormatBox" && page==Page::File && m_backupMode) {
            SyncPathExtFromFormat();
            UpdateMainAction();
            SetIdleStatus();
        } else if (id==L"MethodBox" && page==Page::Advanced && m_backupMode) {
            const int method=wizard::selection(pm,L"MethodBox");
            m_backupCold=method==1 || method==4;
            if (method==2) wizard::check(pm,L"Silent",false);
            UpdateMainAction();
        }
    } else if (msg.sType==DUI_MSGTYPE_TEXTCHANGED && id==L"ImagePath") SyncImagePathFromUi();
    WindowImplBase::Notify(msg);
}
