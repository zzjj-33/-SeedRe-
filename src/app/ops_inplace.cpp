// 九转还原：ops_inplace（阶段 2 从 src/app/ops.cpp 机械拆分而来，逻辑未改）。
// 拆分动机：0.9.96 的 ops.cpp 约 4700 行，备份/暂存/就地/引导/卷操作全部
// 混在一个翻译单元里，无法按职责 review 或单测。本文件只搬代码，不改行为。
// 备份/还原共享操作层实现。语义对齐 CLI（Phase 2-4 已验证）与旧 C# 编排器。
#include "../common/i18n.h"
#include "../common/xpress.h"  // PIT-213：单文件载荷压缩
#include "ops.h"
#include "shortcut.h"
#include "swapleft.h"
#include "staged_identity.h"
#include "universal.h"

#include <windows.h>

#include <cstdio>
#include <cstdlib>
#include <cwctype>
#include <vector>

#include "../boot/bcd.h"
#include "../boot/bootfix.h"
#include "../boot/bootpath.h"
#include "../boot/bootself.h"
#include "../boot/cleanup_marker.h"
#include "../boot/grub.h"
#include "../boot/task.h"
#include "../boot/uefi.h"
#include "../common/ea.h"
#include "../common/crypt.h"
#include "../common/logger.h"
#include "../common/pathutil.h"
#include "../common/cpucap.h"
#include "../common/process.h"
#include "../common/progress.h"
#include "../common/refscan.h"
#include "../common/relocate.h"
#include "../common/selfarch.h"
#include "../common/singleton.h"
#include "../common/vss.h"
#include "../common/version.h"
#include "../disk/disk.h"
#include "../disk/mbrcode.h"
#include "../wim/exclude.h"
#include "safety.h"
#include "selfdiag.h"
#include "imgsrc.h"

#include "ops_internal.h"

namespace seedrecover {


// ── PIT-211：离线改计算机名（目标盘的 SYSTEM 库，不需要目标系统在运行）──
// 与在线 Rename-Computer 等价：ComputerName + ActiveComputerName +
// Tcpip\Parameters(Hostname / NV Hostname)；每个 ControlSet 都写。
bool SetComputerNameOffline(const std::wstring& winDir, const std::wstring& name,
                            std::string& log) {
    if (name.empty()) return true;
    const std::wstring hive = winDir + L"\\System32\\config\\SYSTEM";
    if (GetFileAttributesW(hive.c_str()) == INVALID_FILE_ATTRIBUTES) {
        log += "rename: SYSTEM hive missing (" + W2U(hive) + ")\n";
        return false;
    }
    auto enablePriv = [](const wchar_t* pn) {
        HANDLE tok = nullptr;
        if (!OpenProcessToken(GetCurrentProcess(),
                              TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &tok))
            return;
        TOKEN_PRIVILEGES tp = {};
        tp.PrivilegeCount = 1;
        if (LookupPrivilegeValueW(nullptr, pn, &tp.Privileges[0].Luid)) {
            tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
            AdjustTokenPrivileges(tok, FALSE, &tp, sizeof(tp), nullptr, nullptr);
        }
        CloseHandle(tok);
    };
    enablePriv(L"SeBackupPrivilege");
    enablePriv(L"SeRestorePrivilege");
    const wchar_t* kTmp = L"ZJ_SYSNAME";
    RegUnLoadKeyW(HKEY_LOCAL_MACHINE, kTmp);  // 清上次异常退出的残留
    const LONG lr = RegLoadKeyW(HKEY_LOCAL_MACHINE, kTmp, hive.c_str());
    if (lr != ERROR_SUCCESS) {
        log += "rename: RegLoadKey failed rc=" + std::to_string(lr) + "\n";
        return false;
    }
    auto setSz = [&](const std::wstring& sub, const wchar_t* value,
                     const std::wstring& data) -> bool {
        HKEY k = nullptr;
        if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, sub.c_str(), 0, nullptr, 0,
                            KEY_SET_VALUE, nullptr, &k, nullptr) !=
            ERROR_SUCCESS) {
            log += "rename: open " + W2U(sub) + " failed\n";
            return false;
        }
        const LONG wr =
            RegSetValueExW(k, value, 0, REG_SZ, (const BYTE*)data.c_str(),
                           (DWORD)((data.size() + 1) * sizeof(wchar_t)));
        RegCloseKey(k);
        if (wr != ERROR_SUCCESS) {
            log += "rename: set " + W2U(value) + " failed rc=" +
                   std::to_string(wr) + "\n";
            return false;
        }
        return true;
    };
    bool wrote = false;
    bool allOk = true;
    HKEY root = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, kTmp, 0, KEY_READ, &root) ==
        ERROR_SUCCESS) {
        wchar_t sub[256];
        for (DWORD i = 0;; ++i) {
            DWORD len = 256;
            if (RegEnumKeyExW(root, i, sub, &len, nullptr, nullptr, nullptr,
                              nullptr) != ERROR_SUCCESS)
                break;
            const std::wstring cs(sub);
            if (_wcsnicmp(cs.c_str(), L"ControlSet", 10) != 0) continue;
            const std::wstring base = std::wstring(kTmp) + L"\\" + cs;
            bool ok = true;
            if (!setSz(base + L"\\Control\\ComputerName\\ComputerName",
                       L"ComputerName", name))
                ok = false;
            if (!setSz(base + L"\\Control\\ComputerName\\ActiveComputerName",
                       L"ComputerName", name))
                ok = false;
            if (!setSz(base + L"\\Services\\Tcpip\\Parameters", L"Hostname",
                       name))
                ok = false;
            if (!setSz(base + L"\\Services\\Tcpip\\Parameters", L"NV Hostname",
                       name))
                ok = false;
            if (ok)
                wrote = true;
            else
                allOk = false;
        }
        RegCloseKey(root);
    }
    RegUnLoadKeyW(HKEY_LOCAL_MACHINE, kTmp);
    if (!wrote)
        log += "rename: no ControlSet found in SYSTEM hive\n";
    else
        log += "rename: " + W2U(name) + " stored offline\n";
    return wrote && allOk;
}


