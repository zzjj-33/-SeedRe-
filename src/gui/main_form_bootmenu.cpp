// 拆分自 src/gui/main_form.cpp（按职责）：启动还原菜单（安装 / 删除 / 扫描 / 更多功能）。
// 注意：所有 C++ 标准头已通过 main_form.h 在 StdAfx.h 之前 include（PIT-012）。
#include "common/i18n.h"
#include "main_form.h"

#include <shobjidl.h>
#include <shellapi.h>

#include <algorithm>
#include <cmath>
#include <vector>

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

// ────────────────── 启动还原（常驻引导模块） ──────────────────
// BIOS：GRUB4DOS(grldr/grldr.mbr/menu.lst) + BCD 实模式启动扇区条目；
// UEFI：**固件启动项**（NVRAM Boot#### + BootOrder），由固件直接加载内核。
// 装好后即使 Windows 蓝屏/引导损坏，也能从开机启动菜单进救援。

static bool BootMenuInstalled(std::string& detail) {
    if (IsUefiFirmware())
        return UefiBootEntryExists(detail);
    return !NeedsInstall(detail);  // NeedsInstall=true 表示还没装
}

// 2026-11-28：自删除弹窗与「删除后备恢复系统」菜单共用。
// 只收 ~old；~new 是暂存/交换中间态，不在这里删。
static std::vector<seedrecover::SwapLeftInfo> RetainedOldSystems() {
    std::vector<seedrecover::SwapLeftInfo> out;
    for (const auto& it : seedrecover::ScanSwapLeftovers()) {
        if (it.isNew || !it.drive) continue;
        // 2026-12-03：中断交换时 ~old 可能是唯一可启动副本（当前根不完整），
        // 或同盘还有 ~new；这两种不能列为“可删后备系统”。保留用户明确
        // 标记的 keep-old/删除请求仍可在用户再次确认后处理。
        if (!it.oldWindows || !it.rootIntact || it.siblingNew)
            continue;
        const std::wstring root = std::wstring(1, it.drive) + L":\\~old";
        if (GetFileAttributesW(root.c_str()) != INVALID_FILE_ATTRIBUTES)
            out.push_back(it);
    }
    return out;
}

static std::wstring OldSystemPath(const seedrecover::SwapLeftInfo& it) {
    return std::wstring(1, it.drive) + L":\\~OLD";
}

// 与「移除开机恢复入口」同一判据：固件/BCD/GRUB 或绑定契约任一存在。
static bool BootMenuForDelete() {
    std::string detail;
    std::wstring boundImg;
    int boundIdx = 1;
    unsigned long long boundOff = 0, boundSz = 0;
    return BootMenuInstalled(detail) || HasInstalledMenu() ||
           ReadMenuBinding(&boundImg, &boundIdx, &boundOff, &boundSz);
}

void CMainForm::RequestBootMenuStatusRefresh() {
    if (m_bootStatusLoading.exchange(true)) return;
    if (m_bootStatusWorker.joinable()) m_bootStatusWorker.join();
    try {
        m_bootStatusWorker = std::thread([this] {
            try {
            std::unique_ptr<seedrecover::BootMenuUiSnapshot> snap(
                new (std::nothrow) seedrecover::BootMenuUiSnapshot());
            if (!snap) {
                m_bootStatusLoading = false;
                return;
            }
            std::string detail;
            snap->hasBinding = ReadMenuBinding(
                &snap->boundImage, &snap->boundIndex, &snap->boundOffset,
                &snap->boundSize);
            snap->installed = BootMenuInstalled(detail) || HasInstalledMenu() ||
                              snap->hasBinding;
            snap->portable = seedrecover::IsPortableRuntime();
            for (const auto& it : seedrecover::ScanSwapLeftovers()) {
                if (it.isNew || !it.drive) continue;
                if (!it.oldWindows || !it.rootIntact || it.siblingNew)
                    continue;
                const std::wstring root =
                    std::wstring(1, it.drive) + L":\\~old";
                if (GetFileAttributesW(root.c_str()) == INVALID_FILE_ATTRIBUTES)
                    continue;
                snap->hasOldSystems = true;
                // 菜单项「还原到装机前的旧系统」要求内核/注册表/加载器都可读，
                // 只看到 ~old\Windows 目录不算。该探测只读，放后台，首帧后执行。
                if (!snap->returnOldReady &&
                    seedrecover::OldSystemFilesAvailable(root))
                    snap->returnOldReady = true;
            }
            snap->valid = true;
            auto* raw = snap.release();
            if (!::PostMessageW(m_hWnd, WM_BOOT_STATUS_READY, 0,
                                reinterpret_cast<LPARAM>(raw)))
                delete raw;
            } catch (...) {
                LogWarn("GUI: boot-status worker exception");
            }
            m_bootStatusLoading = false;
        });
    } catch (...) {
        m_bootStatusLoading = false;
        LogWarn("GUI: unable to create boot-status worker");
    }
}

void CMainForm::InvalidateBootMenuStatus() {
    m_bootUi.valid = false;
    RefreshBootMenuBtn();
    if (!m_busy) UpdateMainAction();
}

void CMainForm::ApplyBootMenuStatus(
    seedrecover::BootMenuUiSnapshot* snapshot) {
    std::unique_ptr<seedrecover::BootMenuUiSnapshot> snap(snapshot);
    if (!snap) return;
    m_bootUi = *snap;
    RefreshBootMenuBtn();
    if (!m_busy) UpdateMainAction();
}

void CMainForm::RefreshBootMenuBtn() {
    CControlUI* p = m_PaintManager.FindControl(_T("BootMenuBtn"));
    if (!p) return;
    CButtonUI* btn = static_cast<CButtonUI*>(p);
    if (!m_bootUi.valid) {
        // 启动后很快由后台快照补齐；期间按钮只显示“检查中”，不触发 BCD 写入。
        p->SetText(Tr(L"检查中…"));
        p->SetEnabled(false);
        p->SetBkColor(0xFFFFFFFF);
        btn->SetTextColor(ui_skin::C_TEXT);
        p->SetToolTip(Tr(L"正在后台检查启动还原菜单状态…"));
        p->Invalidate();
        RequestBootMenuStatusRefresh();
        return;
    }
    const bool installed = m_bootUi.installed;
    const bool hasBinding = m_bootUi.hasBinding;
    wchar_t tip[512] = {};
    if (installed) {
        if (hasBinding) {
            std::wstring tgt;
            bool uefiPath = false;
            // 用后台已经枚举好的分区表，避免为了刷新提示再同步扫一遍物理盘
            //（慢盘上 EnumerateDisks 可卡数秒，2026-11-30）。
            for (const auto& q : m_parts) {
                if (m_bootUi.boundOffset && q.offsetBytes == m_bootUi.boundOffset &&
                    q.sizeBytes == m_bootUi.boundSize && !q.letter.empty()) {
                    tgt = q.letter + Tr(L": 盘");
                    uefiPath = UseUefiBootFor(q);  // UEFI=固件启动项，选法不同
                }
            }
            if (tgt.empty()) tgt = Tr(L"（原目标分区）");
            if (uefiPath) {
                if (IsVmwareGuest())
                    swprintf(tip, 512,
                             Tr(L"已安装：关机，然后用「电源 → 打开电源时进入固件」选「SeedRecover」，\n把 %ls（第 %d 个镜像）还原到 %ls。\n要清除请用「工具箱 → 开机与修复 → 移除开机恢复入口」\n镜像请勿移动或删除，否则该菜单无法还原"),
                             m_bootUi.boundImage.c_str(), m_bootUi.boundIndex,
                             tgt.c_str());
                else
                    swprintf(tip, 512,
                             Tr(L"已安装：开机按 %ls 选「SeedRecover」，\n把 %ls（第 %d 个镜像）还原到 %ls。\n要清除请用「工具箱 → 开机与修复 → 移除开机恢复入口」\n镜像请勿移动或删除，否则该菜单无法还原"),
                             BootMenuKeyHint().c_str(), m_bootUi.boundImage.c_str(),
                             m_bootUi.boundIndex, tgt.c_str());
            } else
                swprintf(tip, 512,
                         Tr(L"已安装：开机时连续按 ↑/↓ 进入选单，选「SeedRecover」把\n%ls（第 %d 个镜像）还原到 %ls。\n要清除请用「工具箱 → 开机与修复 → 移除开机恢复入口」\n镜像请勿移动或删除，否则该菜单无法还原"),
                         m_bootUi.boundImage.c_str(), m_bootUi.boundIndex,
                         tgt.c_str());
        } else {
            wcscpy_s(tip, Tr(L"已安装启动还原（旧版安装，未绑定镜像）。\n要清除请用「工具箱 → 开机与修复 → 移除开机恢复入口」"));
        }
        p->SetText(Tr(L"已安装"));
        p->SetEnabled(!m_busy);
        p->SetBkColor(0xFFFFFFFF);
        btn->SetTextColor(ui_skin::C_TEXT);
    } else {
        const bool can = !m_backupMode && !m_wimPath.empty() && m_imageOk &&
                         m_selPart >= 0 && !m_busy;
        if (!can && !m_busy)
            LogInfo("GUI boot menu disabled: backup=" +
                    std::to_string(m_backupMode ? 1 : 0) +
                    " pathEmpty=" + std::to_string(m_wimPath.empty() ? 1 : 0) +
                    " imageOk=" + std::to_string(m_imageOk ? 1 : 0) +
                    " part=" + std::to_string(m_selPart) + " busy=" +
                    std::to_string(m_busy ? 1 : 0));
        p->SetText(Tr(L"安装到启动"));
        p->SetEnabled(can);
        p->SetBkColor(0xFFFFFFFF);
        btn->SetTextColor(ui_skin::C_TEXT);
        wcscpy_s(tip, can
            ? Tr(L"把当前镜像写进开机菜单：BIOS 下重启时连续按 ↑/↓ 进选单，选「SeedRecover」\n自动把该镜像还原到第二步选中的目标分区\n镜像请勿移动或删除，否则该菜单无法还原")
            : Tr(L"请先选择镜像与目标分区，再安装到启动"));
    }
    p->SetToolTip(tip);
    p->Invalidate();
}

