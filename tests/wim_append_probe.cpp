#include "wim/wim.h"
// Isolated production-interface regression. Not a CLI backup or disk operation.
#include "common/relocate.h"
#include "common/logger.h"
#include "common/i18n.h"
#include <windows.h>
#include <cstdio>
#include <string>
#include <vector>
using namespace seedrecover;
int wmain(int argc, wchar_t** argv) {
    if (argc != 2) return 2;
    const std::wstring root = argv[1], source = root + L"\\source";
    SetLogHomeOverride(root); LogInit(root + L"\\logs"); InitI18n("zh");
    CreateDirectoryW(source.c_str(), nullptr);
    auto write = [&](unsigned seed) {
        HANDLE f = CreateFileW((source + L"\\data.bin").c_str(), GENERIC_WRITE, 0,
            nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (f == INVALID_HANDLE_VALUE) return false;
        std::vector<unsigned char> bytes(3 << 20);
        for (auto& b : bytes) { seed = seed * 1664525u + 1013904223u; b = seed >> 24; }
        DWORD count = 0; const bool ok = WriteFile(f, bytes.data(), DWORD(bytes.size()), &count, nullptr) && count == bytes.size();
        CloseHandle(f); return ok;
    };
    WimEngine engine;
    const auto image = root + L"\\append.wim";
    if (!engine.ok() || !write(1) ||
        !CopyFileW((source + L"\\data.bin").c_str(), (root + L"\\baseline-reference.bin").c_str(), TRUE) ||
        engine.Capture(source, image, "fast", L"baseline", false, L"", {}) != 0) return 3;
    if (!write(2) || engine.Append(source, image, "fast", L"second", false, L"", {}) != 0) return 4;
    std::vector<ImageDesc> list;
    if (engine.ListImages(image, list) != 0 || list.size() != 2 || engine.Verify(image) != 0) return 5;
    const auto out = root + L"\\baseline"; CreateDirectoryW(out.c_str(), nullptr);
    if (engine.Apply(image, 1, out, {}) != 0) return 6;
    // Cancel at the real write callback, not at a fake storage API.
    bool cancelled = false;
    if (!write(3)) return 7;
    const int rc = engine.Append(source, image, "fast", L"cancelled", false, L"",
        [&](int, const std::string& stage) { if (stage.find("write") == 0) cancelled = true; return cancelled; });
    list.clear();
    if (!cancelled || rc == 0 || engine.ListImages(image, list) != 0 || list.size() != 2 || engine.Verify(image) != 0) return 8;
    const auto after = root + L"\\after-cancel"; CreateDirectoryW(after.c_str(), nullptr);
    if (engine.Apply(image, 1, after, {}) != 0) return 9;
    std::printf("production Capture/Append/Verify/Apply: append succeeds; write cancellation keeps 2 readable images; baseline extracts before/after\n");
    return 0;
}
