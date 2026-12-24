#include "swapleft.h"
#include "staged_identity.h"
#include "common/version.h"
#include <windows.h>
#include <vector>

namespace seedrecover {
namespace {
// Bilingual on-disk record text is a contract, independent of the UI language.
const char* OldRecordText(const char* text) { return text; }
struct Handle {
    HANDLE h = INVALID_HANDLE_VALUE;
    explicit Handle(HANDLE value) : h(value) {}
    ~Handle() { if (h != INVALID_HANDLE_VALUE) CloseHandle(h); }
    bool ok() const { return h != INVALID_HANDLE_VALUE; }
};
HANDLE OpenDir(const std::wstring& path) {
    HANDLE h = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    BY_HANDLE_FILE_INFORMATION info{};
    if (h != INVALID_HANDLE_VALUE && GetFileInformationByHandle(h, &info) &&
        (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
        !(info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) return h;
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    return INVALID_HANDLE_VALUE;
}
const char* StateName(OldSystemChoice s) {
    switch (s) {
    case OldSystemChoice::Pending: return "pending";
    case OldSystemChoice::Keep: return "keep";
    case OldSystemChoice::KeepSilent: return "keep-no-prompt";
    case OldSystemChoice::Delete: return "delete";
    case OldSystemChoice::DeleteSelf: return "delete-and-self-delete";
    default: return "invalid";
    }
}
bool ReadText(const std::wstring& path, std::string& text) {
    Handle h(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
        OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    BY_HANDLE_FILE_INFORMATION info{};
    LARGE_INTEGER size{};
    if (!h.ok() || !GetFileInformationByHandle(h.h, &info) ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) ||
        !GetFileSizeEx(h.h, &size) || size.QuadPart < 0 || size.QuadPart > 4096) return false;
    text.assign(static_cast<size_t>(size.QuadPart), '\0');
    DWORD got = 0;
    return ReadFile(h.h, text.data(), static_cast<DWORD>(text.size()), &got, nullptr) &&
        got == text.size() && text.find('\0') == std::string::npos;
}
}

OldSystemRecord ParseOldSystemRecord(const std::string& text) {
    OldSystemRecord r;
    if (text.empty()) { r.choice = OldSystemChoice::Pending; return r; }
    r.choice = OldSystemChoice::Invalid;
    std::string state, format;
    if (!ReadUniqueStagedValue(text, "record_version", format) || format != "1" ||
        !ReadUniqueStagedValue(text, "state", state) ||
        !ReadUniqueStagedValue(text, "software_version", r.softwareVersion) ||
        r.softwareVersion.empty()) return r;
    ReadUniqueStagedValue(text, "created_version", r.createdVersion);
    if (r.createdVersion.empty()) r.createdVersion = "unknown";
    for (auto s : {OldSystemChoice::Pending, OldSystemChoice::Keep,
                  OldSystemChoice::KeepSilent, OldSystemChoice::Delete, OldSystemChoice::DeleteSelf})
        if (state == StateName(s)) r.choice = s;
    return r;
}

std::string BuildOldSystemRecord(OldSystemChoice choice, const std::string& createdVersion) {
    const char* cn = OldRecordText("未处理：首次使用请询问");
    const char* en = "Pending: ask on first use";
    switch (choice) {
    case OldSystemChoice::Keep: cn = OldRecordText("保留：下次使用仍提示"); en = "Keep: remind on next use"; break;
    case OldSystemChoice::KeepSilent: cn = OldRecordText("保留：以后不再提示，可在更多功能主动返回"); en = "Keep without reminders: return via More functions"; break;
    case OldSystemChoice::Delete: cn = OldRecordText("用户已选择永久删除旧系统"); en = "User approved permanent deletion of old system"; break;
    case OldSystemChoice::DeleteSelf: cn = OldRecordText("用户已选择删除旧系统后删除本程序"); en = "User approved old system deletion then program removal"; break;
    default: break;
    }
    // Comments are bilingual documentation, not translated UI or executable commands.
    return std::string("record_version=1\nstate=") + StateName(choice) +
        "\nsoftware_version=" SEEDRECOVER_VERSION "\ncreated_version=" +
        (createdVersion.find_first_of("\r\n=") == std::string::npos ? createdVersion : "unknown") +
        OldRecordText("\n# 中文：") + cn + "\n# English: " + en + "\n";
}

OldSystemRecord ReadOldSystemRecord(const std::wstring& oldRoot) {
    Handle old(OpenDir(oldRoot));
    if (!old.ok()) { OldSystemRecord r; r.choice = OldSystemChoice::Invalid; return r; }
    Handle win(OpenDir(oldRoot + L"\\Windows"));
    const auto base = oldRoot + (win.ok() ? L"\\Windows" : L"");
    auto path = base + L"\\SeedRecover.txt";
    if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) {
        // LEGACY：旧版标记名，只读识别；新写入一律用 SeedRecover.txt。
        const auto legacy = base + L"\\Nine" L"Restore.txt";
        if (GetFileAttributesW(legacy.c_str()) != INVALID_FILE_ATTRIBUTES)
            path = legacy;
    }
    const DWORD attrs = GetFileAttributesW(path.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES &&
        (GetLastError() == ERROR_FILE_NOT_FOUND || GetLastError() == ERROR_PATH_NOT_FOUND)) return {};
    std::string text;
    if (ReadText(path, text)) return ParseOldSystemRecord(text);
    OldSystemRecord r; r.choice = OldSystemChoice::Invalid; return r;
}

bool WriteOldSystemRecord(const std::wstring& oldRoot, OldSystemChoice choice,
                         std::string& detail, std::uint32_t volume,
                         std::uint64_t file, bool newlyCreated) {
    detail.clear();
    Handle old(OpenDir(oldRoot));
    BY_HANDLE_FILE_INFORMATION info{};
    if (!old.ok() || !GetFileInformationByHandle(old.h, &info) ||
        (file && (volume != info.dwVolumeSerialNumber || file !=
         ((static_cast<std::uint64_t>(info.nFileIndexHigh) << 32) | info.nFileIndexLow)))) {
        detail = "old tree inaccessible, linked, or generation changed";
        SetLastError(ERROR_INVALID_DATA); return false;
    }
    Handle win(OpenDir(oldRoot + L"\\Windows"));
    // Do not fabricate a Windows directory for a Users-only residue.
    const auto path = oldRoot + (win.ok() ? L"\\Windows\\SeedRecover.txt" : L"\\SeedRecover.txt");
    const DWORD attrs = GetFileAttributesW(path.c_str());
    if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))) {
        detail = "old-system record is not a regular file";
        SetLastError(ERROR_INVALID_DATA); return false;
    }
    std::string previous;
    const auto legacyPath = oldRoot + (win.ok() ? L"\\Windows\\Nine" L"Restore.txt" : L"\\Nine" L"Restore.txt");
    const bool readNew = ReadText(path, previous);
    if (!readNew &&
        GetFileAttributesW(legacyPath.c_str()) != INVALID_FILE_ATTRIBUTES)
        ReadText(legacyPath, previous);
    const auto record = !previous.empty() ? ParseOldSystemRecord(previous) : OldSystemRecord{};
    const auto text = BuildOldSystemRecord(choice, newlyCreated ? SEEDRECOVER_VERSION : record.createdVersion);
    // Exclusive unique temporary file: never overwrite/follow a planted .tmp link.
    const auto tmp = path + L"." + std::to_wstring(GetCurrentProcessId()) + L"." +
        std::to_wstring(GetTickCount64()) + L".tmp";
    bool ok = false;
    {
        Handle h(CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                            FILE_ATTRIBUTE_NORMAL, nullptr));
        DWORD wrote = 0;
        ok = h.ok() && WriteFile(h.h, text.data(), static_cast<DWORD>(text.size()), &wrote, nullptr) &&
            wrote == text.size() && FlushFileBuffers(h.h);
    }
    if (ok) ok = MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != FALSE;
    if (!ok) {
        const DWORD error = GetLastError();
        detail = "old-system record write failed err=" + std::to_string(error);
        DeleteFileW(tmp.c_str()); SetLastError(error); return false;
    }
    std::string actual;
    if (!ReadText(path, actual) || actual != text) { detail = "old-system record readback failed"; return false; }
    return true;
}

