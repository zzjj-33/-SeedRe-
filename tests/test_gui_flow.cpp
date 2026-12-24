// GUI 请求边界回归：只测纯逻辑和计划快照，不启动窗口、不枚举或修改真实磁盘。
#include <string>
#include <vector>

#include "tiny_test.h"
#include "app/request_precheck.h"
#include "disk/disk.h"
#include "disk/partscript.h"
#include "gui/dialog_text.h"
#include "gui/initdisk_dlg.h"
#include "app/restore_plan.h"
#include "gui/worker_cancel.h"

TEST(gui_backup_completion_result_survives_cleanup_ownership_release) {
    const std::wstring saved = L"D:\\backups\\actual-output.esd";
    auto worker = saved;
    const auto completed = seedrecover::TakeCompletedBackupOutput(worker);
    CHECK(worker.empty());
    CHECK_EQ(completed, saved);
    CHECK_EQ(completed.substr(0,completed.find_last_of(L"\\/")), L"D:\\backups");
    CHECK_EQ(completed.substr(completed.find_last_of(L"\\/")+1), L"actual-output.esd");
}

TEST(gui_late_stop_distinguishes_committed_task_from_cancellation_and_applied_files) {
    using namespace seedrecover;
    CHECK(CompletionAfterStop(0,false,true) == StoppedCompletion::StagedTaskRetained);
    CHECK(CompletionAfterStop(0,false,false) == StoppedCompletion::RestoreFinished);
    CHECK(CompletionAfterStop(0,true,true) == StoppedCompletion::Finished); // stale reboot flag
    CHECK(CompletionAfterStop(6,false,true) == StoppedCompletion::Stopped);
    CHECK(CompletionAfterStop(1,false,true) == StoppedCompletion::Stopped);
    CHECK(CompletionAfterStop(RESTORE_BOOT_UNFIXED,false,false) == StoppedCompletion::AppliedUnfinished);
    CHECK(CompletionAfterStop(RESTORE_PREPARATION_UNFINISHED,false,true) == StoppedCompletion::AppliedUnfinished);
    CHECK(CompletionAfterStop(RESTORE_BOOT_UNFIXED,true,true) == StoppedCompletion::Stopped);
    CHECK(ColdBackupCompletionAfterStop(0,true) == StoppedCompletion::StagedTaskRetained);
    CHECK(ColdBackupCompletionAfterStop(0,false) == StoppedCompletion::Finished);
    CHECK(ColdBackupCompletionAfterStop(6,true) == StoppedCompletion::Stopped);
    CHECK(!CompletionMayAct(true)); // no path restarts after a stop request
}

TEST(gui_cancellation_does_not_force_kill_boot_writes_or_restart_completion) {
    using namespace seedrecover;
    CHECK(CanHardCancelBackup(false,false,false));
    CHECK(!CanHardCancelBackup(true,false,false));
    CHECK(!CanHardCancelBackup(false,true,false));
    CHECK(!CanHardCancelBackup(false,false,true));
    CHECK(!BusyCancelTimeout(false,false,60));
    CHECK(!BusyCancelTimeout(true,true,60));
    CHECK(!BusyCancelTimeout(true,false,9));
    CHECK(BusyCancelTimeout(true,false,10));
    CHECK(!CompletionMayAct(true));
    CHECK(CompletionMayAct(false));
}
TEST(retry_completion_keeps_applied_and_cancelled_outcomes_for_history_and_gui) {
    using namespace seedrecover;
    for (int rc : {0, 1, 2, 4, 5, 6, RESTORE_BOOT_UNFIXED, RESTORE_PREPARATION_UNFINISHED}) {
        bool reboot = true; int count = 0, recorded = -1; std::string status;
        const int received = CompleteRetryRestore(rc, true, &reboot, [&](int actual, const char* outcome) {
            ++count; recorded = actual; status = outcome;
        });
        CHECK_EQ(received, rc); CHECK_EQ(recorded, rc); CHECK_EQ(count, 1);
        CHECK_EQ(reboot, rc == 0);
        if (rc == RESTORE_BOOT_UNFIXED || rc == RESTORE_PREPARATION_UNFINISHED) {
            CHECK_EQ(status, rc == RESTORE_BOOT_UNFIXED ? "boot-unfixed" : "preparation-unfinished");
            CHECK(CompletionAfterStop(received, false, reboot) == StoppedCompletion::AppliedUnfinished);
        } else if (rc == 6) {
            CHECK_EQ(status, "cancelled");
            CHECK(CompletionAfterStop(received, false, reboot) == StoppedCompletion::Stopped);
        } else CHECK_EQ(status, rc == 0 ? "ok" : "failed");
    }
    bool reboot = true;
    CHECK_EQ(CompleteRetryRestore(0, false, &reboot, {}), 0); CHECK(!reboot);
}