// 就地还原：快速格式化 → wimlib 目录模式应用（PIT-008）→ 镜像带 ESP 子镜像
// 就恢复 ESP → 系统镜像才 bcdboot 修引导。**全程不重启**。
int RunDirectRestore(const RestoreRequest& req, const PartitionInfo& target,
                     const std::wstring& imagePath, int espIndex, int eaIndex,
                     std::string& err, ProgressFn progress) {
    // Recheck the actual source/target volumes immediately before preparing the
    // destination.  No caller may bypass the shared preservation intent.
    err = CheckRestoreTarget(target, imagePath);
    if (!err.empty()) {
        LogError(err);
        return 4;
    }
    const InPlacePreservePolicy policy = ResolveInPlacePreservePolicy(
        req.keepOld, req.preserveOld, req.formatTarget);
    bool bootIncomplete = false;
    WimEngine wim;
    if (!wim.ok()) {
        err = Tr("wimlib 初始化失败");
        ProgressDone("restore", "failed");
        return 1;
    }
    std::wstring letter(1, target.letter[0]);
    LogInfo("in-place restore -> " + W2U(letter) + ": (" + W2U(imagePath) +
            ", index=" + std::to_string(req.index) + ")");
    // 1) 目标分区准备（PIT-214）：
    //    默认快速格式化（不传 /V：保留原卷标）；
    //    用户在确认框里**取消勾选**时 → 保留文件系统、只清空内容。
    bool oldPreserved = false;
    if (policy.preserveOld) {
        // 用户第 5 条：搬旧树（破坏性动作）之前再核一次目标身份。
        std::string idErr;
        if (!RecheckTargetBeforeWrite(target, L"", L"preserve old system",
                                      idErr)) {
            err = Tr("目标分区在确认后发生了变化，已在搬移旧系统前中止：") +
                  idErr;
            LogError(err);
            ProgressDone("restore", "failed");
            return 4;
        }
        // PIT-216：旧系统整体挪到 ~old，再把新系统解压到根 —— 失败可「返回旧系统」。
        std::string plog;
        ProgressUpdate("restore", 1, "preserve-old");
        const int moved = PreserveOldSystem(letter + L":\\", plog);
        LogInfo(plog);
        if (moved < 0) {
            err = Tr("就地还原：保留旧系统失败（") + plog + Tr("）");
            LogError(err);
            ProgressDone("restore", "failed");
            return 1;
        }
        oldPreserved = true;
    } else {
        // 阶段 2 收敛：格式化与「只清空内容」走同一个入口 PrepareTargetVolume，
        // 与 A 引擎的 formatSwap 共用实现（PIT-211 / PIT-214）。行为保持不变：
        // 日志文案、错误文案、残余项告警均按原样保留；前置校验在阶段 3 加入。
        std::string plog;
        std::string raw;
        const int prep = PrepareTargetVolumeChecked(
            target, L"", letter + L":\\", policy.formatTarget, plog, &raw);
        if (prep == -3) {
            err = Tr("目标分区在确认后发生了变化，已在格式化/清空前中止：") + plog;
            LogError(err);
            ProgressDone("restore", "failed");
            return 4;
        }
        if (policy.formatTarget) {
            LogInfo(plog);
            if (prep != 0) {
                // L7（1.0）：此处 oldPreserved 恒为 false（只有 preserveOld 分支会
                // 置 true，而那是上面的 if 分支），原回滚代码是死代码，删除。
                err = Tr("就地还原：格式化目标分区失败（") + raw + Tr("）");
                LogError(err);
                ProgressDone("restore", "failed");
                return 1;
            }
        } else {
            LogInfo("no-format restore: " + plog);
            if (prep < 0) {
                err = Tr("就地还原：无法清空目标分区（") + plog + Tr("）");
                LogError(err);
                ProgressDone("restore", "failed");
                return 1;
            }
            if (prep > 0)
                LogWarn("no-format restore: " + std::to_string(prep) +
                        " item(s) could not be removed (usually SVI/$RECYCLE.BIN)");
        }
    }
    // 2) 应用镜像（目录模式）
    int arc = wim.Apply(imagePath, req.index, letter + L":\\",
                        [progress](int pct, const std::string& st) {
                            ProgressUpdate("restore", pct, st);
                            // 转投给上层（GUI 用来刷新进度条/百分比）；返回 true = 中止。
                            if (progress)
                                return progress(pct, st);
                            return false;
                        });
    if (arc != 0) {
        if (oldPreserved) {
            std::string rlog;
            RollbackPreservedOld(letter + L":\\", rlog);
            LogWarn("preserve-old rollback: " + rlog);
        }
        err = Tr("就地还原：应用镜像失败 rc=") + std::to_string(arc) + " (" +
              W2U(WimEngine::ErrorString(arc)) + ")";
        LogError(err);
        ProgressDone("restore", "failed");
        return 1;
    }
    // 异机还原（2026-10-21）：Windows 侧 apply 完、修引导之前注入启动驱动。
    if (req.universal) {
        std::string ulog;
        std::wstring uerr;
        auto uProgress = [&](int pct, const std::string& st) {
            ProgressUpdate("restore", pct, st);
            return progress ? progress(pct, st) : false;
        };
        if (!PrepareUniversal(letter + L":", req.driverDir, ulog, uerr,
                              uProgress)) {
            err = Tr("就地还原已完成，但异机还原准备失败：") + W2U(uerr);
            LogError(err);
            LogError("universal log:\n" + ulog);
            ProgressDone("restore", RestoreFailureStatus(RESTORE_PREPARATION_UNFINISHED));
            return RESTORE_PREPARATION_UNFINISHED;
        }
        LogInfo("universal: in-place prepared\n" + ulog);
    }
    // 2.5) ESP 子镜像恢复（方案 C · 就地还原侧；2026-09-30 用户规格：
    //      "还原时根据其备份的ESP分区自动还原ESP"）。与救援层同款语义：
    //      镜像里带 ESP 子镜像（备份时勾了 --esp，任务 esp_index>0）且本机
    //      找得到 ESP → 目录模式 apply（只加不删；BCD 捕获时已排除）。
    //      · 放在 bcdboot **之前** —— 让 bcdboot 最后写，引导文件/BCD 权威；
    //      · **非致命**：失败/找不到 ESP 只记日志，主系统已还原不动摇
    //        （对齐救援层 `say ERROR` 不中断主流程的先例）；
    //      · 传空进度回调：ESP 很小、瞬间完成，不回卷 GUI 进度条。
    if (espIndex > 0) {
        std::wstring espRoot;
        bool guidMatched = false;
        std::string blog;
        if (AcquireEspRoot(espRoot, guidMatched, blog, (int)target.diskIndex)) {
            int erc = wim.Apply(imagePath, espIndex, espRoot, ProgressFn{});
            LogInfo("esp subimage apply (in-place) idx=" +
                    std::to_string(espIndex) + " -> " + W2U(espRoot) +
                    " rc=" + std::to_string(erc));
            if (erc != 0)
                LogWarn("ESP subimage restore failed rc=" +
                        std::to_string(erc) +
                        " (main system restored; ESP not updated)");
            UnmountEsp(espRoot, blog);
        } else {
            LogWarn("task has esp subimage (idx " + std::to_string(espIndex) +
                    ") but no ESP partition found (skip); " + blog);
        }
    }
    // 2.6) ZJEA 修复子镜像（PIT-122 / PIT-136；1019 案 F4 补上**就地还原侧**）：
    //      Windows 侧 apply 原生保 EA（PIT-120），但"被排除的非微软重解析点
    //      文件"（PIT-135）与整体 EA 修复数据都在 ZJEA 子镜像里 —— 就地还原
    //      原先完全没走这条链。语义与救援层一致：解出 eapack/reppack 当场
    //      写回（本进程在正常 Windows / PE，Windows API 直接可用，无需补写器
    //      与 GPO 钩子）；失败**非致命**（主系统已还原不动摇，只记日志）。
    //      顺序：先 reppack（重建被排除的文件）再 eapack（其 EA 才找得到文件）。
    if (eaIndex > 0) {
        std::wstring tmp;
        {
            wchar_t buf[MAX_PATH + 1] = {};
            DWORD n = GetTempPathW(MAX_PATH, buf);
            tmp.assign(buf, n);
        }
        while (!tmp.empty() && (tmp.back() == L'\\' || tmp.back() == L'/'))
            tmp.pop_back();
        wchar_t suffix[80] = {};
        swprintf(suffix, 80, L"\\SeedRecoverEA-%lu-%llu",
                 (unsigned long)GetCurrentProcessId(),
                 (unsigned long long)GetTickCount64());
        tmp += suffix;
        if (CreateDirectoryW(tmp.c_str(), nullptr)) {
            // \* = 子镜像根全部条目（eapack.dat / reppack.dat / 补写器 / 策略
            // 片段；后两者就地路径用不到，解出来无妨）。
            int xrc = wim.ExtractPaths(imagePath, eaIndex, {L"\\*"}, tmp);
            if (xrc != 0) {
                LogWarn("EA fix pack (ZJEA) extract failed rc=" +
                        std::to_string(xrc) + " (in-place restore continues)");
            } else {
                std::wstring root = letter + L":";
                auto log = [](const std::string& s) {
                    LogInfo("ea-apply: " + s);
                };
                std::wstring repPack = tmp + L"\\reppack.dat";
                if (GetFileAttributesW(repPack.c_str()) != INVALID_FILE_ATTRIBUTES) {
                    unsigned long long rok = 0, rbad = 0;
                    int rrc = ea::ApplyRepack(repPack, root, &rok, &rbad, log);
                    LogInfo("reppack (in-place): rc=" + std::to_string(rrc) +
                            " ok=" + std::to_string(rok) +
                            " failed=" + std::to_string(rbad));
                }
                std::wstring eaPack = tmp + L"\\eapack.dat";
                if (GetFileAttributesW(eaPack.c_str()) != INVALID_FILE_ATTRIBUTES) {
                    ea::ApplyStats st;
                    int prc = ea::ApplyPack(eaPack, root, st, log);
                    LogInfo("eapack (in-place): rc=" + std::to_string(prc) +
                            " ok=" + std::to_string(st.ok) +
                            " missing=" + std::to_string(st.missing) +
                            " failed=" + std::to_string(st.failed));
                }
            }
            DeleteTreeRec(tmp);
        } else {
            LogWarn("EA fix temp dir create failed; skipped (in-place restore "
                    "continues)");
        }
    }
    // 3) 只有系统镜像才修引导（看目标里有没有 winload.exe）
    if (req.repairBoot) {
        std::wstring winDir = letter + L":\\Windows";
        if (GetFileAttributesW((winDir + L"\\System32\\winload.exe").c_str()) !=
            INVALID_FILE_ATTRIBUTES) {
            std::string out;
            if (UseUefiBootFor(target)) {
                // 找 ESP（含回退）+ 先预检目标模板（docs/15 · P2/P4）
                std::wstring espRoot;
                bool guidMatched = false;
                std::string blog;
                std::string detail;
                if (!AcquireEspRoot(espRoot, guidMatched, blog,
                                     (int)target.diskIndex)) {
                    LogError("ESP acquire log (in-place):\n" + blog);
                    err = Tr("就地还原已完成，但找不到可用的 ESP 引导分区，无法修复引导：\n") +
                          W2U(DescribePartitions());
                    LogError(err);
                    ProgressDone("restore", RestoreFailureStatus(RESTORE_BOOT_UNFIXED));
                    return RESTORE_BOOT_UNFIXED;
                }
                if (!guidMatched)
                    LogWarn("ESP partition type is not EFI System; used fallback");
                // PIT-216：先清掉以前失败/取消留下的**临时启动项**。它们指向的
                // 内核可能已经删了，却还顶在 BootOrder[0] —— 固件每次先启它，
                // 就永远进不了 Windows（这台客户机就是这么卡的）。
                {
                    std::string clog;
                    CleanupStaleUefiEntries(clog);
                    if (!clog.empty())
                        LogInfo("stale uefi entry cleanup: " + clog);
                }
                // 0.6.35（用户 2026-10-05 规格）：**ESP BCD 已经有效就跳过 bcdboot**
                // —— bcdboot 会把 BCD 重建成只剩 Windows 条目，第三方启动项（易数
                // 一键还原等）被抹掉（客户实测投诉）。同机还原时原 BCD 本就指向同
                // 一块 C:；只有缺失/损坏时才重建（重建前导出备份）。
                // 2026-10-27（用户反馈 2）：bcdboot **缺失或失败**时用随包资产自足
                // （极简 PE 里根本没有 bcdboot；以前这里直接失败、只能拿 fixboot.exe 修）。
                std::string vd;
                if (VerifyEspBcd(espRoot, winDir, vd)) {
                    LogInfo("ESP BCD already valid -> skip bcdboot (preserve "
                            "third-party boot entries): " + vd);
                } else {
                    LogInfo("ESP BCD invalid -> rebuild: " + vd);
                    bool rebuilt = false;
                    if (ToolAvailable(L"bcdboot.exe") &&
                        TargetBcdTemplateOk(letter[0], detail) &&
                        EspHasRoomForBcdboot(espRoot, detail)) {
                        std::wstring ldir = LogBaseDir() + L"\\logs";
                        CreateDirectoryW(ldir.c_str(), nullptr);
                        if (!BcdBackupStoreOrExport(espRoot + L"EFI\\Microsoft\\Boot\\BCD", ldir, out)) {
                            err = Tr("系统文件已还原，但无法备份目标引导库，未继续修改引导。请先使用“修复引导”，不要重复还原系统。");
                            UnmountEsp(espRoot, blog);
                            ProgressDone("restore", RestoreFailureStatus(RESTORE_BOOT_UNFIXED));
                            return RESTORE_BOOT_UNFIXED;
                        }
                        int brc = RunProcess(
                            SysToolPath(L"bcdboot.exe"),
                            winDir + L" /s " + std::wstring(1, espRoot[0]) +
                                L": /f UEFI",
                            out);
                        LogInfo("bcdboot (UEFI) rc=" + std::to_string(brc) +
                                " / " + out);
                        rebuilt = brc == 0;
                    } else {
                        LogInfo("bcdboot unavailable/not applicable -> "
                                "self-contained ESP boot");
                    }
                    if (!rebuilt) {
                        std::string slog, serr;
                        const bool sok = EnsureUefiBootFiles(
                            espRoot, std::wstring(1, letter[0]) + L":\\", winDir,
                            AppDir(), /*overwriteBcd=*/true, slog, serr);
                        LogInfo(std::string("ESP self-contained boot: ") +
                                (sok ? "ok" : "FAILED") + "\n" + slog);
                        if (!sok) {
                            err = Tr("就地还原已完成，但写入 ESP 引导失败：") + serr +
                                  Tr("\n可进入 PE 用 `SeedRecover.exe repair-boot` 重试修复引导。");
                            UnmountEsp(espRoot, blog);
                            LogError(err);
                            ProgressDone("restore", RestoreFailureStatus(RESTORE_BOOT_UNFIXED));
                            return RESTORE_BOOT_UNFIXED;
                        }
                    }
                    if (!VerifyEspBcd(espRoot, winDir, detail)) {
                        err = Tr("就地还原已完成，但 ESP 引导校验未通过：") + detail +
                              Tr("\n可进入 PE 用 `SeedRecover.exe repair-boot` 重试修复引导。");
                        UnmountEsp(espRoot, blog);
                        LogError(err);
                        ProgressDone("restore", RestoreFailureStatus(RESTORE_BOOT_UNFIXED));
                        return RESTORE_BOOT_UNFIXED;
                    }
                }
                const std::wstring uefiStore =
                    espRoot + L"EFI\\Microsoft\\Boot\\BCD";
                if (ToolAvailable(L"bcdedit.exe")) {
                    std::string elog;
                    if (!BcdFinalizeWindowsLoaderEntry(uefiStore, winDir, true,
                                                     elog)) {
                        err = Tr("就地还原已完成，但无法在保留第三方菜单的同时补建标准 Windows 启动项：") +
                              elog +
                              Tr("\n可进入 PE 用 `SeedRecover.exe repair-boot` 重试修复引导。");
                        UnmountEsp(espRoot, blog);
                        LogError(err);
                        ProgressDone("restore", RestoreFailureStatus(RESTORE_BOOT_UNFIXED));
                        return RESTORE_BOOT_UNFIXED;
                    }
                    LogInfo("bcd standard Windows loader (uefi in-place): " +
                            elog);
                } else {
                    LogWarn("bcdedit unavailable: cannot surgically add a standard "
                            "Windows loader while preserving third-party entries");
                }
                // BCD ensure/cleanup/final target verification share one production path.
                // PIT-208：不论"跳过 bcdboot"还是"重建"，都要确保固件里有指向
                // Windows 的条目，并且**排在 BootOrder 第一位** —— 否则还原后
                // 固件可能先去启动第三方恢复工具/已删内核的陈旧条目，表现就是
                // "还原成功、开机却反复重启进不了系统"（2026-11-02 客户机）。
                {
                    std::string wlog;
                    if (EnsureWindowsBootEntry(espRoot, wlog, /*front=*/true))
                        LogInfo("firmware Windows boot entry: " + wlog);
                    else {
                        LogWarn("firmware Windows boot repair incomplete: " +
                                wlog);
                        bootIncomplete = true;
                    }
                }
                UnmountEsp(espRoot, blog);
            } else {
                // BIOS：目标自身已有可引导 BCD（bootmgr + \Boot\BCD + winload 条目）
                // → 跳过重建，保住第三方启动项（同 UEFI 规则，0.6.35）。
                // 2026-10-27（用户反馈 2）：没有 bcdboot 时用随包模板自足。
                std::string vd;
                if (BiosBcdLooksValid(letter[0], vd)) {
                    LogInfo("BIOS BCD already valid -> skip rebuild (preserve "
                            "third-party boot entries): " + vd);
                } else {
                    LogInfo("BIOS BCD invalid -> rebuild: " + vd);
                    bool rebuilt = false;
                    if (ToolAvailable(L"bcdboot.exe")) {
                        std::wstring ldir = LogBaseDir() + L"\\logs";
                        CreateDirectoryW(ldir.c_str(), nullptr);
                        if (!BcdBackupStoreOrExport(letter + L":\\Boot\\BCD", ldir, out)) {
                            err = Tr("系统文件已还原，但无法备份目标引导库，未继续修改引导。请先使用“修复引导”，不要重复还原系统。");
                            ProgressDone("restore", RestoreFailureStatus(RESTORE_BOOT_UNFIXED));
                            return RESTORE_BOOT_UNFIXED;
                        }
                        int brc = RunProcess(
                            SysToolPath(L"bcdboot.exe"),
                            winDir + L" /s " + letter + L": /f BIOS", out);
                        LogInfo("bcdboot (BIOS) rc=" + std::to_string(brc) +
                                " / " + out);
                        rebuilt = brc == 0;
                    } else {
                        LogInfo("bcdboot.exe missing -> self-contained BIOS boot");
                    }
                    if (!rebuilt) {
                        std::string slog, serr;
                        const bool sok = EnsureBiosBootFiles(
                            std::wstring(1, letter[0]) + L":\\", winDir,
                            BootAssetDirFor(AppDir()), /*overwriteBcd=*/true, slog, serr);
                        LogInfo(std::string("BIOS self-contained boot: ") +
                                (sok ? "ok" : "FAILED") + "\n" + slog);
                        if (!sok) {
                            err = Tr("就地还原已完成，但写入引导失败：") + serr +
                                  Tr("\n可进入 PE 用 `SeedRecover.exe repair-boot` 重试修复引导。");
                            LogError(err);
                            ProgressDone("restore", RestoreFailureStatus(RESTORE_BOOT_UNFIXED));
                            return RESTORE_BOOT_UNFIXED;
                        }
                    }
                    if (!BiosBcdLooksValid(letter[0], vd))
                        LogWarn("BIOS boot verify note: " + vd);
                }
                const std::wstring biosStore =
                    std::wstring(1, letter[0]) + L":\\Boot\\BCD";
                if (ToolAvailable(L"bcdedit.exe")) {
                    std::string elog;
                    if (!BcdFinalizeWindowsLoaderEntry(biosStore, winDir, false, elog,
                                                     /*quietMenu=*/true,
                                                     /*preferTargetDefault=*/true)) {
                        err = Tr("就地还原已完成，但无法在保留第三方菜单的同时补建标准 Windows 启动项：") +
                              elog +
                              Tr("\n可进入 PE 用 `SeedRecover.exe repair-boot` 重试修复引导。");
                        LogError(err);
                        ProgressDone("restore", RestoreFailureStatus(RESTORE_BOOT_UNFIXED));
                        return RESTORE_BOOT_UNFIXED;
                    }
                    LogInfo("bcd standard Windows loader (bios in-place): " +
                            elog);
                }
                // BCD ensure/cleanup/final target verification share one production path.
                // 分区引导区/磁盘 MBR 代码：format.com 之后不保证是微软引导代码，
                // 而 BIOS 引导缺了它就是黑屏光标闪（PIT-053）。安全软件
                // 可能拦写（火绒「写磁盘保留扇区」；bootself 内部已自动走物理盘兜底），
                // 写不进去不撤销已还原文件，但整体按引导未完成上报（PIT-285）。
                std::string prlog;
                if (EnsureNtfsBootRegion(std::wstring(1, letter[0]) + L":\\",
                                         BootAssetDirFor(AppDir()), prlog))
                    LogInfo("pbr: " + prlog);
                else {
                    LogWarn("pbr boot repair incomplete: " + prlog);
                    bootIncomplete = true;
                }
                if (DiskStyleOf(target.diskIndex) == PartitionStyle::MBR) {
                    std::string mrlog;
                    if (EnsureDiskMbrCode(target.diskIndex, BootAssetDirFor(AppDir()), mrlog))
                        LogInfo("mbr: " + mrlog);
                    else {
                        LogWarn("mbr boot repair incomplete: " + mrlog);
                        bootIncomplete = true;
                    }
                }
            }
        } else {
            LogInfo("in-place: no winload.exe -> not a system image, skip "
                    "bcdboot");
        }
    }
    // PIT-211（2026-11-15 修正）：就地还原也**不再离线改 SYSTEM** —— 与 A 引擎一致，
    // 改成新系统首次登录时执行。Win7 现场：PE 格式化还原 + 默认勾选改机器名，
    // 重启滚动条后 F4（关键进程终止）；取消勾选即正常。离线改 SYSTEM 会让镜像
    // 精简/万能镜像的新系统在首启无法加载该库。
    if (!req.computerName.empty()) {
        std::string rlog;
        if (InstallFirstBootRename(letter + L":", req.computerName, rlog))
            LogInfo("in-place rename deferred to first boot: " + rlog);
        else
            LogWarn("in-place rename defer failed (non-fatal): " + rlog);
    }
    // PIT-285: the explicit target-store loader operation above already names
    // the restored system. Do not rename entries in the host/PE live store.
    if (bootIncomplete) {
        err = Tr("系统文件已还原，但引导修复未完成。请先使用“修复引导”并查看日志，不要重复还原系统或盲目重启。");
        LogError(err);
        ProgressDone("restore", RestoreFailureStatus(RESTORE_BOOT_UNFIXED));
        return RESTORE_BOOT_UNFIXED;
    }
    ProgressDone("restore", "done");
    LogInfo("in-place restore done (no reboot needed)");
    return 0;
}


