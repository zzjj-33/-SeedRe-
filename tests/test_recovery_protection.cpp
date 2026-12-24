#include "tiny_test.h"
#include "app/swapleft.h"
#include "app/menu_remove.h"

TEST(completed_staging_is_not_discarded_only_because_it_is_old) {
    seedrecover::SwapLeftInfo i;
    i.isNew = true;
    i.hasMarker = true;
    i.ageHours = 240;
    CHECK(seedrecover::DecideSwapLeftover(i).action == seedrecover::SwapLeftAction::Reuse);
    i.newDeleteRequested = true;
    CHECK(seedrecover::DecideSwapLeftover(i).action == seedrecover::SwapLeftAction::Delete);
}

#include "wim/exclude.h"

namespace {

seedrecover::RecoveryTrashEntry DisposableNewTrash() {
    seedrecover::RecoveryTrashEntry entry;
    entry.name = L"new-20261110-123456";
    entry.isDirectory = true;
    entry.probeComplete = true;
    return entry;
}

}  // namespace

TEST(recovery_cleanup_only_running_windows_volume) {
    using seedrecover::CanAutoCleanTrash;
    CHECK(CanAutoCleanTrash(false, L'C', L'C'));
    CHECK(CanAutoCleanTrash(false, L'd', L'D'));
    CHECK(!CanAutoCleanTrash(false, L'D', L'C'));  // 其他离线 Windows
    CHECK(!CanAutoCleanTrash(true, L'C', L'X'));   // PE 内的离线系统盘
    CHECK(!CanAutoCleanTrash(true, L'X', L'X'));   // PE 自身也不清
    CHECK(!CanAutoCleanTrash(false, L'C', 0));
    CHECK(!CanAutoCleanTrash(false, 0, L'C'));
    CHECK(!CanAutoCleanTrash(false, L'?', L'?'));
}

TEST(recovery_legacy_old_is_never_automatic_trash) {
    using seedrecover::CanDeleteRecoveryTrashEntry;
    auto entry = DisposableNewTrash();
    entry.name = L"old-20261110-123456";
    CHECK(!CanDeleteRecoveryTrashEntry(entry));
    // 只有 Users 的中断树、空壳、无 Windows 标记，都不能推断成可丢弃旧系统。
    entry.hasRecoveryData = true;
    CHECK(!CanDeleteRecoveryTrashEntry(entry));
    entry.hasRecoveryData = false;
    entry.probeComplete = false;
    CHECK(!CanDeleteRecoveryTrashEntry(entry));
    entry.probeComplete = true;
    entry.name = L"OLD-20261110-123456";
    CHECK(!CanDeleteRecoveryTrashEntry(entry));
}

TEST(recovery_trash_unknown_and_protection_names_are_kept) {
    using seedrecover::CanDeleteRecoveryTrashEntry;
    auto entry = DisposableNewTrash();
    for (const wchar_t* name : {
             seedrecover::kRecoveryProtectionDir, L".zj-trash", L"Users",
             L"backup", L"new-", L"new-manual", L"new-20261110-12345x",
             L"new-202611101234567", L"new-20261110-123456-extra"}) {
        entry.name = name;
        CHECK(!CanDeleteRecoveryTrashEntry(entry));
    }
}

TEST(recovery_new_trash_requires_complete_safe_probe) {
    using seedrecover::CanDeleteRecoveryTrashEntry;
    auto entry = DisposableNewTrash();
    CHECK(CanDeleteRecoveryTrashEntry(entry));
    entry.name = L"NEW-20261110-123456";
    CHECK(CanDeleteRecoveryTrashEntry(entry));
    entry.hasRecoveryData = true;  // Windows/Users/保留标记/嵌套保护容器之一存在
    CHECK(!CanDeleteRecoveryTrashEntry(entry));
    entry.hasRecoveryData = false;
    entry.probeComplete = false;   // 包括拒绝访问，不能按不存在处理
    CHECK(!CanDeleteRecoveryTrashEntry(entry));
    entry.probeComplete = true;
    entry.isReparsePoint = true;
    CHECK(!CanDeleteRecoveryTrashEntry(entry));
    entry.isReparsePoint = false;
    entry.isDirectory = false;
    CHECK(!CanDeleteRecoveryTrashEntry(entry));
}

TEST(recovery_managed_containers_are_excluded_from_backup) {
    const std::string config = seedrecover::DefaultExclusionConfig();
    CHECK_CONTAINS(config, "\n\\.zj-rollback\n");
    CHECK_CONTAINS(config, "\n\\.zj-trash\n");
    // 用户数据仍按正常备份规则捕获，不为隐藏旧系统而排除整个用户树。
    CHECK_NOT_CONTAINS(config, "\n\\Users\n");
    CHECK_NOT_CONTAINS(config, "\n\\Windows\n");
}

TEST(menu_removal_preserves_execution_data_until_its_references_are_gone) {
    for (int failure = 0; failure < 3; ++failure) {
        bool staging = true, binding = true, pending = true;
        const bool ok = seedrecover::RunRecoveryMenuRemoval(
            [&] { return failure != 0; },
            [&] { if (failure == 1) return false; staging = false; return true; },
            [&] { if (failure == 2) return false; binding = pending = false; return true; });
        CHECK(!ok);
        if (failure == 0) CHECK(staging);
        CHECK(binding); CHECK(pending);
    }
    bool boot = true, staging = true, binding = true;
    CHECK(seedrecover::RunRecoveryMenuRemoval([&] { boot = false; return true; },
        [&] { CHECK(!boot); staging = false; return true; },
        [&] { CHECK(!staging); binding = false; return true; }));
    CHECK(!binding);
}

TEST(menu_removal_cancel_does_not_open_the_next_destructive_step) {
    for (int stop = 0; stop < 3; ++stop) {
        int calls = 0, checkpoints = 0;
        const bool ok = seedrecover::RunRecoveryMenuRemoval(
            [&] { ++calls; return true; }, [&] { ++calls; return true; },
            [&] { ++calls; return true; }, [&] { return checkpoints++ == stop; });
        CHECK(!ok); CHECK_EQ(calls, stop);
    }
}