using namespace seedrecover;

TEST(gui_applied_failure_title_does_not_claim_staging_or_full_success) {
    CHECK_EQ(std::wstring(RestoreFailureTitle(RESTORE_BOOT_UNFIXED)), L"引导修复未完成");
    CHECK_EQ(std::wstring(RestoreFailureTitle(RESTORE_PREPARATION_UNFINISHED)), L"恢复后准备未完成");
    CHECK_EQ(std::wstring(RestoreFailureTitle(1)), L"恢复失败");
}
TEST(gui_confirmation_uses_cached_options_and_cancel_needs_no_probe) {
    PreparationAvailability base{false,false,true};
    CHECK(CanPrepareSwap(CachedPreparationChoices(base,true,"keep=1","keep=1",false),true));
    CHECK(!CanPrepareSwap(CachedPreparationChoices(base,true,"keep=1","keep=0",false),true));
    CHECK(!CanPrepareSwap(CachedPreparationChoices(base,false,"keep=1","keep=1",false),true));
    CHECK(!CanPrepareSwap(CachedPreparationChoices(base,true,"keep=1","keep=1",true),true));
    CHECK(!ConfirmationNeedsPreparationCheck(0,0));
    CHECK(!ConfirmationNeedsPreparationCheck(-1,-1));
    CHECK(!ConfirmationNeedsPreparationCheck(2,2));
    CHECK(ConfirmationNeedsPreparationCheck(1,0));
}

TEST(confirmed_restore_path_never_silently_changes) {
    bool inPlace = true;
    CHECK(ResolveRestorePath(RestorePath::Staged, true, inPlace));
    CHECK(!inPlace);
    CHECK(!ResolveRestorePath(RestorePath::InPlace, false, inPlace));
    CHECK(ResolveRestorePath(RestorePath::Automatic, false, inPlace));
    CHECK(!inPlace);
    CHECK(ResolveRestorePath(RestorePath::Automatic, true, inPlace));
    CHECK(inPlace);
    PreparationAvailability a{true, false, true};
    CHECK(CanPrepareSwap(a, true));
    CHECK(!CanPrepareSwap(a, false));
    a.reusable = false;
    CHECK(!CanPrepareSwap(a, true));
}

TEST(gui_restore_summary_uses_selected_image_index_and_partition) {
    PartitionInfo p; p.diskIndex=3; p.partNumber=7; p.displayNo=2; p.letter=L"E";
    auto summary=RestoreOperationSummary(p, L"D:\\images\\Win11.wim", 5);
    CHECK_CONTAINS(summary, "3"); CHECK_CONTAINS(summary, "2");
    CHECK_CONTAINS(summary, L"E:"); CHECK_CONTAINS(summary, "5");
    CHECK_CONTAINS(summary, L"Win11.wim");
    auto longSummary=RestoreOperationSummary(p, std::wstring(200, L'x') + L".wim", 1);
    CHECK(longSummary.size() < 100);
    CHECK(longSummary.find(L".wim") != std::wstring::npos);
}

TEST(gui_win7_x86_on_gpt_is_recognized_but_not_globally_blocked) {
    using namespace seedrecover;
    // WIM <ARCH>：0=x86、5=ARM、6=IA64、9=x64、12=ARM64。
    CHECK(!WimArchIs64(0));
    CHECK(!WimArchIs64(5));
    CHECK(WimArchIs64(6));
    CHECK(WimArchIs64(9));
    CHECK(WimArchIs64(12));
    CHECK(!WimArchIs64(-1));  // 元数据缺失：不能当成 x64 或 x86

    CHECK(IsWin7X86Image(6, 1, false));   // 本次用户报告的蓝屏组合
    CHECK(!IsWin7X86Image(6, 1, true));   // Win7 x64 可走 UEFI/GPT
    CHECK(!IsWin7X86Image(6, 2, false));  // Win8+ 不在此警告范围
    CHECK(!IsWin7X86Image(10, 0, false));
    CHECK(!IsWin7X86Image(0, 0, false));  // 版本未知：不猜
}