// 往离线 ~new 的 SOFTWARE hive 里写一条 RunOnce（新系统**开机自动跑**）——
//   keepOld=false：跑 zj-swap-cleanup.cmd 静默删 ~old（无人值守默认）；
//   keepOld=true ：首启自动运行本程序 → 搬日志 + 问「是否删除旧系统」
//                  （用户 2026-10-17 规格："全自动化完成日志搬迁后再弹删除询问"）。
// 挂离线 hive 需要 SeBackup/SeRestore 特权（管理员默认持有但要显式启用）。
// 失败只 WARN 不阻断：程序已在桌面放快捷方式，用户可手动点。
//   hiveName ：临时挂载名（两个分支互斥，不会同进程冲突）；
//   valueName：RunOnce 值名（两个分支不同，深夜不会互相覆盖）；
//   cmd      ：要跑的启动命令行（REG_EXPAND_SZ 时支持 %SystemDrive% 展开）。
bool InjectOfflineRunOnce(const std::wstring& newDir, const wchar_t* hiveName,
                          const wchar_t* valueName, const wchar_t* cmd,
                          DWORD type, const char* what) {
    auto enablePriv = [](const wchar_t* name) {
        HANDLE tok = nullptr;
        if (!OpenProcessToken(GetCurrentProcess(),
                              TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &tok))
            return false;
        TOKEN_PRIVILEGES tp = {};
        tp.PrivilegeCount = 1;
        LookupPrivilegeValueW(nullptr, name, &tp.Privileges[0].Luid);
        tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
        AdjustTokenPrivileges(tok, FALSE, &tp, sizeof(tp), nullptr, nullptr);
        bool ok = GetLastError() == ERROR_SUCCESS;
        CloseHandle(tok);
        return ok;
    };
    enablePriv(L"SeBackupPrivilege");
    enablePriv(L"SeRestorePrivilege");
    const std::wstring hive = newDir + L"\\Windows\\System32\\config\\SOFTWARE";
    LONG rc = RegLoadKeyW(HKEY_LOCAL_MACHINE, hiveName, hive.c_str());
    if (rc != ERROR_SUCCESS) {
        LogWarn(std::string("A-engine: ") + what +
                " SOFTWARE hive load failed rc=" + std::to_string(rc));
        return false;
    }
    HKEY hKey = nullptr;
    const std::wstring sub = std::wstring(hiveName) +
                             L"\\Microsoft\\Windows\\CurrentVersion\\RunOnce";
    rc = RegCreateKeyExW(HKEY_LOCAL_MACHINE, sub.c_str(), 0, nullptr, 0,
                         KEY_WRITE, nullptr, &hKey, nullptr);
    if (rc == ERROR_SUCCESS) {
        rc = RegSetValueExW(hKey, valueName, 0, type, (const BYTE*)cmd,
                            (DWORD)((wcslen(cmd) + 1) * 2));
        RegCloseKey(hKey);
    }
    RegUnLoadKeyW(HKEY_LOCAL_MACHINE, hiveName);
    if (rc == ERROR_SUCCESS)
        LogInfo(std::string("A-engine: ") + what +
                " RunOnce injected into ~new");
    else
        LogWarn(std::string("A-engine: ") + what +
                " RunOnce inject failed rc=" + std::to_string(rc));
    return rc == ERROR_SUCCESS;
}

