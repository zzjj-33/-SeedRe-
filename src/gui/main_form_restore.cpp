// 拆分自 src/gui/main_form.cpp（按职责）：还原流程（UI 校验 + worker 线程暂存）。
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

// ────────────────── 还原（UI 校验 + worker 线程暂存） ──────────────────

namespace {

// 确认框里「还原日志将放到 X: 盘」的提示：只有程序自身在目标盘或只读盘上时才需要提。
// （用户 2026-09-23：合并进确认框，不再单独弹第二个 MessageBox。）
std::wstring RestoreLogNote(const PartitionInfo& part) {
    std::wstring ed = ExeDir();
    wchar_t exL = ed.empty() ? 0 : ed[0];
    wchar_t tgL = part.letter.empty() ? 0 : part.letter[0];
    wchar_t exRoot[4] = {exL, L':', L'\\', 0};
    const bool onTarget = exL && tgL && towupper(exL) == towupper(tgL);
    const bool fixedDisk = exL && GetDriveTypeW(exRoot) == DRIVE_FIXED;
    if (!onTarget && fixedDisk) return std::wstring();
    std::wstring dd = FindDataDrive();
    LogInfo("logs will be placed on data drive (exe dir is target/read-only)");
    return dd.empty() ? std::wstring()
                      : (Tr(L"（还原日志将放到 ") + dd.substr(0, 1) + Tr(L": 盘）"));
}

// 启动方式与目标盘风格不一致时的提示行（只提示、不阻止 —— 用户明确要求保留选择权）。
std::wstring RestoreBootModeNote(bool sessionUefi, bool targetGpt) {
    if (!sessionUefi && targetGpt)
        return Tr(L"当前恢复环境以 Legacy 方式启动、目标盘为 GPT："
                  L"还原后请在 BIOS 中改为 UEFI 启动；若启动菜单里没有 "
                  L"Windows，用「修复引导」。");
    if (sessionUefi && !targetGpt)
        return Tr(L"当前恢复环境以 UEFI 方式启动、目标盘为 MBR："
                  L"还原后请在 BIOS 中改为 Legacy/CSM 启动。");
    return std::wstring();
}

// PIT-211：机器名 = W<大版本><厂家><YYMMDDHHMMSS>
std::wstring MakeRestoreComputerName(const PartitionInfo& part) {
    std::wstring vendor;
    LocalBootMenuKey(&vendor);
    int major = WindowsMajorOfDir(
        (part.letter.empty() ? std::wstring(L"C") : part.letter.substr(0, 1)) +
        L":\\Windows");
    if (major == 0) major = 10;
    SYSTEMTIME nowSt = {};
    GetLocalTime(&nowSt);
    return MakeComputerName(vendor, major, nowSt.wYear, nowSt.wMonth, nowSt.wDay,
                            nowSt.wHour, nowSt.wMinute, nowSt.wSecond);
}

}  // namespace

bool CMainForm::AskWin7X86GptWarning(bool win7x86, bool targetIsGpt,
                                     bool silent) {
    if (!win7x86 || !targetIsGpt) return true;
    LogWarn("win7x86-gpt: 32-bit Windows 7 image on GPT target "
            "(warning, not a block)");
    // 静默模式不弹框：它是显式的无人值守路径，不能被模态框卡住；日志保留证据。
    if (silent) return true;
    return CConfirmDlg::Ask2(
               m_hWnd, Tr(L"32 位 Windows 7 与 GPT 磁盘"),
               Tr(L"检测到镜像是 32 位 Windows 7，目标磁盘为 GPT。\n"
                  L"32 位 Windows 7 不支持从 GPT 磁盘启动，\n"
                  L"Legacy/BIOS 启动也一样，还原后可能蓝屏或无法开机。\n"
                  L"建议改用 MBR 磁盘，或改为还原 64 位系统；\n"
                  L"如果仍要继续，请自行承担风险。\n"
                  L"仍要继续还原吗？"),
               Tr(L"取消"), Tr(L"仍然继续还原"),
               /*defaultIsRight=*/false) == 1;
}

