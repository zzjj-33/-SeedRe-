#include "wim/wim.h"
// Isolated production-interface regression for WIM path extraction globs.
// Captures a real directory, then checks exact paths, a wildcard matching the
// whole image root (what the in-place ZJEA fix pack asks for) and a missing
// literal path (must still fail with PATH_DOES_NOT_EXIST).
#include "common/relocate.h"
#include "common/logger.h"
#include "common/i18n.h"
#include <windows.h>
#include <wimlib.h>
#include <cstdio>
#include <string>
using namespace seedrecover;

static bool PutFile(const std::wstring& path, const char* text) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD count = 0;
    const DWORD len = (DWORD)strlen(text);
    const bool ok = WriteFile(f, text, len, &count, nullptr) && count == len;
    CloseHandle(f);
    return ok;
}

static bool Exists(const std::wstring& path) {
    return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
}

int wmain(int argc, wchar_t** argv) {
    if (argc != 2) return 2;
    const std::wstring root = argv[1];
    const std::wstring source = root + L"\\source";
    SetLogHomeOverride(root);
    LogInit(root + L"\\logs");
    InitI18n("zh");
    const std::wstring sub = source + L"\\sub";
    CreateDirectoryW(source.c_str(), nullptr);
    CreateDirectoryW(sub.c_str(), nullptr);
    if (!PutFile(source + L"\\a.txt", "root file\n") ||
        !PutFile(sub + L"\\b.txt", "nested file\n"))
        return 3;

    WimEngine engine;
    const std::wstring image = root + L"\\extract.wim";
    if (!engine.ok() ||
        engine.Capture(source, image, "fast", L"glob", false, L"", {}) != 0)
        return 4;

    const std::wstring exact = root + L"\\out-exact";
    CreateDirectoryW(exact.c_str(), nullptr);
    if (engine.ExtractPaths(image, 1, {L"\\a.txt"}, exact) != 0 ||
        !Exists(exact + L"\\a.txt"))
        return 5;

    const std::wstring glob = root + L"\\out-glob";
    CreateDirectoryW(glob.c_str(), nullptr);
    const int grc = engine.ExtractPaths(image, 1, {L"\\*"}, glob);
    const bool globOk = grc == 0 && Exists(glob + L"\\a.txt") &&
                        Exists(glob + L"\\sub\\b.txt");

    const std::wstring missing = root + L"\\out-missing";
    CreateDirectoryW(missing.c_str(), nullptr);
    const int mrc = engine.ExtractPaths(image, 1, {L"\\nope.txt"}, missing);

    std::printf("exact rc=0; glob \\* rc=%d a=%d sub=%d; missing rc=%d\n", grc,
                (int)Exists(glob + L"\\a.txt"),
                (int)Exists(glob + L"\\sub\\b.txt"), mrc);
    if (!globOk) return 6;
    if (mrc != WIMLIB_ERR_PATH_DOES_NOT_EXIST) return 7;
    std::printf("production ExtractPaths: exact path + wildcard root + missing "
                "literal behave as documented\n");
    return 0;
}
