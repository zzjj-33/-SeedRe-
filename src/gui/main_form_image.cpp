// 拆分自 src/gui/main_form.cpp（按职责）：分区枚举 / 分区向导 / 镜像与备份文件选择 / 格式同步 / CPU 限速。
// 注意：所有 C++ 标准头已通过 main_form.h 在 StdAfx.h 之前 include（PIT-012）。
#include "common/i18n.h"
#include "main_form.h"
#include "app/boot_repair.h"
#include "app/staged_identity.h"

#include <shobjidl.h>
#include <shellapi.h>

#include "gui/ui_skin.h"
#include "gui/wizard_view.h"
#include "gui/confirm_dlg.h"
#include "gui/passwd_dlg.h"
#include "gui/imgsearch.h"

#include <memory>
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

// ────────────────── 分区枚举 ──────────────────

void CMainForm::PopulatePartitions(const std::vector<DiskInfo>& disks) {
    auto* pCombo = static_cast<CPartitionComboUI*>(
        m_PaintManager.FindControl(_T("PartitionBox")));
    if (!pCombo) return;

    ClearReview();
    if (m_flow.page==wizard::Page::Review || m_flow.page==wizard::Page::Advanced)
        m_flow.visit(wizard::Page::Partition);
    if (&disks != &m_diskSnapshot) m_diskSnapshot=disks;
    m_partsScanning=false;
    pCombo->RemoveAll();
    m_partModels.clear();
    m_partUsb.clear();
    m_parts.clear();
    m_partStyles.clear();
    m_partSerials.clear();
    m_selPart = -1;
    // PIT-245：推荐判据按**内容**（见 disk.h::WindowsSystemScore），不看分区号/
    // 列表顺序。同分时取"最近启动过"（config\SYSTEM 的 LastWriteTime），再退
    // 物理顺序（ordinal 升序）。一个都不像时退回第一行（物理最前），与旧行为一致。
    int bestPick = -1;
    int bestScore = 0;
    uint64_t bestStamp = 0;
    for (const auto& disk : disks) {
        uint32_t shownNo = 0;      // 可见行序号：跳过 ESP/MSR 后不跳号（纯显示）
        for (const auto& part : disk.parts) {
            // M12：默认隐藏可移动盘；仅当用户勾选「显示 USB 设备」时保留 USB 盘。
            if (part.isEsp || part.isMsr || part.isRecovery ||
                ((disk.isRemovable || disk.isUsb) && !m_showUsb))
                continue;
            if (part.sizeBytes < 2ULL * 1024 * 1024 * 1024)
                continue;
            ++shownNo;
            m_parts.push_back(part);
            m_parts.back().displayNo = shownNo;
            m_partStyles.push_back(disk.style);
            m_partSerials.push_back(disk.serial);
            m_partModels.push_back(disk.model.empty()?Tr(L"本地磁盘"):disk.model);
            m_partUsb.push_back(disk.isUsb || disk.isRemovable);
            // 分区行四列自绘（对齐老项目 PartitionRow.cs，见 ui_skin.cpp::PaintRow）
            CPartItemUI* item = new CPartItemUI;
            item->SetFixedHeight(main_skin::Y(75));
            std::wstring partNo=Tr(L"磁盘 ")+std::to_wstring(disk.index)+
                Tr(L" / 分区 ")+std::to_wstring(shownNo);
            uint64_t used = part.sizeBytes > part.freeBytes ? part.sizeBytes-part.freeBytes : 0;
            std::wstring cap=Tr(L"总容量 ")+FormatGb(part.sizeBytes);
            std::wstring freeTxt=part.letter.empty() && !part.freeBytes ?
                Tr(L"可用空间未知") : Tr(L"可用 ")+FormatGb(part.freeBytes);
            int pct = part.sizeBytes
                      ? (int)(used * 100 / part.sizeBytes) : 0;
            // M12：USB 盘在分区行显式标注，提醒用户不要误选。
            std::wstring modelTxt =
                disk.model.empty() ? Tr(L"本地磁盘") : disk.model;
            if (disk.isUsb || disk.isRemovable) modelTxt = Tr(L"USB  ·  ")+modelTxt;
            item->SetPart(part.letter.empty() ? Tr(L"—") : part.letter.c_str(),
                          U2W(StyleName(disk.style)).c_str(),
                          part.fs.c_str(), part.isSystem,
                          modelTxt.c_str(),
                          part.label.c_str(), partNo.c_str(),
                          cap.c_str(), freeTxt.c_str(), pct);
            pCombo->Add(item);
            const int score = WindowsSystemScore(part);
            const int idx = (int)m_parts.size() - 1;
            const uint64_t stamp = score > 0 ? WindowsBootStamp(part) : 0;
            if (score > bestScore ||
                (score > 0 && score == bestScore && stamp > bestStamp)) {
                bestScore = score;
                bestStamp = stamp;
                bestPick = idx;
            }
        }
    }
    if (bestPick < 0 && pCombo->GetCount() > 0)
        bestPick = 0;  // 一个都不像系统分区：退回物理最前一行的旧行为
    m_defaultPart=bestPick;
    if (pCombo->GetCount()>0) wizard::select(m_PaintManager,L"PartitionBox",bestPick);
    m_selPart=pCombo->GetCurSel();
    UpdateDefaultNote();
    LogInfo("GUI partitions populated: " + std::to_string(pCombo->GetCount()) +
            " row(s), selected=" + std::to_string(m_selPart));
    UpdateMainAction();
    if (m_flow.page==wizard::Page::Partition && !m_busy) SetIdleStatus();
}

// ────────────────── 新硬盘分区向导（2026-10-20） ──────────────────

