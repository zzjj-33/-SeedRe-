#include "tiny_test.h"
#include "boot/resume.h"
#include "boot/bcd.h"
#include "boot/uefi.h"
#include "app/swapleft.h"
#include <string>
#include <windows.h>
#include <shellapi.h>
#include <map>

TEST(boot_variable_transaction_restores_all_touched_values_without_clobber) {
    using J = seedrecover::BootVariableJournal;
    std::map<std::wstring, J::Bytes> store = {{L"BootOrder", {1, 0, 2, 0}}, {L"Boot0001", {7}}};
    const auto original = store;
    bool failedWrite = false;
    J journal([&](const std::wstring& name, bool& exists, J::Bytes& b) {
        exists = store.count(name) != 0; b = exists ? store[name] : J::Bytes{}; return true;
    }, [&](const std::wstring& name, bool exists, const J::Bytes& b) {
        if (exists) store[name] = b; else store.erase(name);
        return !failedWrite;
    });
    CHECK(journal.Set(L"Boot0001", true, {8}));
    CHECK(journal.Set(L"Boot0003", true, {9}));
    CHECK(journal.Set(L"BootOrder", true, {3, 0, 1, 0, 2, 0}));
    failedWrite = true;
    CHECK(!journal.Set(L"BootNext", true, {3, 0})); // partial failure still wrote
    failedWrite = false;
    CHECK(journal.Rollback());
    CHECK(store == original);
    CHECK(journal.Set(L"Boot0001", true, {8}));
    store[L"Boot0001"] = {42}; // external writer
    CHECK(!journal.Rollback());
    CHECK(store[L"Boot0001"] == J::Bytes{42});
}

TEST(resume_cancel_and_partial_write_restore_the_original_state) {
    using seedrecover::ResumeBootTransaction;
    for (const bool failWrite : {false, true}) {
        int state = 42, before = -1;
        bool cancel = false;
        const int rc = ResumeBootTransaction([&] { before = state; return true; },
            [&] { state = 73; cancel = true; return !failWrite; },
            [&] { state = before; return true; }, [&] { return cancel; });
        CHECK_EQ(state, 42); CHECK_EQ(rc, failWrite ? 1 : 6);
    }
    bool wrote = false;
    CHECK_EQ(ResumeBootTransaction([] { return true; }, [&] { wrote = true; return true; },
        [] { return true; }, [] { return true; }), 6);
    CHECK(!wrote);
}

TEST(boot_journal_does_not_resurrect_an_option_with_a_known_broken_payload) {
    using J = seedrecover::BootVariableJournal; using B = J::Bytes;
    std::map<std::wstring, B> store = {{L"BootOrder", {2, 0, 1, 0}},
        {L"Boot0002", {7}}, {L"BootNext", {2, 0}}};
    J journal([&](const std::wstring& n, bool& exists, B& b) {
        exists = store.count(n) != 0; b = exists ? store[n] : B{}; return true;
    }, [&](const std::wstring& n, bool exists, const B& b) {
        if (exists) store[n] = b; else store.erase(n); return true;
    });
    CHECK(journal.Set(L"BootOrder", true, {1, 0}));
    CHECK(journal.Set(L"Boot0002", false, {}));
    CHECK(journal.Set(L"BootNext", false, {}));
    journal.RetireBrokenOption(L"Boot0002", 2);
    CHECK(journal.Rollback());
    CHECK_EQ(store.size(), size_t{1});
    CHECK(store[L"BootOrder"] == B({1, 0}));
}

TEST(uefi_production_variable_journal_restores_created_changed_and_deleted_variables) {
    using namespace seedrecover;
    using B = BootVariableJournal::Bytes;
    std::map<std::wstring, B> store = {{L"BootOrder", {1, 0, 2, 0}}, {L"Boot0001", {7}}, {L"Boot0002", {8}}};
    const auto original = store;
    bool failWrite = false, unreadable = false;
    UefiSetVariableAccessForTest([&](const std::wstring& n, bool& exists, B& b) {
        if (unreadable) return false;
        exists = store.count(n) != 0; b = exists ? store[n] : B{}; return true;
    }, [&](const std::wstring& n, bool exists, const B& b) {
        if (exists) store[n] = b; else store.erase(n); return !failWrite;
    });
    struct ResetAccess { ~ResetAccess() { UefiSetVariableAccessForTest({}, {}); } } reset;
    std::string log;
    {
        UefiBootTransaction txn(true, log); CHECK(txn.Ready());
        CHECK(UefiWriteVariableForTest(L"Boot0001", true, {42}));
        CHECK(UefiWriteVariableForTest(L"Boot0002", false, {}));
        CHECK(UefiWriteVariableForTest(L"Boot0003", true, {9}));
        CHECK(UefiWriteVariableForTest(L"BootOrder", true, {3, 0, 1, 0}));
        failWrite = true;
        CHECK(!UefiWriteVariableForTest(L"BootNext", true, {3, 0}));
        failWrite = false;
        CHECK(txn.Rollback()); CHECK(store == original);
    }
    {
        UefiBootTransaction txn(true, log); CHECK(txn.Ready());
        unreadable = true;
        CHECK(!UefiWriteVariableForTest(L"BootNext", true, {3, 0}));
        unreadable = false;
        CHECK(store == original);
        CHECK(UefiWriteVariableForTest(L"BootNext", true, {3, 0}));
        store[L"BootNext"] = {99, 0};
        CHECK(!txn.Rollback()); CHECK(store[L"BootNext"] == B({99, 0}));
    }
    UefiSetVariableAccessForTest({}, {});
    CHECK(!UefiWriteVariableForTest(L"BootNext", true, {3, 0})); // never falls back to host IO
}