// ── 需求 2/3（用户 2026-11-09）────────────────────────────────────────────
// 现场（E:\我的下载\SeedRecover-logs-20261109-173704）：镜像在 UDF 光驱 E:，
// 重启后 ISO 不再挂载，救援层 /dev/sr0 mount=FAIL，三轮扫描后 image not found。
// 网络镜像同理（救援层没有网络栈）；U盘可能被拔掉/换机。
// 所以「暂存+重启」/「常驻菜单」这两条链路必须先把镜像放到**本地固定盘**；
// 软件自身在系统盘或目标盘上时也在还原前复制到其它固定盘（还原后还能用）。
// 只在 UI 线程做判定 + 询问，真正的复制在 worker（大镜像几 GB，不能卡界面）。
bool CMainForm::PrepareRestorePlacement(const PartitionInfo& part,
                                        bool staged) {
    m_copyImage = false;
    m_copyImageSrc.clear();
    m_copyImageDir.clear();
    m_selfSettle = false;
    m_placementNote.clear();

    const wchar_t tgt = part.letter.empty() ? 0 : part.letter[0];
    const std::wstring exeDir = ExeDir();
    // 单文件（便携）版：真身被解包到 %LOCALAPPDATA%\SeedRecover\app，那不是用户
    // 眼里的"软件所在文件夹"。用户 2026-11-09 规格：单文件运行时**就直接放在
    // 单文件旁边**，不再建 images 子目录。
    const bool portable = seedrecover::IsPortableRuntime();
    const std::wstring origin = portable ? seedrecover::PortableOriginDir()
                                         : std::wstring();
    const bool originOk = origin.size() > 1 && origin[1] == L':';
    const std::wstring homeDir = originOk ? origin : exeDir;
    const MediaKind mk = ClassifyMedia(m_wimPath);
    const bool imgNeeds = ImageNeedsLocalCopy(m_wimPath);
    const bool imgOnTarget = PathOnDrive(m_wimPath, tgt);
    const bool exeOnSys = PathOnSystemDrive(homeDir);
    const bool exeOnTgt = PathOnDrive(homeDir, tgt);
    // 需求 1（进一步记录日志）：判定依据一次写全 —— 现场只看这一行就知道
    // 为什么复制/不复制、软件和镜像各在哪块盘上。
    LogInfo(std::string("placement: image=") + W2U(m_wimPath) + " media=" +
            MediaKindTag(mk) + " onTarget=" + (imgOnTarget ? "yes" : "no") +
            " onSystem=" + (PathOnSystemDrive(m_wimPath) ? "yes" : "no") +
            " | exe=" + W2U(exeDir) + " onTarget=" +
            (PathOnDrive(exeDir, tgt) ? "yes" : "no") + " onSystem=" +
            (PathOnSystemDrive(exeDir) ? "yes" : "no") +
            " portable=" + (portable ? "yes" : "no") + " home=" + W2U(homeDir) +
            " | targetDisk=" + std::to_string(part.diskIndex) + " staged=" +
            (staged ? "yes" : "no"));

    // ③ 软件自身在系统盘/目标盘上 → 复制到别的固定盘（需求 3）。
    //    放在确认框之前判定、worker 里执行（SettleHome(force)）。
    //    单文件版不搬：%LOCALAPPDATA% 里只是解包出来的临时副本，用户真正的"软件"
    //    是那个单文件本身（用户在管，随时能再解包）；搬它只会留下一坨垃圾。
    wchar_t exRoot[4] = {homeDir.size() > 1 ? homeDir[0] : L'\0', L':', L'\\', 0};
    // 评审 R7（2026-11-10）：就地还原（staged=false）只格式化**目标分区**，系统盘
    // 不动 → 软件在系统盘时不必白搬一份（几十 MB 白白复制，还会把 home 挪走）。
    // 只有两种情况非搬不可：
    //   · 软件就在目标分区上：格式化会连它一起抹掉；
    //   · 暂存还原且软件在系统盘上：重启后系统盘会被新系统整盘覆盖。
    const bool settleNeeded = exeOnTgt || (staged && exeOnSys);
    if (!portable && settleNeeded && homeDir.size() > 1 &&
        GetDriveTypeW(exRoot) == DRIVE_FIXED) {
        m_selfSettle = true;
        LogInfo("placement: software on system/target drive -> copy app to "
                "another fixed drive before restore");
        if (FindDataDrive(tgt).empty()) {
            LogWarn("placement: no other fixed drive to hold the app copy");
            m_placementNote = Tr(L"没有其它本地盘保存程序副本；还原后本程序可能随目标盘一起丢失。");
        }
    } else if (portable) {
        LogInfo("placement: portable single-file run -> skip self settle "
                "(extracted copy under LOCALAPPDATA is disposable)");
    }

    // ② 镜像在光盘/U盘/网络（重启后读不到）或目标盘（会被一起清掉）上 → 复制。
    //    就地还原是 Windows 自己读镜像 → 不需要（staged=false 时跳过）。
    if (!staged || (!imgNeeds && !imgOnTarget))
        return true;
    std::wstring dir;
    {
        const bool exeFixed =
            homeDir.size() > 1 && GetDriveTypeW(exRoot) == DRIVE_FIXED;
        const bool exeSafe = exeFixed && !exeOnSys && !exeOnTgt;
        if (exeSafe)
            // 安装版 → <软件目录>\images；单文件版 → 直接放单文件所在目录。
            dir = portable ? homeDir : homeDir + L"\\images";
        else {
            const std::wstring dd = FindDataDrive(tgt);
            if (!dd.empty())
                dir = dd + L"SeedRecover\\images";  // 软件目录不安全 → 数据盘
        }
    }
    if (dir.empty()) {
        LogError("placement: no local fixed dir for image copy");
        MessageBoxW(m_hWnd,
                    Tr(L"镜像位于光盘/U盘/网络（或目标盘）上，重启进入恢复环境后"
                       L"读不到它；而本机没有其它可写的本地盘可以存放。\n\n"
                       L"请先手动把镜像复制到本地硬盘（如 D:\\），再重新选择。"),
                    Tr(L"无法继续"), MB_OK | MB_ICONERROR);
        SetStatus(Tr(L"已中止：没有可存放镜像的本地盘"));
        return false;
    }
    if (!IsSilent()) {
        std::wstring why;
        if (imgNeeds) {
            const wchar_t* kind =
                mk == MediaKind::Optical ? Tr(L"光盘")
                : mk == MediaKind::Removable ? Tr(L"U盘/移动硬盘")
                                             : Tr(L"网络");
            why = std::wstring(Tr(L"镜像位于")) + kind +
                  Tr(L"：重启进入恢复环境后可能读不到它，还原会失败。");
        } else {
            why = Tr(L"镜像在即将还原的目标盘上，还原时会被一起清掉。");
        }
        m_placementNote += (m_placementNote.empty() ? L"" : L"\n") + why +
            L"\n" + Tr(L"确认后先复制镜像，不覆盖已有文件：") + dir;
    } else {
        LogInfo("placement: silent mode -> copy image without asking");
    }
    m_copyImage = true;
    m_copyImageSrc = m_wimPath;
    m_copyImageDir = dir;
    LogInfo("placement: will copy image to " + W2U(dir));
    return true;
}