void CMainForm::OpenInitDiskWizard() {
    if (m_busy) return;
    // 2026-12-02：FindEmptyDisks 会对每个 PhysicalDrive 发 IOCTL，慢 USB/机械盘
    // 上能卡数秒。先起后台任务并显示脉冲进度，完成后再打开向导。
    auto empties = std::make_shared<std::vector<seedrecover::EmptyDiskInfo>>();
    auto disks = std::make_shared<std::vector<seedrecover::DiskInfo>>();
    RunTask(
        Tr(L"正在检测空盘…"), /*indeterminate=*/true,
        [empties, disks](const TaskProgressFn&) -> int {
            *empties = seedrecover::FindEmptyDisks();
            if (empties->empty()) *disks = seedrecover::EnumerateDisks();
            return 0;
        },
        [this, empties, disks](int rc) {
            if (m_cancel) {
                SetStatus(Tr(L"已取消检测空盘"));
                return;
            }
            if (rc != 0) {
                SetStatus(Tr(L"检测空盘失败，请重试"));
                return;
            }
            ContinueInitDiskWizard(*empties, *disks);
        });
}

void CMainForm::ContinueInitDiskWizard(
    std::vector<seedrecover::EmptyDiskInfo> empties,
    std::vector<seedrecover::DiskInfo> disks) {
    if (empties.empty()) {
        std::wstring msg =
            disks.empty()
                ? Tr(L"未检测到内置硬盘（磁盘可能未联机）。\n"
                     L"请先在磁盘管理中联机后再试。")
                : Tr(L"没有可用的系统分区。\n"
                     L"若磁盘已经分区，请先用磁盘管理调整分区。");
        MessageBoxW(m_hWnd, msg.c_str(), Tr(L"创建分区"),
                    MB_OK | MB_ICONINFORMATION);
        return;
    }
    // 多块空盘（2026-12-01 用户反馈）：以前只弹“请只保留一块后重试”，用户
    // 既不知道哪块可选，也没有继续入口。现在列出空盘让用户选一块，再走同一
    // 套分区向导；取消则不动任何磁盘。
    seedrecover::EmptyDiskInfo disk = empties[0];
    if (empties.size() > 1) {
        const int pick = seedrecover::ShowEmptyDiskPicker(m_hWnd, empties);
        if (pick < 0 || pick >= static_cast<int>(empties.size())) return;
        disk = empties[static_cast<size_t>(pick)];
    }
    if (disk.serial.empty()) {
        // 2026-12-05：VMware/部分 IDE 空盘没有可读硬件序列号。不能把“序列号为空”
        // 直接当成“不能确认身份”而拒绝合法的空盘初始化；改为明确告知用户，
        // 计划里冻结编号/型号/容量/控制器位置，并在清盘前及每一步前复核仍为空盘。
        const unsigned long long gb =
            disk.sizeBytes / (1024ull * 1024ull * 1024ull);
        std::wstring modelText =
            disk.model.empty() ? Tr(L"本地磁盘") : disk.model;
        std::wstring msg =
            std::wstring(Tr(L"该磁盘没有可读取的硬件序列号。\n\n")) +
            Tr(L"磁盘：") + std::to_wstring(disk.index) + L"  " +
            modelText + L"\n" +
            Tr(L"容量：约 ") + std::to_wstring(gb) + Tr(L" GB\n\n") +
            Tr(L"程序将按磁盘编号、型号、容量和控制器位置复核，并在清盘前及"
               L"每一步分区前确认它仍然是空盘。\n"
               L"如果还有同型号、同容量的其他空盘，请先移除或只保留这一块。\n\n"
               L"仍要继续创建分区吗？");
        if (MessageBoxW(m_hWnd, msg.c_str(), Tr(L"创建分区"),
                        MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES) {
            LogInfo("partinit: no serial; user declined empty-disk fallback");
            return;
        }
        LogInfo("partinit: no serial; fallback identity confirmed index=" +
                std::to_string(disk.index) + " size=" +
                std::to_string(disk.sizeBytes) + " locator=" +
                W2U(disk.locator.empty() ? std::wstring(L"-") : disk.locator));
    }
    seedrecover::InitDiskRequest req;
    req.disk = disk;
    req.uefiSession = seedrecover::IsUefiBootSession();
    std::wstring low = m_wimPath;
    for (auto& ch : low) ch = (wchar_t)towlower(ch);
    req.win7Family = low.find(L"win7") != std::wstring::npos ||
                     low.find(L"windows 7") != std::wstring::npos;
    seedrecover::DiskScheme first, second;
    seedrecover::RankPartSchemes(req.uefiSession,
                                seedrecover::IsUefiFirmware(), req.win7Family,
                                req.disk.sizeBytes, first, second,
                                req.mbrAllowed, req.gptAllowed);
    req.preferred = first;
    // 2026-10-21 用户 VM 反馈：小容量磁盘按规则推荐（60GB 盘 Win10/11 → 整盘
    // 做系统盘；Win7 → 30GB + 其余数据盘），这里只给默认/建议下限。
    const auto hint = seedrecover::SuggestPartitionSizes(
        req.win7Family, first, req.disk.sizeBytes);
    req.defaultSystemGb = hint.systemGb;
    req.minSystemGb = req.win7Family ? 30 : 60;
    const auto r = seedrecover::ShowInitDiskDialog(m_hWnd, req);
    if (!r.ok) return;
    // 向导已验证该计划，原样交给 worker；不重新构造而丢失“不建数据盘”等选项。
    const seedrecover::PartInitPlan plan = r.plan;
    // Explicit refusal is the default before dispatching the first disk operation.
    const auto diskName=disk.model.empty()?std::wstring(Tr(L"本地磁盘")):disk.model;
    const std::wstring confirm=Tr(L"这会清空整块硬盘上的所有分区和文件。请核对硬盘信息。\n\n")+
        std::wstring(Tr(L"磁盘 "))+std::to_wstring(plan.diskIndex)+Tr(L"  ·  ")+diskName+Tr(L"  ·  ")+
        FormatGb(plan.diskSizeBytes)+L"\n"+(plan.scheme==seedrecover::DiskScheme::Gpt?L"GPT":L"MBR")+
        Tr(L"  ·  ")+Tr(L"系统盘 ")+std::to_wstring(plan.systemGb)+L" GB"+L"\n"+
        (plan.createData?Tr(L"剩余空间将创建数据分区。"):Tr(L"不再单独创建数据分区。"))+
        L"\n\n"+Tr(L"确定要清空这块硬盘并创建分区吗？");
    if (CConfirmDlg::Ask2(m_hWnd,Tr(L"确认清空硬盘"),confirm,
            Tr(L"取消"),Tr(L"清空并创建分区"),false)!=1) return;

    m_busy = true;
    UpdateMainAction();
    SetStatus(Tr(L"正在为新硬盘创建分区..."));
    SetProgress(0);
    // 进度条必须显式打开（2026-10-27 用户规格）：diskpart 建分区+格式化能跑
    // 几十秒，以前只有状态栏一行字、进度条根本不出现，看着像卡死。
    ShowProgress(true);
    SetTimer(m_hWnd, 1, 1000, nullptr);
    if (m_worker.joinable()) m_worker.join();
    m_lastProgressPost = std::chrono::steady_clock::now();
    m_lastStageRaw.clear();
    m_worker = std::thread([this, plan] {
        std::wstring err;
        std::string log;
        // 阶段 → 进度条（partinit-* 由 StageCn 翻中文）。节流与备份/还原同款：
        // 阶段名一变立刻发（否则 100ms 内首个阶段会被吞掉，PIT-098）。
        auto progressFn = [this](int pct, const std::string& stage) {
            auto now = std::chrono::steady_clock::now();
            auto elapsed =
                std::chrono::duration_cast<std::chrono::milliseconds>(
                    now - m_lastProgressPost)
                    .count();
            const bool stageChanged = stage != m_lastStageRaw;
            if (elapsed < kProgressThrottleMs && pct < 100 && !stageChanged)
                return;
            m_lastProgressPost = now;
            m_lastStageRaw = stage;
            auto* pStage = new std::wstring(U2W(stage));
            PostMessage(WM_PROGRESS_UPDATE, (WPARAM)pct, (LPARAM)pStage);
        };
        const int rc = seedrecover::ApplyPartInitPlan(plan, err, log, progressFn);
        m_initErr = err;
        m_initLog = log;
        LogInfo("partinit rc=" + std::to_string(rc) + "\n" + log);
        ::PostMessageW(m_hWnd, WM_PART_INIT_DONE, (WPARAM)rc, 0);
    });
}

void CMainForm::StartRepairBoot(bool confirm) {
    if (m_busy) return;
    if (confirm) {
        const bool selected = m_flow.inTask() && m_selPart >= 0 && static_cast<size_t>(m_selPart) < m_parts.size();
        const auto target = selected ? m_parts[m_selPart] : PartitionInfo{};
        const auto serial = selected && static_cast<size_t>(m_selPart) < m_partSerials.size()
            ? m_partSerials[m_selPart] : std::wstring();
        const auto identity = selected ? BuildStagedTargetIdentity(target, serial) : std::string();
        m_busy = true; m_cancel = false; m_workerDest.clear(); UpdateMainAction();
        SetStatus(Tr(L"正在查找修引导目标，尚未修改引导…"));
        ShowPostProgress(true);
        if (m_worker.joinable()) m_worker.join();
        try {
            m_worker = std::thread([this, selected, target, identity] {
                const auto disks = EnumerateDisks(true);
                m_fixCandidates.clear(); m_fixIdentities.clear(); m_fixMsg.clear();
                m_fixCandidates = FindBootRepairCandidates(disks,
                    selected ? static_cast<int>(target.diskIndex) : -1,
                    selected ? static_cast<int>(target.partNumber) : -1);
                if (selected) {
                    PartitionInfo current; std::string detail;
                    if (!VerifyBootRepairTarget(target, identity, disks, current, detail)) {
                        m_fixCandidates.clear(); m_fixMsg = detail;
                    }
                }
                for (const auto& candidate : m_fixCandidates) {
                    std::wstring diskSerial;
                    for (const auto& d : disks) if (d.index == candidate.diskIndex) diskSerial = d.serial;
                    m_fixIdentities.push_back(selected ? identity : BuildStagedTargetIdentity(candidate, diskSerial));
                }
                PostMessage(WM_FIXBOOT_TARGETS_READY, 0, 0);
            });
        } catch (...) {
            LogError("GUI: unable to create boot-repair discovery worker");
            m_busy = false; ShowPostProgress(false); UpdateMainAction();
            SetStatus(Tr(L"线程创建失败"));
        }
        return;
    }
    if (m_fixIdentity.empty()) {
        MessageBoxW(m_hWnd, Tr(L"未能确认修引导目标的身份，请重新选择系统分区。"),
            Tr(L"修复引导"), MB_OK | MB_ICONWARNING); return;
    }
    LogInfo(std::string("GUI repair-boot start") + (confirm ? "" : " (retry)"));
    m_busy = true;
    m_fixBlocked = false;
    UpdateMainAction();
    SetStatus(Tr(L"正在修复引导..."));
    SetProgress(0);
    ShowPostProgress(true);
    SetTimer(m_hWnd, 1, 1000, nullptr);
    if (m_worker.joinable()) m_worker.join();
    const auto target = m_fixTarget;
    const auto identity = m_fixIdentity;
    try { m_worker = std::thread([this, target, identity] {
        seedrecover::ResetBootBlocked();
        std::string msg;
        const int rc = seedrecover::RepairBoot(target, identity, msg, [this] { return m_cancel.load(); });
        m_fixMsg = msg;
        // 必须在**同一 worker 线程**取（线程局部标志；PIT-184 更正段）
        m_fixBlocked = seedrecover::TakeBootBlocked();
        LogInfo("repair-boot rc=" + std::to_string(rc) +
                " blocked=" + std::to_string(m_fixBlocked ? 1 : 0) + ": " + msg);
        ::PostMessageW(m_hWnd, WM_FIXBOOT_DONE, (WPARAM)rc, 0);
    }); } catch (...) {
        LogError("GUI: unable to create boot-repair worker");
        m_busy = false; KillTimer(m_hWnd, 1); ShowPostProgress(false);
        UpdateMainAction(); SetStatus(Tr(L"线程创建失败"));
    }
}

void CMainForm::OnFixBootTargetsReady() {
    if (m_worker.joinable()) m_worker.join();
    m_busy = false;
    ShowPostProgress(false);
    UpdateMainAction();
    if (m_cancel) return;
    SetIdleStatus();
    if (m_fixCandidates.empty()) {
        MessageBoxW(m_hWnd, (Tr(L"所选分区没有可确认的 Windows 系统，或目标身份已变化；未修改引导。\n") + U2W(m_fixMsg)).c_str(),
            Tr(L"修复引导"), MB_OK | MB_ICONWARNING); return;
    }
    size_t index = 0;
    if (m_fixCandidates.size() > 1) {
        HMENU menu = CreatePopupMenu();
        if (!menu) return;
        for (size_t i=0; i<m_fixCandidates.size(); ++i) {
            const auto& p = m_fixCandidates[i];
            const auto text = p.letter + L":  " + Tr(L"磁盘 ") + std::to_wstring(p.diskIndex) +
                Tr(L" / 分区 ") + std::to_wstring(p.displayNo ? p.displayNo : p.partNumber);
            AppendMenuW(menu, MF_STRING, static_cast<UINT_PTR>(i+1), text.c_str());
        }
        POINT point{}; GetCursorPos(&point);
        const int pick = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_LEFTALIGN,
            point.x, point.y, 0, m_hWnd, nullptr);
        DestroyMenu(menu);
        if (pick <= 0 || static_cast<size_t>(pick) > m_fixCandidates.size()) return;
        index = static_cast<size_t>(pick-1);
    }
    m_fixTarget = m_fixCandidates[index]; m_fixIdentity = m_fixIdentities[index];
    const auto& p = m_fixTarget;
    const auto text = Tr(L"修引导目标：") + p.letter + L":  " + Tr(L"磁盘 ") + std::to_wstring(p.diskIndex) +
        Tr(L" / 分区 ") + std::to_wstring(p.displayNo ? p.displayNo : p.partNumber) + L"\n" +
        Tr(L"只修复该系统的引导，不重新还原系统；修改前将备份实际启动库。");
    if (CConfirmDlg::Ask2(m_hWnd, Tr(L"修复引导"), text, Tr(L"取消"), Tr(L"开始修复"), false) != 1) return;
    StartRepairBoot(false);
}

