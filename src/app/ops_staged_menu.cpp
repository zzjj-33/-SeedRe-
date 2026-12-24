// 九转还原：ops_staged（阶段 2 从 src/app/ops.cpp 机械拆分而来，逻辑未改）。
// 拆分动机：0.9.96 的 ops.cpp 约 4700 行，备份/暂存/就地/引导/卷操作全部
// 混在一个翻译单元里，无法按职责 review 或单测。本文件只搬代码，不改行为。
// 备份/还原共享操作层实现。语义对齐 CLI（Phase 2-4 已验证）与旧 C# 编排器。
#include "../common/i18n.h"
#include "../common/xpress.h"  // PIT-213：单文件载荷压缩
#include "ops.h"
#include "shortcut.h"
#include "swapleft.h"
#include "staged_identity.h"
#include "boot_repair.h"
#include "universal.h"
#include "menu_remove.h"

#include <windows.h>

#include <cstdio>
#include <cstdlib>
#include <cwctype>
#include <vector>

#include "../boot/bcd.h"
#include "../boot/bcd_parse.h"
#include "../boot/bootfix.h"
#include "../boot/bootpath.h"
#include "../boot/bootself.h"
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
#include "../wim/wim.h"
#include "../wim/wim_precheck.h"
#include "safety.h"
#include "selfdiag.h"
#include "imgsrc.h"

#include "ops_internal.h"

