#include "tiny_test.h"
#include "../src/app/staged_identity.h"
#include "common/file_copy.h"
#include "app/swapleft.h"
#include "app/menu_remove.h"
#include "app/ops_internal.h"
#include "boot/grub.h"

#include <windows.h>
#include <winioctl.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <string>
#include <vector>

namespace {

using namespace seedrecover;
std::string OwnedConf(const std::string& id = "{11111111-1111-1111-1111-111111111111}");
std::string OwnedLog(const std::string& id = "{11111111-1111-1111-1111-111111111111}");

std::string Utf8(const std::wstring& w) {
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(),
                                    static_cast<int>(w.size()), nullptr, 0,
                                    nullptr, nullptr);
    std::string out(static_cast<size_t>(n), '\0');
    if (n) WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()),
                              out.data(), n, nullptr, nullptr);
    return out;
}

// Test-only recursive cleanup.  Reparse points are removed, never traversed.
// The caller verifies the absolute root lies in this process's scratch fixture.
void RemoveFixtureTree(const std::wstring& root) {
    const std::wstring accessRoot = root.compare(0, 4, L"\\\\?\\") == 0
        ? root : (root.compare(0, 2, L"\\\\") == 0
            ? L"\\\\?\\UNC\\" + root.substr(2) : L"\\\\?\\" + root);
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW((accessRoot + L"\\*").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L".."))
                continue;
            const std::wstring p = accessRoot + L"\\" + fd.cFileName;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))
                    RemoveFixtureTree(p);
                else
                    RemoveDirectoryW(p.c_str());
            } else {
                SetFileAttributesW(p.c_str(), FILE_ATTRIBUTE_NORMAL);
                DeleteFileW(p.c_str());
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryW(accessRoot.c_str());
}

struct Fixture {
    std::wstring root, relative, safePrefix;
    bool ok = false;
    Fixture() {
        wchar_t cwd[32768]{};
        const DWORD n = GetCurrentDirectoryW(32768, cwd);
        if (!n || n >= 32768) return;
        const std::wstring base = std::wstring(cwd) + L"\\temp\\scratch";
        CreateDirectoryW((std::wstring(cwd) + L"\\temp").c_str(), nullptr);
        CreateDirectoryW(base.c_str(), nullptr);
        static unsigned sequence = 0;
        relative = L"temp\\scratch\\test-staged-flow-" +
                   std::to_wstring(GetCurrentProcessId()) + L"-" +
                   std::to_wstring(GetTickCount64()) + L"-" +
                   std::to_wstring(++sequence);
        root = std::wstring(cwd) + L"\\" + relative;
        safePrefix = base + L"\\test-staged-flow-";
        ok = root.compare(0, safePrefix.size(), safePrefix) == 0 &&
             CreateDirectoryW(root.c_str(), nullptr) != FALSE;
    }
    ~Fixture() {
        if (ok && !root.empty() && !safePrefix.empty() &&
            root.compare(0, safePrefix.size(), safePrefix) == 0)
            RemoveFixtureTree(root);
    }
    std::wstring Path(const wchar_t* p) const { return root + L"\\" + p; }
    bool Dir(const wchar_t* rel) const {
        const std::wstring p = Path(rel);
        for (size_t i = root.size() + 1; i < p.size(); ++i)
            if (p[i] == L'\\') CreateDirectoryW(p.substr(0, i).c_str(), nullptr);
        if (CreateDirectoryW(p.c_str(), nullptr)) return true;
        return GetLastError() == ERROR_ALREADY_EXISTS;
    }
    bool Put(const wchar_t* rel, const std::string& data) const {
        const std::wstring p = Path(rel);
        for (size_t i = root.size() + 1; i < p.size(); ++i)
            if (p[i] == L'\\') CreateDirectoryW(p.substr(0, i).c_str(), nullptr);
        HANDLE h = CreateFileW(p.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) return false;
        DWORD wrote = 0;
        const bool result = WriteFile(h, data.data(), static_cast<DWORD>(data.size()),
                                      &wrote, nullptr) != FALSE &&
                            wrote == data.size() && FlushFileBuffers(h) != FALSE;
        CloseHandle(h);
        return result;
    }
    bool Junction(const wchar_t* name, const wchar_t* destination) const {
        if (!Dir(name)) return false;
        const std::wstring target = Path(destination);
        const std::wstring substitute = L"\\??\\" + target;
        struct Header {
            DWORD tag;
            WORD dataBytes, reserved;
            WORD substituteOffset, substituteBytes, printOffset, printBytes;
        };
        static_assert(sizeof(Header) == 16, "mount-point reparse header");
        const size_t pathBytes = (substitute.size() + target.size() + 2) *
                                 sizeof(wchar_t);
        std::vector<unsigned char> data(sizeof(Header) + pathBytes, 0);
        auto* hdr = reinterpret_cast<Header*>(data.data());
        hdr->tag = IO_REPARSE_TAG_MOUNT_POINT;
        hdr->dataBytes = static_cast<WORD>(pathBytes + 8);
        hdr->substituteBytes = static_cast<WORD>(substitute.size() * sizeof(wchar_t));
        hdr->printOffset = static_cast<WORD>((substitute.size() + 1) * sizeof(wchar_t));
        hdr->printBytes = static_cast<WORD>(target.size() * sizeof(wchar_t));
        std::memcpy(data.data() + sizeof(Header), substitute.c_str(),
                    (substitute.size() + 1) * sizeof(wchar_t));
        std::memcpy(data.data() + sizeof(Header) + hdr->printOffset,
                    target.c_str(), (target.size() + 1) * sizeof(wchar_t));
        HANDLE h = CreateFileW(Path(name).c_str(), GENERIC_WRITE, 0, nullptr,
                                OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT |
                                FILE_FLAG_BACKUP_SEMANTICS, nullptr);
        if (h == INVALID_HANDLE_VALUE) return false;
        DWORD returned = 0;
        const bool result = DeviceIoControl(
            h, FSCTL_SET_REPARSE_POINT, data.data(), static_cast<DWORD>(data.size()),
            nullptr, 0, &returned, nullptr) != FALSE;
        CloseHandle(h);
        return result;
    }
};

StagedImageMarker MarkerFor(const ExistingPathIdentity& image, int index = 1) {
    StagedImageMarker m;
    m.source = image;
    m.contentBytes = 8000000;  // intentionally unlike our tiny container fixture
    m.imageIndex = index;
    m.preparationKey = "keep_old=1\nuniversal=0\ndrivers=\ncomputer_name=";
    return m;
}

std::string ConfFor(const ExistingPathIdentity& image, const char* engine,
                    int index = 1, bool keepOld = true) {
    return std::string("action=restore\nengine=") + engine +
           "\nimage_path=" + Utf8(image.canonicalPath) +
           "\nimage_index=" + std::to_string(index) +
           "\nimage_size=" + std::to_string(image.fileBytes) +
           "\nkeep_old=" + (keepOld ? "1" : "0") +
           "\ntarget_offset=1048576\ntarget_size=107374182400\n";
}

bool AddStagedWindows(const Fixture& f) {
    return f.Put(L"~new\\Windows\\System32\\winload.exe", "fixture-loader") &&
           f.Put(L"~new\\Windows\\System32\\ntoskrnl.exe", "fixture-kernel") &&
           f.Put(L"~new\\Windows\\System32\\config\\SYSTEM", "fixture-hive");
}