// ── 异机还原（2026-10-21，0.9）：只用一个勾选框 ────────────────────
// 勾选后：程序目录 `Drivers\` 存在且含 .inf → 自动注入；否则仅启用内置驱动。
bool CMainForm::IsUniversalChecked() {
    COptionUI* p = static_cast<COptionUI*>(
        m_PaintManager.FindControl(_T("Universal")));
    return p && p->IsSelected();
}

// ────────────────── 文件对话框 ──────────────────

void CMainForm::BrowseWimFile() {
    IFileOpenDialog* pDlg = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_FileOpenDialog, nullptr,
                                  CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&pDlg));
    if (FAILED(hr) || !pDlg) { SetStatus(Tr(L"文件对话框创建失败")); return; }
    COMDLG_FILTERSPEC filters[] = {
        {Tr(L"系统镜像（WIM、ESD、ZJE、ISO）"), L"*.wim;*.esd;*.zje;*.iso"},
        {Tr(L"所有文件"), L"*.*"},
    };
    pDlg->SetFileTypes(2, filters);
    pDlg->SetTitle(Tr(L"选择系统镜像文件"));
    if (SUCCEEDED(pDlg->Show(m_hWnd))) {
        IShellItem* pItem = nullptr;
        if (SUCCEEDED(pDlg->GetResult(&pItem))) {
            LPWSTR psz = nullptr;
            pItem->GetDisplayName(SIGDN_FILESYSPATH, &psz);
            if (psz) {
                std::wstring path=psz;
                CoTaskMemFree(psz);
                if (path.size()>4 && !_wcsicmp(path.c_str()+path.size()-4,L".iso")) {
                    ExtractIsoFlow(path);
                } else {
                    m_wimPath=path;
                    SetImagePathEdit(m_wimPath);
                    LoadWimImages(m_wimPath);
                }
            }
            pItem->Release();
        }
    }
    pDlg->Release();
}