bool OldSystemFilesAvailable(const std::wstring& root) {
    Handle old(OpenDir(root)), win(OpenDir(root + L"\\Windows")),
        sys(OpenDir(root + L"\\Windows\\System32")),
        config(OpenDir(root + L"\\Windows\\System32\\config"));
    if (!old.ok() || !win.ok() || !sys.ok() || !config.ok()) return false;
    auto readable = [&](const wchar_t* rel) {
        Handle h(CreateFileW((root + rel).c_str(), GENERIC_READ, FILE_SHARE_READ,
            nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
        BY_HANDLE_FILE_INFORMATION info{}; char byte; DWORD got = 0;
        return h.ok() && GetFileInformationByHandle(h.h, &info) &&
            !(info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) &&
            ReadFile(h.h, &byte, 1, &got, nullptr) && got == 1;
    };
    return readable(L"\\Windows\\System32\\ntoskrnl.exe") &&
        readable(L"\\Windows\\System32\\config\\SYSTEM") &&
        (readable(L"\\Windows\\System32\\winload.exe") || readable(L"\\Windows\\System32\\winload.efi"));
}
bool WriteOldSystemDeletionRecord(const std::wstring& root, OldSystemChoice choice,
    std::string& detail, std::uint32_t volume, std::uint64_t file) {
    if (!file || (choice != OldSystemChoice::Delete && choice != OldSystemChoice::DeleteSelf)) {
        detail = "explicit generation-bound deletion choice required"; return false;
    }
    if (WriteOldSystemRecord(root, choice, detail, volume, file)) return true;
    if (GetLastError() != ERROR_ACCESS_DENIED) return false;
    if (!RepairOldSystemRecordAccess(root, volume, file, detail)) return false;
    // Permission repair is not approval or success. The state must still be
    // atomically published and read back on this exact directory generation.
    return WriteOldSystemRecord(root, choice, detail, volume, file);
}
} // namespace seedrecover