void CMainForm::ToggleBootMenu() {
    // 「安装到启动」= **只负责安装**（2026-10-27 用户规格）：已安装时按钮文字变
    //「已安装」且仍可点（点击只弹说明，见下）；删除入口唯一化到「更多功能>>」→
    //「移除开机恢复入口」（ClearBootMenuEntry）。这里不保留"已安装就走删除"的分支。
    if (m_busy) return;
    if (!m_bootUi.valid) {
        RequestBootMenuStatusRefresh();
        SetStatus(Tr(L"正在检查启动还原菜单状态，请稍后再试"));
        return;
    }
    // 已安装（P2）：按钮可点但只说明状态 —— 不重复安装、也不在这里删除
    //（删除入口唯一化到「工具箱 → 开机与修复 → 移除开机恢复入口」）。
    if (m_bootUi.installed) {
        MessageBoxW(m_hWnd,
                    Tr(L"启动还原菜单已安装，无需重复安装。\n"
                       L"要清除或换绑镜像，请用「工具箱 → 开机与修复」→"
                       L"「移除开机恢复入口」，之后本按钮会恢复为可安装。"),
                    Tr(L"已安装"), MB_OK | MB_ICONINFORMATION);
        return;
    }
    // ── 安装（用户 2026-09-29 规格）：把**当前镜像 → 第二步选中的目标分区**写成
    //    常驻任务契约，并装常驻启动项；开机菜单里选「SeedRecover」即执行该还原。
    if (m_wimPath.empty() || m_selPart < 0 ||
        m_selPart >= (int)m_parts.size()) {
        SetStatus(Tr(L"请先选择镜像与目标分区，再安装到启动"));
        return;
    }
    {
        const PartitionInfo& part = m_parts[m_selPart];
        // 常驻菜单也是“把镜像还原到目标盘”；32 位 Win7 + GPT 同样会蓝屏。
        // 先按 WIM 元数据判断，自产镜像（无 <WINDOWS>）再由 StartMenuScan 后台探测。
        m_menuWin7X86 = SelectedImageIsWin7X86();
        // 需求 2/3（用户 2026-11-09）：常驻菜单的还原由**重启后的救援层**执行 ——
        // 镜像在光盘/U盘/网络上（现场失败的根因）、软件/镜像在系统盘/目标盘上时，
        // 先复制到本地固定盘，再写契约、装启动项。
        if (!PrepareRestorePlacement(part, /*staged=*/true))
            return;
        // ⚠️ CConfirmDlg 的正文只显示**最多 3 行**、且是**单行标签**（PIT-039），
        // 超长/超行会被静默裁掉（行宽预算 376px/fs13 ≈ 28 全角字）—— 刻意压成
        // 3 行短句：第 1 行 = 用法（按引导链分措辞：BIOS 是 bootmgr 启动菜单 /
        // UEFI 是固件启动项，键名按品牌/机型识别（bioskey），识别不到用中性
        // 「快捷启动键」——不能写"BIOS菜单"会把用户误导进 BIOS 设置，也不能
        // 写死 F12（HP 是 F9，2026-10-18 客户反馈）；第 2 行只显示文件名（路径
        // 可能很长，裁到 18 字符）；第 3 行**必须保留"会格式化"的危险告知**
        //（§11 二次确认红线）。
        std::wstring name = m_wimPath;
        size_t sl = name.find_last_of(L"\\/");
        if (sl != std::wstring::npos)
            name = name.substr(sl + 1);
        if (name.size() > 18)
            name = name.substr(0, 18) + L"...";
        wchar_t msg[512];
        if (UseUefiBootFor(part)) {
            if (IsVmwareGuest())
                swprintf(msg, 512,
                         Tr(L"关机后用「电源 → 打开电源时进入固件」选「SeedRecover」还原\n"
                            L"镜像：%ls（第 %d 个）\n"
                            L"目标：%ls: 盘 —— 选中即格式化该分区"),
                         name.c_str(), m_selImageIndex,
                         part.letter.empty() ? L"?" : part.letter.c_str());
            else
                swprintf(msg, 512,
                         Tr(L"重启后按 %ls 选「SeedRecover」还原\n"
                            L"镜像：%ls（第 %d 个）\n"
                            L"目标：%ls: 盘 —— 选中即格式化该分区"),
                         BootMenuKeyHint().c_str(), name.c_str(), m_selImageIndex,
                         part.letter.empty() ? L"?" : part.letter.c_str());
        } else
            swprintf(msg, 512,
                     Tr(L"重启时连续按 ↑/↓ 进选单，选「SeedRecover」还原\n"
                        L"镜像：%ls（第 %d 个）\n"
                        L"目标：%ls: 盘 —— 选中即格式化该分区"),
                     name.c_str(), m_selImageIndex,
                     part.letter.empty() ? L"?" : part.letter.c_str());
        // 与"确认还原"一致：右按钮（动作）高亮且为回车默认项，ESC 一律取消。
        // 2026-10-28（用户规格）：「安装到启动」给两个选项 ——
        //   「扫描后安装」= 只检查镜像能否**只靠救援层**还原（block 引擎，不另占空间），
        //                  通过就直接装启动项；
        //   「解压并安装」= 现在就解压到 C:\~new 再装启动项（A 引擎；EFS/特殊重解析点必须走这条）。
        // 最后一行括号里的容量 = 镜像**未压缩内容大小**（即解压后实际写入 ~new 的量），
        // 由 QuerySwapSpace 现算（只读元数据）；算不出来就退回不带数字的说法。
        double needGb = 0.0;
        {
            seedrecover::SwapSpaceEstimate est;
            if (seedrecover::QuerySwapSpace(m_wimPath, m_selImageIndex, part, est) &&
                est.content > 0)
                needGb = (double)est.content / kGiB;
        }
        std::wstring full = msg;
        if (needGb > 0.0) {
            // 自适应单位：≥1G 用 G（1 位小数），否则用 M（整数），再小用 K ——
            // 避免小镜像显示 "0.0G"/"0M"。
            wchar_t cap[32] = {};
            if (needGb >= 1.0)
                swprintf(cap, 32, L"%.1fG", needGb);
            else if (needGb * 1024.0 >= 1.0)
                swprintf(cap, 32, L"%.0fM", needGb * 1024.0);
            else
                swprintf(cap, 32, L"%.0fK", needGb * 1024.0 * 1024.0);
            wchar_t line[320] = {};
            swprintf(line, 320,
                     Tr(L"\n先检查镜像能否直接还原\n不行会提示改用「解压并安装」（占 C 盘 %ls）"),
                     cap);
            full += line;
        } else {
            full += Tr(L"\n先检查镜像能否直接还原\n不行会提示改用「解压并安装」（占 C 盘空间）");
        }
        m_scanThenSwap = false;
        const int pick = CConfirmDlg::Ask3(
            m_hWnd, Tr(L"安装到启动"), full, Tr(L"扫描后安装"), Tr(L"解压并安装"),
            Tr(L"取消"), /*defaultIdx=*/0, /*midDisabled=*/false, /*escIdx=*/2,
            /*centerTitle=*/true);
        if (pick == 2) return;
        if (pick == 1) {
            // 用户选「解压」时也先做只读扫描：linux-only 镜像用救援层还原，
            // 避免 Windows 解压路径遇到 Linux 能写、Windows 写不了的重解析点。
            LogInfo("GUI menu install: user chose 解压 (engine=swap); scan first");
            m_scanThenSwap = true;
            StartMenuScan();
            return;
        }
        LogInfo("GUI menu install: user chose 扫描");
        StartMenuScan();
        return;
    }
    RefreshBootMenuBtn();
    UpdateMainAction();
}