// Win32 progress callbacks are stdcall on x86 (x64 hides this distinction).
DWORD CALLBACK RacingCopyWriter(LARGE_INTEGER, LARGE_INTEGER, LARGE_INTEGER,
    LARGE_INTEGER, DWORD, DWORD, HANDLE, HANDLE, LPVOID data) {
    const auto& path = *static_cast<std::wstring*>(data);
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr,
                           CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        DWORD n = 0; WriteFile(h, "old-backup", 10, &n, nullptr); CloseHandle(h);
    }
    return PROGRESS_CONTINUE;
}
DWORD CALLBACK CancelCopy(LARGE_INTEGER, LARGE_INTEGER, LARGE_INTEGER,
    LARGE_INTEGER, DWORD, DWORD, HANDLE, HANDLE, LPVOID) { return PROGRESS_CANCEL; }

}  // namespace

TEST(image_copy_publish_race_and_cancel_never_overwrite_existing_backup) {
    Fixture f;
    CHECK(f.ok); CHECK(f.Dir(L"dest")); CHECK(f.Put(L"image.wim", std::string(1 << 20, 'N')));
    const auto final = f.Path(L"dest\\image.wim");
    std::wstring competing = final, output;
    DWORD error = 0;
    CHECK(CopyFileUnique(f.Path(L"image.wim"), f.Path(L"dest"), RacingCopyWriter,
                          &competing, output, error));
    CHECK(output != final);
    std::string content, detail;
    CHECK(ReadStagedTextFile(final, content, detail)); CHECK_EQ(content, "old-backup");
    CHECK(!CopyFileUnique(f.Path(L"image.wim"), f.Path(L"dest"), CancelCopy,
                           nullptr, output, error));
    CHECK(output.empty()); CHECK_EQ(error, static_cast<DWORD>(ERROR_REQUEST_ABORTED));
    CHECK(ReadStagedTextFile(final, content, detail)); CHECK_EQ(content, "old-backup");
    CHECK(!CopyFileUnique(f.Path(L"missing.wim"), f.Path(L"dest"), nullptr,
                           nullptr, output, error));
    CHECK(ReadStagedTextFile(final, content, detail)); CHECK_EQ(content, "old-backup");
}

TEST(reuse_checks_actual_key_files_and_separates_failed_driver_preparation) {
    Fixture f; CHECK(f.ok); CHECK(f.Put(L"source.wim", "source-container"));
    ExistingPathIdentity image; std::string detail;
    CHECK(ReadExistingPathIdentity(f.Path(L"source.wim"), image, detail));
    const auto marker = MarkerFor(image);
    CHECK(AddStagedWindows(f));
    CHECK(f.Put(L"~new\\.zj-done", BuildStagedImageMarker(marker, "2026-01-01")));
    auto inspect = [&] { return InspectStagedPreparation(f.Path(L"~new"), image, 1,
        marker.contentBytes, marker.preparationKey, detail); };
    CHECK(inspect() == PreparationState::Reusable);
    CHECK(f.Put(L"~new\\.zj-universal-failed", "driver failure"));
    CHECK(inspect() == PreparationState::NeedsPreparation);
    CHECK(DeleteFileW(f.Path(L"~new\\Windows\\System32\\config\\SYSTEM").c_str()));
    CHECK(inspect() == PreparationState::Invalid);
    CHECK(AddStagedWindows(f));
    CHECK(f.Put(L"~new\\Windows\\System32\\ntoskrnl.exe", ""));
    CHECK(inspect() == PreparationState::Invalid);
    CHECK(InspectStagedPreparation(f.Path(L"~new"), image, 2, marker.contentBytes,
        marker.preparationKey, detail) == PreparationState::Invalid);
}

TEST(staged_path_identity_resolves_aliases_and_relative_paths) {
    Fixture f;
    CHECK(f.ok);
    if (!f.ok) return;
    CHECK(f.Put(L"actual\\image.wim", "fixture-image"));
    CHECK(f.Junction(L"alias", L"actual"));
    ExistingPathIdentity original, alias, relative, extended, target;
    std::string detail;
    CHECK(ReadExistingPathIdentity(f.Path(L"actual\\image.wim"), original, detail));
    CHECK(ReadExistingPathIdentity(f.Path(L"alias\\image.wim"), alias, detail));
    CHECK(ReadExistingPathIdentity(f.relative + L"\\actual\\image.wim", relative,
                                   detail));
    CHECK(ReadExistingPathIdentity(L"\\\\?\\" + f.Path(L"actual\\image.wim"),
                                   extended, detail));
    CHECK(ReadExistingPathIdentity(f.Path(L"actual"), target, detail));
    CHECK(SameImageIdentity(original, alias));
    CHECK(SameImageIdentity(original, relative));
    CHECK(SameImageIdentity(original, extended));
    CHECK(ComparePathVolumes(alias, target) == PathVolumeRelation::Same);
    CHECK_EQ(alias.canonicalPath, original.canonicalPath);
    CHECK(!ReadExistingPathIdentity(f.Path(L"missing.wim"), alias, detail));
    CHECK(ComparePathVolumes(alias, target) == PathVolumeRelation::Unknown);
    ExistingPathIdentity different = target;
    different.volumeGuidPath = L"\\\\?\\Volume{00000000-0000-0000-0000-000000000001}";
    CHECK(ComparePathVolumes(original, different) == PathVolumeRelation::Different);
}

TEST(staged_paths_separate_file_access_from_contract_spelling) {
    const std::wstring dos = L"D:\\images\\system.wim";
    const std::wstring extended = L"\\\\?\\" + dos;
    CHECK_EQ(StagedFileAccessPath(extended), extended);
    CHECK_EQ(NormalizeResolvedPath(extended), dos);
    CHECK_EQ(NormalizeResolvedPath(L"D:/images/system.wim"), dos);
    CHECK_EQ(NormalizeResolvedPath(extended).substr(3), L"images\\system.wim");

    const std::wstring unc = L"\\\\server\\share\\system.wim";
    const std::wstring extendedUnc = L"\\\\?\\UNC\\server\\share\\system.wim";
    CHECK_EQ(StagedFileAccessPath(extendedUnc), extendedUnc);
    CHECK_EQ(NormalizeResolvedPath(extendedUnc), unc);
    const std::wstring longDos = L"D:\\" + std::wstring(MAX_PATH, L'x') + L"\\a.wim";
    CHECK_EQ(StagedFileAccessPath(longDos), L"\\\\?\\" + longDos);
    CHECK_EQ(NormalizeResolvedPath(StagedFileAccessPath(longDos)), longDos);
    const std::wstring longUnc = L"\\\\server\\share\\" +
                                 std::wstring(MAX_PATH, L'x') + L"\\a.wim";
    CHECK_EQ(StagedFileAccessPath(longUnc), L"\\\\?\\UNC\\" + longUnc.substr(2));
    CHECK_EQ(NormalizeResolvedPath(StagedFileAccessPath(longUnc)), longUnc);
    const std::wstring volume =
        L"\\\\?\\Volume{00000000-0000-0000-0000-000000000001}\\a.wim";
    CHECK_EQ(StagedFileAccessPath(volume), volume);
    CHECK_EQ(NormalizeResolvedPath(volume), volume);
}