TEST(gui_confirmation_wrap_preserves_words_newlines_and_all_content) {
    const std::wstring text = L"12345 67890\nABCD EFGH\n\nend";
    auto wrapped = WrapDialogText(text, 8, [](const std::wstring& s) { return (int)s.size(); });
    std::wstring before, after;
    for (auto c : text) if (c != L'\n') before += c;
    for (auto c : wrapped) if (c != L'\n') after += c;
    CHECK_EQ(before, after);
    CHECK(wrapped.find(L"\n\n") != std::wstring::npos);
    for (size_t pos=0; pos<wrapped.size();) {
        auto e=wrapped.find(L'\n',pos); if(e==std::wstring::npos) e=wrapped.size();
        CHECK(e-pos <= 8); pos=e+1;
    }
    CHECK_EQ(WrapDialogText(text, 0, [](const std::wstring& s) { return (int)s.size(); }), text);
}

TEST(gui_backup_source_never_defaults_to_c) {
    std::vector<PartitionInfo> parts(2);
    parts[0].letter = L"D";
    // 一个普通、无盘符分区仍可能出现在列表里，不能退回备份 C 盘。
    parts[1].letter.clear();
    CHECK(BackupSourceRoot({}, 0).empty());
    CHECK(BackupSourceRoot(parts, -1).empty());
    CHECK(BackupSourceRoot(parts, 2).empty());
    CHECK(BackupSourceRoot(parts, 1).empty());
    CHECK_EQ(BackupSourceRoot(parts, 0), std::wstring(L"D:/"));
    CHECK(parts[1].letter.empty());
}

TEST(gui_backup_source_accepts_only_a_single_drive_letter) {
    std::vector<PartitionInfo> parts(1);
    for (const wchar_t* bad : {L"", L"C:", L"C:/", L"CD", L"1", L"?"}) {
        parts[0].letter = bad;
        CHECK(BackupSourceRoot(parts, 0).empty());
    }
    parts[0].letter = L"e";
    CHECK_EQ(BackupSourceRoot(parts, 0), std::wstring(L"E:/"));
    parts[0].letter = L"C";
    CHECK_EQ(BackupSourceRoot(parts, 0), std::wstring(L"C:/"));
    parts[0].letter = L"Z";
    CHECK_EQ(BackupSourceRoot(parts, 0), std::wstring(L"Z:/"));
}

TEST(gui_backup_format_roundtrip_keeps_fast_wim) {
    const std::wstring wim = L"D:\\backup.wim";
    const int beforeModeSwitch = 2;
    CHECK_EQ(BackupFormatForPath(wim, beforeModeSwitch), 2);
    CHECK_EQ(BackupFormatForPath(wim, 1), 1);
    CHECK_EQ(BackupFormatForPath(wim, 0), 1);
    CHECK_EQ(BackupFormatForPath(L"D:\\backup.ESD", 2), 0);
    CHECK_EQ(BackupFormatForPath(L"D:\\backup.WIM\" ", 2), 2);
    CHECK_EQ(BackupFormatForPath(L"D:\\folder.wim\\notes.txt", 2), 2);
    CHECK_EQ(BackupFormatForPath(L"", 0), 0);
    CHECK_EQ(BackupFormatForPath(wim, -1), 1);
    CHECK_EQ(BackupFormatForPath(wim, 3), 1);
}

TEST(gui_image_password_failed_read_allows_explicit_retry) {
    std::wstring cache = L"wrong password";
    cache = ImagePasswordToCache(cache, -1, 0);
    CHECK(cache.empty());  // 下次用户重选时与首次一样需要输入口令。
    cache = ImagePasswordToCache(L"correct password", 0, 1);
    CHECK_EQ(cache, std::wstring(L"correct password"));
    CHECK(ImagePasswordToCache(cache, 0, 0).empty());
    CHECK(ImagePasswordToCache(cache, 5, 1).empty());
    CHECK(ImagePasswordToCache(L"", 0, 1).empty());
}