// 2026-11-15：A 引擎的所有“首启动作”改用**公共启动文件夹**脚本，不再写
// HKLM\...\RunOnce（离线写 SOFTWARE 会让精简镜像的 OOBE/windeploy 报
// “Windows 无法完成系统配置”）。启动文件夹在用户首次登录后才运行，B 引擎
// 的清理器本来也是这条路径。脚本执行完自删。
bool WriteStartupCmd(const std::wstring& newDir, const wchar_t* fileName,
                     const std::wstring& script, std::string& log) {
    const std::wstring dir = newDir +
        L"\\ProgramData\\Microsoft\\Windows\\Start Menu\\Programs\\StartUp";
    if (!MakeDirTree(dir)) {
        log = "startup: cannot create " + W2U(dir);
        return false;
    }
    const std::wstring path = dir + L"\\" + fileName;
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        log = "startup: cannot write " + W2U(path) +
              " err=" + std::to_string(GetLastError());
        return false;
    }
    const std::string bytes = W2U(script);
    DWORD written = 0;
    const BOOL ok = WriteFile(h, bytes.data(), (DWORD)bytes.size(), &written,
                              nullptr);
    CloseHandle(h);
    if (!ok || written != bytes.size()) {
        log = "startup: short write";
        return false;
    }
    log = "startup script written: " + W2U(path);
    return true;
}