TEST(staged_long_path_identity_remains_openable_and_contract_readable) {
    Fixture f;
    CHECK(f.ok);
    if (!f.ok) return;
    // Create with explicit extended paths, independently of the helper under test.
    std::wstring dir = L"\\\\?\\" + f.root;
    bool dirsOk = true;
    for (unsigned i = 0; i < 5; ++i) {
        dir += L"\\" + std::wstring(50, static_cast<wchar_t>(L'a' + i));
        if (!CreateDirectoryW(dir.c_str(), nullptr)) { dirsOk = false; break; }
    }
    CHECK(dirsOk);
    if (!dirsOk) return;
    const std::wstring path = dir + L"\\image.wim";
    CHECK(path.size() > MAX_PATH);
    std::string detail;
    CHECK(WriteStagedTextFile(path, "long-path-container", detail));
    ExistingPathIdentity image, reopened, fromContract;
    CHECK(ReadExistingPathIdentity(path, image, detail));
    CHECK_EQ(image.canonicalPath, NormalizeResolvedPath(path));
    CHECK(image.accessPath.compare(0, 4, L"\\\\?\\") == 0);
    // Same Win32 open used by the quick precheck; no library/real WIM needed.
    HANDLE h = CreateFileW(image.accessPath.c_str(), GENERIC_READ, FILE_SHARE_READ,
                            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    CHECK(h != INVALID_HANDLE_VALUE);
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    CHECK(ReadExistingPathIdentity(image.accessPath, reopened, detail));
    CHECK(SameImageIdentity(image, reopened));
    CHECK(ReadExistingPathIdentity(image.canonicalPath, fromContract, detail));
    CHECK(SameImageIdentity(image, fromContract));
    CHECK(CheckStagedDataAtRoot(f.root, ConfFor(image, "block"), detail) ==
          StagedDataState::Ready);
    CHECK(AddStagedWindows(f));
    CHECK(WriteStagedTextFile(f.Path(L"~new\\.zj-done"),
                              BuildStagedImageMarker(MarkerFor(image),
                                                      "2026-11-10 12:34:56"),
                              detail));
    CHECK(CheckStagedDataAtRoot(f.root, ConfFor(image, "swap") + "esp_index=2\n",
                                detail) == StagedDataState::Ready);
}

TEST(staged_marker_binds_source_index_and_preparation_options) {
    Fixture f;
    CHECK(f.ok);
    if (!f.ok) return;
    CHECK(f.Put(L"a.wim", "aaaa-same-length"));
    CHECK(f.Put(L"b.wim", "bbbb-same-length"));
    ExistingPathIdentity a, b;
    std::string detail;
    CHECK(ReadExistingPathIdentity(f.Path(L"a.wim"), a, detail));
    CHECK(ReadExistingPathIdentity(f.Path(L"b.wim"), b, detail));
    CHECK_EQ(a.fileBytes, b.fileBytes);
    const StagedImageMarker expected = MarkerFor(a);
    const std::string text = BuildStagedImageMarker(expected, "2026-11-10 12:34:56");
    CHECK(text.find("content=8000000 time=2026-11-10 12:34:56\n") == 0);
    StagedImageMarker marker;
    CHECK(ParseStagedImageMarker(text, marker, detail));
    CHECK(StagedMarkerMatches(marker, a, 1, expected.contentBytes,
                              expected.preparationKey));
    CHECK(!StagedMarkerMatches(marker, b, 1, expected.contentBytes,
                               expected.preparationKey));
    CHECK(!StagedMarkerMatches(marker, a, 2, expected.contentBytes,
                               expected.preparationKey));
    CHECK(!StagedMarkerMatches(marker, a, 1, expected.contentBytes,
                               "keep_old=0"));
    CHECK(!StagedMarkerMatches(marker, a, 1, expected.contentBytes + 1,
                               expected.preparationKey));
    CHECK(!ParseStagedImageMarker("content=8000000 time=2026-11-10 12:34:56\n",
                                  marker, detail));
    std::string unknownVersion = text;
    const size_t version = unknownVersion.find("identity_version=1");
    CHECK(version != std::string::npos);
    if (version != std::string::npos) {
        unknownVersion.replace(version, std::strlen("identity_version=1"),
                                "identity_version=2");
        CHECK(!ParseStagedImageMarker(unknownVersion, marker, detail));
    }
    CHECK(!ParseStagedImageMarker(text + "image_index=2\n", marker, detail));
    std::string overflow = text;
    const size_t id = overflow.find("image_file_id=");
    CHECK(id != std::string::npos);
    if (id != std::string::npos) {
        const size_t end = overflow.find('\n', id);
        overflow.replace(id, end - id, "image_file_id=18446744073709551616");
        CHECK(!ParseStagedImageMarker(overflow, marker, detail));
    }
    CHECK(!ParseStagedImageMarker(text.substr(0, text.size() / 2), marker, detail));
}

TEST(staged_marker_rejects_replaced_or_changed_same_length_file) {
    Fixture f;
    CHECK(f.ok);
    if (!f.ok) return;
    CHECK(f.Put(L"image.wim", "first-image"));
    CHECK(f.Put(L"replacement.wim", "other-image"));
    ExistingPathIdentity original, replacement, changed;
    std::string detail;
    CHECK(ReadExistingPathIdentity(f.Path(L"image.wim"), original, detail));
    const StagedImageMarker marker = MarkerFor(original);
    CHECK(MoveFileExW(f.Path(L"replacement.wim").c_str(), f.Path(L"image.wim").c_str(),
                      MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != FALSE);
    CHECK(ReadExistingPathIdentity(f.Path(L"image.wim"), replacement, detail));
    CHECK_EQ(original.fileBytes, replacement.fileBytes);
    CHECK(!StagedMarkerMatches(marker, replacement, 1, marker.contentBytes,
                               marker.preparationKey));
    HANDLE h = CreateFileW(f.Path(L"image.wim").c_str(), FILE_WRITE_ATTRIBUTES,
                            FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    CHECK(h != INVALID_HANDLE_VALUE);
    if (h != INVALID_HANDLE_VALUE) {
        const std::uint64_t later = replacement.lastWriteTime + 10000000ull;
        FILETIME ft{static_cast<DWORD>(later), static_cast<DWORD>(later >> 32)};
        CHECK(SetFileTime(h, nullptr, nullptr, &ft) != FALSE);
        CloseHandle(h);
    }
    CHECK(ReadExistingPathIdentity(f.Path(L"image.wim"), changed, detail));
    CHECK(!SameImageIdentity(replacement, changed));
}

TEST(staged_evidence_io_preserves_existing_file_on_publish_failure) {
    Fixture f;
    CHECK(f.ok);
    if (!f.ok) return;
    const std::wstring path = f.Path(L".zj-done");
    std::string detail, text;
    CHECK(WriteStagedTextFile(path, "old-evidence\n", detail));
    HANDLE guard = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ,
                                nullptr, OPEN_EXISTING, 0, nullptr);
    CHECK(guard != INVALID_HANDLE_VALUE);
    if (guard == INVALID_HANDLE_VALUE) return;
    CHECK(!WriteStagedTextFile(path, "replacement-evidence\n", detail));
    CloseHandle(guard);
    CHECK(ReadStagedTextFile(path, text, detail));
    CHECK_EQ(text, std::string("old-evidence\n"));
    CHECK(GetFileAttributesW((path + L".tmp").c_str()) == INVALID_FILE_ATTRIBUTES);
    CHECK(f.Put(L"empty", ""));
    CHECK(!ReadStagedTextFile(f.Path(L"empty"), text, detail));
    CHECK(text.empty());
    CHECK(f.Put(L"too-large", std::string((256u << 10) + 1, 'x')));
    CHECK(!ReadStagedTextFile(f.Path(L"too-large"), text, detail));
    CHECK(f.Put(L"nul-data.bin", std::string("a\0b", 3)));
    CHECK(!ReadStagedTextFile(f.Path(L"nul-data.bin"), text, detail));
    guard = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0,
                        nullptr);
    CHECK(guard != INVALID_HANDLE_VALUE);
    if (guard != INVALID_HANDLE_VALUE) {
        CHECK(!ReadStagedTextFile(path, text, detail));
        CHECK(text.empty());
        CloseHandle(guard);
    }
    CHECK(ReadStagedTextFile(path, text, detail));
    CHECK_EQ(text, std::string("old-evidence\n"));
}

TEST(pending_marker_keeps_full_image_path_and_reports_locked_publication) {
    Fixture f; CHECK(f.ok); if (!f.ok) return;
    const auto path = f.Path(L"pending-restore.txt");
    const std::wstring image = L"D:\\" + std::wstring(1200, L'a') + L".esd";
    std::string detail, text;
    CHECK(seedrecover::WritePendingRestoreMarker(path, L"C", image, detail));
    CHECK(seedrecover::ReadStagedTextFile(path, text, detail));
    CHECK_CONTAINS(text, std::string(1200, 'a') + ".esd\n");
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ,
        nullptr, OPEN_EXISTING, 0, nullptr);
    CHECK(h != INVALID_HANDLE_VALUE);
    if (h == INVALID_HANDLE_VALUE) return;
    CHECK(!seedrecover::WritePendingRestoreMarker(path, L"D", L"new.wim", detail));
    CloseHandle(h);
    std::string after;
    CHECK(seedrecover::ReadStagedTextFile(path, after, detail));
    CHECK_EQ(after, text);
}