namespace seedrecover {

StagedTaskState CheckStagedTaskState(std::string* detailOut, int* firmwareEntry) {
    if (firmwareEntry) *firmwareEntry = -1;
    auto setD = [&](const std::string& d) {
        if (detailOut) *detailOut = d;
    };
    const std::wstring pend = LogBaseDir() + L"\\logs\\pending-restore.txt";
    std::string body, detail;
    if (!ReadStagedTextFile(pend, body, detail)) {
        const DWORD attr = GetFileAttributesW(pend.c_str());
        const DWORD e = GetLastError();
        if (attr == INVALID_FILE_ATTRIBUTES &&
            (e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND)) {
            setD("no pending-restore marker at " + W2U(pend));
            return StagedTaskState::None;
        }
        setD("pending marker unreadable (kept): " + detail);
        return StagedTaskState::NoContract;
    }
    std::string tgt;
    if (!ReadUniqueStagedValue(body, "target", tgt) ||
        !(tgt.size() == 1 || (tgt.size() == 2 && tgt[1] == ':')) ||
        !((tgt[0] >= 'A' && tgt[0] <= 'Z') ||
          (tgt[0] >= 'a' && tgt[0] <= 'z'))) {
        setD("pending marker has no unambiguous target drive");
        return StagedTaskState::NoContract;
    }
    const wchar_t drive = (wchar_t)toupper((unsigned char)tgt[0]);
    const std::wstring root = std::wstring(1, drive) + L":\\";

    // ① Both target-root contracts must be fully readable and agree.  A partial
    // read is not an empty/default engine, and a log alone is not a current task.
    // This check never cleans up either file.
    std::string conf;
    if (!ReadStagedTextFile(root + L"restore-task.conf", conf, detail)) {
        // 用户 2026-11-15（返回旧系统后立刻开软件）：契约**明确不存在**时一定是
        // 没有待执行任务（上一代留下的 pending 标记就是这样），不能按“读不了”
        // 弹“无法确认任务可以安全运行”。只有真的读失败才保持严格口径。
        const DWORD attr = GetFileAttributesW((root + L"restore-task.conf").c_str());
        const DWORD attrErr = GetLastError();
        if (attr == INVALID_FILE_ATTRIBUTES &&
            (attrErr == ERROR_FILE_NOT_FOUND || attrErr == ERROR_PATH_NOT_FOUND)) {
            setD("stale pending marker: target-root restore-task.conf absent -> no task");
            return StagedTaskState::None;
        }
        setD("target-root restore-task.conf unreadable (kept): " + detail);
        return StagedTaskState::NoContract;
    }
    std::wstring contractName;
    {
        std::vector<std::wstring> names;
        for (const wchar_t* pat : {L"_seedre*.log", L"_zjresy*.log"}) {
            WIN32_FIND_DATAW fd = {};
            HANDLE h = FindFirstFileW((root + pat).c_str(), &fd);
            if (h == INVALID_HANDLE_VALUE) continue;
            do { names.push_back(fd.cFileName); } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
        if (names.empty()) {
            setD("no _seedre contract on target root");
            return StagedTaskState::NoContract;
        }
        if (names.size() != 1) {
            setD("target-root contract log enumeration ambiguous or incomplete (kept)");
            return StagedTaskState::NoContract;
        }
        contractName = names.front();
    }
    std::string taskLog;
    if (!ReadStagedTextFile(root + contractName, taskLog, detail) ||
        !StagedContractsAgree(conf, taskLog, detail)) {
        setD(detail);
        return StagedTaskState::NoContract;
    }
    PartitionInfo verifiedTarget;
    if (!FindUniqueStagedTarget(conf, EnumerateDisks(true), verifiedTarget, detail) ||
        verifiedTarget.letter.size() != 1 ||
        (wchar_t)towupper(verifiedTarget.letter[0]) != drive) {
        setD("pending target is not uniquely verified on its recorded drive: " + detail);
        return StagedTaskState::NoContract;
    }

    // ② action/engine select their own requirements.  A-engine compares the
    // source-bound marker's container length to image_size, not expanded content.
    // B-engine and returnold do not require ~new/.zj-done.
    std::string dataDetail;
    switch (CheckStagedDataAtRoot(root, conf, dataDetail)) {
        case StagedDataState::MissingNew:
            setD(dataDetail);
            return StagedTaskState::MissingNew;
        case StagedDataState::InvalidContract:
            setD(dataDetail);
            return StagedTaskState::NoContract;
        case StagedDataState::Ready:
            break;
    }

    // ③ UEFI：临时启动项在 + **临时内核真的在 ESP 上**。
    // 只看 NVRAM 不够：救援层跑过一次就会把临时内核删掉（自失效，PIT-197），
    // 此时条目还在、BootOrder[0] 也还是它 → 会误判"可以重启"，用户白重启一次。
    if (IsUefiFirmware()) {
        int diskIdx = -1;
        for (const auto& dk : EnumerateDisks())
            for (const auto& pt : dk.parts)
                if (!pt.letter.empty() &&
                    (wchar_t)towupper(pt.letter[0]) == drive)
                    diskIdx = (int)dk.index;
        std::wstring espRoot;
        bool guidMatched = false;
        std::string blog;
        if (diskIdx < 0 || !AcquireEspRoot(espRoot, guidMatched, blog, diskIdx)) {
            setD("cannot mount ESP to verify the temporary kernel");
            return StagedTaskState::NoBootEntry;
        }
        int entry = -1;
        std::string d;
        const bool bootOk = UefiEntryOnEsp(espRoot, true, entry, d) &&
                            UefiTempBootStateOk(d, entry);
        const DWORD ka = GetFileAttributesW(
            (espRoot + L"EFI\\SeedRecover\\vmlinuz-zjtemp.efi").c_str());
        UnmountEsp(espRoot, blog);
        if (!bootOk || ka == INVALID_FILE_ATTRIBUTES) {
            setD("temporary kernel missing on ESP (staged entry already disarmed)");
            return StagedTaskState::NoBootEntry;
        }
        if (firmwareEntry) *firmwareEntry = entry;
    } else {
        // BIOS read-only checks are restricted to normal Windows, never PE.
        const std::wstring guid = TemporaryGuid();
        const std::wstring exe = SysToolPath(L"bcdedit.exe");
        std::string entry;
        bool entryOk = false;
        if (!IsWinPE() && RunProcess(exe, L"/enum " + guid, entry) == 0) {
            for (const auto& e : BcdListEntries(entry)) {
                std::string device = e.device, path = e.path;
                for (auto& c : device) if (c >= 'A' && c <= 'Z') c = (char)(c-'A'+'a');
                for (auto& c : path) if (c >= 'A' && c <= 'Z') c = (char)(c-'A'+'a');
                if (SameGuidAscii(e.id, guid) && path == "\\grldr.mbr" &&
                    device == "partition=" + std::string(1, (char)towlower(drive)) + ":") entryOk = true;
            }
        }
        if (!entryOk ||
            GetFileAttributesW((root + L"grldr.mbr").c_str()) == INVALID_FILE_ATTRIBUTES ||
            GetFileAttributesW((root + L"menu.lst").c_str()) == INVALID_FILE_ATTRIBUTES) {
            setD("BIOS temporary entry/files missing or pointing at another volume (kept)");
            return StagedTaskState::NoBootEntry;
        }
    }
    setD("staged task ready: " + dataDetail + "; boot entry ready");
    return StagedTaskState::Ok;
}

bool UndoExistingStagedArm(BootResumeSnapshot& before, std::string& err) {
    if (!before.valid) return true;
    std::string detail;
    const bool ok = before.uefi ? UefiRestoreBootNext(before.previousNext, detail, before.armedNext)
        : BcdRestoreBootsequenceValues(before.previousSequence, TemporaryGuid(), detail);
    LogInfo("undo resumed boot: " + detail);
    if (ok) before.valid = false;
    else err = Tr("取消时未能确认启动状态已恢复；原任务已保留，请查看日志，勿直接重启。");
    return ok;
}

int ArmExistingStagedTask(std::string& err, BootResumeSnapshot& before,
                          const std::function<bool()>& cancel) {
    before = {};
    // Only re-arm one-time boot. Do not decrypt, replace contracts, or re-extract.
    OpLockGuard lock;
    if (!lock.ok()) { err = Tr("另一个任务正在执行，请等待完成后重试"); return 1; }
    if (IsWinPE()) { err = Tr("待执行任务只能在正常 Windows 中继续"); return 4; }
    std::string detail;
    if (CheckStagedTaskState(&detail, &before.armedNext) != StagedTaskState::Ok) {
        err = Tr("待执行任务未通过自检，已保留原任务，请先查看日志：") + detail;
        return 4;
    }
    if (!IsUefiFirmware() && !BcdExport(LogBaseDir() + L"\\logs\\BCD-before-resume.bak")) {
        err = Tr("无法备份 BCD，未重新设置待执行任务的启动项"); return 1;
    }
    before.uefi = IsUefiFirmware();
    auto cancelled = [&] { return cancel && cancel(); };
    const int rc = ResumeBootTransaction([&] {
        before.valid = before.uefi ? UefiReadBootNext(before.previousNext, detail)
            : BcdReadBootsequenceValues(before.previousSequence, detail);
        return before.valid;
    }, [&] { return before.uefi ? SetUefiBootNext(detail, true, before.armedNext)
                              : BcdSetBootsequence(TemporaryGuid(), detail); },
       [&] { return UndoExistingStagedArm(before, err); }, cancelled);
    LogInfo("resume existing staged task: " + detail);
    if (rc != 0 && err.empty()) err = rc == 6
        ? Tr("已取消继续任务，启动状态已恢复，原任务保留。")
        : Tr("单次启动项设置失败，任务已保留，请查看日志：") + detail;
    return rc;
}

int CleanupStaleStagedTask() {
    int n = 0;
    const std::wstring pend = LogBaseDir() + L"\\logs\\pending-restore.txt";
    if (DeleteFileW(pend.c_str())) ++n;
    // 目标盘根的陈旧契约（_seedre*.log）
    DWORD mask = GetLogicalDrives();
    for (wchar_t c = L'C'; c <= L'Z'; ++c) {
        if (!(mask & (1u << (c - L'A')))) continue;
        for (const wchar_t* patName : {L"_seedre*.log", L"_zjresy*.log"}) {
            const std::wstring pat = std::wstring(1, c) + L":\\" + patName;
            WIN32_FIND_DATAW fd = {};
            HANDLE h = FindFirstFileW(pat.c_str(), &fd);
            if (h == INVALID_HANDLE_VALUE) continue;
            do {
                const std::wstring p = std::wstring(1, c) + L":\\" + fd.cFileName;
                SetFileAttributesW(p.c_str(), FILE_ATTRIBUTE_NORMAL);
                if (DeleteFileW(p.c_str())) ++n;
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
    }
    // UEFI 临时启动项（含 BootNext）
    if (IsUefiFirmware()) {
        std::string log;
        if (RemoveUefiBootEntry(log, /*temporary=*/true)) ++n;
    }
    if (n > 0)
        LogWarn("stale staged task cleaned (" + std::to_string(n) + " item(s))");
    return n;
}

// 读"已安装菜单项"绑定的镜像/目标：<ContractDir()>\restore-task.conf（UTF-8，key=value）。
bool ReadMenuBinding(std::wstring* imagePath, int* imageIndex,
                     unsigned long long* targetOffset,
                     unsigned long long* targetSize) {
    // 只有显式「安装菜单」才写 restore-menu.flag；日常还原的临时契约不能
    // 让 GUI 把「安装菜单」按钮误显示成「删除菜单」。
    if (!HasInstalledMenu())
        return false;
    std::wstring conf = ContractDir() + L"\\restore-task.conf";
    HANDLE h = CreateFileW(conf.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                           OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return false;
    std::string text;
    {
        char buf[4096];
        DWORD n = 0;
        while (ReadFile(h, buf, sizeof(buf), &n, nullptr) && n > 0)
            text.append(buf, n);
        CloseHandle(h);
    }
    std::string img = TaskConfGet(text, "image_path");
    std::string idx = TaskConfGet(text, "image_index");
    std::string off = TaskConfGet(text, "target_offset");
    std::string sz = TaskConfGet(text, "target_size");
    if (img.empty())
        return false;
    if (imagePath)
        *imagePath = U2W(img);
    if (imageIndex)
        *imageIndex = idx.empty() ? 1 : std::atoi(idx.c_str());
    if (targetOffset)
        *targetOffset = off.empty() ? 0 : strtoull(off.c_str(), nullptr, 10);
    if (targetSize)
        *targetSize = sz.empty() ? 0 : strtoull(sz.c_str(), nullptr, 10);
    return true;
}

// 删除"菜单绑定"副契约（用户 2026-10-05 bug：「删除菜单」后按钮仍是「删除菜单」，
// 因为 ReadMenuBinding 读的 restore-task.conf 没被删）。
namespace {
bool DeleteMenuBindingChecked(std::string& log, const std::string* expected = nullptr) {
    std::wstring dir = ContractDir();
    for (const wchar_t* nm : {L"restore-task.conf", L"restore-task.json"}) {
        std::wstring p = dir + L"\\" + nm;
        if (expected && std::wstring(nm) == L"restore-task.conf") {
            if (!DeleteMenuBindingFileIfMatches(p, *expected, log)) return false;
        } else if (!DeleteMenuBindingFile(p, log)) return false;
    }
    // Publish absence only after executable contracts/pending were removed.
    std::wstring pend = LogBaseDir() + L"\\logs\\pending-restore.txt";
    return DeleteMenuBindingFile(pend, log) && DeleteMenuBindingFile(MenuFlagPath(), log);
}
} // namespace
void DeleteMenuBinding() {
    // Existing rollback consumers keep their best-effort API, but failures are
    // now observable. Explicit uninstall uses the checked result below.
    std::string log;
    const bool ok = DeleteMenuBindingChecked(log);
    if (ok) LogInfo(log); else LogWarn(log);
}

bool RemoveRecoveryMenu(std::string& log, std::wstring* keep,
                        const std::function<bool()>& cancelled) {
    if (keep) keep->clear();
    OpLockGuard lock;
    if (!lock.ok()) { log += "menu removal: another operation is running\n"; return false; }
    std::string binding, detail;
    const auto path = ContractDir() + L"\\restore-task.conf";
    if (ReadMenuBindingSnapshot(path, binding, detail) == MenuBindingRead::Failed) {
        log += "cannot snapshot bound task; removal not started: " + detail + "\n"; return false;
    }
    const bool ok = RunRecoveryMenuRemoval([&] { return RemoveBootLayer(log); },
        [&] { return CleanupMenuStaging(log, keep, &binding); },
        [&] { return DeleteMenuBindingChecked(log, &binding); }, cancelled);
    if (!ok) log += "menu removal incomplete; remaining data/program kept for retry\n";
    return ok;
}

// 一键重试（P3 / PIT-148）：从 <ContractDir()>\restore-task.conf 重建请求并
// StageRestore。仅 A/B 类失败可走此路（调用方已用 RescueStepRetryable 把关）；
// keepOld 恒 false（重试要备返请走正常流程，见 ops.h）。
int RetryStagedRestore(std::string& err, bool* needReboot,
                       const std::function<bool()>& cancelled,
                       ProgressFn progress) {
    err.clear();
    if (needReboot) *needReboot = false;
    // ① 读 conf（key=value；TaskConfGet 已处理注释/转义，见 task.cpp）
    std::wstring confPath = ContractDir() + L"\\restore-task.conf";
    std::string text;
    {
        std::string detail;
        if (!ReadStagedTextFile(confPath, text, detail)) {
            err = Tr("重试失败：程序目录没有 restore-task.conf，请重新执行还原");
            LogError("retry: conf missing/unreadable: " + W2U(confPath) + " " + detail);
            return 2;
        }
    }
    // ② 只允许 action=restore（returnold 另有入口；混用会把任务改坏）
    std::string action = TaskConfGet(text, "action");
    if (!action.empty() && action != "restore") {
        err = Tr("重试失败：上次任务不是还原（") + action +
              Tr("），请重新执行「返回旧系统」");
        LogError("retry: non-restore action=" + action);
        return 2;
    }
    std::string img = TaskConfGet(text, "image_path");
    if (img.empty()) {
        err = Tr("重试失败：restore-task.conf 缺 image_path，请重新执行还原");
        LogError("retry: conf missing image_path");
        return 2;
    }
    // Same pure, fail-closed selector as check-staged and the rescue gate.
    PartitionInfo target;
    const auto disks = EnumerateDisks(true);
    std::string targetDetail;
    if (!FindUniqueStagedTarget(text, disks, target, targetDetail)) {
        err = Tr("重试失败：目标身份未能唯一匹配，原任务已保留：") + targetDetail;
        return 4;
    }
    DiskInfo tdisk;
    for (const auto& d : disks) if (d.index == target.diskIndex) tdisk = d;
    const std::string offS = TaskConfGet(text, "target_offset");
    LogInfo("retry: target disk=" + std::to_string(target.diskIndex) +
            " part=" + std::to_string(target.partNumber) + " letter=" +
            W2U(target.letter) + ": offset=" + offS);
    // ④ 重建请求 → StageRestore（安全检查/契约/引导层全流程复用）
    RestoreRequest req;
    req.image = U2W(img);
    req.disk = (int)tdisk.index;
    req.part = (int)target.partNumber;
    // Image prechecks may be lengthy. Preserve the original contract identity
    // and current volume mapping; never confirm a replacement by its index.
    req.confirmedTargetIdentity = text;
    req.confirmedTargetVolume = target.volumeName;
    req.index = 1;
    std::string idxS = TaskConfGet(text, "image_index");
    if (!idxS.empty()) req.index = std::atoi(idxS.c_str());
    req.repairBoot = TaskConfGet(text, "repair_boot") != "0";
    std::string eng = TaskConfGet(text, "engine");
    req.engine = eng.empty() ? "block" : eng;  // 老 conf 缺键 = B 引擎
    req.keepOld = false;  // 重试要备返请走正常流程（AGENTS 注明边界）
    const std::string oldDisp = TaskConfGet(text, "old_disposition");
    req.keepExistingOld = oldDisp == "keep_existing";
    if (oldDisp == "replace") req.keepOld = true;
    std::string preparedText, preparedKey, readDetail;
    if (req.engine == "swap" && !target.letter.empty() &&
        ReadStagedTextFile(target.letter + L":\\~new\\.zj-done", preparedText, readDetail)) {
        StagedImageMarker marker;
        if (ParseStagedImageMarker(preparedText, marker, readDetail)) preparedKey = marker.preparationKey;
    }
    RetryPreparationOptions options;
    if (req.engine == "swap" && TaskConfGet(text, "windows_universal").empty() && preparedKey.empty()) {
        err = Tr("旧任务没有完整的准备选项记录，请从正常还原流程重新选择；已有目录和任务不会因此删除。");
        return 2;
    }
    if (!ReadRetryPreparationOptions(text, preparedKey, options, readDetail)) {
        err = std::string(Tr("重试失败（详见日志）")) + ": " + readDetail;
        return 2;
    }
    req.targetMode = options.targetMode;
    req.computerName = options.computerName;
    req.universal = options.universal;
    req.driverDir = options.driverDir;
    bool reboot = false;
    std::string serr;
    ErrAdvice adv = ADV_NONE;
    int rc = StageRestore(req, serr, &reboot,
        [cancelled, progress](int pct, const std::string& stage) {
            if (progress) return progress(pct, stage);
            return cancelled && cancelled();
        },
        &adv);
    rc = CompleteRetryRestore(rc, reboot, needReboot, [&](int result, const char* status) {
        const std::string outcome = result == 0 ? status : std::string(status) + " rc=" + std::to_string(result);
        AppendHistory("restore-retry", req.image,
                      L"disk" + std::to_wstring(req.disk) + L" part" + std::to_wstring(req.part),
                      0, outcome.c_str());
    });
    if (rc == 0) {
        LogInfo("retry: staged ok reboot=" + std::string(reboot ? "1" : "0"));
        return 0;
    }
    err = serr.empty() ? Tr("重试失败（详见日志）") : serr;
    LogError("retry: StageRestore rc=" + std::to_string(rc) + " " + err);
    return rc;
}

// Explicit uninstall: only the bound target and generation. A .zj-* filename
// alone does not authorize deleting another task's ~new on another partition.
bool CleanupMenuStaging(std::string& log, std::wstring* keep,
    const std::string* expectedBinding) {
    if (keep) keep->clear();
    auto preserved = [&] {
        if (keep) *keep += Tr(L"\n未能确认归属的任务文件或解压目录已保留；其他分区及旧系统不受影响。请查看日志中的保留原因。");
    };
    std::string conf, detail;
    const auto binding = ContractDir() + L"\\restore-task.conf";
    const auto snapshot = ReadMenuBindingSnapshot(binding, conf, detail);
    if (snapshot == MenuBindingRead::Failed) {
        log += "bound contract unreadable; task files kept: " + detail + "\n"; return false;
    }
    if (expectedBinding && conf != *expectedBinding) {
        log += "bound task changed after boot removal; no cleanup of a new task\n"; return false;
    }
    if (snapshot == MenuBindingRead::Missing || conf.empty()) {
        log += "no executable binding; do not guess target or delete task files on other drives\n";
        preserved(); return true;
    }
    PartitionInfo target;
    if (!FindUniqueStagedTarget(conf, EnumerateDisks(true), target, detail) || target.letter.size() != 1) {
        log += "bound task target unavailable/ambiguous; kept: " + detail + "\n";
        preserved(); return true;
    }
    const auto root = target.letter + L":\\";
    bool stagingChecked = false;
    const auto result = DeleteOwnedTaskContractsAtRoot(root, conf, log, [&] {
        stagingChecked = true;
        PartitionInfo current;
        ExistingPathIdentity actual;
        auto volume = target.volumeName;
        while (!volume.empty() && (volume.back() == L'\\' || volume.back() == L'/')) volume.pop_back();
        if (!VerifyBootRepairTarget(target, conf, EnumerateDisks(true), current, detail) ||
            !ReadExistingPathIdentity(root, actual, detail) || target.volumeName.empty() ||
            _wcsicmp(actual.volumeGuidPath.c_str(), volume.c_str()) != 0) return false;
        std::string action, engine;
        if (!ReadUniqueStagedValue(conf, "action", action) || !ReadUniqueStagedValue(conf, "engine", engine)) return false;
        if (action != "restore" || engine != "swap") return true; // no owned ~new in block/returnold tasks
        const auto nn = root + L"~new";
        const auto attr = GetFileAttributesW(LongPath(nn).c_str()); const auto error = GetLastError();
        if (attr == INVALID_FILE_ATTRIBUTES)
            return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND;
        std::string markerText; StagedImageMarker marker;
        if (!(attr & FILE_ATTRIBUTE_DIRECTORY) || (attr & FILE_ATTRIBUTE_REPARSE_POINT) ||
            !ReadStagedTextFile(nn + L"\\.zj-done", markerText, detail) ||
            !ParseStagedImageMarker(markerText, marker, detail) ||
            !StagedPreparationMatchesContract(marker, conf, detail)) {
            log += "unbound/unknown prepared tree kept: " + detail + "\n";
            preserved(); return true;
        }
        DeleteTreeRec(nn); // pinned target root/contract remain stable during this explicit cleanup
        const auto after = GetFileAttributesW(LongPath(nn).c_str()); const auto afterError = GetLastError();
        return after == INVALID_FILE_ATTRIBUTES &&
            (afterError == ERROR_FILE_NOT_FOUND || afterError == ERROR_PATH_NOT_FOUND);
    });
    if (!stagingChecked && result == OwnedTaskCleanup::Removed &&
        GetFileAttributesW(LongPath(root + L"~new").c_str()) != INVALID_FILE_ATTRIBUTES) preserved();
    if (result == OwnedTaskCleanup::Preserved) preserved();
    return result != OwnedTaskCleanup::Failed;
}

}  // namespace seedrecover