void CMainForm::StartRestore() {
    if (m_busy || m_backupMode || !m_imageOk || !SelectedImageDesc() ||
        m_lastLoadedWim != m_wimPath) return;
    if (m_wimListLoading) {
        SetStatus(Tr(L"正在读取镜像，请稍候…"));
        return;
    }
    if (m_wimPath.empty()) { SetStatus(Tr(L"请先选择镜像文件")); return; }
    if (m_selPart < 0 || m_selPart >= (int)m_parts.size()) {
        SetStatus(Tr(L"请选择目标分区")); return;
    }
    m_restoreTarget = m_parts[m_selPart];
    m_restoreTargetIdentity = BuildStagedTargetIdentity(m_restoreTarget,
        m_selPart < (int)m_partSerials.size() ? m_partSerials[m_selPart] : L"");
    m_restoreTargetGpt = m_selPart < (int)m_partStyles.size() &&
                         m_partStyles[m_selPart] == PartitionStyle::GPT;
    m_restoreUniversal = IsUniversalChecked();
    m_restoreSilent = IsSilent();
    m_workerDest.clear();  // Preflight/restore never owns an old backup .tmp path.
    const auto image = m_wimPath;
    const int index = m_selImageIndex;
    // 32 位 Win7 + GPT 的提示以 WIM XML 的架构/版本为首选（秒级）；本程序自己
    // Capture 的镜像通常没有 <WINDOWS> 字段，目标为 GPT 时再在后台读一次
    // ntoskrnl/winload 的 PE 版本。加密镜像不在这里解密，保持只读元数据路径。
    const ImageDesc* imageDesc = SelectedImageDesc();
    const bool imageMetaKnown =
        imageDesc && imageDesc->arch >= 0 && imageDesc->osMajor > 0;
    m_restoreImageWin7X86 = SelectedImageIsWin7X86();
    const bool probeImageOs = m_restoreTargetGpt && !imageMetaKnown &&
                              !ImageIsEncrypted(image);
    LogInfo(std::string("restore: image metadata arch=") +
            (imageDesc ? std::to_string(imageDesc->arch) : std::string("none")) +
            " os=" +
            (imageDesc ? std::to_string(imageDesc->osMajor) + "." +
                             std::to_string(imageDesc->osMinor)
                       : std::string("unknown")) +
            " win7x86=" + (m_restoreImageWin7X86 ? "yes" : "no") +
            " probe=" + (probeImageOs ? "yes" : "no"));
    if (m_worker.joinable()) m_worker.join();
    m_busy = true; m_cancel = false; UpdateMainAction();
    SetStatus(Tr(L"正在后台检查目标、风险和已有解压系统，尚未执行还原…"));
    ShowPostProgress(true);
    try {
        m_worker = std::thread([this, image, index, probeImageOs] {
            m_restoreDrivers.clear();
            if (m_restoreUniversal) {
                int count = 0; std::wstring detail;
                const auto dir = DriversRoot();
                if (ValidateDriverFolder(dir, &count, detail)) m_restoreDrivers = dir;
            }
            m_restoreWarnings.clear();
            const auto encrypted = BitLockerVolumes();
            if (!encrypted.empty()) {
                m_restoreWarnings = Tr(L"BitLocker：请保存以下加密卷的密码或恢复密钥，否则还原后可能无法访问：");
                for (const auto& volume : encrypted) m_restoreWarnings += L" " + volume;
            }
            const auto health = CheckDiskHealth((int)m_restoreTarget.diskIndex);
            if (!health.empty()) m_restoreWarnings += L"\n" + U2W(health);
            std::string why;
            m_confirmNeedReboot = !CanRestoreInPlace(m_restoreTarget, why);
            RestoreRequest req;
            req.image = image; req.index = index; req.keepOld = false;
            req.universal = m_restoreUniversal; req.driverDir = m_restoreDrivers;
            m_restoreEstimate = std::make_unique<RestorePreparationEstimate>();
            if (!QueryRestorePreparation(req, m_restoreTarget, *m_restoreEstimate))
                m_restoreEstimate.reset();
            if (probeImageOs) {
                int major = 0, minor = 0;
                bool is64 = false;
                std::wstring probeErr;
                if (ProbeImageOs(image, index, &major, &minor, &is64, probeErr) == 0) {
                    m_restoreImageWin7X86 = IsWin7X86Image(major, minor, is64);
                    LogInfo("restore: image OS probed " + std::to_string(major) +
                            "." + std::to_string(minor) +
                            (is64 ? " x64" : " x86") + " win7x86=" +
                            (m_restoreImageWin7X86 ? "yes" : "no"));
                } else {
                    LogWarn("restore: image OS probe failed: " + W2U(probeErr));
                }
            }
            PostMessage(WM_RESTORE_PREFLIGHT, 0, 0);
        });
    } catch (...) {
        LogError("GUI: unable to create restore preflight worker thread");
        m_busy = false; ShowPostProgress(false); UpdateMainAction();
        SetStatus(Tr(L"线程创建失败"));
    }
}