namespace {
std::wstring sequence;
bool inlineSequence = false;
int ResumeRunner(const std::wstring&, const std::wstring& args, std::string& out) {
    if (args == L"/enum {bootmgr}") {
        out = "identifier {bootmgr}\n";
        if (!sequence.empty()) {
            out += "bootsequence ";
            for (wchar_t c : sequence) out += c == L' ' && !inlineSequence ? '\n' : static_cast<char>(c);
            out += '\n';
        }
        out += "timeout 10\n"; return 0;
    }
    if (args == L"/deletevalue {bootmgr} bootsequence") { sequence.clear(); return 0; }
    if (args.find(L"/bootsequence ") == 0) { sequence = args.substr(14); return 0; }
    return 1;
}
}

TEST(bcd_cancel_preserves_multi_entry_sequence_and_does_not_clobber_other_writer) {
    using namespace seedrecover;
    BcdSetToolRunnerForTest(ResumeRunner);
    const std::wstring a = L"{aaaaaaaa-aaaa-aaaa-aaaa-aaaaaaaaaaaa}";
    const std::wstring b = L"{bbbbbbbb-bbbb-bbbb-bbbb-bbbbbbbbbbbb}";
    const std::wstring armed = L"{cccccccc-cccc-cccc-cccc-cccccccccccc}";
    sequence = a + L" " + b;
    std::wstring before; std::string log;
    CHECK(BcdReadBootsequenceValues(before, log)); CHECK_EQ(before, sequence);
    inlineSequence = true;
    CHECK(BcdReadBootsequenceValues(before, log)); CHECK_EQ(before, sequence);
    inlineSequence = false;
    sequence = armed;
    CHECK(BcdRestoreBootsequenceValues(before, armed, log)); CHECK_EQ(sequence, before);
    sequence = b;
    CHECK(!BcdRestoreBootsequenceValues(before, armed, log)); CHECK_EQ(sequence, b);
    sequence = armed;
    CHECK(BcdRestoreBootsequenceValues(L"", armed, log)); CHECK(sequence.empty());
    BcdSetToolRunnerForTest(nullptr);
}

TEST(cleanup_job_cannot_delete_a_new_generation_or_another_directory) {
    using seedrecover::OldCleanupIdentityMatches;
    CHECK(OldCleanupIdentityMatches(L"C:\\~old", 123, 456, 123, 456, false));
    CHECK(!OldCleanupIdentityMatches(L"C:\\~old", 123, 456, 123, 789, false));
    CHECK(!OldCleanupIdentityMatches(L"C:\\~old", 123, 456, 999, 456, false));
    CHECK(!OldCleanupIdentityMatches(L"C:\\~old", 123, 456, 123, 456, true));
    CHECK(!OldCleanupIdentityMatches(L"C:\\Users", 123, 456, 123, 456, false));
    CHECK(!OldCleanupIdentityMatches(L"C:\\~old\\Users", 123, 456, 123, 456, false));
    CHECK(!OldCleanupIdentityMatches(L"C:\\~old", 0, 0, 0, 0, false));
}

TEST(cleanup_job_filename_and_nested_task_arguments_bind_the_generation) {
    using namespace seedrecover;
    CHECK(OldCleanupJobPathMatches(L"D:\\logs\\0000007b-00000000000001c8.conf", 123, 456));
    CHECK(!OldCleanupJobPathMatches(L"D:\\logs\\0000007b-00000000000001c8.conf", 123, 789));
    CHECK(!OldCleanupJobPathMatches(L"D:\\logs\\other.conf", 123, 456));
    const std::wstring worker = L"D:\\程序 文件\\SeedRecover.exe";
    const std::wstring job = L"D:\\程序 文件\\logs\\0000007b-00000000000001c8.conf";
    const auto action = CleanupQuoteArg(worker) + L" cleanup-old-job --job " + CleanupQuoteArg(job);
    int count = 0;
    auto args = CommandLineToArgvW((L"schtasks /tr " + CleanupQuoteArg(action)).c_str(), &count);
    CHECK(args != nullptr);
    if (!args) return;
    CHECK_EQ(count, 3); CHECK_EQ(std::wstring(args[2]), action);
    int workerCount = 0;
    auto inner = CommandLineToArgvW(args[2], &workerCount);
    CHECK(inner != nullptr);
    if (inner) {
        CHECK_EQ(workerCount, 4); CHECK_EQ(std::wstring(inner[0]), worker);
        CHECK_EQ(std::wstring(inner[3]), job); LocalFree(inner);
    }
    LocalFree(args);
}
