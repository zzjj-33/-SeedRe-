// Single-file automatic update UI.
#include "common/i18n.h"
#include "main_form.h"
#include "gui/confirm_dlg.h"
#include "common/logger.h"
#include "common/pathutil.h"
#include "common/update.h"
#include "common/version.h"

#include <windows.h>

#include <memory>
#include <string>

using namespace seedrecover;

namespace {

std::wstring SelfLeaf() {
    wchar_t self[MAX_PATH] = {};
    if (!GetModuleFileNameW(nullptr, self, MAX_PATH)) return std::wstring();
    std::wstring p(self);
    const size_t k = p.find_last_of(L"\\/");
    return k == std::wstring::npos ? p : p.substr(k + 1);
}

bool RunningCli() { return _wcsicmp(SelfLeaf().c_str(), L"SeedRecover.exe") == 0; }
bool RunningGui() { return _wcsicmp(SelfLeaf().c_str(), L"SeedRecoverUI.exe") == 0; }

std::wstring SizeText(unsigned long long n) {
    wchar_t b[64] = {};
    if (n >= 1024ull * 1024 * 1024)
        swprintf(b, 64, L"%.1f GB", (double)n / (1024.0 * 1024 * 1024));
    else
        swprintf(b, 64, L"%.1f MB", (double)n / (1024.0 * 1024));
    return b;
}

std::string NarrowAscii(const std::wstring& s) {
    std::string out;
    out.reserve(s.size());
    for (wchar_t c : s)
        if (c < 128) out.push_back((char)c);
    return out;
}

}  // namespace

void CMainForm::CheckUpdatesInBackground() {
    if (m_updateCheckStarted) return;
    m_updateCheckStarted = true;
    if (!IsPortableRuntime()) return;
    if (!IsUpdateCheckDue()) return;
    UpdateInfo info;
    std::wstring error;
    const bool ok = CheckForUpdates(info, error, nullptr);
    MarkUpdateChecked();
    if (!ok) {
        LogWarn("update check failed: " + W2U(error));
        return;
    }
    if (!info.available) return;
    auto* p = new (std::nothrow) UpdateInfo(std::move(info));
    if (!p) return;
    if (!::PostMessageW(m_hWnd, WM_UPDATE_AVAILABLE, 0, (LPARAM)p)) delete p;
}

LRESULT CMainForm::OnUpdateAvailable(WPARAM, LPARAM lParam) {
    std::unique_ptr<UpdateInfo> info(reinterpret_cast<UpdateInfo*>(lParam));
    if (!info || !info->available) return 0;
    const bool cli = RunningCli();
    if (!cli && !RunningGui()) return 0;
    const UpdateAsset& asset = cli ? info->cli : info->gui;
    if (asset.name.empty() || asset.url.empty()) return 0;
    m_updateAvailable = true;
    m_updateVersion = info->version;
    m_updateAssetName = asset.name;
    m_updateAssetUrl = asset.url;
    m_updateSha = std::wstring(asset.sha256.begin(), asset.sha256.end());
    m_updateSize = asset.size;
    m_updateNotes = info->notes_url;
    if (!m_busy && m_flow.page==wizard::Page::Home)
        SetStatus(Tr(L"发现新版本 ") + m_updateVersion +
              Tr(L"，可从「工具箱 → 程序与诊断 → 检查更新」下载。"));
    LogInfo("update available: " + W2U(m_updateVersion));
    return 0;
}

void CMainForm::CheckForUpdatesManual() {
    if (m_busy) return;
    if (m_updateReady) {
        PromptApplyUpdate();
        return;
    }
    if (m_updateAvailable) {
        PromptDownloadUpdate();
        return;
    }
    auto info = std::make_shared<UpdateInfo>();
    auto error = std::make_shared<std::wstring>();
    RunTask(
        Tr(L"正在检查更新…"), true,
        [info, error](const TaskProgressFn&) -> int {
            return CheckForUpdates(*info, *error, nullptr) ? 0 : 1;
        },
        [this, info, error](int rc) {
            MarkUpdateChecked();
            if (rc != 0) {
                std::wstring msg = Tr(L"检查更新失败：\n") + *error;
                MessageBoxW(m_hWnd, msg.c_str(), Tr(L"检查更新"),
                            MB_OK | MB_ICONWARNING);
                return;
            }
            if (!info->available) {
                MessageBoxW(m_hWnd, Tr(L"当前已经是最新版本。"),
                            Tr(L"检查更新"), MB_OK | MB_ICONINFORMATION);
                return;
            }
            const bool cli = RunningCli();
            const UpdateAsset& asset = cli ? info->cli : info->gui;
            if (asset.name.empty() || asset.url.empty()) {
                MessageBoxW(m_hWnd, Tr(L"更新清单缺少当前版本所需的文件。"),
                            Tr(L"检查更新"), MB_OK | MB_ICONERROR);
                return;
            }
            m_updateAvailable = true;
            m_updateVersion = info->version;
            m_updateAssetName = asset.name;
            m_updateAssetUrl = asset.url;
            m_updateSha = std::wstring(asset.sha256.begin(), asset.sha256.end());
            m_updateSize = asset.size;
            m_updateNotes = info->notes_url;
            PromptDownloadUpdate();
        });
}