// 2026-11-15：A 引擎改机器名改为**首启后执行**。
// 现场：GUI 默认勾选“改机器名”时，“先解压再重启”必定蓝屏；取消勾选即正常。
// 原因是还原阶段离线加载并修改新系统的 SYSTEM hive（运行中的旧系统仍在用同一
// 卷），换位后新系统无法加载该库。现在改为公共启动文件夹脚本，不写注册表。
bool InstallFirstBootRename(const std::wstring& newDir,
                            const std::wstring& name, std::string& log) {
    if (name.empty())
        return true;
    // 计算机名由程序生成（ASCII）；异常字符直接拒绝，避免 cmd 注入。
    for (wchar_t c : name) {
        if (c < 0x20 || c == L'"' || c == L'%' || c == L'&' || c == L'|' ||
            c == L'<' || c == L'>' || c == L'^') {
            log = "firstboot-rename: invalid computer name";
            return false;
        }
    }
    const std::wstring script =
        L"@echo off\r\n"
        L"setlocal\r\n"
        L"set \"NEWNAME=" + name + L"\"\r\n"
        L"wmic computersystem where name=\"%COMPUTERNAME%\" call rename "
        L"name=\"%NEWNAME%\" >nul 2>&1\r\n"
        L"if errorlevel 1 powershell -NoProfile -ExecutionPolicy Bypass "
        L"-Command \"try { Rename-Computer -NewName '%NEWNAME%' -Force "
        L"-ErrorAction Stop; exit 0 } catch { exit 1 }\" >nul 2>&1\r\n"
        L"if errorlevel 1 (echo failed>\"%SystemDrive%\\.zj-rename-state\") "
        L"else (echo ok>\"%SystemDrive%\\.zj-rename-state\")\r\n"
        L"del /f /q \"%~f0\" >nul 2>&1\r\n";
    return WriteStartupCmd(newDir, L"zj-firstboot-rename.cmd", script, log);
}

