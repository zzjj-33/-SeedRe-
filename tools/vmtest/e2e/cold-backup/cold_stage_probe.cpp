// cold_stage_probe.cpp - exercise the production StageColdBackup path on a real
// running system. Test-only helper; not shipped in the product package.
#include <windows.h>

#include <cstdio>
#include <string>

#include "app/ops.h"
#include "disk/disk.h"

int wmain(int argc, wchar_t** argv) {
    if (argc < 2) {
        std::fwprintf(stderr, L"usage: cold_stage_probe <dest.wim|.esd>\n");
        return 2;
    }
    seedrecover::PartitionInfo sys;
    bool found = false;
    for (const auto& disk : seedrecover::EnumerateDisks(false)) {
        for (const auto& p : disk.parts) {
            if (p.isSystem) { sys = p; found = true; break; }
        }
        if (found) break;
    }
    if (!found) {
        std::fwprintf(stderr, L"system partition not found\n");
        return 3;
    }
    std::fwprintf(stdout, L"system disk=%u part=%u letter=%ls size=%llu\n",
                  sys.diskIndex, sys.partNumber, sys.letter.c_str(),
                  static_cast<unsigned long long>(sys.sizeBytes));
    seedrecover::ColdBackupRequest req;
    req.disk = static_cast<int>(sys.diskIndex);
    req.part = static_cast<int>(sys.partNumber);
    std::wstring dest = argv[1];
    if (dest.size() >= 3 && dest[1] == L':' && dest[2] == L':')
        dest.erase(2, 1);
    req.dest = dest;
    req.compress = "fast";
    req.name = L"Backup";
    std::string err;
    bool needReboot = false;
    const int rc = seedrecover::StageColdBackup(
        req, err, &needReboot,
        [](int pct, const std::string& stage) {
            std::fwprintf(stdout, L"  %3d%% %hs\n", pct, stage.c_str());
            return true;
        });
    std::fwprintf(stdout, L"StageColdBackup rc=%d needReboot=%d err=%hs\n", rc,
                  needReboot ? 1 : 0, err.c_str());
    if (rc == 0 && needReboot) {
        std::fwprintf(stdout, L"rebooting...\n");
        std::fflush(stdout);
        ::ExitWindowsEx(EWX_REBOOT | EWX_FORCEIFHUNG, 0);
    }
    return rc;
}