// 装/删菜单的异步执行（2026-10-18，用户实测"点了没反应"的修复）：
// 之前 StageRestoreMenu 在 UI 线程同步跑（写 ~28MB 救援载荷 + 逐文件双读
// CRC 校验 ≈ 56MB I/O），Windows 5 秒无消息泵即判定"无响应" → 幽灵窗。
// 现在与备份/还原同款：worker 线程 + WM_PROGRESS_UPDATE 进度 + 完成消息。
void CMainForm::StartMenuToggle(bool install, const std::string& engine) {
    if (m_busy) return;
    if (install) {
        const bool targetGpt =
            m_selPart >= 0 && m_selPart < (int)m_partStyles.size() &&
            m_partStyles[m_selPart] == PartitionStyle::GPT;
        if (!AskWin7X86GptWarning(m_menuWin7X86, targetGpt, IsSilent())) {
            LogInfo("menu install cancelled at 32-bit Win7 GPT warning");
            return;
        }
    }
    // 安装的请求在此定格（镜像/分区/子镜像索引在 busy 期间不可改）；
    // 删除不用请求，但统一传一份默认值，worker 里按 install 分支取用。
    RestoreRequest req;
    req.image = m_wimPath;
    if (m_selPart >= 0 && m_selPart < (int)m_parts.size()) {
        req.disk = (int)m_parts[m_selPart].diskIndex;
        req.part = (int)m_parts[m_selPart].partNumber;
    }
    // 引导方式不匹配：用户 2026-11-09 定案 —— 不再硬拒绝，弹"我确认，仍要继续"
    //（默认取消）。确认后 allowBootPathMismatch=true；取消则不装。
    if (install && m_selPart >= 0 && m_selPart < (int)m_partStyles.size()) {
        const bool sessUefi = IsUefiBootSession();
        const PartitionStyle st = m_partStyles[m_selPart];
        const bool mismatch =
            (!sessUefi && st == PartitionStyle::GPT) ||
            (sessUefi && st == PartitionStyle::MBR);
        if (mismatch) {
            if (MessageBoxW(
                    m_hWnd,
                    Tr(L"警告：当前启动方式与目标盘分区格式不一致，重启后可能"
                       L"进不了恢复环境。\n\n仍要继续安装吗？"),
                    Tr(L"引导方式不一致"),
                    MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES) {
                LogInfo("menu install cancelled by user (boot path mismatch)");
                return;
            }
            req.allowBootPathMismatch = true;
            LogWarn("menu install: boot path mismatch allowed by user");
        }
    }
    req.index = m_selImageIndex;
    req.repairBoot = true;
    // 2026-10-28（用户规格）：engine 由「扫描/解压」决定 —— 扫描通过用 block
    // （救援层直接还原，安装时不解压），否则 swap（现在就解压到 C 盘）。
    req.engine = engine;
    m_busy = true;
    m_menuInstall = install;
    m_menuErr.clear();
    m_menuBlocked = false;
    LogInfo("GUI menu " + std::string(install ? "install" : "remove") +
            " request: image=" + W2U(req.image) + " disk=" +
            std::to_string(req.disk) + " part=" + std::to_string(req.part) +
            " index=" + std::to_string(req.index) +
            " engine=" + (install ? req.engine : std::string("-")) +
            " keepOld=" + std::to_string(req.keepOld ? 1 : 0));
    last_adv_ = seedrecover::ADV_NONE;
    // m_lastStage 给 WM_TIMER(1) 每秒刷新「已用」用（状态栏文字 + 流逝时间）。
    m_lastStage = install ? Tr(L"正在安装启动还原菜单（写入契约 + 部署救援环境）...")
                          : Tr(L"正在删除启动还原菜单...");
    SetStatus(m_lastStage);
    SetProgress(0);
    ShowPostProgress(true);  // 部署/删除救援载荷可能几十秒
    m_start = std::chrono::steady_clock::now();
    SetTimer(m_hWnd, 1, 1000, nullptr);
    UpdateMainAction();
    RefreshBootMenuBtn();
    LogInfo(std::string("GUI boot menu toggle: ") +
            (install ? "install" : "remove"));
    if (m_worker.joinable()) { m_worker.join(); }
    m_cancel = false;
    try {
        m_worker = std::thread(&CMainForm::MenuToggleAsync, this, install, req);
    } catch (...) {
        LogError("GUI: unable to create boot menu worker thread");
        m_busy = false;
        UpdateMainAction();
        RefreshBootMenuBtn();
        SetStatus(Tr(L"线程创建失败"));
        MessageBoxW(m_hWnd, Tr(L"无法创建工作线程，请重试"), Tr(L"错误"),
                    MB_OK | MB_ICONERROR);
    }
}

// 「安装到启动」→「扫描」（2026-10-28 用户规格）：只读元数据，判断镜像能否
// **只靠救援层**还原（block 引擎）。能 → 直接免解压安装；不能 → 提示改用「解压」。
void CMainForm::StartMenuScan() {
    if (m_busy) return;
    m_busy = true;
    m_scanBad = 0;
    m_scanEnc = 0;
    m_lastStage = Tr(L"正在检查镜像能否由救援层直接还原...");
    SetStatus(m_lastStage);
    SetProgress(0);
    ShowPostProgress(true);  // 扫描镜像元数据可能较久：脉冲进度提示仍在工作
    m_start = std::chrono::steady_clock::now();
    SetTimer(m_hWnd, 1, 1000, nullptr);
    UpdateMainAction();
    RefreshBootMenuBtn();
    const std::wstring image = m_wimPath;
    const int index = m_selImageIndex;
    // 32 位 Win7 + GPT 的提示：WIM XML 有 <WINDOWS> 时已在 ToggleBootMenu 判定；
    // 自产备份没有该字段，目标为 GPT 时在这里顺带读 ntoskrnl/winload 确认。
    // 加密镜像不在扫描阶段解密，保持既有只读边界。
    const bool targetGpt =
        m_selPart >= 0 && m_selPart < (int)m_partStyles.size() &&
        m_partStyles[m_selPart] == PartitionStyle::GPT;
    const ImageDesc* scanDesc = SelectedImageDesc();
    const bool metaKnown = scanDesc && scanDesc->arch >= 0 && scanDesc->osMajor > 0;
    const bool probeWin7X86 = targetGpt && !metaKnown &&
                              !seedrecover::ImageIsEncrypted(image);
    if (m_worker.joinable()) m_worker.join();
    m_cancel = false;
    m_worker = std::thread([this, image, index, probeWin7X86] {
        ::SetThreadPriority(::GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        size_t bad = 0, enc = 0;
        std::string err;
        const bool ok =
            seedrecover::CanRestoreInLinuxOnly(image, index, &bad, &enc, err);
        m_scanBad = bad;
        m_scanEnc = enc;
        LogInfo(std::string("GUI menu scan: linux_only=") +
                (ok ? "yes" : "no") + " reparse=" + std::to_string(bad) +
                " efs=" + std::to_string(enc) +
                (err.empty() ? "" : (" / " + err)));
        if (probeWin7X86) {
            int major = 0, minor = 0;
            bool is64 = false;
            std::wstring probeErr;
            if (ProbeImageOs(image, index, &major, &minor, &is64, probeErr) == 0) {
                m_menuWin7X86 = IsWin7X86Image(major, minor, is64);
                LogInfo("menu scan: image OS probed " + std::to_string(major) +
                        "." + std::to_string(minor) +
                        (is64 ? " x64" : " x86") + " win7x86=" +
                        (m_menuWin7X86 ? "yes" : "no"));
            } else {
                LogWarn("menu scan: image OS probe failed: " + W2U(probeErr));
            }
        }
        ::PostMessageW(m_hWnd, WM_MENU_SCAN_DONE, ok ? 1 : 0, 0);
    });
}

void CMainForm::OnMenuScanDone(bool linuxOnly) {
    KillTimer(m_hWnd, 1);
    m_busy = false;
    ShowProgress(false);
    ShowPostProgress(false);
    if (m_worker.joinable()) m_worker.join();
    if (m_cancel) {
        m_scanThenSwap = false;
        UpdateMainAction();
        return;
    }
    SetProgress(0);
    if (linuxOnly) {
        // 能在救援层直接还原 → 免解压安装（安装时只写契约 + 引导层）
        if (m_scanThenSwap) {
            m_scanThenSwap = false;
            MessageBoxW(
                m_hWnd,
                Tr(L"该镜像可以免解压安装（救援层直接还原）。\n"
                   L"已改用「扫描后安装」，不会先解压到 C 盘。\n\n"
                   L"如果仍然失败，请用新版重新备份；新版会排除 Windows\\servicing\\"
                   L"Sessions\\Sessions.back.xml。"),
                Tr(L"安装到启动"), MB_OK | MB_ICONINFORMATION);
        }
        StartMenuToggle(/*install=*/true, /*engine=*/"block");
        return;
    }
    if (m_scanThenSwap) {
        // 用户已明确选「解压」，扫描也确认不能只靠救援层；直接按选择执行。
        m_scanThenSwap = false;
        StartMenuToggle(/*install=*/true, /*engine=*/"swap");
        return;
    }
    // 不能 → 说明为什么，并把「解压并安装」放到默认项（回车=解压、ESC=取消）
    std::wstring why;
    if (m_scanBad > 0)
        why = Tr(L"镜像含特殊重解析点，救援层无法写回。");
    else if (m_scanEnc > 0)
        why = Tr(L"镜像含 EFS 加密文件，救援层会还原成空文件。");
    else
        why = Tr(L"镜像无法只在救援层中还原。");
    why += Tr(L"\n要现在解压到 C 盘吗？（约需与镜像内容等量的空间）");
    if (CConfirmDlg::Ask2(m_hWnd, Tr(L"该镜像需要先解压"), why, Tr(L"取消"),
                          Tr(L"解压并安装"), /*defaultIsRight=*/true) == 1) {
        StartMenuToggle(/*install=*/true, /*engine=*/"swap");
        return;
    }
    UpdateMainAction();
}

void CMainForm::MenuToggleAsync(bool install, const RestoreRequest& req) {    // 同 StartRestoreAsync：让出 CPU，写盘期间窗口仍可拖动（否则拖窗发飘）。
    ::SetThreadPriority(::GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    seedrecover::ResetBootBlocked();
    int rc = 0;
    if (install) {
        // 进度：ops 层 StageRestoreImpl 的 Apply（菜单安装同样要完整解压
        // ~new，见 ops.cpp 注释）、引导层前有 progress(99,"boot") 收官标记。
        // 约定：回调返回 **true = 请求中止**（与还原链路一致）。
        auto progressFn = [this](int pct, const std::string& stage) -> bool {
            if (m_cancel) return true;
            auto now = std::chrono::steady_clock::now();
            auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                          now - m_lastProgressPost).count();
            bool stageChanged = stage != m_lastStageRaw;
            if (ms < kProgressThrottleMs && pct < 100 && !stageChanged)
                return false;
            m_lastProgressPost = now;
            m_lastStageRaw = stage;
            PostMessage(WM_PROGRESS_UPDATE, (WPARAM)pct,
                        (LPARAM)new std::wstring(U2W(stage)));
            return false;
        };
        m_lastProgressPost = std::chrono::steady_clock::now();
        m_lastStageRaw.clear();
        std::string err;
        // 需求 2/3（用户 2026-11-09）：镜像/软件先落到本地固定盘，再写契约、
        // 装启动项 —— 常驻菜单的还原在重启后的救援层里跑，那时读不到光盘/U盘/网络。
        RestoreRequest prep = req;
        if (m_selfSettle) {
            const std::wstring ed = ExeDir();
            if (ed.size() > 1 && ed[1] == L':') {
                PartitionInfo settleTarget;
                for (const auto& disk : EnumerateDisks(true))
                    for (const auto& part : disk.parts)
                        if (static_cast<int>(part.diskIndex) == req.disk && static_cast<int>(part.partNumber) == req.part)
                            settleTarget = part;
                const SettleResult sr = SettleHome(settleTarget, /*force=*/true);
                LogInfo("placement(menu): settle moved=" +
                        std::string(sr.moved ? "yes" : "no") + " home=" +
                        W2U(sr.newHome) + " (" + sr.detail + ")");
            }
        }
        if (m_copyImage) {
            PostMessage(WM_PROGRESS_UPDATE, (WPARAM)0,
                        (LPARAM)new std::wstring(L"image-copy"));
            std::wstring dst;
            std::string cerr;
            const int crc = CopyImageToLocalDir(m_copyImageSrc, m_copyImageDir,
                                                progressFn, &dst, &cerr);
            if (crc != 0) {
                LogError("placement(menu): image copy failed rc=" +
                         std::to_string(crc) + " (" + cerr + ")");
                m_menuErr = crc == 2
                                ? std::string(Tr("已取消复制镜像"))
                                : std::string(Tr("复制镜像到本地盘失败：")) + cerr;
                m_menuBlocked = false;
                PostMessage(WM_MENU_DONE, (WPARAM)1, 1);
                return;
            }
            LogInfo("placement(menu): image copy done -> " + W2U(dst));
            prep.image = dst;
            // 评审 R4（2026-11-10）：与「开始还原」同一条规则 —— 副本路径必须回
            // UI 线程再写 m_wimPath（worker 里写 std::wstring 是 UB），否则会被
            // 500ms 兜底定时器用界面里的旧源路径冲掉。
            PostMessage(WM_IMAGE_PATH_UPD, 0, (LPARAM)new std::wstring(dst));
            if (seedrecover::ImageIsEncrypted(m_copyImageSrc))
                prep.password = seedrecover::GetImagePassword(m_copyImageSrc);
        }
        rc = StageRestoreMenu(prep, err, progressFn, &last_adv_);
        m_menuErr = err;
    } else {
        std::string log;
        const bool ok = RemoveRecoveryMenu(log, &m_menuKeep, [this] { return m_cancel.load(); });
        m_menuErr = log;
        rc = ok ? 0 : 1;
    }
    // 线程局部标志必须在 worker 线程取（PIT-184 更正段）
    m_menuBlocked = seedrecover::TakeBootBlocked();
    PostMessage(WM_MENU_DONE, (WPARAM)rc, install ? 1 : 0);
}

void CMainForm::OnMenuDone(int rc, bool install) {
    KillTimer(m_hWnd, 1);
    m_busy = false;
    ShowPostProgress(false);
    if (m_worker.joinable()) m_worker.join();
    LogInfo(std::string("GUI boot menu ") + (install ? "install" : "remove") +
            " done rc=" + std::to_string(rc) + " / " + m_menuErr);
    InvalidateBootMenuStatus();
    if (m_cancel) {
        // 「终止并退出」流程：不要再弹提示（窗口马上关），只留日志。
        ShowProgress(false);
        return;
    }
    ShowProgress(false);
    if (rc == 0) {
        if (install) {
            // 两条引导链的"进菜单"方式不同（PIT-092/094）：BIOS 在 bootmgr 的
            // 选择菜单里选；UEFI 是固件启动项，要开机按快捷启动键（键名按品牌/
            // 机型识别，bioskey；识别不到用中性措辞，不写死 F12）。
            bool uefiPath = m_selPart >= 0 && m_selPart < (int)m_parts.size() &&
                            UseUefiBootFor(m_parts[m_selPart]);
            if (uefiPath) {
                wchar_t done[256];
                if (IsVmwareGuest())
                    swprintf(done, 256,
                             Tr(L"启动还原菜单已安装：关机后用「电源 → 打开电源时进入固件」选「SeedRecover」即可还原该镜像"));
                else
                    swprintf(done, 256,
                             Tr(L"启动还原菜单已安装：开机按 %ls 选「SeedRecover」即可还原该镜像"),
                             BootMenuKeyHint().c_str());
                SetStatus(done);
            } else {
                SetStatus(Tr(L"启动还原菜单已安装：开机时连续按 ↑/↓ 进选单，选「SeedRecover」即可还原该镜像"));
            }
        } else {
            SetStatus(Tr(L"已删除启动还原"));
            // ~new 拿不准归属时明确提示（不是所有盘都能确认是我们写的；绝不猜删）
            if (!m_menuKeep.empty())
                MessageBoxW(m_hWnd, m_menuKeep.c_str(),
                            Tr(L"清除启动还原"), MB_OK | MB_ICONINFORMATION);
        }
    } else if (install) {
        // 失败必须看得见（静默模式也弹，fail-safe —— 与 OnTaskComplete 同款）。
        std::wstring e = m_menuErr.empty() ? Tr(L"安装启动还原菜单失败")
                                           : U2W(m_menuErr);
        std::string advice = seedrecover::ErrorAdvice(rc, last_adv_);
        SetStatus(e);
        if (m_menuBlocked) {
            MessageBoxW(m_hWnd,
                Tr(L"启动设置写入被拦截，操作已停止。\n请保持安全防护开启，查看安全记录，核实程序来源和目标分区后再决定是否重新操作。"),
                Tr(L"安装启动还原菜单未完成"), MB_OK | MB_ICONWARNING);
            RefreshBootMenuBtn();
            UpdateMainAction();
            return;
        }
        MessageBoxW(m_hWnd, (e + U2W(advice)).c_str(),
                    rc == 4 ? Tr(L"安全门禁拒绝") : Tr(L"安装启动还原菜单失败"),
                    MB_OK | MB_ICONERROR);
    } else {
        SetStatus(Tr(L"删除启动还原未完全成功"));
        MessageBoxW(m_hWnd,
                    Tr(L"启动菜单中可能仍有 SeedRecover 入口。\n请先检查操作日志和系统安全记录，确认入口状态后再处理。"),
                    Tr(L"清除启动还原"), MB_OK | MB_ICONWARNING);
    }
    RefreshBootMenuBtn();
    if (rc==0 && install) ShowResult();
    UpdateMainAction();
}

// ── 「更多功能>>」下拉（2026-10-27 用户规格） ─────────────────────
// 自绘菜单项数据：原生菜单只保存指针，菜单关闭后统一释放。
struct MenuDrawItem {
    std::wstring text;
    bool separator = false;
};

bool CMainForm::HandleMenuMessage(UINT msg, WPARAM wParam, LPARAM lParam) {
    (void)wParam;
    // m_menuFont 仅用于开机快捷键选择，其他原生菜单
    // （镜像下拉/旧系统列表）不经过这里，避免把它们的 itemData 当结构体解引用。
    if (!m_menuFont) return false;
    const main_skin::Scale3 s = main_skin::Scale();
    if (msg == WM_MEASUREITEM) {
        auto* mis = reinterpret_cast<MEASUREITEMSTRUCT*>(lParam);
        if (!mis || mis->CtlType != ODT_MENU) return false;
        auto* item = reinterpret_cast<MenuDrawItem*>(mis->itemData);
        if (!item || item->separator) {
            mis->itemHeight = static_cast<UINT>(std::max<long>(1, std::lround(8 * s.y)));
            mis->itemWidth = 1;
            return true;
        }
        HDC dc = ::GetDC(m_hWnd);
        HFONT old = nullptr;
        SIZE sz = {};
        if (dc) {
            old = static_cast<HFONT>(::SelectObject(dc, m_menuFont));
            ::GetTextExtentPoint32W(dc, item->text.c_str(),
                                    static_cast<int>(item->text.size()), &sz);
            ::SelectObject(dc, old);
            ::ReleaseDC(m_hWnd, dc);
        }
        mis->itemHeight = static_cast<UINT>(
            std::max<long>(1, std::lround(40 * s.y)));
        mis->itemWidth = static_cast<UINT>(
            std::max<long>(1, sz.cx + std::lround(64 * s.x)));
        return true;
    }
    if (msg == WM_DRAWITEM) {
        auto* dis = reinterpret_cast<DRAWITEMSTRUCT*>(lParam);
        if (!dis || dis->CtlType != ODT_MENU) return false;
        auto* item = reinterpret_cast<MenuDrawItem*>(dis->itemData);
        if (!item) return false;
        const bool disabled = (dis->itemState & (ODS_DISABLED | ODS_GRAYED)) != 0;
        const bool selected = (dis->itemState & ODS_SELECTED) != 0;
        const bool checked = (dis->itemState & ODS_CHECKED) != 0;
        const COLORREF bg = RGB(253, 252, 251);
        const COLORREF hot = RGB(232, 242, 247);
        const COLORREF line = RGB(213, 221, 222);
        const COLORREF fg = disabled ? RGB(154, 163, 178) : RGB(36, 78, 97);
        const COLORREF check = RGB(43, 92, 224);
        HBRUSH brush = ::CreateSolidBrush(selected ? hot : bg);
        ::FillRect(dis->hDC, &dis->rcItem, brush);
        ::DeleteObject(brush);
        if (item->separator) {
            HPEN pen = ::CreatePen(PS_SOLID, 1, line);
            HGDIOBJ oldPen = ::SelectObject(dis->hDC, pen);
            const int y = (dis->rcItem.top + dis->rcItem.bottom) / 2;
            ::MoveToEx(dis->hDC, dis->rcItem.left + static_cast<int>(std::lround(12 * s.x)), y, nullptr);
            ::LineTo(dis->hDC, dis->rcItem.right - static_cast<int>(std::lround(12 * s.x)), y);
            ::SelectObject(dis->hDC, oldPen);
            ::DeleteObject(pen);
            return true;
        }
        ::SetBkMode(dis->hDC, TRANSPARENT);
        HFONT oldFont = static_cast<HFONT>(::SelectObject(dis->hDC, m_menuFont));
        RECT tr = dis->rcItem;
        tr.left += static_cast<LONG>(std::lround(46 * s.x));
        tr.right -= static_cast<LONG>(std::lround(12 * s.x));
        if (checked) {
            RECT cr = dis->rcItem;
            cr.right = tr.left;
            ::SetTextColor(dis->hDC, disabled ? fg : check);
            ::DrawTextW(dis->hDC, L"✓", -1, &cr,
                        DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_NOPREFIX);
        }
        ::SetTextColor(dis->hDC, fg);
        ::DrawTextW(dis->hDC, item->text.c_str(), -1, &tr,
                    DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_NOPREFIX);
        ::SelectObject(dis->hDC, oldFont);
        return true;
    }
    return false;
}

// 原「异机」勾选框、「修复引导」按钮、原「清除菜单」按钮 + 新增「镜像检查」
// 全部收进这个菜单：第三行原本挤了 6 个按钮，英文/高分屏下必然裁字。
// 用原生 TrackPopupMenu（与 ShowImagePickMenu 同款）：菜单项的勾选/禁用态
// 每次打开时按当前状态现算，不依赖皮肤控件（也就没有尺寸/裁剪问题）。
void CMainForm::OnWizardRow(int index, const RECT& pos) {
    if (m_busy || m_cancelling) return;
    const auto item=wizard::row(m_flow,WizardView(),index);
    if (!item.enabled || !item.action) return;
    if (m_flow.page==wizard::Page::Tools) {
        if (item.action<101 || item.action>105) return;
        m_flow.group=item.action-100;
        ChangePage(wizard::Page::Group);
        if (!m_bootUi.valid) RequestBootMenuStatusRefresh();
        return;
    }
    if (m_flow.page!=wizard::Page::Group) return;
    POINT pt{pos.left,pos.bottom};
    ::ClientToScreen(m_hWnd,&pt);
    RunToolCommand(item.action,pt);
}

void CMainForm::RunToolCommand(int cmd, POINT pt) {
    if (m_busy || m_cancelling) return;
    if (cmd==1030 || cmd==1040) {
        if (cmd==1030 && (!m_bootUi.valid || m_bootUi.installed)) return;
        OpenTask(cmd==1030 ? wizard::Task::Boot : wizard::Task::Verify);
    } else if (cmd == 23) {
        if (!m_bootUi.valid || m_bootUi.installed || !WizardView().bootOnly) return;
        ToggleBootMenu();
    } else if (cmd == 24) {
        ShowHotkeyMenu(pt);
    } else if (cmd == 1) {
        // 2026-11-05：菜单第一项现在是「打包日志」（原为「使用异机还原」开关）。
        ExportSupportFlow();
    } else if (cmd == 12) {
        CheckPendingTaskFlow();
    } else if (cmd == 25) {
        CheckForUpdatesManual();
    } else if (cmd == 14) {
        const auto folders = ScanRecoveryArchiveFolders();
        if (folders.empty()) {
            MessageBoxW(m_hWnd, Tr(L"没有可查看的旧系统归档；无法访问的目录仍会保留。"),
                Tr(L"旧系统归档"), MB_OK | MB_ICONINFORMATION);
            return;
        }
        HMENU archives = CreatePopupMenu();
        if (!archives) return;
        for (size_t i = 0; i < folders.size(); ++i)
            AppendMenuW(archives, MF_STRING, static_cast<UINT>(i + 1), folders[i].c_str());
        const int picked = TrackPopupMenu(archives, TPM_RETURNCMD | TPM_LEFTALIGN,
            pt.x, pt.y, 0, m_hWnd, nullptr);
        DestroyMenu(archives);
        if (picked <= 0 || static_cast<size_t>(picked) > folders.size()) return;
        const auto& folder = folders[picked - 1];
        std::wstring msg = folder + L"\n\n" + Tr(L"这里保存的是先前保留或中断的旧系统，不会自动删除。\n可打开目录取回文件；查看文件夹属性可知道占用空间。\n不再需要时，请在资源管理器中只删除选中的这一代归档，不要删除整个保护目录。\n列表中的 ~OLD 是当前可返回的旧系统；.zj-rollback 是历史归档，返回旧系统不会使用它们。");
        if (CConfirmDlg::Ask2(m_hWnd, Tr(L"旧系统归档"), msg,
                Tr(L"取消"), Tr(L"打开目录"), true) == 1)
            ShellExecuteW(m_hWnd, L"open", folder.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    } else if (cmd == 13) {
        // Explicit menu access is independent of the stored reminder preference.
        const bool canReturnOld = m_bootUi.valid && m_bootUi.returnOldReady;
        if (!canReturnOld) return;
        extern bool ShowReturnOldFlow(HWND owner, wchar_t drive);
        HMENU oldMenu = CreatePopupMenu();
        if (!oldMenu) return;
        std::vector<wchar_t> drives;
        for (const auto& old : ScanSwapLeftovers()) {
            if (old.isNew || !OldSystemFilesAvailable(std::wstring(1, old.drive) + L":\\~old")) continue;
            drives.push_back(old.drive);
            AppendMenuW(oldMenu, MF_STRING, static_cast<UINT>(drives.size()),
                (std::wstring(1, old.drive) + L":\\~OLD").c_str());
        }
        if (drives.empty()) {
            DestroyMenu(oldMenu);
            MessageBoxW(m_hWnd, Tr(L"没有可返回的完整旧系统；旧目录不会被自动删除。"),
                Tr(L"返回旧系统"), MB_OK | MB_ICONINFORMATION);
            return;
        }
        // 用户 2026-11-15：只有 ~OLD 一项时不必再让用户选一次，直接进下一步确认。
        if (drives.size() == 1) {
            DestroyMenu(oldMenu);
            ShowReturnOldFlow(m_hWnd, drives[0]);
            return;
        }
        const int pick = TrackPopupMenu(oldMenu, TPM_RETURNCMD | TPM_LEFTALIGN,
            pt.x, pt.y, 0, m_hWnd, nullptr);
        DestroyMenu(oldMenu);
        if (pick > 0 && static_cast<size_t>(pick) <= drives.size())
            ShowReturnOldFlow(m_hWnd, drives[pick - 1]);
    } else if (cmd == 2) {
        StartRepairBoot();
    } else if (cmd == 15) {
        StartConsolidateBootMenu();
    } else if (cmd == 16) {
        StrongSelfDeleteFlow();
    } else if (cmd == 21) {
        if (!m_bootUi.valid || !m_bootUi.hasOldSystems) return;
        DeleteBackupSystemFlow();
    } else if (cmd == 17) {
        ClearLogsFlow();
    } else if (cmd == 18) {
        ExtractIsoFlow();
    } else if (cmd == 3) {
        if (!m_bootUi.valid || !m_bootUi.installed) return;
        ClearBootMenuEntry();
    } else if (cmd == 4) {
        StartVerifyImage();
    } else if (cmd == 11 || cmd==26) {
        // M12：显式开关 —— 打开后才枚举 USB 设备；关闭时恢复默认（隐藏）。
        // 2026-12-02：枚举可能被慢 USB 盘卡数秒，改到后台；代次号确保只有
        // 最后一次开关的结果能填下拉，晚到的旧结果直接丢弃。
        if (m_flow.page!=wizard::Page::Partition) return;
        if (cmd==11) m_showUsb = wizard::checked(m_PaintManager,L"UsbCheck");
        m_partsScanning=true;
        ClearReview();
        const bool showUsb = m_showUsb;
        const unsigned gen = ++m_partsGen;
        auto disks = std::make_shared<std::vector<seedrecover::DiskInfo>>();
        SetStatus(m_showUsb ? Tr(L"正在枚举磁盘（含 USB 设备）…")
                            : Tr(L"正在枚举磁盘（已隐藏 USB 设备）…"));
        RunTask(
            Tr(L"正在枚举磁盘…"), /*indeterminate=*/true,
            [showUsb, disks](const TaskProgressFn&) -> int {
                *disks = seedrecover::EnumerateDisks(showUsb);
                return 0;
            },
            [this, gen, showUsb, disks](int rc) {
                if (gen != m_partsGen)
                    return;  // 已有更新的一次枚举
                if (rc != 0) {
                    PopulatePartitions({});
                    SetStatus(Tr(L"枚举磁盘失败，请重试"));
                    return;
                }
                PopulatePartitions(*disks);
                SetStatus(showUsb
                              ? Tr(L"已显示 USB 设备（还原目标请谨慎选择）")
                              : Tr(L"已隐藏 USB 设备"));
                LogInfo(std::string("GUI show usb devices: ") +
                        (showUsb ? "on" : "off"));
            });
    } else if (cmd == 20) {
        StartColdBootBackup();
    } else if (cmd == 5) {
        StartIncrementalBackup();
    } else if (cmd == 7) {
        ExportDriversFlow();
    } else if (cmd == 8) {
        PackSelfFlow();
    } else if (cmd == 9) {
        ExtractSelfFlow();
    } else if (cmd == 6) {
        if (!m_backupPassword.empty()) {
            m_backupPassword.clear();
            m_backupPath=wizard::outputPath(m_backupPath,false,BackupFmt());
            SetImagePathEdit(m_backupPath);
            SetStatus(Tr(L"已关闭备份加密"));
            LogInfo("GUI backup encryption: off");
            return;
        }
        std::wstring pwd;
        if (!CPasswordDlg::Ask(
                m_hWnd, Tr(L"加密备份"),
                Tr(L"请设置密码并妥善保存。忘记密码后将无法恢复备份。"), pwd,
                Tr(L"启用加密")))
            return;
        m_backupPassword = pwd;
        m_backupPath=wizard::outputPath(m_backupPath,true,BackupFmt());
        SetImagePathEdit(m_backupPath);
        SetStatus(Tr(L"已启用备份加密（下次备份输出 .zje，请牢记密码）"));
        LogInfo("GUI backup encryption: on");
    }
}

// 「更多功能 >> 设置开机热键…」：UEFI Key#### 绑定常驻 Boot####。
// 只在固件 BootOptionSupport 声明支持时出现；BIOS/未安装时菜单项已置灰。
//
// 2026-12-07 用户反馈：首次改热键要等很久。固件变量枚举/写入都在 UI 线程
// 同步跑，窗口会假死。这里拆成两段 RunTask：
//   ① 读 BootOptionSupport → 找常驻 Boot#### → 读当前 Key####（脉冲进度）
//   ② 菜单选定后，占用检查 + Set/Remove（脉冲进度）
namespace {
struct HotkeyProbe {
    int cap = -1;
    int bootNum = -1;
    int current = -2;  // GetUefiHotkey：>=0 当前键；-1 未绑定；-2 未知
    int keyNum = -1;
    std::string detail;
};
struct HotkeyApplyResult {
    bool removed = false;
    bool ok = false;
    int owner = -1;
    std::string log;
};
}  // namespace

void CMainForm::ShowHotkeyMenu(const POINT& pt) {
    if (m_busy) return;
    if (!IsUefiFirmware()) {
        MessageBoxW(m_hWnd, Tr(L"当前是 BIOS/传统启动，不支持 UEFI 开机热键。"),
                    Tr(L"设置开机热键"), MB_OK | MB_ICONINFORMATION);
        return;
    }
    auto probe = std::make_shared<HotkeyProbe>();
    RunTask(Tr(L"正在读取固件开机热键…"), /*indeterminate=*/true,
            [probe](const TaskProgressFn&) -> int {
                probe->cap = UefiQueryHotkeySupport(probe->detail);
                if (probe->cap > 0) {
                    probe->bootNum = UefiFindPermanentEntry(probe->detail);
                    if (probe->bootNum >= 0)
                        probe->current = GetUefiHotkey(
                            probe->bootNum, &probe->keyNum, probe->detail);
                }
                return 0;
            },
            [this, pt, probe](int) {
                if (probe->cap < 0) {
                    LogWarn("GUI hotkey support unreadable: " + probe->detail);
                    MessageBoxW(m_hWnd,
                                Tr(L"无法读取固件的开机热键支持信息。\n"
                                   L"当前可能是 BIOS/传统启动，或固件变量不可读。"),
                                Tr(L"设置开机热键"), MB_OK | MB_ICONWARNING);
                    return;
                }
                if (probe->cap == 0) {
                    LogInfo("GUI hotkey unsupported: " + probe->detail);
                    MessageBoxW(m_hWnd,
                                Tr(L"当前固件没有声明支持开机热键（BootOptionSupport）。"),
                                Tr(L"设置开机热键"), MB_OK | MB_ICONINFORMATION);
                    return;
                }
                if (probe->bootNum < 0) {
                    LogWarn("GUI hotkey: no permanent UEFI entry: " + probe->detail);
                    MessageBoxW(m_hWnd,
                                Tr(L"还没有安装 UEFI 启动菜单，请先使用「安装到启动」。"),
                                Tr(L"设置开机热键"), MB_OK | MB_ICONINFORMATION);
                    return;
                }
                if (probe->current == -2) {
                    LogWarn("GUI hotkey: current binding unknown: " + probe->detail);
                    MessageBoxW(m_hWnd,
                                Tr(L"读取当前热键失败，仍可重新设置；如果设置失败请查看日志。"),
                                Tr(L"设置开机热键"), MB_OK | MB_ICONWARNING);
                }
                OpenHotkeyMenu(pt, probe->bootNum, probe->current);
            });
}

// 纯 UI：能力查询已在 worker 完成，这里只弹菜单并把选择交给下一段 worker。
void CMainForm::OpenHotkeyMenu(const POINT& pt, int bootNum, int current) {
    if (m_busy) return;
    HMENU hMenu = ::CreatePopupMenu();
    if (!hMenu) return;
    std::vector<MenuDrawItem*> items;
    auto add = [&](UINT flags, UINT id, const std::wstring& text) {
        auto* item = new MenuDrawItem;
        item->text = text;
        item->separator = text.empty();
        items.push_back(item);
        ::AppendMenuW(hMenu,
                      MF_OWNERDRAW |
                          (flags & (MF_GRAYED | MF_CHECKED | MF_DISABLED)),
                      id, reinterpret_cast<LPCTSTR>(item));
    };
    auto sep = [&] { add(0, 0, std::wstring()); };

    NONCLIENTMETRICSW ncm = {};
    ncm.cbSize = sizeof(ncm);
    ::SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0);
    LOGFONTW lf = ncm.lfMenuFont;
    if (lf.lfFaceName[0] == 0) wcscpy(lf.lfFaceName, L"Microsoft YaHei UI");
    lf.lfHeight = -static_cast<LONG>(
        std::max<long>(12, std::lround(24.0 * main_skin::Scale().font)));
    lf.lfWeight = FW_NORMAL;
    lf.lfCharSet = DEFAULT_CHARSET;
    lf.lfQuality = CLEARTYPE_QUALITY;
    m_menuFont = ::CreateFontIndirectW(&lf);

    add((current < 0 || current == -2) ? MF_CHECKED : 0u, 1,
        Tr(L"不设置热键"));
    sep();
    for (int i = 0; i < UefiHotkeyChoiceCount(); ++i) {
        add((current == i) ? MF_CHECKED : 0u, static_cast<UINT>(100 + i),
            UefiHotkeyChoiceName(i));
    }
    sep();
    add(MF_GRAYED, 0, Tr(L"部分按键可能已被固件设置/启动菜单占用"));

    m_pickGuard = true;
    const int cmd = ::TrackPopupMenu(hMenu, TPM_RETURNCMD | TPM_LEFTALIGN,
                                     pt.x, pt.y, 0, m_hWnd, nullptr);
    ::DestroyMenu(hMenu);
    if (m_menuFont) {
        ::DeleteObject(m_menuFont);
        m_menuFont = nullptr;
    }
    for (auto* item : items) delete item;
    items.clear();
    m_pickGuard = false;
    if (cmd <= 0) return;

    if (cmd == 1) {
        ApplyHotkeyChoice(bootNum, -1);
        return;
    }
    const int keyIndex = static_cast<int>(cmd) - 100;
    if (keyIndex < 0 || keyIndex >= UefiHotkeyChoiceCount()) return;
    ApplyHotkeyChoice(bootNum, keyIndex);
}

// 第二段 worker：占用检查 + 写入/删除固件变量。速度慢的是这里，所以窗口
// 只显示脉冲进度条；结果回主线程再弹框。
void CMainForm::ApplyHotkeyChoice(int bootNum, int keyIndex) {
    if (m_busy) return;
    const bool remove = keyIndex < 0;
    const std::wstring keyName =
        remove ? std::wstring() : UefiHotkeyChoiceName(keyIndex);
    auto res = std::make_shared<HotkeyApplyResult>();
    RunTask(remove ? Tr(L"正在取消开机热键…") : Tr(L"正在设置开机热键…"),
            /*indeterminate=*/true,
            [bootNum, keyIndex, remove, res](const TaskProgressFn&) -> int {
                if (remove) {
                    res->removed = true;
                    res->ok = RemoveUefiHotkey(bootNum, res->log);
                    return res->ok ? 0 : 1;
                }
                res->owner = UefiHotkeyOwner(keyIndex, res->log);
                if (res->owner == -2) return 2;
                if (res->owner >= 0 && res->owner != bootNum) return 3;
                res->ok = SetUefiHotkey(bootNum, keyIndex, res->log);
                return res->ok ? 0 : 1;
            },
            [this, remove, keyName, res](int rc) {
                // 关闭窗口的取消流程里不再弹模态框（否则会卡住 CancelAndExit）。
                if (m_cancelling) return;
                if (remove) {
                    if (rc != 0) {
                        LogWarn("GUI hotkey remove failed: " + res->log);
                        MessageBoxW(m_hWnd,
                                    Tr(L"取消开机热键失败，详情见日志。"),
                                    Tr(L"设置开机热键"), MB_OK | MB_ICONWARNING);
                        return;
                    }
                    LogInfo("GUI hotkey removed: " + res->log);
                    SetStatus(Tr(L"已取消开机热键"));
                    MessageBoxW(m_hWnd, Tr(L"已取消开机热键。"),
                                Tr(L"设置开机热键"), MB_OK | MB_ICONINFORMATION);
                    return;
                }
                if (rc == 2) {
                    LogWarn("GUI hotkey occupancy unknown: " + res->log);
                    MessageBoxW(m_hWnd,
                                Tr(L"无法确认该按键是否被其他启动项占用，暂未设置。"),
                                Tr(L"设置开机热键"), MB_OK | MB_ICONWARNING);
                    return;
                }
                if (rc == 3) {
                    LogInfo("GUI hotkey occupied by Boot" +
                            std::to_string(res->owner));
                    MessageBoxW(m_hWnd,
                                Tr(L"该按键已被另一个启动项占用，请换一个键。"),
                                Tr(L"设置开机热键"), MB_OK | MB_ICONWARNING);
                    return;
                }
                if (rc != 0) {
                    LogWarn("GUI hotkey set failed: " + res->log);
                    MessageBoxW(m_hWnd, Tr(L"设置开机热键失败，详情见日志。"),
                                Tr(L"设置开机热键"), MB_OK | MB_ICONWARNING);
                    return;
                }
                LogInfo("GUI hotkey set: " + res->log);
                SetStatus(Tr(L"已设置开机热键：") + keyName);
                MessageBoxW(m_hWnd,
                            (Tr(L"已设置开机热键：") + keyName + L"\n\n" +
                             Tr(L"开机时按该键进入「芥子还原」启动菜单。\n"
                                L"部分按键可能被固件设置菜单占用；若无效请换一个键。"))
                                .c_str(),
                            Tr(L"设置开机热键"), MB_OK | MB_ICONINFORMATION);
            });
}

// 「移除开机恢复入口」（原 RepairBootBtn 的逻辑）：确认 → **异步**删引导层 +
// 绑定副契约。异步是必须的：删除要卸载 ESP 上的 ~28MB 载荷，同步跑在慢盘上
// 会触发 Windows 的"无响应"幽灵窗（PIT-152 同款）。
void CMainForm::StartConsolidateBootMenu() {
    if (m_busy) return;
    if (CConfirmDlg::Ask2(m_hWnd, Tr(L"整理启动菜单（本程序与固件残留）"),
            Tr(L"整理本程序与同一 Windows 的重复启动项；UEFI 还会清理\n"
               L"固件里已不再被启动顺序引用的孤立对象。\n"
               L"第三方/自定义菜单保留，磁盘上的 grldr/menu.lst 不动。\n"
               L"确定继续吗？"),
            Tr(L"取消"), Tr(L"开始整理"),
            /*defaultIsRight=*/false) != 1)
        return;
    m_busy = true;
    UpdateMainAction();
    SetStatus(Tr(L"正在整理启动菜单…"));
    ShowPostProgress(true);
    if (m_worker.joinable()) m_worker.join();
    try {
        m_worker = std::thread([this] {
            std::string msg;
            int removed = 0;
            const int rc = ConsolidateBootMenuNow(
                removed, msg, [this] { return m_cancel.load(); });
            m_consolidateMsg = msg;
            m_consolidateRemoved = removed;
            ::PostMessageW(m_hWnd, WM_CONSOLIDATE_DONE, (WPARAM)rc, 0);
        });
    } catch (...) {
        LogError("GUI: unable to create consolidate-menu worker");
        m_busy = false;
        UpdateMainAction();
        SetStatus(Tr(L"线程创建失败"));
    }
}

void CMainForm::OnConsolidateDone(int rc) {
    m_busy = false;
    ShowPostProgress(false);
    if (m_worker.joinable()) m_worker.join();
    UpdateMainAction();
    SetStatus(rc == 0 ? Tr(L"启动菜单已整理") : Tr(L"整理启动菜单未完成"));
    MessageBoxW(m_hWnd, U2W(m_consolidateMsg).c_str(),
                Tr(L"整理启动菜单（本程序与固件残留）"),
                MB_OK | (rc == 0 ? MB_ICONINFORMATION : MB_ICONWARNING));
}

// 用户 2026-11-14 第 4 条；2026-11-28 用户定稿：自删除本程序时可选清理
// 引导菜单/救援层与保留的旧系统（后备恢复系统）。不存在的项在弹窗里置灰。
void CMainForm::StrongSelfDeleteFlow() {
    if (m_busy) return;
    const auto oldSystems = RetainedOldSystems();
    ConfirmOptions opt;
    opt.showDeleteBootMenu = true;
    opt.deleteBootMenuEnabled = BootMenuForDelete();
    opt.showDeleteOldSystem = true;
    opt.deleteOldSystemEnabled = !oldSystems.empty();
    const std::wstring scope = seedrecover::AppDir();
    const std::wstring portableSource = seedrecover::PortableSourcePath();
    std::wstring selfMsg =
        Tr(L"将删除本程序的文件：\n") + scope;
    if (!portableSource.empty() && _wcsicmp(portableSource.c_str(), scope.c_str()) != 0)
        selfMsg += Tr(L"\n\n单文件原始文件：\n") + portableSource;
    selfMsg += Tr(L"\n\n含其他文件的子目录会整体保留；日志请用「删除日志」处理。"
                  L"默认不删除引导菜单或保留的旧系统。\n"
                  L"需要一并删除时请勾选下方选项。删除后本程序立即退出，"
                  L"无法自动重启。确定继续吗？");
    if (CConfirmDlg::Ask2(
            m_hWnd, Tr(L"自删除本程序"), selfMsg,
            Tr(L"取消"), Tr(L"删除本程序"),
            /*defaultIsRight=*/false, std::wstring(), &opt) != 1)
        return;
    if (opt.deleteBootMenu) {
        std::string log;
        if (!RemoveRecoveryMenu(log)) {
            MessageBoxW(
                m_hWnd,
                Tr(L"启动菜单或执行数据清除未完全成功，已取消删除本程序。\n"
                   L"可稍后用「清除引导项」重试。"),
                Tr(L"自删除本程序"), MB_OK | MB_ICONWARNING);
            return;
        }
    }
    if (opt.deleteOldSystem) {
        for (const auto& it : oldSystems) {
            if (!SeedRecoverDeleteSwapLeftWithProgress(m_hWnd, it)) {
                MessageBoxW(
                    m_hWnd,
                    Tr(L"删除未完全成功，~old 仍有残留；"
                       L"为避免留下半成品，本次未删除本程序。\n"
                       L"可稍后重试，或重启后再删。"),
                    Tr(L"自删除本程序"), MB_OK | MB_ICONWARNING);
                return;
            }
        }
    }
    LogInfo(std::string("GUI self-delete requested (boot menu=") +
            (opt.deleteBootMenu ? "yes" : "no") + ", backup system=" +
            (opt.deleteOldSystem ? "yes" : "no") + ")");
    if (!SeedRecoverSelfDeleteScoped(m_hWnd, /*strongest=*/true)) {
        MessageBoxW(m_hWnd,
                    Tr(L"未能启动删除程序文件的助手，程序目录仍然保留。\n"
                       L"可稍后手动删除，或重新打开程序再试。"),
                    Tr(L"自删除本程序"), MB_OK | MB_ICONWARNING);
        return;
    }
    MessageBoxW(m_hWnd,
                Tr(L"程序文件将在退出后删除；含其他文件的子目录会保留。"
                   L"现在关闭程序。"),
                Tr(L"自删除本程序"), MB_OK | MB_ICONINFORMATION);
    ::DestroyWindow(m_hWnd);
}

// 2026-11-28 用户定稿：独立的「删除后备恢复系统」入口。
// 后备恢复系统 = 保留的旧系统 ~old（不是 .zj-rollback 归档，也不是救援层）。
void CMainForm::DeleteBackupSystemFlow() {
    if (m_busy) return;
    auto oldSystems = std::make_shared<std::vector<seedrecover::SwapLeftInfo>>();
    RunTask(
        Tr(L"正在检查后备恢复系统…"), /*indeterminate=*/true,
        [oldSystems](const TaskProgressFn&) -> int {
            *oldSystems = RetainedOldSystems();
            return 0;
        },
        [this, oldSystems](int rc) {
            if (m_cancel) {
                SetStatus(Tr(L"已取消检查后备恢复系统"));
                return;
            }
            if (rc != 0) {
                SetStatus(Tr(L"检查后备恢复系统失败，请重试"));
                return;
            }
            ContinueDeleteBackupSystems(std::move(*oldSystems));
        });
}

void CMainForm::ContinueDeleteBackupSystems(
    std::vector<seedrecover::SwapLeftInfo> oldSystems) {
    if (oldSystems.empty()) {
        MessageBoxW(m_hWnd,
                    Tr(L"没有可删除的后备恢复系统（保留的旧系统 ~old）。"),
                    Tr(L"删除后备恢复系统"), MB_OK | MB_ICONINFORMATION);
        return;
    }
    std::wstring list;
    for (const auto& it : oldSystems) {
        if (!list.empty()) list += L"\n";
        list += OldSystemPath(it);
    }
    std::wstring msg = Tr(L"将永久删除以下后备恢复系统（保留的旧系统）：\n") + list;
    msg += L"\n\n";
    msg += Tr(L"删除后无法再返回这些旧系统；旧系统归档和其他文件不受影响。\n"
              L"确定继续吗？");
    if (CConfirmDlg::Ask2(m_hWnd, Tr(L"删除后备恢复系统"), msg,
                          Tr(L"取消"), Tr(L"删除"),
                          /*defaultIsRight=*/false) != 1)
        return;
    for (const auto& it : oldSystems) {
        if (!SeedRecoverDeleteSwapLeftWithProgress(m_hWnd, it)) {
            SetStatus(Tr(L"后备恢复系统未完全删除"));
            MessageBoxW(m_hWnd,
                        Tr(L"删除未完全成功，~old 仍有残留。\n可稍后重试。"),
                        Tr(L"删除后备恢复系统"), MB_OK | MB_ICONWARNING);
            return;
        }
    }
    SetStatus(Tr(L"后备恢复系统已删除"));
    InvalidateBootMenuStatus();
    MessageBoxW(m_hWnd, Tr(L"后备恢复系统已删除，磁盘空间已释放。"),
                Tr(L"删除后备恢复系统"), MB_OK | MB_ICONINFORMATION);
}

// 用户 2026-11-14 第 4 条：「删除日志」（总量 32MB 的自动轮转在启动时已做）。
void CMainForm::ClearLogsFlow() {
    if (m_busy) return;
    if (CConfirmDlg::Ask2(
            m_hWnd, Tr(L"删除日志"),
            Tr(L"将删除本程序日志目录里的旧日志（当前会话日志保留到退出后）。\n"
               L"不会删除镜像、旧系统或用户文件。确定继续吗？"),
            Tr(L"取消"), Tr(L"删除日志"),
            /*defaultIsRight=*/false) != 1)
        return;
    SeedRecoverClearLogs(m_hWnd);
}

void CMainForm::ClearBootMenuEntry() {
    if (m_busy) return;
    if (CConfirmDlg::Ask2(
            m_hWnd, Tr(L"移除启动还原菜单"),
            Tr(L"将移除开机菜单里的 SeedRecover 条目（含 UEFI 固件启动项），\n"
               L"并清理目标分区上的救援文件。\n"
               L"确定继续吗？"),
            Tr(L"取消"), Tr(L"移除"),
            /*defaultIsRight=*/false) != 1)
        return;
    StartMenuToggle(/*install=*/false);
}
