#include "tiny_test.h"
#include "app/swapleft.h"
#include "common/version.h"
#include "app/staged_identity.h"
#include <windows.h>

TEST(old_system_without_record_is_not_automatic_garbage) {
    seedrecover::SwapLeftInfo old;
    old.oldWindows = true;
    old.rootIntact = true;
    old.rescueOk = true;
    old.ageHours = 1000;
    CHECK(seedrecover::DecideSwapLeftover(old).action ==
          seedrecover::SwapLeftAction::AskUndo);
}

TEST(old_system_record_keeps_choice_and_build_version) {
    using namespace seedrecover;
    CHECK(ParseOldSystemRecord("").choice == OldSystemChoice::Pending);
    CHECK_EQ(OldSystemDialogDefault(OldSystemRecord{}), 2);
    CHECK_EQ(OldSystemDialogDefault(ParseOldSystemRecord("")), 0);
    for (auto choice : {OldSystemChoice::Pending, OldSystemChoice::Keep,
            OldSystemChoice::KeepSilent, OldSystemChoice::Delete, OldSystemChoice::DeleteSelf}) {
        const auto text = BuildOldSystemRecord(choice, "1.0.0.44");
        const auto record = ParseOldSystemRecord(text);
        CHECK(record.choice == choice);
        CHECK_EQ(record.createdVersion, std::string("1.0.0.44"));
        CHECK_EQ(record.softwareVersion, std::string(SEEDRECOVER_VERSION));
        CHECK_CONTAINS(text, "# English:");
    }
    CHECK(ParseOldSystemRecord("state=delete\n").choice == OldSystemChoice::Invalid);
    CHECK(ParseOldSystemRecord(BuildOldSystemRecord(OldSystemChoice::Keep, "unknown") +
        "state=delete\n").choice == OldSystemChoice::Invalid);
    SwapLeftInfo i;
    i.rootIntact = true; i.oldWindows = true; i.keepOldMarker = true;
    i.oldRecord.choice = OldSystemChoice::KeepSilent;
    CHECK(DecideSwapLeftover(i).action == SwapLeftAction::Keep);
    i.oldRecord.choice = OldSystemChoice::Pending;
    CHECK(DecideSwapLeftover(i).action == SwapLeftAction::AskUndo);
    i.oldRecord.choice = OldSystemChoice::Invalid;
    CHECK(DecideSwapLeftover(i).action == SwapLeftAction::AskUndo);
}

TEST(old_system_real_record_roundtrip_and_no_fabricated_windows) {
    using namespace seedrecover;
    wchar_t cwd[32768]{};
    GetCurrentDirectoryW(32768, cwd);
    const auto root = std::wstring(cwd) + L"\\temp\\scratch\\old-record-" +
        std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64());
    CHECK(CreateDirectoryW(root.c_str(), nullptr) != FALSE);
    std::string error;
    CHECK(ReadOldSystemRecord(root).choice == OldSystemChoice::Missing);
    CHECK(!OldSystemFilesAvailable(root));
    CHECK(WriteOldSystemRecord(root, OldSystemChoice::KeepSilent, error));
    CHECK(ReadOldSystemRecord(root).choice == OldSystemChoice::KeepSilent);
    CHECK(GetFileAttributesW((root + L"\\Windows").c_str()) == INVALID_FILE_ATTRIBUTES);
    DeleteFileW((root + L"\\SeedRecover.txt").c_str());
    CreateDirectoryW((root + L"\\Windows").c_str(), nullptr);
    CHECK(WriteOldSystemRecord(root, OldSystemChoice::Pending, error, 0, 0, true));
    auto r = ReadOldSystemRecord(root);
    CHECK_EQ(r.createdVersion, std::string(SEEDRECOVER_VERSION));
    CHECK(WriteOldSystemRecord(root, OldSystemChoice::KeepSilent, error));
    CHECK(ReadOldSystemRecord(root).choice == OldSystemChoice::KeepSilent);
    CHECK(!OldSystemFilesAvailable(root));  // A record alone does not prove completeness.
    CreateDirectoryW((root + L"\\Windows\\System32").c_str(), nullptr);
    CreateDirectoryW((root + L"\\Windows\\System32\\config").c_str(), nullptr);
    CHECK(WriteStagedTextFile(root + L"\\Windows\\System32\\ntoskrnl.exe", "kernel", error));
    CHECK(WriteStagedTextFile(root + L"\\Windows\\System32\\winload.exe", "loader", error));
    CHECK(WriteStagedTextFile(root + L"\\Windows\\System32\\config\\SYSTEM", "hive", error));
    CHECK(OldSystemFilesAvailable(root));
    ExistingPathIdentity id;
    CHECK(ReadExistingPathIdentity(root, id, error));
    CHECK(!WriteOldSystemRecord(root, OldSystemChoice::Delete, error, id.volumeSerial, id.fileId + 1));
    CHECK(ReadOldSystemRecord(root).choice == OldSystemChoice::KeepSilent);
    const auto recordPath = root + L"\\Windows\\SeedRecover.txt";
    CHECK(SetFileAttributesW(recordPath.c_str(), FILE_ATTRIBUTE_READONLY));
    CHECK(!WriteOldSystemDeletionRecord(root, OldSystemChoice::Delete, error, id.volumeSerial, id.fileId+1));
    CHECK(ReadOldSystemRecord(root).choice == OldSystemChoice::KeepSilent);
    CHECK(WriteOldSystemDeletionRecord(root, OldSystemChoice::Delete, error, id.volumeSerial, id.fileId));
    CHECK(ReadOldSystemRecord(root).choice == OldSystemChoice::Delete);
    CHECK(OldSystemFilesAvailable(root)); // Only the record changed, not the old tree.
    SetFileAttributesW(recordPath.c_str(), FILE_ATTRIBUTE_NORMAL);
    DeleteFileW((root + L"\\Windows\\SeedRecover.txt").c_str());
    DeleteFileW((root + L"\\Windows\\System32\\ntoskrnl.exe").c_str());
    DeleteFileW((root + L"\\Windows\\System32\\winload.exe").c_str());
    DeleteFileW((root + L"\\Windows\\System32\\config\\SYSTEM").c_str());
    RemoveDirectoryW((root + L"\\Windows\\System32\\config").c_str());
    RemoveDirectoryW((root + L"\\Windows\\System32").c_str());
    RemoveDirectoryW((root + L"\\Windows").c_str());
    RemoveDirectoryW(root.c_str());
}
