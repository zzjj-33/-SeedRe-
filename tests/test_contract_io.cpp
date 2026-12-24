#include "tiny_test.h"
#include "boot/task.h"
#include "boot/bcd.h"
#include "app/staged_identity.h"

#include <windows.h>
#include <cwchar>

TEST(menu_entry_is_additive_and_defaults_to_one_time_task) {
    using namespace seedrecover;
    RestoreTask task;
    CHECK_CONTAINS(BuildTaskConf(task), "menu_entry=0\n");
    CHECK_CONTAINS(BuildTaskJson(task), "\"menu_entry\":0");
    task.menuEntry = 1;
    CHECK_CONTAINS(BuildTaskConf(task), "menu_entry=1\n");
    CHECK_CONTAINS(BuildTaskJson(task), "\"menu_entry\":1");
}

TEST(task_generation_is_written_to_both_contracts_and_json_without_changing_legacy_tasks) {
    using namespace seedrecover;
    RestoreTask task;
    CHECK_NOT_CONTAINS(BuildTaskConf(task), "task_id=");
    CHECK_NOT_CONTAINS(BuildRestoreLogText(task,"fixture-time"), "task_id=");
    task.taskId = CreateRestoreTaskId();
    CHECK_EQ(task.taskId.size(), 38u);
    CHECK(task.taskId != CreateRestoreTaskId());
    CHECK_CONTAINS(BuildTaskConf(task), "task_id=" + task.taskId + "\n");
    CHECK_CONTAINS(BuildRestoreLogText(task,"fixture-time"), "task_id=" + task.taskId + "\n");
    CHECK_CONTAINS(BuildTaskJson(task), "\"task_id\":\"" + task.taskId + "\"");
    std::string detail;
    CHECK(StagedContractsAgree(BuildTaskConf(task),BuildRestoreLogText(task,"fixture-time"),detail));
}

namespace {

struct ContractFixture {
    std::wstring root, prefix;
    bool ok = false;
    ContractFixture() {
        wchar_t cwd[32768]{};
        const DWORD n = GetCurrentDirectoryW(32768, cwd);
        if (!n || n >= 32768) return;
        const std::wstring temp = std::wstring(cwd) + L"\\temp";
        const std::wstring scratch = temp + L"\\scratch";
        CreateDirectoryW(temp.c_str(), nullptr);
        CreateDirectoryW(scratch.c_str(), nullptr);
        prefix = scratch + L"\\test-contract-io-";
        static unsigned sequence = 0;
        root = prefix + std::to_wstring(GetCurrentProcessId()) + L"-" +
               std::to_wstring(GetTickCount64()) + L"-" +
               std::to_wstring(++sequence);
        ok = CreateDirectoryW(root.c_str(), nullptr) != FALSE;
    }
    ~ContractFixture() {
        if (!ok || prefix.empty() || root.compare(0, prefix.size(), prefix) != 0)
            return;
        // The fixture only creates direct files; never recurse or follow links.
        WIN32_FIND_DATAW fd{};
        HANDLE h = FindFirstFileW((root + L"\\*").c_str(), &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
                const std::wstring path = root + L"\\" + fd.cFileName;
                SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_NORMAL);
                DeleteFileW(path.c_str());
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
        RemoveDirectoryW(root.c_str());
    }
    std::wstring Path(const wchar_t* name) const { return root + L"\\" + name; }
    std::wstring LogPath() const {
        WIN32_FIND_DATAW fd{};
        HANDLE h = FindFirstFileW(Path(L"_seedre*.log").c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) return {};
        const std::wstring path = Path(fd.cFileName);
        FindClose(h);
        return path;
    }
};

int FakeBcdExportRunner(const std::wstring&, const std::wstring& args,
                        std::string& out) {
    const std::wstring key = L"/export \"";
    const size_t p = args.find(key);
    if (p == std::wstring::npos) return 1;
    const size_t q = args.find(L'"', p + key.size());
    if (q == std::wstring::npos) return 1;
    const std::wstring path = args.substr(p + key.size(), q - p - key.size());
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return 1;
    const char data[] = "fake-bcd-export";
    DWORD wrote = 0;
    const BOOL ok = WriteFile(h, data, sizeof(data) - 1, &wrote, nullptr);
    CloseHandle(h);
    out = "exported";
    return ok && wrote == sizeof(data) - 1 ? 0 : 1;
}

}  // namespace