// 2026-12-06 用户定稿：等待时间按**目标系统**原值保留；新盘没有原值才用 0。
// 首启脚本只负责把目标原值写回新系统的 {bootmgr}，不再从运行主机继承。
bool InstallFirstBootTimeout(const std::wstring& newDir, int seconds,
                             std::string& log) {
    if (seconds < 0)
        seconds = 0;
    const std::wstring script =
        L"@echo off\r\n"
        L"bcdedit /set {bootmgr} timeout " + std::to_wstring(seconds) +
        L" >nul 2>&1\r\n"
        L"if errorlevel 1 (echo failed>\"%SystemDrive%\\.zj-timeout-state\") "
        L"else (echo ok>\"%SystemDrive%\\.zj-timeout-state\")\r\n"
        L"del /f /q \"%~f0\" >nul 2>&1\r\n";
    return WriteStartupCmd(newDir, L"zj-firstboot-boottimeout.cmd", script,
                           log);
}


// 把首启清理器写进新系统，并挂 RunOnce：
//   - 只用于**日常还原的临时菜单**（menuEntry=false）；
//   - A 引擎把 helper + 公共启动文件夹 cmd 写进 ~new（不写 RunOnce）；
//   - B 引擎由救援层写同样两份文件（target 已没有离线 ~new）；
//   - cmd 先启动非提权 helper → 弹提示 → helper 自己再请求 UAC。
bool InstallFirstBootCleanup(const std::wstring& newDir,
                             const std::wstring& exeDir, std::string& log) {
    const std::wstring src =
        BootAssetDirFor(exeDir) + L"\\bootfiles\\zj-restore-boot.exe";
    if (GetFileAttributesW(src.c_str()) == INVALID_FILE_ATTRIBUTES) {
        log += "first-boot cleanup helper missing: zj-restore-boot.exe\n";
        return false;
    }
    const std::wstring dir = newDir + L"\\ProgramData\\SeedRecover";
    const std::wstring startup =
        newDir + L"\\ProgramData\\Microsoft\\Windows\\Start Menu\\Programs\\Startup";
    CreateDirectoryW((newDir + L"\\ProgramData").c_str(), nullptr);
    CreateDirectoryW(dir.c_str(), nullptr);
    CreateDirectoryW(startup.c_str(), nullptr);
    const std::wstring dst = dir + L"\\zj-restore-boot.exe";
    SetFileAttributesW(dst.c_str(), FILE_ATTRIBUTE_NORMAL);
    if (!CopyFileW(src.c_str(), dst.c_str(), FALSE)) {
        log += "copy zj-restore-boot.exe failed err=" +
               std::to_string(GetLastError()) + "\n";
        return false;
    }
    // 启动文件夹：首次登录由资源管理器以普通权限启动 helper；helper 先弹说明，
    // 再自行 ShellExecute(runas) 请求 UAC。非提权实例会等待提权实例完成；
    // 标记带结果（ok=1/ok=0）——清理成功才自删，失败保留到下次登录重试
    //（见 boot/cleanup_marker.h 的单一模板）。
    const std::wstring cmdPath = startup + L"\\SeedRecover-RestoreBoot.cmd";
    HANDLE h = CreateFileW(cmdPath.c_str(), GENERIC_WRITE, 0, nullptr,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        log += "write startup cmd failed err=" +
               std::to_string(GetLastError()) + "\n";
        return false;
    }
    DWORD wr = 0;
    WriteFile(h, kFirstBootCleanupCmd,
              (DWORD)(sizeof(kFirstBootCleanupCmd) - 1), &wr, nullptr);
    CloseHandle(h);
    log += "first-boot cleanup deployed (helper + startup cmd)\n";
    return true;
}

}  // namespace seedrecover
