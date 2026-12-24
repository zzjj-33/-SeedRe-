#include "menu_remove.h"
#include "staged_identity.h"
#include <memory>
#include <vector>
#include <windows.h>
#include "../common/i18n.h"

namespace seedrecover {
namespace {
struct PinnedHandles {
    std::vector<HANDLE> values;
    ~PinnedHandles() { for (auto h : values) CloseHandle(h); }
    bool PinDirectories(const std::wstring& root) {
        // Only local absolute DOS paths, including the long-path spelling.
        const auto path = NormalizeResolvedPath(root);
        if (path.size() < 3 || path[1] != L':' || path[2] != L'\\') return false;
        for (size_t end = 3;;) {
            auto part = path.substr(0, end);
            HANDLE h = CreateFileW(StagedFileAccessPath(part).c_str(), FILE_READ_ATTRIBUTES,
                FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
            if (h == INVALID_HANDLE_VALUE) return false;
            values.push_back(h);
            BY_HANDLE_FILE_INFORMATION info{};
            if (!GetFileInformationByHandle(h, &info) ||
                !(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
                (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) return false;
            if (end >= path.size()) return true;
            const auto next = path.find(L'\\', end + (end == 3 ? 0 : 1));
            end = next == std::wstring::npos ? path.size() : next;
            if (end == 3) end = path.size();
        }
    }
};
struct PinnedText {
    HANDLE handle = INVALID_HANDLE_VALUE;
    std::wstring path;
    std::string text;
    BY_HANDLE_FILE_INFORMATION info{};
    bool deleteAccess = false;
    ~PinnedText() { if (handle != INVALID_HANDLE_VALUE) CloseHandle(handle); }
    bool Open(const std::wstring& name, bool allowEmpty = false, bool removeAccess = true) {
        path = StagedFileAccessPath(name);
        deleteAccess = removeAccess;
        handle = CreateFileW(path.c_str(), GENERIC_READ | FILE_READ_ATTRIBUTES | (removeAccess ? DELETE : 0),
            FILE_SHARE_READ | (removeAccess ? 0 : FILE_SHARE_DELETE), nullptr, OPEN_EXISTING,
            FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
        if (handle == INVALID_HANDLE_VALUE || !GetFileInformationByHandle(handle, &info) ||
            (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) ||
            info.nFileSizeHigh || (!allowEmpty && !info.nFileSizeLow) || info.nFileSizeLow > (256u << 10)) return false;
        text.resize(info.nFileSizeLow);
        if (text.empty()) return true;
        DWORD bytes = 0;
        return ReadFile(handle, text.data(), static_cast<DWORD>(text.size()), &bytes, nullptr) &&
            bytes == text.size() && text.find('\0') == std::string::npos;
    }
    bool Remove() {
        if (!deleteAccess) {
            HANDLE upgraded = ReOpenFile(handle, GENERIC_READ | FILE_READ_ATTRIBUTES | DELETE,
                FILE_SHARE_READ | FILE_SHARE_DELETE, FILE_FLAG_OPEN_REPARSE_POINT);
            if (upgraded == INVALID_HANDLE_VALUE) return false;
            CloseHandle(handle); handle = upgraded; deleteAccess = true;
        }
        if (info.dwFileAttributes & FILE_ATTRIBUTE_READONLY) {
            if (info.nNumberOfLinks != 1) return false;
            HANDLE attr = ReOpenFile(handle, FILE_WRITE_ATTRIBUTES | FILE_READ_ATTRIBUTES,
                FILE_SHARE_READ | FILE_SHARE_DELETE, FILE_FLAG_OPEN_REPARSE_POINT);
            if (attr == INVALID_HANDLE_VALUE) return false;
            FILE_BASIC_INFO basic{};
            bool ok = GetFileInformationByHandleEx(attr, FileBasicInfo, &basic, sizeof(basic)) != FALSE;
            if (ok) {
                basic.FileAttributes &= ~FILE_ATTRIBUTE_READONLY;
                if (!basic.FileAttributes) basic.FileAttributes = FILE_ATTRIBUTE_NORMAL;
                ok = SetFileInformationByHandle(attr, FileBasicInfo, &basic, sizeof(basic)) != FALSE;
            }
            CloseHandle(attr);
            if (!ok) return false;
        }
        FILE_DISPOSITION_INFO disposition{TRUE};
        if (!SetFileInformationByHandle(handle, FileDispositionInfo, &disposition, sizeof(disposition))) return false;
        CloseHandle(handle); handle = INVALID_HANDLE_VALUE;
        const auto attributes = GetFileAttributesW(path.c_str());
        const DWORD error = GetLastError();
        return attributes == INVALID_FILE_ATTRIBUTES &&
            (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND);
    }
};
} // namespace

MenuBindingRead ReadMenuBindingSnapshot(const std::wstring& path,
    std::string& text, std::string& detail) {
    text.clear(); detail.clear();
    const auto attr = GetFileAttributesW(StagedFileAccessPath(path).c_str());
    const DWORD error = GetLastError();
    if (attr == INVALID_FILE_ATTRIBUTES && (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND))
        return MenuBindingRead::Missing;
    PinnedHandles dirs;
    if (!dirs.PinDirectories(path.substr(0, path.find_last_of(L"\\/")))) {
        detail = "menu binding ancestor unreadable/linked";
        return MenuBindingRead::Failed;
    }
    PinnedText file;
    if (!file.Open(path, true, false)) {
        const DWORD error = GetLastError();
        if (file.handle == INVALID_HANDLE_VALUE && (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND))
            return MenuBindingRead::Missing;
        detail = "menu binding not a fully readable plain text file";
        return MenuBindingRead::Failed;
    }
    text = file.text;
    return MenuBindingRead::Readable;
}

OwnedTaskCleanup DeleteOwnedTaskContractsAtRoot(const std::wstring& directory,
    const std::string& boundConf, std::string& log, const std::function<bool()>& validateTarget) {
    PinnedHandles dirs;
    if (boundConf.empty() || !dirs.PinDirectories(directory)) {
        log += "owned task cleanup: directory unreadable/linked; kept\n";
        return OwnedTaskCleanup::Failed;
    }
    const auto root = directory + (directory.back() == L'\\' ? L"" : L"\\");
    PinnedText conf;
    if (!conf.Open(root + L"restore-task.conf")) {
        const DWORD error = GetLastError();
        log += "owned task cleanup: no readable bound target conf; root files kept\n";
        if (conf.handle != INVALID_HANDLE_VALUE ||
            (error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND)) return OwnedTaskCleanup::Failed;
        WIN32_FIND_DATAW entry{};
        HANDLE find = FindFirstFileW(StagedFileAccessPath(root + L"_seedre*.log").c_str(), &entry);
        if (find != INVALID_HANDLE_VALUE) { FindClose(find); return OwnedTaskCleanup::Preserved; }
        return GetLastError() == ERROR_FILE_NOT_FOUND ? OwnedTaskCleanup::Removed : OwnedTaskCleanup::Failed;
    }
    if (conf.text != boundConf) {
        log += "owned task cleanup: target now belongs to another generation; kept\n";
        return OwnedTaskCleanup::Preserved;
    }
    // Open all matching logs before the first deletion. A read/lock/scan error
    // must not leave half a supposedly successful removal.
    std::vector<std::unique_ptr<PinnedText>> logs;
    std::string id;
    const bool identified = ReadUniqueStagedValue(boundConf, "task_id", id) && !id.empty();
    const auto scan = [&] {
        logs.clear();
        WIN32_FIND_DATAW data{};
        HANDLE find = FindFirstFileW(StagedFileAccessPath(root + L"_seedre*.log").c_str(), &data);
        DWORD scanError = GetLastError();
        if (find != INVALID_HANDLE_VALUE) {
            do {
                auto file = std::make_unique<PinnedText>();
                std::string detail;
                // An empty discovery log has no executable content/ownership.
                // Keep it, without blocking removal of the confirmed task.
                if (!file->Open(root + data.cFileName, true, false)) { FindClose(find); return false; }
                if (StagedContractsAgree(boundConf, file->text, detail)) logs.push_back(std::move(file));
                else {
                    std::string fileId;
                    if (identified && ReadUniqueStagedValue(file->text, "task_id", fileId) && fileId == id) {
                        log += "same-generation log has conflicting content; kept\n";
                        FindClose(find); return false;
                    }
                    log += "other/unknown task log retained: " + W2U(root + data.cFileName) + "\n";
                }
            } while (FindNextFileW(find, &data));
            scanError = GetLastError(); FindClose(find);
        }
        return scanError == ERROR_NO_MORE_FILES || scanError == ERROR_FILE_NOT_FOUND;
    };
    if (!scan()) return OwnedTaskCleanup::Failed;
    if (!identified && logs.size() != 1) {
        log += "legacy task generation not uniquely paired; root contracts kept\n";
        return OwnedTaskCleanup::Preserved;
    }
    if (validateTarget && !validateTarget()) {
        log += "owned task target changed before deletion; kept\n";
        return OwnedTaskCleanup::Failed;
    }
    for (auto& file : logs) if (!file->Remove()) return OwnedTaskCleanup::Failed;
    if (!conf.Remove()) return OwnedTaskCleanup::Failed;
    // A callback/another writer can publish a new log after the first scan.
    // Do not delete that new object, but do not falsely publish completion.
    if (!scan() || !logs.empty()) {
        log += "task log reappeared/unreadable after cleanup; new files kept, removal incomplete\n";
        return OwnedTaskCleanup::Failed;
    }
    const auto finalConf = GetFileAttributesW(conf.path.c_str()); const DWORD finalError = GetLastError();
    if (finalConf != INVALID_FILE_ATTRIBUTES ||
        (finalError != ERROR_FILE_NOT_FOUND && finalError != ERROR_PATH_NOT_FOUND)) return OwnedTaskCleanup::Failed;
    log += "bound target task contracts removed and absence verified\n";
    return OwnedTaskCleanup::Removed;
}

bool DeleteMenuBindingFileIfMatches(const std::wstring& path,
    const std::string& expected, std::string& log) {
    const auto attr = GetFileAttributesW(StagedFileAccessPath(path).c_str()); const DWORD error = GetLastError();
    if (attr == INVALID_FILE_ATTRIBUTES && (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND)) return true;
    PinnedHandles dirs;
    const auto parent = path.substr(0, path.find_last_of(L"\\/"));
    if (!dirs.PinDirectories(parent)) return false;
    PinnedText file;
    if (!file.Open(path, true)) {
        const DWORD error = GetLastError();
        return file.handle == INVALID_HANDLE_VALUE &&
            (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND);
    }
    if (file.text != expected) { log += "menu binding generation changed; kept\n"; return false; }
    return file.Remove();
}

bool DeleteMenuBindingFile(const std::wstring& path, std::string& log) {
    const auto existing = GetFileAttributesW(StagedFileAccessPath(path).c_str()); const DWORD missing = GetLastError();
    if (existing == INVALID_FILE_ATTRIBUTES && (missing == ERROR_FILE_NOT_FOUND || missing == ERROR_PATH_NOT_FOUND)) return true;
    PinnedHandles dirs;
    const auto parent = path.substr(0, path.find_last_of(L"\\/"));
    if (!dirs.PinDirectories(parent)) {
        log += "menu binding ancestor unreadable/linked; kept\n"; return false;
    }
    HANDLE h = CreateFileW(path.c_str(), DELETE | FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        const DWORD error = GetLastError();
        if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) return true;
        log += "menu binding open failed: " + W2U(path) + " err=" + std::to_string(error) + "\n";
        return false;
    }
    BY_HANDLE_FILE_INFORMATION info{};
    FILE_BASIC_INFO basic{};
    bool ok = GetFileInformationByHandle(h, &info) &&
        !(info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY));
    if (ok && (info.dwFileAttributes & FILE_ATTRIBUTE_READONLY)) {
        // Do not alter attributes shared by another hardlink. The handle fixes
        // which file we change; a path replacement cannot redirect this write.
        HANDLE attributes = info.nNumberOfLinks == 1 ? ReOpenFile(h,
            FILE_WRITE_ATTRIBUTES | FILE_READ_ATTRIBUTES,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, FILE_FLAG_OPEN_REPARSE_POINT) : INVALID_HANDLE_VALUE;
        ok = attributes != INVALID_HANDLE_VALUE && GetFileInformationByHandleEx(attributes, FileBasicInfo, &basic, sizeof(basic));
        if (ok) {
            basic.FileAttributes &= ~FILE_ATTRIBUTE_READONLY;
            if (!basic.FileAttributes) basic.FileAttributes = FILE_ATTRIBUTE_NORMAL;
            ok = SetFileInformationByHandle(attributes, FileBasicInfo, &basic, sizeof(basic)) != FALSE;
        }
        if (attributes != INVALID_HANDLE_VALUE) CloseHandle(attributes);
    }
    FILE_DISPOSITION_INFO disposition{TRUE};
    if (ok) ok = SetFileInformationByHandle(h, FileDispositionInfo, &disposition, sizeof(disposition)) != FALSE;
    CloseHandle(h);
    const DWORD attr = GetFileAttributesW(path.c_str());
    const DWORD error = GetLastError();
    ok = ok && attr == INVALID_FILE_ATTRIBUTES && (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND);
    log += std::string(ok ? "menu binding removed: " : "menu binding removal incomplete: ") + W2U(path) + "\n";
    return ok;
}
} // namespace seedrecover