TEST(bcd_backup_saves_actual_store_and_distinguishes_missing_directory_and_collision) {
    using namespace seedrecover;
    ContractFixture f; CHECK(f.ok); if (!f.ok) return;
    const auto store = f.Path(L"BCD");
    std::string detail, log, text;
    CHECK(WriteStagedTextFile(store, "actual-store-before\n", detail));
    CHECK(BcdBackupStore(store, f.root, log));
    CHECK(BcdBackupStore(store, f.root, log)); // two distinct backups, neither overwritten
    WIN32_FIND_DATAW fd{}; int count = 0;
    HANDLE scan = FindFirstFileW(f.Path(L"BCD-store-*.bak").c_str(), &fd);
    CHECK(scan != INVALID_HANDLE_VALUE);
    if (scan != INVALID_HANDLE_VALUE) {
        do { ++count; CHECK(ReadStagedTextFile(f.Path(fd.cFileName), text, detail));
             CHECK_EQ(text, std::string("actual-store-before\n")); } while (FindNextFileW(scan, &fd));
        FindClose(scan);
    }
    CHECK_EQ(count, 2);
    CHECK(BcdBackupStore(f.Path(L"absent-BCD"), f.root, log));
    CHECK_CONTAINS(log, "no previous BCD store");
    // A directory is not a plain BCD store; backup semantics opens it but the
    // attribute check must refuse it. (A file pinned with share=0 can now be
    // read via SeBackupPrivilege + FILE_FLAG_BACKUP_SEMANTICS, which is the
    // whole point of the cold-backup fix.)
    const auto dirStore = f.Path(L"BCD-dir");
    CHECK(CreateDirectoryW(dirStore.c_str(), nullptr) != 0);
    log.clear();
    CHECK(!BcdBackupStore(dirStore, f.root, log));
    CHECK_CONTAINS(log, "not a plain file");
    CHECK(!BcdBackupStore(store, f.Path(L"BCD"), log)); // destination is a file
    CHECK(ReadStagedTextFile(store, text, detail));
    CHECK_EQ(text, std::string("actual-store-before\n"));
}

TEST(bcd_backup_falls_back_to_live_export_when_store_is_unreadable) {
    using namespace seedrecover;
    ContractFixture f; CHECK(f.ok); if (!f.ok) return;
    const auto store = f.Path(L"BCD");
    CHECK(CreateDirectoryW(store.c_str(), nullptr) != 0);
    BcdSetToolRunnerForTest(&FakeBcdExportRunner);
    std::string log;
    const bool ok = BcdBackupStoreOrExport(store, f.root, log);
    BcdSetToolRunnerForTest(nullptr);
    CHECK(ok);
    CHECK_CONTAINS(log, "not a plain file");
    CHECK_CONTAINS(log, "live BCD export OK");
}

TEST(contract_root_success_requires_matching_conf_and_discovery_log) {
    ContractFixture f;
    CHECK(f.ok);
    if (!f.ok) return;
    seedrecover::RestoreTask task;
    task.engine = "swap";
    task.imagePath = L"D:\\fixture.wim";
    task.imageSize = 1234;
    task.keepOld = true;
    std::string log, conf, discovery, detail;
    CHECK(seedrecover::WriteRestoreLogAtRoot(f.root, task, log));
    CHECK(seedrecover::ReadStagedTextFile(f.Path(L"restore-task.conf"), conf, detail));
    CHECK_EQ(conf, seedrecover::BuildTaskConf(task));
    const std::wstring path = f.LogPath();
    CHECK(!path.empty());
    CHECK(seedrecover::ReadStagedTextFile(path, discovery, detail));
    CHECK(seedrecover::StagedContractsAgree(conf, discovery, detail));
}

TEST(contract_root_locked_conf_must_not_report_success_or_publish_log) {
    ContractFixture f;
    CHECK(f.ok);
    if (!f.ok) return;
    std::string detail, log, text;
    CHECK(seedrecover::WriteStagedTextFile(f.Path(L"restore-task.conf"),
                                         "previous-conf\n", detail));
    HANDLE guard = CreateFileW(f.Path(L"restore-task.conf").c_str(),
                                GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    CHECK(guard != INVALID_HANDLE_VALUE);
    if (guard == INVALID_HANDLE_VALUE) return;
    const bool wrote = seedrecover::WriteRestoreLogAtRoot(
        f.root, seedrecover::RestoreTask{}, log);
    CloseHandle(guard);
    CHECK(!wrote);
    CHECK_CONTAINS(log, "target-root restore-task.conf FAIL");
    CHECK(f.LogPath().empty());
    CHECK(seedrecover::ReadStagedTextFile(f.Path(L"restore-task.conf"), text, detail));
    CHECK_EQ(text, std::string("previous-conf\n"));
}

TEST(contract_root_locked_old_log_prevents_ambiguous_task_publication) {
    ContractFixture f;
    CHECK(f.ok);
    if (!f.ok) return;
    std::string detail, log, text;
    CHECK(seedrecover::WriteStagedTextFile(f.Path(L"_seedre-old.log"),
                                         "previous-log\n", detail));
    HANDLE guard = CreateFileW(f.Path(L"_seedre-old.log").c_str(),
                                GENERIC_READ, FILE_SHARE_READ, nullptr,
                                OPEN_EXISTING, 0, nullptr);
    CHECK(guard != INVALID_HANDLE_VALUE);
    if (guard == INVALID_HANDLE_VALUE) return;
    const bool wrote = seedrecover::WriteRestoreLogAtRoot(
        f.root, seedrecover::RestoreTask{}, log);
    CloseHandle(guard);
    CHECK(!wrote);
    CHECK_CONTAINS(log, "remove old target contract FAIL");
    CHECK(seedrecover::ReadStagedTextFile(f.Path(L"_seedre-old.log"), text, detail));
    CHECK_EQ(text, std::string("previous-log\n"));
    CHECK(GetFileAttributesW(f.Path(L"restore-task.conf").c_str()) ==
          INVALID_FILE_ATTRIBUTES);
}