TEST(initdisk_empty_serial_uses_locator_and_still_empty_check) {
    using namespace seedrecover;
    PartInitPlan p;
    p.diskIndex = 1;
    p.diskModel = L"VMware Virtual S";
    p.diskSizeBytes = 596ull << 30;
    p.diskLocator = L"scsi:0:0:1:0";
    p.diskSerial.clear();
    p.allowMissingSerial = true;
    EmptyDiskInfo cur;
    cur.index = 1;
    cur.model = p.diskModel;
    cur.sizeBytes = p.diskSizeBytes;
    cur.locator = p.diskLocator;
    EmptyDiskInfo empty = cur;
    std::wstring why;
    CHECK(VerifyPlanIdentity(p, cur, &empty, why));
    CHECK(VerifyPlanIdentity(p, cur, nullptr, why));  // later diskpart steps
    p.allowMissingSerial = false;
    CHECK(!VerifyPlanIdentity(p, cur, &empty, why));
    p.allowMissingSerial = true;
    cur.locator = L"scsi:0:0:2:0";
    CHECK(!VerifyPlanIdentity(p, cur, &empty, why));
    cur.locator = p.diskLocator;
    cur.serial = L"SN-NOW-READABLE";
    CHECK(!VerifyPlanIdentity(p, cur, &empty, why));
    cur.serial.clear();
    empty.serial = L"SN-NOW-READABLE";
    CHECK(!VerifyPlanIdentity(p, cur, &empty, why));
    empty.serial.clear();
    empty.sizeBytes++;
    CHECK(!VerifyPlanIdentity(p, cur, &empty, why));
}

TEST(gui_initdisk_handoff_preserves_the_validated_plan) {
    PartInitPlan validated;
    validated.diskIndex = 3;
    validated.diskModel = L"Test Disk";
    validated.diskSerial = L"SN-123";
    validated.diskLocator = L"scsi:0:0:1:0";
    validated.allowMissingSerial = true;
    validated.diskSizeBytes = 512ull << 30;
    validated.scheme = DiskScheme::Gpt;
    validated.espMb = 512;
    validated.msrMb = 32;
    validated.systemGb = 58;
    validated.win7Family = false;
    validated.createData = false;
    const InitDiskResult result = InitDiskResult::FromValidatedPlan(validated);
    validated.createData = true;  // 返回的是快照，不再读取或重新构造界面选择。
    CHECK(result.ok);
    CHECK_EQ(result.plan.diskIndex, 3u);
    CHECK_EQ(result.plan.diskModel, std::wstring(L"Test Disk"));
    CHECK_EQ(result.plan.diskSerial, std::wstring(L"SN-123"));
    CHECK_EQ(result.plan.diskLocator, std::wstring(L"scsi:0:0:1:0"));
    CHECK(result.plan.allowMissingSerial);
    CHECK_EQ(result.plan.diskSizeBytes, 512ull << 30);
    CHECK(result.plan.scheme == DiskScheme::Gpt);
    CHECK_EQ(result.plan.espMb, 512ull);
    CHECK_EQ(result.plan.msrMb, 32ull);
    CHECK_EQ(result.plan.systemGb, 58ull);
    CHECK(!result.plan.win7Family);
    CHECK(!result.plan.createData);
    const auto& p = result.plan;
    const auto steps = BuildDiskpartSteps(
        p.scheme == DiskScheme::Gpt, p.diskIndex, p.espMb, p.msrMb,
        p.systemGb, p.createData, L'S', L'T', L'U');
    bool sawSystem = false;
    for (const auto& step : steps) {
        CHECK(step.stage != "partinit-data");
        if (step.stage == "partinit-system") sawSystem = true;
    }
    CHECK(sawSystem);
}

TEST(gui_initdisk_handoff_keeps_data_partition_and_cancel_state) {
    CHECK(!InitDiskResult{}.ok);
    PartInitPlan validated;
    validated.diskIndex = 4;
    validated.scheme = DiskScheme::Mbr;
    validated.systemGb = 30;
    validated.win7Family = true;
    validated.createData = true;
    const auto result = InitDiskResult::FromValidatedPlan(validated);
    CHECK(result.ok);
    CHECK(result.plan.scheme == DiskScheme::Mbr);
    CHECK(result.plan.win7Family);
    CHECK(result.plan.createData);
    const auto& p = result.plan;
    const auto steps = BuildDiskpartSteps(
        false, p.diskIndex, p.espMb, p.msrMb, p.systemGb, p.createData,
        0, L'T', L'U');
    bool sawData = false;
    for (const auto& step : steps)
        if (step.stage == "partinit-data") sawData = true;
    CHECK(sawData);
}