void CMainForm::BrowseSaveFile() {
    IFileSaveDialog* pDlg = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_FileSaveDialog, nullptr,
                                  CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&pDlg));
    if (FAILED(hr) || !pDlg) { SetStatus(Tr(L"文件对话框创建失败")); return; }
    // ★ 2026-09-30 用户规格：浏览框的「保存类型」必须与界面上的「类型」下拉**一致**
    //   （同样的三项），且选中后**要生效** —— 以前只有两项、选了既不回写界面下拉、
    //   也改变不了真正决定格式的东西（文件名后缀/界面下拉），属 bug。
    //   现在三项一一对应：选完立即回写界面「类型」下拉，并把文件名后缀对齐到所选类型。
    COMDLG_FILTERSPEC filters[] = {
        {Tr(L"省空间 · ESD（较慢）"), L"*.esd"},
        {Tr(L"均衡 · WIM"), L"*.wim"},
        {Tr(L"速度优先 · WIM（文件较大）"), L"*.wim"},
    };
    pDlg->SetFileTypes(3, filters);
    pDlg->SetTitle(Tr(L"选择备份保存位置"));
    int fmtIdx = BackupFmt();                 // 0=.esd 1=.wim正常 2=.wim高速
    pDlg->SetFileTypeIndex(static_cast<UINT>(fmtIdx + 1));  // COMDLG 1-based
    const wchar_t* ext = fmtIdx == 0 ? L".esd" : L".wim";
    // 默认文件名（用户规格 2026-09-21）：`20260921Win10.19044备份.esd`
    std::wstring tag;
    if (m_selPart>=0 && m_selPart<(int)m_parts.size()) {
        const auto& p=m_parts[m_selPart];
        tag=(!m_pe && p.isSystem && !m_sysDesc.shortTag.empty()) ? m_sysDesc.shortTag : p.letter;
    }
    std::wstring defName=TimestampDate()+L"-"+tag+Tr(L"备份")+ext;
    pDlg->SetFileName(defName.c_str());
    if (SUCCEEDED(pDlg->Show(m_hWnd))) {
        IShellItem* pItem = nullptr;
        if (SUCCEEDED(pDlg->GetResult(&pItem))) {
            LPWSTR psz = nullptr;
            pItem->GetDisplayName(SIGDN_FILESYSPATH, &psz);
            if (psz) {
                std::wstring path = psz;
                CoTaskMemFree(psz);
                // 对话框里选的「保存类型」→ 生效：回写界面「类型」下拉 + 后缀对齐
                UINT fti = 0;
                if (SUCCEEDED(pDlg->GetFileTypeIndex(&fti)) && fti >= 1 && fti <= 3) {
                    int want = static_cast<int>(fti) - 1;   // 0/1/2
                    const wchar_t* wantExt = (want == 0) ? L".esd" : L".wim";
                    size_t slash = path.find_last_of(L"\\/");
                    size_t base = (slash == std::wstring::npos) ? 0 : slash + 1;
                    size_t dot = path.find_last_of(L'.');
                    if (dot != std::wstring::npos && dot > base)
                        path = path.substr(0, dot) + wantExt;  // 换掉旧后缀
                    else
                        path += wantExt;                       // 本来就没后缀
                    CComboUI* pFmt = static_cast<CComboUI*>(
                        m_PaintManager.FindControl(_T("FormatBox")));
                    if (pFmt && pFmt->GetCount() > want) pFmt->SelectItem(want, false, false);
                }
                m_backupPath = wizard::outputPath(path,!m_backupPassword.empty(),BackupFmt());
                SetImagePathEdit(m_backupPath);
                if (wizard::checkSavePath(m_backupPath,BackupSourceRoot(m_parts,m_selPart),
                                           !m_backupPassword.empty())==wizard::SaveProblem::None)
                    SetStatus(Tr(L"备份保存至：") + m_backupPath);
                else SetIdleStatus();
            }
            pItem->Release();
        }
    }
    pDlg->Release();
    UpdateMainAction();
}