TEST(recovery_archive_management_lists_generations_without_deleting_or_following_links) {
    Fixture f; CHECK(f.ok); if (!f.ok) return;
    CHECK(f.Put(L".zj-rollback\\old-20261113-100000-7\\Users\\keep.txt", "protected-data"));
    CHECK(f.Put(L".zj-trash\\old-20261112-100000\\Users\\keep.txt", "legacy-data"));
    CHECK(f.Dir(L".zj-trash\\new-20261113-100000"));
    CHECK(f.Dir(L"outside"));
    CHECK(f.Junction(L".zj-rollback\\linked", L"outside"));
    const auto listed = seedrecover::RecoveryArchiveFoldersAtRoot(f.root);
    CHECK_EQ(listed.size(), size_t{2});
    for (const auto& p : listed) CHECK(p.find(L"old-2026") != std::wstring::npos);
    CHECK(GetFileAttributesW(f.Path(L".zj-rollback\\old-20261113-100000-7\\Users\\keep.txt").c_str()) != INVALID_FILE_ATTRIBUTES);
    CHECK(GetFileAttributesW(f.Path(L".zj-trash\\old-20261112-100000\\Users\\keep.txt").c_str()) != INVALID_FILE_ATTRIBUTES);
    CHECK(seedrecover::RecoveryArchiveFoldersAtRoot(L"").empty());
    CHECK(f.Put(L"~old\\Users\\profile.txt", "current-old"));
    CHECK_EQ(seedrecover::RecoveryArchiveFoldersAtRoot(f.root).size(), size_t{3});
    CHECK(f.Put(L"~old\\SeedRecover.txt", "state=keep-no-prompt\n"));
    CHECK_EQ(seedrecover::RecoveryArchiveFoldersAtRoot(f.root).size(), size_t{3});
    CHECK(GetFileAttributesW(f.Path(L"~old\\Users\\profile.txt").c_str()) != INVALID_FILE_ATTRIBUTES);
}