void CMainForm::PromptDownloadUpdate() {
    if (m_busy || !m_updateAvailable) return;
    std::wstring msg = Tr(L"新版本：") + m_updateVersion + L"\n";
    msg += Tr(L"大小：") + SizeText(m_updateSize) + L"\n\n";
    msg += Tr(L"下载完成后不会立即替换当前程序；重启后才会生效。\n是否下载并准备升级？");
    msg += Tr(L"\n\n这是原项目的官方版本，升级后会替换当前向导界面。");
    const int r = CConfirmDlg::Ask2(
        m_hWnd, Tr(L"发现新版本"), msg, Tr(L"稍后"),
        Tr(L"下载并升级"), false);
    if (r == 1) StartUpdateDownload();
}

bool CMainForm::PrepareUpdateTarget(std::wstring& error) {
    if (!RunningCli() && !RunningGui()) {
        error = Tr(L"当前不是可自动升级的单文件主程序。");
        return false;
    }
    const std::wstring source = PortableSourcePath();
    if (source.empty()) {
        error = Tr(L"当前不是单文件版，暂不支持自动升级。");
        return false;
    }
    if (source.size() < 3 || source[1] != L':') {
        error = Tr(L"自动升级只支持本地固定盘上的单文件。");
        return false;
    }
    const std::wstring root = source.substr(0, 2) + L"\\";
    if (GetDriveTypeW(root.c_str()) != DRIVE_FIXED) {
        error = Tr(L"自动升级只支持本地固定盘上的单文件；请先复制到本地盘。");
        return false;
    }
    const DWORD attr = GetFileAttributesW(source.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_DIRECTORY)) {
        error = Tr(L"找不到当前单文件程序。");
        return false;
    }
    if (attr & FILE_ATTRIBUTE_READONLY) {
        error = Tr(L"当前程序是只读文件，无法自动升级。");
        return false;
    }
    const std::wstring dir = ParentDir(source);
    const std::wstring probe = dir + L"\\.zj-update-probe";
    HANDLE h = CreateFileW(probe.c_str(), GENERIC_WRITE, 0, nullptr,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        error = Tr(L"当前程序所在目录不可写，无法自动升级。");
        return false;
    }
    CloseHandle(h);
    DeleteFileW(probe.c_str());
    ULARGE_INTEGER freeBytes = {};
    if (!GetDiskFreeSpaceExW(dir.c_str(), &freeBytes, nullptr, nullptr)) {
        error = Tr(L"无法读取当前程序所在磁盘的剩余空间。");
        return false;
    }
    const unsigned long long need =
        m_updateSize > 0x7FFFFFFFFFFFFFFFull / 2 ? 0 : m_updateSize * 2 + 16 * 1024 * 1024;
    if (need && freeBytes.QuadPart < need) {
        error = Tr(L"磁盘剩余空间不足，无法下载并保留旧版本。");
        return false;
    }
    const bool cli = RunningCli();
    const std::wstring suffix = cli ? L"-cli" : L"-gui";
    m_updateFilePath =
        dir + L"\\.SeedRecover-" + m_updateVersion + suffix + L".ready";
    if (GetFileAttributesW(m_updateFilePath.c_str()) != INVALID_FILE_ATTRIBUTES) {
        std::wstring verifyError;
        if (VerifyFileSha256(m_updateFilePath,
                             NarrowAscii(m_updateSha), verifyError)) {
            m_updateReady = true;
        } else {
            SetFileAttributesW(m_updateFilePath.c_str(), FILE_ATTRIBUTE_NORMAL);
            DeleteFileW(m_updateFilePath.c_str());
        }
    }
    return true;
}