// 「搜索」（还原模式第一步）：按 imgsearch.h 的三规则扫附近 .esd/.wim，
// 结果按修改时间新→旧，把最新一个填进输入框并立即解析子镜像。
void CMainForm::OnSearchImages() {
    if (m_busy) return;
    // 搜索可能扫上万级目录（慢速 U 盘/多数据盘），必须后台执行并显示脉冲进度；
    // 结果回主线程后再填输入框/解析镜像。
    auto hits = std::make_shared<std::vector<std::wstring>>();
    RunTask(
        Tr(L"正在搜索镜像…"), /*indeterminate=*/true,
        [this, hits](const TaskProgressFn& progress) -> int {
            auto cb = [&](int dirs, const std::wstring&) -> bool {
                if (dirs % 100 != 0) return true;  // 避免刷爆 UI 消息队列
                std::wstring text = Tr(L"正在搜索镜像…已检查 ") +
                                    std::to_wstring(dirs) + Tr(L" 个目录");
                return progress(-1, text);
            };
            *hits = imgsearch::Search(cb);
            return m_cancel.load() ? 2 : 0;
        },
        [this, hits](int rc) {
            if (rc == 2) {
                SetStatus(Tr(L"已取消搜索镜像"));
                return;
            }
            m_searchHits = std::move(*hits);
            if (m_searchHits.empty()) {
                SetStatus(Tr(L"附近未找到 .esd/.wim 镜像文件"));
                return;
            }
            const std::wstring best = m_searchHits[0];
            m_wimPath = best;
            SetImagePathEdit(best);  // 同步原生 EDIT → EN_CHANGE 闭环
            const std::wstring foundMsg =
                Tr(L"找到 ") + std::to_wstring(m_searchHits.size()) +
                Tr(L" 个镜像文件，已填入最新：");
            SetStatus(foundMsg + best);  // 解析失败时会被 LoadWimImages 的错误覆盖
            LoadWimImages(best);
        });
}