TEST(cleanup_unrelated_log_needs_only_read_access) {
    Fixture f; CHECK(f.ok); if (!f.ok) return;
    CHECK(f.Put(L"restore-task.conf", OwnedConf()));
    CHECK(f.Put(L"_seedre-own.log", OwnedLog()));
    CHECK(f.Put(L"_seedre-foreign.log", OwnedLog("another-task")));
    HANDLE h = CreateFileW(f.Path(L"_seedre-foreign.log").c_str(), GENERIC_READ,
        FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    CHECK(h != INVALID_HANDLE_VALUE);
    std::string log;
    const auto result = DeleteOwnedTaskContractsAtRoot(f.root, OwnedConf(), log);
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    CHECK(result == OwnedTaskCleanup::Removed);
    CHECK(GetFileAttributesW(f.Path(L"_seedre-foreign.log").c_str()) != INVALID_FILE_ATTRIBUTES);
}

TEST(cleanup_same_generation_changed_content_is_not_complete) {
    Fixture f; CHECK(f.ok); if (!f.ok) return;
    CHECK(f.Put(L"restore-task.conf", OwnedConf()));
    CHECK(f.Put(L"_seedre-own.log", OwnedLog()));
    std::string log;
    const auto result = DeleteOwnedTaskContractsAtRoot(f.root, OwnedConf(), log, [&] {
        auto changed = OwnedLog();
        changed.replace(changed.find("image_index=1"), 13, "image_index=2");
        CHECK(f.Put(L"_seedre-late.log", changed));
        return true;
    });
    CHECK(result != OwnedTaskCleanup::Removed);
    CHECK(GetFileAttributesW(f.Path(L"_seedre-late.log").c_str()) != INVALID_FILE_ATTRIBUTES);
}

TEST(noformat_removes_plain_files_but_reports_real_failures) {
    Fixture f; CHECK(f.ok); if (!f.ok) return;
    CHECK(f.Put(L"plain.txt", "old"));
    CHECK(f.Put(L"folder\\nested.txt", "old"));
    std::string log;
    CHECK_EQ(PrepareTargetVolume(f.root + L"\\", 0, false, log, nullptr), 0);
    CHECK(GetFileAttributesW(f.Path(L"plain.txt").c_str()) == INVALID_FILE_ATTRIBUTES);
    CHECK(GetFileAttributesW(f.Path(L"folder").c_str()) == INVALID_FILE_ATTRIBUTES);
    CHECK(f.Put(L"locked.txt", "must-not-overwrite"));
    HANDLE h = CreateFileW(f.Path(L"locked.txt").c_str(), GENERIC_READ,
        FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    CHECK(h != INVALID_HANDLE_VALUE);
    CHECK(PrepareTargetVolume(f.root + L"\\", 0, false, log, nullptr) < 0);
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
}

TEST(rollback_preserves_whole_old_tree_on_destination_conflict) {
    Fixture f; CHECK(f.ok); if (!f.ok) return;
    CHECK(f.Put(L"~old\\Windows\\original.txt", "system"));
    CHECK(f.Put(L"~old\\Users\\profile.txt", "profile"));
    CHECK(f.Put(L"Windows\\partial.txt", "partial-new"));
    std::string log;
    RollbackPreservedOld(f.root + L"\\", log);
    CHECK(GetFileAttributesW(f.Path(L"~old\\Windows\\original.txt").c_str()) != INVALID_FILE_ATTRIBUTES);
    CHECK(GetFileAttributesW(f.Path(L"~old\\Users\\profile.txt").c_str()) != INVALID_FILE_ATTRIBUTES);
    CHECK(GetFileAttributesW(f.Path(L"Users").c_str()) == INVALID_FILE_ATTRIBUTES);
    CHECK(DeleteFileW(f.Path(L"Windows\\partial.txt").c_str()) != FALSE);
    CHECK(RemoveDirectoryW(f.Path(L"Windows").c_str()) != FALSE);
    RollbackPreservedOld(f.root + L"\\", log);
    CHECK(GetFileAttributesW(f.Path(L"Windows\\original.txt").c_str()) != INVALID_FILE_ATTRIBUTES);
    CHECK(GetFileAttributesW(f.Path(L"Users\\profile.txt").c_str()) != INVALID_FILE_ATTRIBUTES);
    CHECK(GetFileAttributesW(f.Path(L"~old").c_str()) == INVALID_FILE_ATTRIBUTES);
}

TEST(boot_deployment_preserves_foreign_menu) {
    Fixture f; CHECK(f.ok); if (!f.ok) return;
    const std::string foreign = "title Third-party menu\nchainloader /bootmgr\n";
    CHECK(f.Put(L"menu.lst", foreign));
    std::string log, actual, detail;
    CHECK(!WriteMenuLst(f.root + L"\\", log));
    CHECK(ReadStagedTextFile(f.Path(L"menu.lst"), actual, detail));
    CHECK_EQ(actual, foreign);
}

TEST(menu_lst_marks_persistent_and_temporary_entry_kind) {
    Fixture f; CHECK(f.ok); if (!f.ok) return;
    std::string log, text, detail;
    CHECK(WriteMenuLst(f.root + L"\\", log));
    CHECK(ReadStagedTextFile(f.Path(L"menu.lst"), text, detail));
    CHECK_CONTAINS(text, " zjentry=menu\n");
    CHECK(WriteMenuLst(f.root + L"\\", log, /*temporary=*/true));
    CHECK(ReadStagedTextFile(f.Path(L"menu.lst"), text, detail));
    CHECK_CONTAINS(text, " zjentry=temp\n");
}

TEST(retry_keeps_format_name_and_windows_driver_preparation_options) {
    using namespace seedrecover;
    RetryPreparationOptions out; std::string why;
    CHECK(ReadRetryPreparationOptions("target_mode=keep\nnew_computer_name=WIN10\n"
        "windows_universal=1\nwindows_driver_dir=D:\\Drivers\n", "", out, why));
    CHECK_EQ(out.targetMode, std::string("keep"));
    CHECK_EQ(out.computerName, std::wstring(L"WIN10"));
    CHECK_EQ(out.driverDir, std::wstring(L"D:\\Drivers")); CHECK(out.universal);
    CHECK(ReadRetryPreparationOptions("engine=swap\n", "keep_old=1\nuniversal=1\n"
        "drivers=D:\\OldDrivers\ncomputer_name=\n", out, why));
    CHECK(out.universal); CHECK_EQ(out.driverDir, std::wstring(L"D:\\OldDrivers"));
    CHECK(ReadRetryPreparationOptions("engine=block\n", "", out, why));
    CHECK_EQ(out.targetMode, std::string("format")); CHECK(!out.universal);
    CHECK(!ReadRetryPreparationOptions("target_mode=keep\ntarget_mode=format\n", "", out, why));
    CHECK(!ReadRetryPreparationOptions("target_mode=unknown\n", "", out, why));
}

TEST(staged_data_check_separates_expanded_and_container_sizes) {
    Fixture f;
    CHECK(f.ok);
    if (!f.ok) return;
    CHECK(f.Put(L"image.wim", "tiny-container"));
    CHECK(AddStagedWindows(f));
    ExistingPathIdentity image;
    std::string detail;
    CHECK(ReadExistingPathIdentity(f.Path(L"image.wim"), image, detail));
    const StagedImageMarker marker = MarkerFor(image);
    CHECK(marker.contentBytes != image.fileBytes);
    const std::wstring markerPath = f.Path(L"~new\\.zj-done");
    const std::string evidence = BuildStagedImageMarker(marker, "2026-11-10 12:34:56");
    CHECK(WriteStagedTextFile(markerPath, evidence, detail));
    CHECK(CheckStagedDataAtRoot(f.root, ConfFor(image, "swap"), detail) ==
          StagedDataState::Ready);
    CHECK(CheckStagedDataAtRoot(f.root, ConfFor(image, "swap", 2), detail) ==
          StagedDataState::MissingNew);
    CHECK(CheckStagedDataAtRoot(f.root, ConfFor(image, "swap") +
                                "esp_index=0\nesp_index=2\n", detail) ==
          StagedDataState::InvalidContract);
    CHECK(CheckStagedDataAtRoot(f.root, ConfFor(image, "swap") +
                                "ea_index=invalid\n", detail) ==
          StagedDataState::InvalidContract);
    CHECK(f.Put(L"replacement.wim", "next-container"));
    CHECK(MoveFileExW(f.Path(L"replacement.wim").c_str(), f.Path(L"image.wim").c_str(),
                      MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != FALSE);
    CHECK(CheckStagedDataAtRoot(f.root, ConfFor(image, "swap") + "esp_index=2\n",
                                detail) == StagedDataState::InvalidContract);
    CHECK(DeleteFileW(f.Path(L"image.wim").c_str()) != FALSE);
    CHECK(CheckStagedDataAtRoot(f.root, ConfFor(image, "swap"), detail) ==
          StagedDataState::Ready);  // source is not needed for an ordinary A task
    CHECK(CheckStagedDataAtRoot(f.root, ConfFor(image, "swap") + "esp_index=2\n",
                                detail) == StagedDataState::InvalidContract);
    CHECK(f.Put(L"~new\\.zj-universal-failed", "failed"));
    CHECK(CheckStagedDataAtRoot(f.root, ConfFor(image, "swap"), detail) ==
          StagedDataState::MissingNew);
    CHECK(DeleteFileW(f.Path(L"~new\\.zj-universal-failed").c_str()) != FALSE);
    CHECK(DeleteFileW(f.Path(L"~new\\Windows\\System32\\config\\SYSTEM").c_str()) != FALSE);
    CHECK(CheckStagedDataAtRoot(f.root, ConfFor(image, "swap"), detail) ==
          StagedDataState::MissingNew);
    std::string after;
    CHECK(ReadStagedTextFile(markerPath, after, detail));
    CHECK_EQ(after, evidence);  // diagnosis never consumes the marker
}

TEST(staged_data_check_binds_preservation_intent_across_interrupted_restage) {
    Fixture f;
    CHECK(f.ok);
    if (!f.ok) return;
    CHECK(f.Put(L"image.wim", "container"));
    CHECK(AddStagedWindows(f));
    ExistingPathIdentity image;
    std::string detail;
    CHECK(ReadExistingPathIdentity(f.Path(L"image.wim"), image, detail));
    const std::string preserveConf = ConfFor(image, "swap");
    const std::string discardConf = ConfFor(image, "swap", 1, false);
    StagedImageMarker marker = MarkerFor(image);
    const std::wstring markerPath = f.Path(L"~new\\.zj-done");
    auto publish = [&]() {
        return WriteStagedTextFile(markerPath,
            BuildStagedImageMarker(marker, "2026-11-10 12:34:56"), detail);
    };
    CHECK(publish());
    CHECK(CheckStagedDataAtRoot(f.root, preserveConf, detail) == StagedDataState::Ready);
    CHECK(CheckStagedDataAtRoot(f.root, discardConf, detail) == StagedDataState::MissingNew);
    marker.preparationKey = "keep_old=0\nuniversal=0\ndrivers=\ncomputer_name=";
    CHECK(publish());
    // The new marker exists, but the older keep-old contract is still on disk.
    CHECK(CheckStagedDataAtRoot(f.root, preserveConf, detail) == StagedDataState::MissingNew);
    CHECK(CheckStagedDataAtRoot(f.root, discardConf, detail) == StagedDataState::Ready);
    CHECK(CheckStagedDataAtRoot(f.root, discardConf + "keep_old=0\n", detail) ==
          StagedDataState::InvalidContract);
    std::string invalidConf = discardConf;
    const size_t keepAt = invalidConf.find("keep_old=0\n");
    invalidConf.replace(keepAt, std::strlen("keep_old=0\n"), "keep_old=invalid\n");
    CHECK(CheckStagedDataAtRoot(f.root, invalidConf, detail) == StagedDataState::InvalidContract);
    invalidConf = discardConf;
    invalidConf.erase(keepAt, std::strlen("keep_old=0\n"));
    CHECK(CheckStagedDataAtRoot(f.root, invalidConf, detail) == StagedDataState::InvalidContract);
    marker.preparationKey += "\nkeep_old=0";
    CHECK(publish());
    CHECK(CheckStagedDataAtRoot(f.root, discardConf, detail) == StagedDataState::MissingNew);
    marker.preparationKey = "universal=0\ndrivers=\ncomputer_name=";
    CHECK(publish());
    CHECK(CheckStagedDataAtRoot(f.root, discardConf, detail) == StagedDataState::MissingNew);
}

TEST(staged_data_check_handles_block_returnold_and_unreadable_evidence) {
    Fixture f;
    CHECK(f.ok);
    if (!f.ok) return;
    CHECK(f.Put(L"image.wim", "container"));
    ExistingPathIdentity image;
    std::string detail;
    CHECK(ReadExistingPathIdentity(f.Path(L"image.wim"), image, detail));
    CHECK(CheckStagedDataAtRoot(f.root, ConfFor(image, "block"), detail) ==
          StagedDataState::Ready);
    CHECK(GetFileAttributesW(f.Path(L"~new").c_str()) == INVALID_FILE_ATTRIBUTES);
    CHECK(f.Dir(L"~old\\Windows"));
    const std::string undo = "action=returnold\nengine=swap\n";
    CHECK(CheckStagedDataAtRoot(f.root, undo, detail) == StagedDataState::InvalidContract);
    CHECK(f.Put(L"~old\\Windows\\System32\\winload.exe", "loader"));
    CHECK(f.Put(L"~old\\Windows\\System32\\ntoskrnl.exe", "kernel"));
    CHECK(f.Put(L"~old\\Windows\\System32\\config\\SYSTEM", "registry"));
    CHECK(CheckStagedDataAtRoot(f.root, undo, detail) == StagedDataState::Ready);
    CHECK(CheckStagedDataAtRoot(f.root, "action=returnold\nengine=block\n", detail) ==
          StagedDataState::InvalidContract);
    CHECK(CheckStagedDataAtRoot(f.root, ConfFor(image, "unknown"), detail) ==
          StagedDataState::InvalidContract);
    CHECK(CheckStagedDataAtRoot(f.root, ConfFor(image, "block") + "engine=swap\n",
                                detail) == StagedDataState::InvalidContract);
    CHECK(CheckStagedDataAtRoot(f.root, ConfFor(image, "swap"), detail) ==
          StagedDataState::MissingNew);
    CHECK(f.Put(L"~new\\.zj-done", "content=123 time=old-marker\n"));
    CHECK(CheckStagedDataAtRoot(f.root, ConfFor(image, "swap"), detail) ==
          StagedDataState::MissingNew);
    CHECK(GetFileAttributesW(f.Path(L"~new\\.zj-done").c_str()) != INVALID_FILE_ATTRIBUTES);
    CHECK(DeleteFileW(f.Path(L"image.wim").c_str()) != FALSE);
    CHECK(CheckStagedDataAtRoot(f.root, ConfFor(image, "block"), detail) ==
          StagedDataState::InvalidContract);
    CHECK(CheckStagedDataAtRoot(f.root, undo, detail) == StagedDataState::Ready);
    CHECK(DeleteFileW(f.Path(L"~old\\Windows\\System32\\ntoskrnl.exe").c_str()));
    CHECK(CheckStagedDataAtRoot(f.root, undo, detail) == StagedDataState::InvalidContract);
    CHECK(f.Put(L"~old\\Windows\\System32\\ntoskrnl.exe", ""));
    CHECK(CheckStagedDataAtRoot(f.root, undo, detail) == StagedDataState::InvalidContract);
    CHECK(GetFileAttributesW(f.Path(L"~old\\Windows\\System32\\config\\SYSTEM").c_str()) != INVALID_FILE_ATTRIBUTES);
}

TEST(staged_continue_rejects_missing_empty_and_locked_kernel_without_deleting_data) {
    Fixture f;
    CHECK(f.Put(L"image.wim", "container"));
    ExistingPathIdentity image;
    std::string detail;
    CHECK(ReadExistingPathIdentity(f.Path(L"image.wim"), image, detail));
    CHECK(AddStagedWindows(f));
    CHECK(f.Put(L"~new\\.zj-done", BuildStagedImageMarker(MarkerFor(image), "2026-11-14")));
    const auto conf = ConfFor(image, "swap");
    CHECK(CheckStagedDataAtRoot(f.root, conf, detail) == StagedDataState::Ready);
    CHECK(DeleteFileW(f.Path(L"~new\\Windows\\System32\\ntoskrnl.exe").c_str()));
    CHECK(CheckStagedDataAtRoot(f.root, conf, detail) == StagedDataState::MissingNew);
    CHECK(f.Put(L"~new\\Windows\\System32\\ntoskrnl.exe", ""));
    CHECK(CheckStagedDataAtRoot(f.root, conf, detail) == StagedDataState::MissingNew);
    CHECK(f.Put(L"~new\\Windows\\System32\\ntoskrnl.exe", "kernel"));
    HANDLE lock = CreateFileW(f.Path(L"~new\\Windows\\System32\\ntoskrnl.exe").c_str(),
        GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    CHECK(lock != INVALID_HANDLE_VALUE);
    CHECK(CheckStagedDataAtRoot(f.root, conf, detail) == StagedDataState::MissingNew);
    if (lock != INVALID_HANDLE_VALUE) CloseHandle(lock);
    CHECK(CheckStagedDataAtRoot(f.root, conf, detail) == StagedDataState::Ready);
    CHECK(GetFileAttributesW(f.Path(L"image.wim").c_str()) != INVALID_FILE_ATTRIBUTES);
    CHECK(GetFileAttributesW(f.Path(L"~new\\.zj-done").c_str()) != INVALID_FILE_ATTRIBUTES);
}

TEST(staged_contract_pair_requires_complete_matching_fields) {
    ExistingPathIdentity image;
    image.canonicalPath = L"D:\\fixture-image.wim";
    image.fileBytes = 123;
    const std::string conf = ConfFor(image, "swap");
    std::string log = conf;
    size_t pos = log.find("target_offset=");
    log.replace(pos, std::strlen("target_offset="), "target_part_offset=");
    pos = log.find("target_size=");
    log.replace(pos, std::strlen("target_size="), "target_part_size=");
    std::string detail;
    CHECK(StagedContractsAgree(conf, log, detail));
    CHECK(!StagedContractsAgree(conf, log + "image_index=2\n", detail));
    CHECK(!StagedContractsAgree(conf, "action=restore\n", detail));
    CHECK(!StagedContractsAgree(conf + "keep_old=0\n", log, detail));
}

TEST(staged_preserve_intent_and_pending_boot_age_are_explicit) {
    for (bool keep : {false, true})
        for (bool preserve : {false, true})
            for (bool format : {false, true}) {
                const auto policy = ResolveInPlacePreservePolicy(keep, preserve, format);
                CHECK_EQ(policy.preserveOld, keep || preserve);
                CHECK_EQ(policy.formatTarget, format && !(keep || preserve));
            }
    constexpr std::uint64_t second = 10000000ull;
    constexpr std::uint64_t boot = 100000ull * second;
    const std::uint64_t now = boot + 600 * second;
    CHECK(ClassifyPendingBootAge(boot + 300 * second, now, 600000) ==
          PendingBootAge::ThisBoot);
    CHECK(ClassifyPendingBootAge(boot - 300 * second, now, 600000) ==
          PendingBootAge::EarlierBoot);
    CHECK(ClassifyPendingBootAge(0, now, 600000) == PendingBootAge::Unknown);
    CHECK(ClassifyPendingBootAge(now + second, now, 600000) == PendingBootAge::Unknown);
    CHECK(ClassifyPendingBootAge(boot, now, 600000) == PendingBootAge::Unknown);
    CHECK(ClassifyPendingBootAge(boot, now, UINT64_MAX) == PendingBootAge::Unknown);
}

TEST(menu_binding_delete_verifies_actual_files_and_keeps_locked_files_and_directories) {
    Fixture f; CHECK(f.ok); if (!f.ok) return;
    std::string log;
    CHECK(f.Put(L"restore-task.conf", "task"));
    const auto path = f.Path(L"restore-task.conf");
    HANDLE lock = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    CHECK(lock != INVALID_HANDLE_VALUE);
    CHECK(!DeleteMenuBindingFile(path, log));
    CHECK(GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES);
    if (lock != INVALID_HANDLE_VALUE) CloseHandle(lock);
    CHECK(SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_READONLY));
    CHECK(DeleteMenuBindingFile(path, log));
    CHECK(GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES);
    CHECK(DeleteMenuBindingFile(path, log)); // already absent
    CHECK(f.Dir(L"not-a-binding"));
    CHECK(!DeleteMenuBindingFile(f.Path(L"not-a-binding"), log));
    CHECK(GetFileAttributesW(f.Path(L"not-a-binding").c_str()) != INVALID_FILE_ATTRIBUTES);
}

namespace {
std::string OwnedConf(const std::string& id) {
    return (id.empty() ? std::string() : "task_id=" + id + "\n") +
        "action=restore\nengine=swap\nimage_path=D:/image.wim\nimage_index=1\nimage_size=20\n"
        "keep_old=0\ntarget_offset=1048576\ntarget_size=107374182400\n";
}
std::string OwnedLog(const std::string& id) {
    return (id.empty() ? std::string() : "task_id=" + id + "\n") +
        "action=restore\nengine=swap\nimage_path=D:/image.wim\nimage_index=1\nimage_size=20\n"
        "keep_old=0\ntarget_part_offset=1048576\ntarget_part_size=107374182400\n";
}
}
TEST(menu_empty_binding_can_be_snapshotted_and_conditionally_removed_without_authorizing_target_cleanup) {
    Fixture f; CHECK(f.ok); if (!f.ok) return;
    const auto path = f.Path(L"restore-task.conf");
    std::string text = "stale", detail, log;
    CHECK(ReadMenuBindingSnapshot(path, text, detail) == MenuBindingRead::Missing);
    CHECK(text.empty());
    CHECK(f.Put(L"restore-task.conf", ""));
    CHECK(ReadMenuBindingSnapshot(path, text, detail) == MenuBindingRead::Readable);
    CHECK(text.empty());
    CHECK(DeleteOwnedTaskContractsAtRoot(f.root, text, log) == OwnedTaskCleanup::Failed);
    CHECK(GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES);
    CHECK(f.Put(L"restore-task.conf", OwnedConf()));
    CHECK(!DeleteMenuBindingFileIfMatches(path, "", log));
    CHECK(ReadMenuBindingSnapshot(path, text, detail) == MenuBindingRead::Readable);
    CHECK_EQ(text, OwnedConf());
    CHECK(f.Put(L"restore-task.conf", ""));
    HANDLE lock = CreateFileW(path.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    CHECK(lock != INVALID_HANDLE_VALUE);
    CHECK(ReadMenuBindingSnapshot(path, text, detail) == MenuBindingRead::Failed);
    CHECK(!DeleteMenuBindingFileIfMatches(path, "", log));
    if (lock != INVALID_HANDLE_VALUE) CloseHandle(lock);
    CHECK(SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_READONLY));
    CHECK(DeleteMenuBindingFileIfMatches(path, "", log));
    CHECK(GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES);
    CHECK(f.Dir(L"real")); CHECK(f.Put(L"real\\restore-task.conf", ""));
    CHECK(f.Junction(L"alias", L"real"));
    CHECK(ReadMenuBindingSnapshot(f.Path(L"alias\\restore-task.conf"), text, detail) == MenuBindingRead::Failed);
    CHECK(!DeleteMenuBindingFileIfMatches(f.Path(L"alias\\restore-task.conf"), "", log));
    CHECK(GetFileAttributesW(f.Path(L"real\\restore-task.conf").c_str()) != INVALID_FILE_ATTRIBUTES);
}
TEST(menu_empty_discovery_log_is_kept_without_blocking_the_confirmed_task_removal) {
    for (const std::string& id : {std::string(), std::string("new-task")}) {
        Fixture f; CHECK(f.ok); if (!f.ok) return;
        CHECK(f.Put(L"restore-task.conf", OwnedConf(id)));
        CHECK(f.Put(L"_seedre-own.log", OwnedLog(id)));
        CHECK(f.Put(L"_seedre-empty.log", ""));
        std::string log;
        CHECK(DeleteOwnedTaskContractsAtRoot(f.root, OwnedConf(id), log) == OwnedTaskCleanup::Removed);
        CHECK(GetFileAttributesW(f.Path(L"restore-task.conf").c_str()) == INVALID_FILE_ATTRIBUTES);
        CHECK(GetFileAttributesW(f.Path(L"_seedre-own.log").c_str()) == INVALID_FILE_ATTRIBUTES);
        WIN32_FILE_ATTRIBUTE_DATA data{};
        CHECK(GetFileAttributesExW(f.Path(L"_seedre-empty.log").c_str(), GetFileExInfoStandard, &data));
        CHECK_EQ(data.nFileSizeHigh, 0u); CHECK_EQ(data.nFileSizeLow, 0u);
    }
}
TEST(menu_task_cleanup_deletes_only_the_bound_generation_and_is_idempotent) {
    Fixture f; CHECK(f.ok); if (!f.ok) return;
    CHECK(f.Put(L"restore-task.conf", OwnedConf()));
    CHECK(f.Put(L"_seedre-own.log", OwnedLog()));
    CHECK(f.Put(L"_seedre-foreign.log", OwnedLog("another-task")));
    CHECK(f.Put(L"~old\\user-file.txt", "old system must survive"));
    CHECK(f.Put(L"other-part\\restore-task.conf", "other partition must survive"));
    std::string log, text, detail;
    CHECK(DeleteOwnedTaskContractsAtRoot(f.root, OwnedConf(), log) == OwnedTaskCleanup::Removed);
    CHECK(GetFileAttributesW(f.Path(L"restore-task.conf").c_str()) == INVALID_FILE_ATTRIBUTES);
    CHECK(GetFileAttributesW(f.Path(L"_seedre-own.log").c_str()) == INVALID_FILE_ATTRIBUTES);
    CHECK(ReadStagedTextFile(f.Path(L"_seedre-foreign.log"), text, detail)); CHECK_EQ(text, OwnedLog("another-task"));
    CHECK(ReadStagedTextFile(f.Path(L"~old\\user-file.txt"), text, detail)); CHECK_EQ(text, "old system must survive");
    CHECK(ReadStagedTextFile(f.Path(L"other-part\\restore-task.conf"), text, detail)); CHECK_EQ(text, "other partition must survive");
    CHECK(DeleteOwnedTaskContractsAtRoot(f.root, OwnedConf(), log) == OwnedTaskCleanup::Preserved);
    CHECK(DeleteFileW(f.Path(L"_seedre-foreign.log").c_str()));
    CHECK(DeleteOwnedTaskContractsAtRoot(f.root, OwnedConf(), log) == OwnedTaskCleanup::Removed);
}
TEST(menu_task_cleanup_locks_and_rechecks_before_any_destructive_step) {
    Fixture f; CHECK(f.ok); if (!f.ok) return;
    const auto conf = f.Path(L"restore-task.conf"), taskLog = f.Path(L"_seedre-own.log");
    CHECK(f.Put(L"restore-task.conf", OwnedConf())); CHECK(f.Put(L"_seedre-own.log", OwnedLog()));
    HANDLE lock = CreateFileW(taskLog.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    CHECK(lock != INVALID_HANDLE_VALUE);
    std::string log;
    CHECK(DeleteOwnedTaskContractsAtRoot(f.root, OwnedConf(), log) == OwnedTaskCleanup::Failed);
    CHECK(GetFileAttributesW(conf.c_str()) != INVALID_FILE_ATTRIBUTES);
    if (lock != INVALID_HANDLE_VALUE) CloseHandle(lock);
    CHECK(DeleteOwnedTaskContractsAtRoot(f.root, OwnedConf(), log, [&] {
        HANDLE changed = CreateFileW(conf.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            nullptr, CREATE_ALWAYS, 0, nullptr);
        CHECK(changed == INVALID_HANDLE_VALUE); if (changed != INVALID_HANDLE_VALUE) CloseHandle(changed);
        return false; // independent target identity changed
    }) == OwnedTaskCleanup::Failed);
    CHECK(GetFileAttributesW(taskLog.c_str()) != INVALID_FILE_ATTRIBUTES);
    CHECK(SetFileAttributesW(conf.c_str(), FILE_ATTRIBUTE_READONLY));
    CHECK(SetFileAttributesW(taskLog.c_str(), FILE_ATTRIBUTE_READONLY));
    CHECK(DeleteOwnedTaskContractsAtRoot(f.root, OwnedConf(), log) == OwnedTaskCleanup::Removed);
}
TEST(menu_task_cleanup_does_not_report_success_when_the_same_task_log_appears_during_cleanup) {
    Fixture f; CHECK(f.ok); if (!f.ok) return;
    CHECK(f.Put(L"restore-task.conf", OwnedConf())); CHECK(f.Put(L"_seedre-own.log", OwnedLog()));
    std::string log, content, detail;
    CHECK(DeleteOwnedTaskContractsAtRoot(f.root, OwnedConf(), log, [&] {
        CHECK(f.Put(L"_seedre-late.log", OwnedLog())); // independent writer, after the initial snapshot
        return true;
    }) == OwnedTaskCleanup::Failed);
    CHECK(ReadStagedTextFile(f.Path(L"_seedre-late.log"), content, detail));
    CHECK_EQ(content, OwnedLog()); // do not blindly delete newly created files
}
TEST(menu_task_cleanup_new_foreign_generation_is_preserved_without_blocking_owned_removal) {
    Fixture f; CHECK(f.ok); if (!f.ok) return;
    CHECK(f.Put(L"restore-task.conf", OwnedConf())); CHECK(f.Put(L"_seedre-own.log", OwnedLog()));
    std::string log, content, detail;
    CHECK(DeleteOwnedTaskContractsAtRoot(f.root, OwnedConf(), log, [&] {
        CHECK(f.Put(L"_seedre-other.log", OwnedLog("other-generation")));
        return true;
    }) == OwnedTaskCleanup::Removed);
    CHECK(ReadStagedTextFile(f.Path(L"_seedre-other.log"), content, detail));
    CHECK_EQ(content, OwnedLog("other-generation"));
}
TEST(menu_task_cleanup_preserves_replacement_legacy_ambiguity_and_ancestor_junctions) {
    Fixture f; CHECK(f.ok); if (!f.ok) return;
    std::string log;
    CHECK(f.Put(L"restore-task.conf", OwnedConf("replacement"))); CHECK(f.Put(L"_seedre-own.log", OwnedLog("replacement")));
    CHECK(DeleteOwnedTaskContractsAtRoot(f.root, OwnedConf(), log) == OwnedTaskCleanup::Preserved);
    CHECK(f.Put(L"restore-task.conf", OwnedConf(""))); CHECK(f.Put(L"_seedre-own.log", OwnedLog("")));
    CHECK(DeleteOwnedTaskContractsAtRoot(f.root, OwnedConf(""), log) == OwnedTaskCleanup::Removed);
    CHECK(f.Put(L"restore-task.conf", OwnedConf(""))); CHECK(f.Put(L"_seedre-own.log", OwnedLog("")));
    CHECK(f.Put(L"_seedre-duplicate.log", OwnedLog("")));
    CHECK(DeleteOwnedTaskContractsAtRoot(f.root, OwnedConf(""), log) == OwnedTaskCleanup::Preserved);
    CHECK(f.Dir(L"actual")); CHECK(f.Put(L"actual\\restore-task.conf", OwnedConf()));
    CHECK(f.Put(L"actual\\_seedre-own.log", OwnedLog())); CHECK(f.Junction(L"alias", L"actual"));
    CHECK(DeleteOwnedTaskContractsAtRoot(f.Path(L"alias"), OwnedConf(), log) == OwnedTaskCleanup::Failed);
    CHECK(!DeleteMenuBindingFile(f.Path(L"alias\\restore-task.conf"), log));
    CHECK(!DeleteMenuBindingFileIfMatches(f.Path(L"actual\\restore-task.conf"), OwnedConf("other"), log));
    CHECK(GetFileAttributesW(f.Path(L"actual\\restore-task.conf").c_str()) != INVALID_FILE_ATTRIBUTES);
    CHECK(DeleteMenuBindingFile(f.Path(L"missing-parent\\restore-task.conf"), log));
    CHECK(DeleteMenuBindingFileIfMatches(f.Path(L"missing-parent\\restore-task.conf"), OwnedConf(), log));
}
TEST(staged_cleanup_checks_all_present_source_and_preparation_options_without_requiring_key_files) {
    Fixture f; CHECK(f.ok); if (!f.ok) return;
    CHECK(f.Put(L"image.wim", "source")); ExistingPathIdentity image; std::string detail;
    CHECK(ReadExistingPathIdentity(f.Path(L"image.wim"), image, detail));
    auto marker = MarkerFor(image);
    const auto conf = ConfFor(image,"swap") + "new_computer_name=\nwindows_universal=0\nwindows_driver_dir=\n";
    CHECK(StagedPreparationMatchesContract(marker, conf, detail));
    for (const auto& key : {"keep_old", "new_computer_name", "windows_universal", "windows_driver_dir"}) {
        auto changed = conf;
        const auto begin = changed.find(std::string(key) + '=');
        const auto end = changed.find('\n', begin);
        changed.replace(begin, end-begin, std::string(key) + "=OTHER");
        CHECK(!StagedPreparationMatchesContract(marker, changed, detail));
        CHECK(!StagedPreparationMatchesContract(marker, conf + key + "=0\n", detail));
    }
    marker.imageIndex = 2; CHECK(!StagedPreparationMatchesContract(marker, conf, detail));
    marker.imageIndex = 1; marker.source.fileBytes++; CHECK(!StagedPreparationMatchesContract(marker, conf, detail));
}

TEST(staged_contract_generation_is_additive_but_mixed_or_duplicate_generations_are_rejected) {
    std::string detail;
    CHECK(StagedContractsAgree(OwnedConf(), OwnedLog(), detail));
    CHECK(StagedContractsAgree(OwnedConf(""), OwnedLog(""), detail));
    CHECK(!StagedContractsAgree(OwnedConf(), OwnedLog("replacement"), detail));
    CHECK(!StagedContractsAgree(OwnedConf(), OwnedLog(""), detail));
    CHECK(!StagedContractsAgree(OwnedConf(""), OwnedLog(), detail));
    CHECK(!StagedContractsAgree(OwnedConf() + "task_id=duplicate\n", OwnedLog(), detail));
}