void CMainForm::OnRestorePreflight() {
    if (m_worker.joinable()) m_worker.join();
    m_busy = false;
    ShowPostProgress(false);
    UpdateMainAction();
    if (m_cancel) return;
    SetIdleStatus();
    ContinueRestore();
}

void CMainForm::ContinueRestore() {
    const PartitionInfo& part = m_restoreTarget;
    const bool universal = m_restoreUniversal;
    // BitLocker 提醒（用户规格 2026-09-23）：**只要系统里有加密卷**就提醒。
    // 目标盘健康提醒（PIT-086，用户 2026-09-26）：坏盘先警告（默认取消）。
    // 静默仅控制确认展示；默认均为 A 引擎、不保留旧系统。
    m_restoreEngine  = "swap";
    m_restoreKeepOld = false;
    m_formatSwap     = false;
    m_formatTarget   = true;
    m_preserveOld    = false;
    m_targetMode     = "format";
    m_computerName.clear();
    m_allowBootMismatch = false;
    m_reusePrepared = false;
    // 需求 2/3（用户 2026-11-09）：先判定这条链路是否要重启进救援层（后续文案、
    // 引导不匹配判断、镜像复制询问都依赖它）。复用 ops 层同一个函数，不另写一套。
    const bool needReboot = m_confirmNeedReboot;
    // 32 位 Windows 7 + GPT：先于复制镜像/写任务提示；用户点「仍然继续还原」
    // 才进入后面的常规确认，取消则本次不还原（目标未被改动）。
    if (!AskWin7X86GptWarning(m_restoreImageWin7X86, m_restoreTargetGpt,
                              m_restoreSilent)) {
        LogInfo("restore cancelled at 32-bit Win7 GPT warning");
        return;
    }
    // 镜像在光盘/U盘/网络/目标盘、软件在系统盘/目标盘 → 先复制到本地固定盘，
    // 再继续后面的确认与暂存。用户在这里选"否"= 本次还原不继续。
    if (!PrepareRestorePlacement(part, needReboot))
        return;
    // 非静默模式：需重启时弹三选（取消/先解压再重启/重启后清空还原）；就地还原仍二选。
    // 静默模式：不弹框，直接暂存并重启（静默默认 = 先解压再重启 / keepOld=false）。
    if (!m_restoreSilent) {
        // 提示文案必须与**真实行为**一致（PIT-072）：PE 里 / 还原到非系统盘走的是
        // "就地还原、不重启"，以前这里一律写"重启后清空还原"，用户 2026-09-21 在 PE 里
        // 实测被误导。判断复用 ops 层同一个函数（CanRestoreInPlace），两边不漂移。
        const std::wstring logNote = RestoreLogNote(part);
        const bool sessionUefi = IsUefiBootSession();
        const bool targetGpt = m_restoreTargetGpt;
        const std::wstring bootNote = RestoreBootModeNote(sessionUefi, targetGpt);
        // 引导方式不匹配（仅暂存路径依赖重启后的引导方式）：用户 2026-11-09
        // 定案 —— 不再硬拒绝，改为警告 + "我确认，仍要继续"（默认取消）。
        if (needReboot && !bootNote.empty())
            m_restoreWarnings += std::wstring(L"\n") + Tr(L"引导方式不一致：重启后可能无法进入恢复环境；选择执行表示确认该风险。");
        if (needReboot) {
            if (!AskRebootRestoreConfirm(part, universal, bootNote)) return;
            m_allowBootMismatch = !bootNote.empty();
        } else {
            if (!AskInPlaceRestoreConfirm(part, logNote, bootNote)) return;
        }
    }
    // （日志落点的提示已**合并进上面的确认框**，不再单独弹窗 —— 用户 2026-09-23
    //   反馈连续两个提示框很烦。这里只留一行日志备查。）
    m_busy = true;
    UpdateMainAction();
    SetStatus(Tr(L"正在校验镜像并暂存还原任务..."));
    SetProgress(0);
    m_start = std::chrono::steady_clock::now();
    SetTimer(m_hWnd, 1, 1000, nullptr);
    if (m_worker.joinable()) { m_worker.join(); }
    m_cancel = false;
    m_stagingWorkerActive = m_confirmNeedReboot;
    try {
        m_worker = std::thread(&CMainForm::StartRestoreAsync, this);
    } catch (...) {
        LogError("GUI: unable to create restore worker thread");
        m_stagingWorkerActive = false;
        m_busy = false;
        UpdateMainAction();
        SetStatus(Tr(L"线程创建失败"));
        MessageBoxW(m_hWnd, Tr(L"无法创建工作线程，请重试"), Tr(L"错误"), MB_OK | MB_ICONERROR);
    }
}