// 点输入框 → 在其下方弹「搜索结果」下拉（TrackPopupMenu，选中回填 + 解析）。
// 由 EN_SETFOCUS 进入（HandleMessage），m_pickGuard 防菜单关闭后 SetFocus 重入。
void CMainForm::ShowImagePickMenu() {
    CControlUI* pCtl = m_PaintManager.FindControl(_T("ImagePath"));
    if (!pCtl) return;
    HWND hEdit = static_cast<CSkinEditUI*>(pCtl)->GetNativeEditHWND();
    if (!hEdit) return;
    HMENU hMenu = ::CreatePopupMenu();
    if (!hMenu) return;
    for (size_t i = 0; i < m_searchHits.size(); ++i) {
        // 列表显示文件名（过长截断）；菜单项 ID = 下标 + 1（0 视为无效）
        std::wstring name = m_searchHits[i];
        size_t bs = name.find_last_of(L'\\');
        if (bs != std::wstring::npos) name = name.substr(bs + 1);
        if (name.size() > 48) name = name.substr(0, 45) + L"...";  // ASCII 截断符，不做词条
        UINT flags = MF_STRING;
        if (_wcsicmp(m_searchHits[i].c_str(), m_wimPath.c_str()) == 0)
            flags |= MF_CHECKED;  // 当前输入框里的那一个打勾
        ::AppendMenuW(hMenu, flags, (UINT)(i + 1), name.c_str());
    }
    RECT rc{};
    ::GetWindowRect(hEdit, &rc);
    m_pickGuard = true;
    int cmd = ::TrackPopupMenu(hMenu, TPM_RETURNCMD | TPM_LEFTALIGN,
                               rc.left, rc.bottom + 1, 0, m_hWnd, nullptr);
    ::DestroyMenu(hMenu);
    if (cmd > 0 && cmd <= (int)m_searchHits.size()) {
        const std::wstring pick = m_searchHits[(size_t)cmd - 1];
        m_wimPath = pick;
        pCtl->SetText(pick.c_str());
        SetStatus(std::wstring(Tr(L"已选择镜像：")) + pick);
        LoadWimImages(pick);
    }
    if (::IsWindow(hEdit)) ::SetFocus(hEdit);  // 焦点还给输入框（guard 拦下再弹）
    m_pickGuard = false;
}

// WM_DROPFILES：把拖进来的 .esd/.wim 填到第一步输入框并立即解析子镜像。
void CMainForm::HandleDroppedFiles(WPARAM wParam) {
    HDROP hDrop = reinterpret_cast<HDROP>(wParam);
    if (m_busy || m_cancelling || !m_flow.acceptDrop()) {
        ::DragFinish(hDrop);
        return;
    }
    UINT n = ::DragQueryFileW(hDrop, 0xFFFFFFFF, nullptr, 0);
    if (n == 0) { ::DragFinish(hDrop); return; }
    std::wstring dropped;
    {
        UINT len = ::DragQueryFileW(hDrop, 0, nullptr, 0);  // 长度不含结尾 0
        if (len > 0) {
            std::vector<wchar_t> buf((size_t)len + 1, 0);
            ::DragQueryFileW(hDrop, 0, buf.data(), len + 1);
            dropped = buf.data();
        }
    }
    ::DragFinish(hDrop);
    if (dropped.empty()) return;
    // 只认镜像后缀：拖错文件时给明确提示，不静默失败
    std::wstring ext =
        dropped.size() >= 4 ? dropped.substr(dropped.size() - 4) : L"";
    for (auto& c : ext) c = (wchar_t)towlower(c);
    if (ext!=L".esd" && ext!=L".wim" && ext!=L".zje" && ext!=L".iso") {
        SetStatus(Tr(L"请拖入 WIM、ESD、ZJE 或 ISO 文件。"));
        return;
    }
    if (m_flow.page==wizard::Page::Home)
        OpenTask(ext==L".iso"?wizard::Task::Install:wizard::Task::Restore);
    if (ext==L".iso") { ExtractIsoFlow(dropped); return; }
    m_wimPath=dropped;
    SetImagePathEdit(m_wimPath);
    LoadWimImages(m_wimPath);
}

void CMainForm::EnsureWimListWorker() {
    if (m_wimListWorker.joinable()) return;
    try {
        m_wimListWorker = std::thread([this] { WimListWorkerMain(); });
    } catch (...) {
        m_wimListLoading = false;
        LogError("GUI: unable to create image-list worker");
    }
}

void CMainForm::WimListWorkerMain() {
    for (;;) {
        std::wstring path;
        unsigned gen = 0;
        {
            std::unique_lock<std::mutex> lk(m_wimListMu);
            m_wimListCv.wait(lk, [this] {
                return m_wimListStop || !m_wimListPendingPath.empty();
            });
            if (m_wimListStop) return;
            path = m_wimListPendingPath;
            gen = m_wimListPendingGen;
            m_wimListPendingPath.clear();
        }
        std::vector<seedrecover::ImageDesc> images;
        int rc = -1;
        try {
            rc = seedrecover::ImageList(path, images);
        } catch (...) {
            rc = -1;
        }
        auto* result = new (std::nothrow) seedrecover::WimListResult;
        if (!result) continue;
        result->generation = gen;
        result->path = path;
        result->rc = rc;
        result->images = std::move(images);
        if (!::PostMessageW(m_hWnd, WM_WIM_LIST_DONE, (WPARAM)gen,
                            reinterpret_cast<LPARAM>(result)))
            delete result;
    }
}

