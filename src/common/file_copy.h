#pragma once
#include <windows.h>
#include <string>

namespace seedrecover {
// Copies into an exclusively-created private file, then publishes without
// replacement. Final names are NEVER removed on copy/publish failure.
inline bool CopyFileUnique(const std::wstring& source, const std::wstring& dir,
                           LPPROGRESS_ROUTINE progress, void* context,
                           std::wstring& published, DWORD& error) {
    published.clear(); error = ERROR_SUCCESS;
    static volatile LONG sequence = 0;
    std::wstring tmp;
    BY_HANDLE_FILE_INFORMATION owner{};
    HANDLE h = INVALID_HANDLE_VALUE;
    for (unsigned i = 0; i < 100 && h == INVALID_HANDLE_VALUE; ++i) {
        tmp = dir + L"\\.zj-copy-" + std::to_wstring(GetCurrentProcessId()) +
              L"-" + std::to_wstring(GetTickCount64()) + L"-" +
              std::to_wstring(InterlockedIncrement(&sequence)) + L".tmp";
        h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                        FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE && GetLastError() != ERROR_FILE_EXISTS &&
            GetLastError() != ERROR_ALREADY_EXISTS) {
            error = GetLastError(); return false;
        }
    }
    if (h == INVALID_HANDLE_VALUE) { error = ERROR_FILE_EXISTS; return false; }
    const bool identified = GetFileInformationByHandle(h, &owner) != FALSE;
    CloseHandle(h);
    if (!identified) { error = ERROR_INVALID_DATA; return false; }
    auto own = [&] {
        HANDLE f = CreateFileW(tmp.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ |
            FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
            FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        BY_HANDLE_FILE_INFORMATION info{};
        bool ok = f != INVALID_HANDLE_VALUE && GetFileInformationByHandle(f, &info) &&
            !(info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) &&
            info.dwVolumeSerialNumber == owner.dwVolumeSerialNumber &&
            info.nFileIndexHigh == owner.nFileIndexHigh &&
            info.nFileIndexLow == owner.nFileIndexLow;
        if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
        return ok;
    };
    if (!CopyFileExW(source.c_str(), tmp.c_str(), progress, context, nullptr,
                     COPY_FILE_ALLOW_DECRYPTED_DESTINATION)) {
        error = GetLastError();
        if (own()) DeleteFileW(tmp.c_str());
        return false;
    }
    if (!own()) { error = ERROR_INVALID_DATA; return false; }
    const size_t slash = source.find_last_of(L"\\/");
    const std::wstring name = source.substr(slash == std::wstring::npos ? 0 : slash + 1);
    const size_t dot = name.find_last_of(L'.');
    const std::wstring stem = dot == std::wstring::npos ? name : name.substr(0, dot);
    const std::wstring ext = dot == std::wstring::npos ? L"" : name.substr(dot);
    for (unsigned n = 0; n < 10000; ++n) {
        const std::wstring dst = dir + L"\\" + stem +
            (n ? L"_" + std::to_wstring(n) : L"") + ext;
        if (MoveFileExW(tmp.c_str(), dst.c_str(), MOVEFILE_WRITE_THROUGH)) {
            published = dst; return true;
        }
        error = GetLastError();
        if (error != ERROR_ALREADY_EXISTS && error != ERROR_FILE_EXISTS) break;
    }
    if (own()) DeleteFileW(tmp.c_str());
    return false;
}
}  // namespace seedrecover