// 需要重启时的三选确认（A 引擎「先解压再重启」/ B 引擎「重启后清空还原」）。
// 返回 false = 用户取消；选项写进 m_* 成员。
bool CMainForm::AskRebootRestoreConfirm(const PartitionInfo& part,
                                        bool universal,
                                        const std::wstring& bootNote) {
    // 2026-10-19（1019 案 W3）：第 4 行前移特殊镜像提示 —— 含 EFS 加密
    // 文件/特殊重解析点的镜像走「重启后清空还原」会被暂存预检拒绝（W1/W2），
    // 在选择时刻就告诉用户该选哪个（CConfirmDlg 已扩到 4 行）。
    // 2026-10-20（用户规格）：空间不足时，开始前就显示「需要/可用」，
    // 并把「先解压再重启」按钮变成红色「空间不足」且不可点；空间够则
    // 与以前完全一样（不追加提示）。默认回车落在「取消」（安全项）。
    bool spaceShort = false;
    std::wstring confirm = WizardView().details(m_flow.task) +
        L"\n" + Tr(L"“先解压再重启”会先准备新系统，可选择保留旧系统。") +
        L"\n" + Tr(L"“重启后清空恢复”会清空目标分区，无法返回原系统。");
    if (seedrecover::ImageIsEncrypted(m_wimPath))
        confirm += L"\n" + std::wstring(Tr(L"加密镜像：重启后清空还原需要输入密码"));
    else
        confirm += L"\n" + std::wstring(Tr(L"EFS 或特殊重解析点镜像请选择“先解压再重启”。"));
    // 2026-10-30：异机还原只能在 Windows 侧注入驱动 → 「重启后清空还原」
    // （B 引擎）直接置灰并说明，不再让用户点完再弹"请去 PE"。
    if (universal) {
        confirm += L"\n";
        confirm +=
               Tr(L"异机还原需要在 Windows 侧注入启动驱动：\n"
                  L"只能选「先解压再重启」（不需要 PE）");
    }
    // PIT-211：机器名 = W<大版本><厂家><YYMMDDHHMMSS>
    const std::wstring newName = MakeRestoreComputerName(part);
    ConfirmOptions opt;
    opt.showFormatSwap = false;  // 已确认脱机交换，不再暴露不可用的先格式化选项
    opt.formatSwap = false;
    opt.showFormatBlock = true;
    opt.formatBlock = true;
    opt.showRename = true;
    opt.rename = true;  // 用户 2026-11-14：默认勾选，可取消
    opt.renameLabel = Tr(L"恢复后修改电脑名称为 ") + newName;
    opt.showPreserveOld = true;
    const bool targetHasOld = !part.letter.empty() &&
        GetFileAttributesW((part.letter + L":\\~old").c_str()) != INVALID_FILE_ATTRIBUTES;
    // 2026-12-09 用户定稿：旧系统只保留一个。目标已有 ~OLD 时不再提供
    // “保留以前的旧系统/丢弃当前系统”的二选一；当前系统固定作为唯一旧系统，
    // 以前的 ~OLD 在用户明确确认后删除。没有 ~OLD 时沿用原勾选语义。
    opt.preserveOld = targetHasOld;
    opt.preserveOldEnabled = !targetHasOld;
    opt.preserveOldLabel = targetHasOld
        ? Tr(L"保留本次操作前的系统（只保留一个旧系统）")
        : Tr(L"保留旧系统（勾选后可返回旧系统）");
    if (targetHasOld) {
        opt.preserveOldHighlight = Tr(L"只保留一个旧系统");
    }
    RestoreRequest base;
    base.image = m_wimPath; base.index = m_selImageIndex;
    base.keepOld = false; base.universal = universal; base.driverDir = m_restoreDrivers;
    RestorePreparationEstimate pe;
    if (m_restoreEstimate) {
        pe = *m_restoreEstimate;
        opt.showReuse = GetFileAttributesW((part.letter + L":\\~new").c_str()) != INVALID_FILE_ATTRIBUTES;
        opt.reuseEnabled = pe.availability.reusable && pe.availability.reuseEnough;
        opt.reusePrepared = opt.reuseEnabled;
        spaceShort = !CanPrepareSwap(pe.availability, opt.reusePrepared);
        wchar_t sizes[192];
        swprintf(sizes, 192, Tr(L"重新解压约需 %.1f GB；复用后续约需 %.1f GB；可用 %.1f GB。"),
            pe.fresh.required / 1073741824.0, pe.reuseRequired / 1073741824.0,
            pe.fresh.freeBytes / 1073741824.0);
        confirm += L"\n" + std::wstring(sizes);
        if (opt.showReuse) confirm += std::wstring(L"\n") + (pe.preparedDataReusable
            ? Tr(L"已有系统来源及关键文件检查通过；复用资格随选项变化，执行前会再次复核。")
            : Tr(L"已有系统来源或关键文件未通过检查，不能直接复用。"));
        if (pe.needsPreparation)
            confirm += std::wstring(L"\n") + Tr(L"解压已完成，但驱动准备曾失败；复用时会补做准备，失败则停止。");
    }
    opt.reuseLabel = Tr(L"复用已有解压系统（不勾选则重新解压）");
    if (!m_restoreEstimate) pe.availability.freshEnough = true;
    opt.preparationCheck = [base, pe, newName](const ConfirmOptions& options) mutable {
        base.keepOld = options.preserveOld;
        base.computerName = options.rename ? newName : std::wstring();
        base.formatSwap = options.formatSwap;
        return CachedPreparationChoices(pe.availability, pe.preparedDataReusable,
            pe.preparedKey, RestorePreparationKey(base), options.formatSwap);
    };
    if (!m_restoreWarnings.empty()) confirm += L"\n" + m_restoreWarnings;
    if (!m_placementNote.empty()) confirm += L"\n" + m_placementNote;
    if (!bootNote.empty()) {
        confirm += L"\n";
        confirm += bootNote;
    }
    if (targetHasOld) {
        confirm += L"\n" + std::wstring(Tr(
            L"目标分区已有以前保留的旧系统（~OLD）：\n"
            L"继续还原将删除它，只保留本次操作前的系统作为唯一旧系统；\n"
            L"“重启后清空还原”会清空目标分区（含 ~OLD），且不保留本次操作前的系统。"));
    }
    int r = CConfirmDlg::Ask3(
        m_hWnd, m_flow.task==wizard::Task::Install ? Tr(L"确认重装 Windows") : Tr(L"确认恢复"), confirm, Tr(L"取消"),
        Tr(L"先解压再重启"),
        Tr(L"重启后清空还原"), /*defaultIdx=*/0,
        /*midDisabled=*/spaceShort, /*escIdx=*/0,
        /*centerTitle=*/false, /*rightDisabled=*/universal,
        &opt);
    if (r == 0) return false;  // 取消
    if (targetHasOld) {
        // 2026-12-09 用户定稿：以前的 ~OLD 不能静默保留（会变成多个旧系统），
        // 也不能静默删除；必须由用户明确同意。默认/ESC 都落在“取消”。
        const std::wstring oldMsg = r == 2
            ? Tr(L"目标分区已有以前保留的旧系统（~OLD）。\n\n"
                 L"“重启后清空还原”会删除它，并且不会保留本次操作前的系统。\n"
                 L"如需保留本次操作前的系统，请取消后改选“先解压再重启”。\n\n"
                 L"是否继续？")
            : Tr(L"目标分区已有以前保留的旧系统（~OLD）。\n\n"
                 L"继续还原会删除它；本次操作前的系统将成为唯一的旧系统，"
                 L"还原失败时可返回。\n\n是否继续？");
        if (CConfirmDlg::Ask2(m_hWnd, Tr(L"删除以前的旧系统"), oldMsg,
                              Tr(L"取消"), Tr(L"同意删除并继续"),
                              /*defaultIsRight=*/false) != 1) {
            return false;
        }
    }
    m_formatSwap = opt.formatSwap;
    m_targetMode = opt.formatBlock ? "format" : "keep";
    m_formatTarget = opt.formatBlock;
    m_reusePrepared = r == 1 && opt.reusePrepared;
    m_keepExistingOld = false;
    m_restoreKeepOld = targetHasOld ? true : opt.preserveOld;
    m_computerName = opt.rename ? newName : std::wstring();
    if (r == 2 && universal) {
        // 双保险（按钮已禁用，正常走不到这里）
        MessageBoxW(m_hWnd,
                    Tr(L"异机还原需要在 Windows 侧注入启动驱动，"
                       L"只能选「先解压再重启」——不需要进 PE。"),
                    Tr(L"异机还原"), MB_OK | MB_ICONWARNING);
        return false;
    }
    if (r == 1) {        // 先解压再重启：A 引擎 swap + keepOld
        m_restoreEngine  = "swap";
        m_restoreKeepOld = opt.preserveOld;
    } else {             // 重启后清空还原：B 引擎 block，内容全丢
        m_restoreEngine  = "block";
        m_restoreKeepOld = false;
    }
    return true;
}