void CMainForm::ApplyWimListResult(seedrecover::WimListResult* raw,
                                   unsigned gen) {
    std::unique_ptr<seedrecover::WimListResult> result(raw);
    if (!result) return;
    if (gen != m_wimListGen.load() || result->path != m_wimPath)
        return;  // 已被新的路径/请求取代
    m_wimListLoading = false;

    CComboUI* pCombo = static_cast<CComboUI*>(
        m_PaintManager.FindControl(_T("ImageIndexBox")));
    CControlUI* pNote = m_PaintManager.FindControl(_T("NoteText"));
    auto showPlaceholder = [&](bool placeholder) {
        if (pCombo) pCombo->SetVisible(!placeholder);
        if (pNote) pNote->SetVisible(placeholder);
    };
    if (!pCombo) {
        UpdateMainAction();
        return;
    }

    const bool encrypted = seedrecover::ImageIsEncrypted(result->path);
    if (result->rc != 0 || result->images.empty()) {
        m_imageOk = false;
        m_wimRestoreIndex = -1;
        if (encrypted)
            seedrecover::SetImagePassword(
                result->path,
                ImagePasswordToCache(seedrecover::GetImagePassword(result->path),
                                     result->rc, result->images.size()));
        if (pNote) pNote->SetText(Tr(L"（加载镜像后显示）"));
        showPlaceholder(true);
        UpdateMainAction();
        if (encrypted)
            SetStatus(Tr(L"密码错误或加密镜像损坏，请重新选择镜像后再输入密码"));
        else
            SetStatus(std::wstring(Tr(L"镜像不可用（可能上次备份未完成，请重新备份）")) +
                      L": " + WimEngine::ErrorString(result->rc));
        return;
    }

    pCombo->RemoveAll();
    m_imgIdx.clear();
    m_imgDesc.clear();
    for (const auto& img : result->images) {
        CTextItemUI* item = new CTextItemUI;
        item->SetFixedHeight(main_skin::Y(39));
        wchar_t sizeText[32];
        swprintf(sizeText, 32, L"%.1f", img.sizeBytes / 1073741824.0);
        const std::wstring row = std::to_wstring(img.index) + L" - " +
                                 img.name + Tr(L"（") + sizeText +
                                 Tr(L" GB）");
        item->SetText(row.c_str());
        pCombo->Add(item);
        m_imgIdx.push_back(img.index);
    }
    m_imgDesc = result->images;
    if (pCombo->GetCount() > 0) {
        showPlaceholder(false);
        pCombo->SelectItem(0,false,false);
    } else {
        showPlaceholder(true);
    }
    m_selImageIndex = m_imgIdx.empty() ? 1 : m_imgIdx[0];
    if (m_wimRestoreIndex > 0) {
        for (size_t i = 0; i < m_imgIdx.size(); ++i) {
            if (m_imgIdx[i] == m_wimRestoreIndex) {
                pCombo->SelectItem((int)i,false,false);
                m_selImageIndex = m_wimRestoreIndex;
                break;
            }
        }
    }
    m_wimRestoreIndex = -1;
    m_imageOk = true;
    m_lastLoadedWim = result->path;
    LogInfo("GUI image loaded: " + W2U(result->path) + " (" +
            std::to_string(result->images.size()) + " subimage(s), first idx=" +
            std::to_string(m_selImageIndex) + ")");
    LogInfo(std::string("GUI image media: ") +
            MediaKindTag(ClassifyMedia(result->path)) +
            (PathOnSystemDrive(result->path) ? " onSystemDrive=yes"
                                             : " onSystemDrive=no") +
            (ImageNeedsLocalCopy(result->path) ? " needsLocalCopy=yes"
                                               : " needsLocalCopy=no"));
    UpdateMainAction();
    SetIdleStatus();
}

const seedrecover::ImageDesc* CMainForm::SelectedImageDesc() const {
    for (std::size_t i = 0; i < m_imgIdx.size() && i < m_imgDesc.size(); ++i)
        if (m_imgIdx[i] == m_selImageIndex) return &m_imgDesc[i];
    return nullptr;
}

bool CMainForm::SelectedImageIsWin7X86() const {
    const seedrecover::ImageDesc* desc = SelectedImageDesc();
    return desc && desc->arch >= 0 && desc->osMajor > 0 &&
           seedrecover::IsWin7X86Image(desc->osMajor, desc->osMinor,
                                       seedrecover::WimArchIs64(desc->arch));
}

void CMainForm::LoadWimImages(const std::wstring& path, int restoreIndex) {
    ClearReview();
    m_imageOk = false;
    m_wimListLoading = true;
    m_wimRestoreIndex = restoreIndex;
    const unsigned gen = ++m_wimListGen;
    CComboUI* pCombo = static_cast<CComboUI*>(
        m_PaintManager.FindControl(_T("ImageIndexBox")));
    CControlUI* pNote = m_PaintManager.FindControl(_T("NoteText"));
    if (pCombo) {
        pCombo->RemoveAll();
        pCombo->SetVisible(false);
    }
    m_imgIdx.clear();
    m_imgDesc.clear();
    m_selImageIndex = 1;
    if (pNote) {
        pNote->SetVisible(true);
        pNote->SetText(Tr(L"正在读取镜像…"));
    }
    if (path.empty()) {
        m_wimListLoading = false;
        {
            std::lock_guard<std::mutex> lk(m_wimListMu);
            m_wimListDebouncePath.clear();
        }
        ::KillTimer(m_hWnd, 4);
        UpdateMainAction();
        return;
    }

    // 加密镜像：口令框必须在 UI 线程；确认后再把只读解析放到 worker。
    UpdateMainAction();
    SetStatus(Tr(L"正在读取镜像…"));
    const bool encrypted = seedrecover::ImageIsEncrypted(path);
    if (encrypted && seedrecover::GetImagePassword(path).empty()) {
        std::wstring pwd;
        if (!CPasswordDlg::Ask(m_hWnd, Tr(L"加密镜像"),
                               Tr(L"请输入密码以打开这份备份。"), pwd)) {
            m_wimListLoading = false;
            UpdateMainAction();
            SetStatus(Tr(L"已取消输入密码"));
            return;
        }
        seedrecover::SetImagePassword(path, pwd);
    }

    // 250ms 防抖：手动输入/粘贴路径时只在停顿后解析一次，避免每个字符
    // 都打开文件；真正的读取仍在独立 worker，不占 UI。
    if (gen != m_wimListGen.load() || path != m_wimPath || m_backupMode) return;
    {
        std::lock_guard<std::mutex> lk(m_wimListMu);
        m_wimListDebouncePath = path;
        m_wimListDebounceGen = gen;
    }
    if (!::SetTimer(m_hWnd, 4, 250, nullptr)) DispatchWimListRequest();
    UpdateMainAction();
}

