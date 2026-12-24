#pragma once
// Single-file automatic update core.
//
// The release must publish `latest.json` as a release asset. The stable URL
//   https://github.com/<repo>/releases/latest/download/latest.json
// avoids the GitHub API rate limit and always points at the current release.
//
// This module only downloads and verifies. Applying the update is done by the
// separate SeedRecoverUpdater.exe after the user restarts and logs on.
#include <atomic>
#include <functional>
#include <string>

namespace seedrecover {

struct UpdateAsset {
    std::wstring name;
    std::wstring url;
    unsigned long long size = 0;
    std::string sha256;
};

struct UpdateInfo {
    bool available = false;
    std::wstring version;
    std::wstring notes_url;
    UpdateAsset gui;
    UpdateAsset cli;
};

// true = cancel requested. `done`/`total` are bytes; total may be 0 while the
// server has not supplied a length yet.
using UpdateProgressFn = std::function<bool(unsigned long long done,
                                            unsigned long long total,
                                            const std::wstring& stage)>;

std::wstring UpdateRepo();
std::wstring UpdateDir();
std::wstring LatestJsonUrl();

bool ParseVersion(const std::wstring& text, int out[4]);
int CompareVersion(const std::wstring& a, const std::wstring& b);

// Parses and validates the release manifest. Does not compare with the running
// version; CheckForUpdates does that.
bool ParseLatestJson(const std::string& utf8, UpdateInfo& out,
                     std::wstring& error);

// Fetches latest.json over HTTPS and compares it with SEEDRECOVER_VERSION.
bool CheckForUpdates(UpdateInfo& out, std::wstring& error,
                     const std::atomic<bool>* cancel = nullptr);

// Downloads one asset to `final_path` (usually a hidden `.ready` file next to
// the running single-file EXE). A sibling `.part` file is kept on failure so a
// later run can resume. The completed file is verified with SHA-256.
bool DownloadUpdate(const UpdateAsset& asset, const std::wstring& version,
                    const std::wstring& final_path,
                    const UpdateProgressFn& progress,
                    const std::atomic<bool>* cancel,
                    std::wstring& error);

bool VerifyFileSha256(const std::wstring& path, const std::string& expected,
                      std::wstring& error);

// Automatic check is limited to once per 24 hours. Manual checks bypass this.
bool IsUpdateCheckDue();
void MarkUpdateChecked();

// Copies SeedRecoverUpdater.exe from the extracted application directory to
// %LOCALAPPDATA%\SeedRecover\update, writes pending.txt (UTF-16LE key<TAB>value)
// and registers a HKCU RunOnce entry. The target path is the original
// single-file EXE returned by PortableSourcePath().
bool ScheduleUpdateApply(const std::wstring& target,
                         const std::wstring& new_file,
                         const std::wstring& version,
                         const std::string& sha256,
                         const std::wstring& old_version,
                         std::wstring& error);

}  // namespace seedrecover