// 就地还原的二选确认。返回 false = 用户取消。
bool CMainForm::AskInPlaceRestoreConfirm(const PartitionInfo& part,
                                         const std::wstring& logNote,
                                         const std::wstring& bootNote) {
    std::wstring confirm = WizardView().details(m_flow.task) + L"\n" +
        Tr(L"目标分区的数据将被清空。勾选“保留旧系统”后可回退。") + L"\n" +
        Tr(L"现在会直接写入所选分区，完成后需自行重启进入新系统。") + logNote;
    if (!bootNote.empty()) {
        confirm += L"\n";
        confirm += bootNote;
    }
    if (!m_restoreWarnings.empty()) confirm += L"\n" + m_restoreWarnings;
    if (!m_placementNote.empty()) confirm += L"\n" + m_placementNote;
    const std::wstring newName2 = MakeRestoreComputerName(part);
    ConfirmOptions opt2;
    // PIT-214（用户 2026-11-03）：格式化是**可选项**，默认勾选；
    // 取消后保留文件系统、只清空内容（不是"保留旧文件"）。
    // PIT-216：保留旧系统（旧系统移到 ~old，可「返回旧系统」）——
    // 空间按"镜像内容 + 余量"估；不够就置灰。
    {
        // Use the same background space evidence as the staged confirmation;
        // do not synchronously reread a large image on the UI thread.
        const bool spaceOk2 = m_restoreEstimate &&
                              m_restoreEstimate->availability.freshEnough;
        opt2.showPreserveOld = true;
        opt2.preserveOldEnabled = spaceOk2;
        opt2.preserveOld = false;
        opt2.preserveOldLabel = spaceOk2
            ? Tr(L"保留旧系统（移到 ~old，可返回旧系统）")
            : Tr(L"保留旧系统（空间不足，已禁用）");
    }
    opt2.showFormatBlock = true;
    opt2.formatBlockLabel =
        Tr(L"格式化目标分区（不勾选则保留文件系统、只清空内容）");
    opt2.formatBlockEnabled = true;
    opt2.formatBlock = true;
    opt2.showRename = true;
    opt2.rename = true;  // 用户 2026-11-14：默认勾选，可取消
    opt2.renameLabel = Tr(L"恢复后修改电脑名称为 ") + newName2;
    if (CConfirmDlg::Ask2(m_hWnd, m_flow.task==wizard::Task::Install ? Tr(L"确认重装 Windows") : Tr(L"确认恢复"), confirm, Tr(L"取消"),
                          m_flow.task==wizard::Task::Install ? Tr(L"开始重装") : Tr(L"开始恢复"), /*defaultIsRight=*/false,
                          Tr(L"目标分区的数据将被清空。"), &opt2) != 1)
        return false;
    m_formatSwap = false;
    m_formatTarget = opt2.formatBlock;
    m_targetMode = opt2.formatBlock ? "format" : "keep";
    m_preserveOld = opt2.preserveOld;
    if (m_preserveOld) m_formatTarget = false;  // 保留旧系统时不做格式化
    m_computerName = opt2.rename ? newName2 : std::wstring();
    // 就地还原不走交换，引擎无意义但保持默认 swap（StageRestore 内部按需处理）
    m_restoreEngine  = "swap";
    m_restoreKeepOld = false;
    m_keepExistingOld = false;  // 新任务恒为 false；仅旧任务兼容字段
    return true;
}