void CMainForm::DispatchWimListRequest() {
    ::KillTimer(m_hWnd, 4);
    std::wstring path;
    unsigned gen = 0;
    {
        std::lock_guard<std::mutex> lk(m_wimListMu);
        if (m_wimListDebouncePath.empty()) return;
        path = m_wimListDebouncePath;
        gen = m_wimListDebounceGen;
        m_wimListDebouncePath.clear();
    }
    if (gen != m_wimListGen.load()) return;
    {
        std::lock_guard<std::mutex> lk(m_wimListMu);
        m_wimListPendingPath = path;
        m_wimListPendingGen = gen;
    }
    EnsureWimListWorker();
    if (m_wimListWorker.joinable()) m_wimListCv.notify_one();
    else {
        m_wimListLoading=false;
        UpdateMainAction();
        SetStatus(Tr(L"线程创建失败"));
    }
}

// ────────────────── 备份格式 combo 辅助 ──────────────────

int CMainForm::BackupFmt() const {
    CComboUI* pFmt =
        static_cast<CComboUI*>(m_PaintManager.FindControl(_T("FormatBox")));
    int fmt = pFmt ? pFmt->GetCurSel() : 1;
    return (fmt < 0 || fmt > 2) ? 1 : fmt;
}

// 按第一步的文件后缀定「格式」（用户 2026-09-28 规格）：路径里输了 `.wim` 就自动
// 选中 WIM（已有正常/高速选择则保留）、`.esd` 选 ESD，不必再手点一次下拉。
// 只在**路径变化**时同步 —— 手动换格式不会改路径，所以不会被反复顶回去。
void CMainForm::SyncFormatFromPath() {
    if (!m_backupMode) return;
    CComboUI* pFmt =
        static_cast<CComboUI*>(m_PaintManager.FindControl(_T("FormatBox")));
    if (!pFmt) return;
    const int want = BackupFormatForPath(m_backupPath, pFmt->GetCurSel());
    if (pFmt->GetCount() > want && pFmt->GetCurSel() != want)
        wizard::select(m_PaintManager,L"FormatBox",want);  // 程序选择：不触发 SELECTCHANGED（免回环）
}

// ★ 2026-09-30 用户规格：换「类型」→ **同步改文件名后缀**（只改后缀，文件名其余不动）。
// 例：`D:\x\20260921Win10备份.esd` 选「wim(中)」→ `...备份.wim`。
// 与 SyncFormatFromPath 互为反向：那个是「后缀→下拉」，这个是「下拉→后缀」。
void CMainForm::SyncPathExtFromFormat() {
    if (!m_backupMode || m_backupPath.empty()) return;
    const wchar_t* wantExt = !m_backupPassword.empty() ? L".zje" : (BackupFmt() == 0) ? L".esd" : L".wim";
    std::wstring p = m_backupPath;
    size_t slash = p.find_last_of(L"\\/");
    size_t base = (slash == std::wstring::npos) ? 0 : slash + 1;
    size_t dot = p.find_last_of(L'.');
    std::wstring np = (dot != std::wstring::npos && dot > base)
                          ? p.substr(0, dot) + wantExt   // 换掉旧后缀
                          : p + wantExt;                 // 本来就没后缀
    if (np == m_backupPath) return;
    m_backupPath = np;
    SetImagePathEdit(m_backupPath);
}

// 「限制CPU」下拉 → 上限百分比。条目顺序（用户 2026-10-27 规格）：
//   不限速 / CPU 75% / CPU 50% / CPU 25%（从宽到严，见 skin/main.xml）。
// 备份中改了立即生效：改的是 Job 对象的速率，不打断正在跑的 wimlib。
void CMainForm::ApplyCpuCapFromUi() {
    // 下标 → 上限（**不是** sel*25：第 1 项是 75%，顺序已按用户要求重排）
    static const int kCapByIndex[] = {0, 75, 50, 25};
    CComboUI* p =
        static_cast<CComboUI*>(m_PaintManager.FindControl(_T("CpuCapBox")));
    if (!p) return;
    int sel = p->GetCurSel();
    if (sel < 0 || sel >= (int)(sizeof(kCapByIndex) / sizeof(kCapByIndex[0])))
        sel = 0;
    m_cpuCap = kCapByIndex[sel];
    std::wstring msg = Tr(L"CPU 不限制");
    if (m_cpuCap != 0) {
        // L1：固定文本 + 数值拼接（不再把译文当格式串）。
        msg = Tr(L"CPU 限制：") + std::to_wstring(m_cpuCap) + L"%";
    }
    if (m_busy) {
        std::string why;
        if (!SetCpuCap(m_cpuCap, &why)) {
            LogWarn("cpu cap change failed: " + why);
            SetStatus(U2W(why));
            return;
        }
    }
    SetStatus(msg);
}