void CMainForm::StartUpdateDownload() {
    if (m_busy || !m_updateAvailable) return;
    if (m_updateReady) {
        PromptApplyUpdate();
        return;
    }
    std::wstring error;
    if (!PrepareUpdateTarget(error)) {
        MessageBoxW(m_hWnd, error.c_str(), Tr(L"无法自动升级"),
                    MB_OK | MB_ICONWARNING);
        return;
    }
    if (m_updateReady) {
        PromptApplyUpdate();
        return;
    }
    UpdateAsset asset;
    asset.name = m_updateAssetName;
    asset.url = m_updateAssetUrl;
    asset.size = m_updateSize;
    asset.sha256 = NarrowAscii(m_updateSha);
    const std::wstring version = m_updateVersion;
    const std::wstring path = m_updateFilePath;
    auto errorOut = std::make_shared<std::wstring>();
    RunTask(
        Tr(L"正在下载新版本…"), false,
        [this, asset, version, path, errorOut](const TaskProgressFn& progress) -> int {
            const UpdateProgressFn updateProgress =
                [&progress](unsigned long long done, unsigned long long total,
                            const std::wstring& stage) -> bool {
                    const int pct = total
                        ? (int)((done * 100) / total)
                        : -1;
                    return progress(pct, stage);
                };
            return DownloadUpdate(asset, version, path, updateProgress, &m_cancel,
                                  *errorOut)
                       ? 0
                       : 1;
        },
        [this, path, errorOut](int rc) {
            if (rc != 0) {
                if (m_cancel.load()) {
                    SetStatus(Tr(L"下载已取消；已下载部分保留，下次可继续。"));
                } else {
                    std::wstring msg = Tr(L"下载失败：\n") + *errorOut;
                    MessageBoxW(m_hWnd, msg.c_str(), Tr(L"下载新版本"),
                                MB_OK | MB_ICONERROR);
                }
                return;
            }
            m_updateReady = true;
            m_updateFilePath = path;
            SetStatus(Tr(L"新版本已下载，等待安排升级。"));
            PromptApplyUpdate();
        });
}

void CMainForm::PromptApplyUpdate() {
    if (!m_updateReady) return;
    if (GetFileAttributesW(m_updateFilePath.c_str()) == INVALID_FILE_ATTRIBUTES) {
        m_updateReady = false;
        MessageBoxW(m_hWnd, Tr(L"已下载的更新文件不存在，请重新检查更新。"),
                    Tr(L"升级"), MB_OK | MB_ICONWARNING);
        return;
    }
    const std::wstring source = PortableSourcePath();
    if (source.empty()) {
        MessageBoxW(m_hWnd, Tr(L"当前不是单文件版，暂不支持自动升级。"),
                    Tr(L"升级"), MB_OK | MB_ICONWARNING);
        return;
    }
    std::wstring msg = Tr(L"新版本 ") + m_updateVersion +
                       Tr(L" 已下载。\n\n是否在下次重启后替换当前程序？\n"
                          L"重启前不会修改现有文件。");
    msg += Tr(L"\n\n这是原项目的官方版本，升级后会替换当前向导界面。");
    const int r = CConfirmDlg::Ask2(
        m_hWnd, Tr(L"准备升级"), msg, Tr(L"稍后"),
        Tr(L"下次重启升级"), false);
    if (r != 1) {
        SetStatus(Tr(L"已下载新版本，等待安排升级。"));
        return;
    }
    std::wstring error;
    if (!ScheduleUpdateApply(source, m_updateFilePath, m_updateVersion,
                             NarrowAscii(m_updateSha),
                             SEEDRECOVER_VERSION_W, error)) {
        std::wstring text = Tr(L"安排升级失败：\n") + error;
        MessageBoxW(m_hWnd, text.c_str(), Tr(L"升级"), MB_OK | MB_ICONERROR);
        return;
    }
    MessageBoxW(m_hWnd,
                Tr(L"已安排升级。请正常重启；下次登录后会替换当前单文件，"
                   L"旧版本会保留一份供回滚。"),
                Tr(L"升级"), MB_OK | MB_ICONINFORMATION);
    SetStatus(Tr(L"升级已安排，重启后生效。"));
}