void CMainForm::StartRestoreAsync() {
    // 让出 CPU 给界面：任务吃满所有核时界面会明显发飘（"点了半天没反应"）。
    // 降到 BELOW_NORMAL 后交互明显跟手，任务耗时几乎不变（只让出空闲时间片）。
    ::SetThreadPriority(::GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    RestoreRequest req;
    req.image = m_wimPath;
    req.disk  = static_cast<int>(m_restoreTarget.diskIndex);
    req.part  = static_cast<int>(m_restoreTarget.partNumber);
    req.confirmedTargetIdentity = m_restoreTargetIdentity;
    req.confirmedTargetVolume = m_restoreTarget.volumeName;
    req.index = m_selImageIndex;
    req.repairBoot = true;
    req.path = m_confirmNeedReboot ? RestorePath::Staged : RestorePath::InPlace;
    req.preparation = m_restoreSilent ? PreparationChoice::Automatic :
        (m_reusePrepared ? PreparationChoice::Reuse : PreparationChoice::Reextract);
    req.engine = m_restoreEngine;       // "swap"=先解压再重启 / "block"=重启后清空还原
    req.keepOld = m_restoreKeepOld;     // swap 时 true=保留 ~old 可返回；block 恒 false
    req.keepExistingOld = m_keepExistingOld;  // 旧任务兼容；新任务恒为 false（旧系统只保留一个）
    req.universal = m_restoreUniversal;  // UI 线程快照；worker 不访问控件
    req.driverDir = m_restoreDrivers;
    req.formatSwap = m_formatSwap;               // PIT-211
    req.formatTarget = m_formatTarget;           // PIT-214
    req.preserveOld = m_preserveOld;             // PIT-216
    req.targetMode = m_targetMode;               // "format" | "keep"
    req.computerName = m_computerName;           // 空 = 不改名
    req.verifyImage = m_restoreVerifyImage;      // H4（1.0）：默认关
    req.allowBootPathMismatch = m_allowBootMismatch;  // 用户已确认"仍要继续"
    // 加密镜像：口令来自本次运行输入（LoadWimImages 里问过并记在 imgsrc 表里）。
    if (seedrecover::ImageIsEncrypted(req.image))
        req.password = seedrecover::GetImagePassword(req.image);
    if (req.universal) LogInfo("universal: confirmed driver dir=" + W2U(req.driverDir));
    std::string err;
    bool needReboot = true;
    // 进度：把 ops 层 apply 的进度转投到界面 —— 用户 2026-09-23 反馈"还原时进度条
    // 和百分比全程不动、最后才一下跳满"，因为这条链路以前**根本没接** ✗
    //（备份那条接了、还原这条漏了）。约定：回调返回 **true = 请求中止**。
    auto progressFn = [this](int pct, const std::string& stage) -> bool {
        if (m_cancel) return true;
        auto now = std::chrono::steady_clock::now();
        auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                      now - m_lastProgressPost)
                      .count();
        // 阶段名一变就发（不受 100ms 节流）：收官标记（esp/verify/probe）与
        // 上一次上报常在 100ms 内，会被吞掉 → 状态栏永远停在旧阶段（PIT-098）。
        bool stageChanged = stage != m_lastStageRaw;
        if (ms < kProgressThrottleMs && pct < 100 && !stageChanged) return false;
        m_lastProgressPost = now;
        m_lastStageRaw = stage;
        PostMessage(WM_PROGRESS_UPDATE, (WPARAM)pct,
                    (LPARAM)new std::wstring(U2W(stage)));
        return false;
    };
    m_lastProgressPost = std::chrono::steady_clock::now();
    m_lastStageRaw.clear();
    // ── 需求 2/3（用户 2026-11-09）：把"重启后读不到"的东西先搬到本地盘 ──
    // ③ 软件自身在系统盘/目标盘上 → SettleHome(force) 复制整包到别的固定盘
    //    （日志/契约随之落在新家；StageRestore 内部会因 checked 复用同一结果）。
    if (m_selfSettle) {
        const std::wstring ed = ExeDir();
        if (ed.size() > 1 && ed[1] == L':') {
            const int exeDisk = VolumeDiskIndex(ed[0]);
            LogInfo("placement: settle(force) exe=" + W2U(ed) +
                    " exeDisk=" + std::to_string(exeDisk) +
                    " targetDisk=" + std::to_string(req.disk));
            PartitionInfo settleTarget;
            for (const auto& disk : EnumerateDisks(true))
                for (const auto& part : disk.parts)
                    if (static_cast<int>(part.diskIndex) == req.disk && static_cast<int>(part.partNumber) == req.part)
                        settleTarget = part;
            const SettleResult sr = SettleHome(settleTarget, /*force=*/true);
            LogInfo("placement: settle result moved=" + std::string(sr.moved ? "yes" : "no") +
                    " noSafeDrive=" + (sr.noSafeDrive ? "yes" : "no") +
                    " home=" + W2U(sr.newHome) + " (" + sr.detail + ")");
            if (!sr.moved) {
                // 用户第 1 条：没有放得下的固定分区 → 停止，不进重启还原。
                last_err_ = Tr("程序副本就在本次还原的目标分区上，但找不到有足够空间的其它固定分区来存放它。已中止：未格式化、未暂存、不会进入重启还原。请腾出空间或接入一块固定磁盘后重试。");
                last_err_ += "\n";
                last_err_ += sr.detail;
                LogError("placement: settle failed -> abort before staging (" +
                         sr.detail + ")");
                m_needReboot = false;
                PostMessage(WM_TASK_COMPLETE, (WPARAM)4, 0);
                return;
            }
        }
    }
    // ② 镜像在光盘/U盘/网络/目标盘上 → 先复制到本地盘，再走暂存（否则救援层
    //    重启后必然 image not found；现场 2026-11-09 就是这样失败的）。
    if (m_copyImage) {
        // 进度经 WM_PROGRESS_UPDATE 回 UI 线程（worker 里不能直接动控件）。
        PostMessage(WM_PROGRESS_UPDATE, (WPARAM)0,
                    (LPARAM)new std::wstring(L"image-copy"));
        std::wstring dst;
        std::string cerr;
        const int crc = CopyImageToLocalDir(m_copyImageSrc, m_copyImageDir,
                                            progressFn, &dst, &cerr);
        if (crc != 0) {
            LogError("placement: image copy failed rc=" + std::to_string(crc) +
                     " (" + cerr + ")");
            last_err_ = crc == 2
                            ? std::string(Tr("已取消复制镜像"))
                            : std::string(Tr("复制镜像到本地盘失败：")) + cerr;
            m_needReboot = false;
            PostMessage(WM_TASK_COMPLETE, (WPARAM)1, 0);
            return;
        }
        LogInfo("placement: image copy done -> " + W2U(dst));
        req.image = dst;
        // 评审 R4：副本路径必须回 UI 线程再写 m_wimPath（跨线程写 std::wstring 是 UB，
        // 且 500ms 兜底定时器会把旧路径写回）。后续操作（重试/菜单）用它。
        PostMessage(WM_IMAGE_PATH_UPD, 0, (LPARAM)new std::wstring(dst));
        // 口令表以原路径为键 → 复制后要用**源路径**取口令，否则口令丢了。
        if (seedrecover::ImageIsEncrypted(m_copyImageSrc))
            req.password = seedrecover::GetImagePassword(m_copyImageSrc);
    }
    int rc = StageRestore(req, err, &needReboot, progressFn, &last_adv_);
    last_err_ = err;
    m_needReboot = needReboot;
    PostMessage(WM_TASK_COMPLETE, (WPARAM)rc, 0);
}
