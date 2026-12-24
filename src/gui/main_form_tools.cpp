// 拆分自 src/gui/main_form.cpp（按职责）：导出驱动 / 自打包解包 / 镜像检查。
// 注意：所有 C++ 标准头已通过 main_form.h 在 StdAfx.h 之前 include（PIT-012）。
#include "common/i18n.h"
#include <memory>
#include <new>
#include "main_form.h"

#include <shobjidl.h>
#include <shellapi.h>

#include "gui/ui_skin.h"
#include "gui/confirm_dlg.h"
#include "gui/passwd_dlg.h"
#include "gui/imgsearch.h"
#include "gui/iso_progress_dlg.h"
#include "app/ops.h"
#include "app/ops_iso.h"
#include "app/imgsrc.h"
#include "app/universal.h"
#include "app/request_precheck.h"
#include "app/safety.h"
#include "app/selfdiag.h"
#include "app/swapleft.h"
#include "app/pending_task.h"
#include "boot/bcd.h"
#include "boot/grub.h"
#include "boot/uefi.h"
#include "common/bioskey.h"
#include "common/cpucap.h"
#include "common/logger.h"
#include "common/process.h"
#include "common/relocate.h"
#include "common/pathutil.h"  // DriversRoot()
#include "common/selfarch.h"
#include "disk/disk.h"  // IsWinPE()（PIT-214：PE 重启要靠 wpeutil）
#include "common/bioskey.h"   // 厂家名（PIT-211 改机器名）
#include "common/compname.h"  // MakeComputerName / WindowsMajorOfDir  // AppDir()（导出驱动目录用）
#include "common/sysinfo.h"
#include "common/progress.h"
#include "common/units.h"
#include "disk/disk.h"
#include "disk/partinit.h"
#include "gui/initdisk_dlg.h"
#include "wim/wim.h"

using namespace seedrecover;

namespace {

std::wstring IsoSizeText(unsigned long long bytes) {
    wchar_t b[64] = {};
    if (bytes >= 1073741824ull)
        swprintf(b, 64, L"%.2f GB", bytes / 1073741824.0);
    else
        swprintf(b, 64, L"%.1f MB", bytes / 1048576.0);
    return b;
}

std::wstring PickIsoFile(HWND owner, bool* dialogFailed) {
    if (dialogFailed) *dialogFailed = false;
    IFileOpenDialog* dlg = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_FileOpenDialog, nullptr,
                                  CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg));
    if (FAILED(hr) || !dlg) {
        if (dialogFailed) *dialogFailed = true;
        return std::wstring();
    }
    DWORD opts = 0;
    dlg->GetOptions(&opts);
    dlg->SetOptions(opts | FOS_FILEMUSTEXIST | FOS_FORCEFILESYSTEM |
                    FOS_PATHMUSTEXIST);
    COMDLG_FILTERSPEC filters[] = {{Tr(L"ISO 光盘镜像"), L"*.iso"}};
    dlg->SetFileTypes(1, filters);
    dlg->SetDefaultExtension(L"iso");
    dlg->SetTitle(Tr(L"选择要提取的 ISO 文件"));
    std::wstring out;
    if (SUCCEEDED(dlg->Show(owner))) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(dlg->GetResult(&item)) && item) {
            LPWSTR psz = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &psz)) &&
                psz) {
                out = psz;
                CoTaskMemFree(psz);
            }
            item->Release();
        }
    }
    dlg->Release();
    return out;
}

std::wstring PickIsoFolder(HWND owner, const std::wstring& initial) {
    IFileOpenDialog* dlg = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_FileOpenDialog, nullptr,
                                  CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg));
    if (FAILED(hr) || !dlg) return std::wstring();
    DWORD opts = 0;
    dlg->GetOptions(&opts);
    dlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM |
                    FOS_PATHMUSTEXIST);
    dlg->SetTitle(Tr(L"选择保存提取结果的文件夹"));
    if (!initial.empty()) {
        IShellItem* psi = nullptr;
        if (SUCCEEDED(SHCreateItemFromParsingName(initial.c_str(), nullptr,
                                                  IID_PPV_ARGS(&psi))) &&
            psi) {
            dlg->SetFolder(psi);
            psi->Release();
        }
    }
    std::wstring out;
    if (SUCCEEDED(dlg->Show(owner))) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(dlg->GetResult(&item)) && item) {
            LPWSTR psz = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &psz)) &&
                psz) {
                out = psz;
                CoTaskMemFree(psz);
            }
            item->Release();
        }
    }
    dlg->Release();
    return out;
}

std::wstring IsoCandidateMenuText(const IsoImageCandidate& c) {
    std::wstring text = c.displayName + L"  " + IsoSizeText(c.totalBytes);
    if (c.partCount > 1) {
        wchar_t parts[96] = {};
        swprintf(parts, 96, Tr(L"（%d 个分卷）"), c.partCount);
        text += parts;
    }
    return text;
}

void ShowIsoScanError(HWND owner, const std::wstring& iso,
                      const IsoScanResult& scan) {
    LogWarn("GUI iso scan failed: status=" +
            std::to_string(static_cast<int>(scan.status)) +
            " detail=" + scan.detail + " iso=" + W2U(iso));
    std::wstring msg;
    switch (scan.status) {
        case IsoFindStatus::UdfOnly:
            msg = Tr(L"这个 ISO 的安装镜像在 UDF 区，但内置 UDF 读取失败或布局不完整。请挂载后复制 sources\\install.*，或换用其它工具。");
            break;
        case IsoFindStatus::UdfUnsupported:
            msg = Tr(L"这个 UDF 镜像的布局暂不支持（可能是 UDF 2.50 元数据分区/VAT/sparing）。请挂载后复制 sources\\install.*，或换用其它工具。");
            break;
        case IsoFindStatus::NoInstallImage:
            msg = Tr(L"这个 ISO 里没有可安装镜像（只找到 boot.wim 之类）。");
            break;
        case IsoFindStatus::NotIso:
            msg = Tr(L"这个文件不是可识别的 ISO9660/UDF 光盘镜像（可能已损坏或格式不受支持）。");
            break;
        case IsoFindStatus::OpenFailed:
            msg = Tr(L"无法打开 ISO 文件：") + iso;
            break;
        case IsoFindStatus::Corrupt:
            msg = Tr(L"ISO/UDF 的目录结构损坏，没有写出任何文件。\n文件：") + iso;
            break;
        case IsoFindStatus::Ok:
            return;
    }
    if (!scan.detail.empty() &&
        (scan.status == IsoFindStatus::Corrupt ||
         scan.status == IsoFindStatus::OpenFailed ||
         scan.status == IsoFindStatus::UdfOnly ||
         scan.status == IsoFindStatus::UdfUnsupported)) {
        msg += Tr(L"\n原因：") + U2W(scan.detail);
    }
    MessageBoxW(owner, msg.c_str(), Tr(L"从 ISO 中提取 ESD/WIM 文件"),
                MB_OK | MB_ICONWARNING);
}

}  // namespace

// 导出本机启动关键驱动（2026-10-30，用户规格）：只导 SCSIAdapter/HDC/System/
// DiskDrive/Volume/USB/HIDClass/Keyboard/Mouse，避免 `dism /export-driver`
// 那种 1.8GB 全量（网络/打印/蓝牙/显卡全在里面）。
// ── PIT-207：自我打包 / 解包（用户 2026-11-01：「更多功能」里随时可用）──
// 打包：把当前程序目录打成一个自解压单文件（stub 取自 bootfiles\portable-stub.exe）。
void CMainForm::PackSelfFlow() {
    if (m_busy) return;
    // 2026-11-18 用户定稿：单文件版与文件夹版的操作互斥（菜单项也会置灰，
    // 这里再兜一层，防止其它入口/旧快捷键绕过）。
    if (seedrecover::IsPortableRuntime()) {
        SetStatus(Tr(L"当前已是单文件版，无需再打包"));
        return;
    }
    wchar_t defName[96] = {};
    swprintf(defName, 96, L"%ls%hs.exe", Tr(L"芥子还原"), SEEDRECOVER_VERSION);
    std::wstring out;
    {
        IFileSaveDialog* pDlg = nullptr;
        HRESULT hr = CoCreateInstance(CLSID_FileSaveDialog, nullptr,
                                      CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&pDlg));
        if (FAILED(hr) || !pDlg) {
            SetStatus(Tr(L"保存对话框创建失败"));
            return;
        }
        COMDLG_FILTERSPEC filters[] = {{Tr(L"单文件程序"), L"*.exe"}};
        pDlg->SetFileTypes(1, filters);
        pDlg->SetDefaultExtension(L"exe");
        pDlg->SetFileName(defName);
        pDlg->SetTitle(Tr(L"打包成单文件（保存到）"));
        if (SUCCEEDED(pDlg->Show(m_hWnd))) {
            IShellItem* pItem = nullptr;
            if (SUCCEEDED(pDlg->GetResult(&pItem)) && pItem) {
                LPWSTR psz = nullptr;
                pItem->GetDisplayName(SIGDN_FILESYSPATH, &psz);
                if (psz) {
                    out = psz;
                    CoTaskMemFree(psz);
                }
                pItem->Release();
            }
        }
        pDlg->Release();
    }
    if (out.empty()) {
        SetStatus(Tr(L"已取消打包"));
        return;
    }
    // 2026-11-16：单文件必须有品牌图标，而图标在 stub 里 —— 所以优先用 GUI stub
    // （和「导出驱动→重新打包」一致），没有才退回控制台 stub。
    std::wstring stub =
        seedrecover::BootAssetDirFor(seedrecover::AppDir()) +
        L"\\bootfiles\\portable-stub-gui.exe";
    if (GetFileAttributesW(stub.c_str()) == INVALID_FILE_ATTRIBUTES)
        stub = seedrecover::BootAssetDirFor(seedrecover::AppDir()) +
               L"\\bootfiles\\portable-stub.exe";
    struct PackResult {
        bool ok = false;
        std::string err;
        int count = 0;
    };
    auto res = std::make_shared<PackResult>();
    RunTask(
        Tr(L"正在打包成单文件..."), /*indeterminate=*/false,
        [this, out, stub, res](const TaskProgressFn& progress) -> int {
            auto cb = [&](int done, int total, const std::wstring& cur) {
                std::wstring text = Tr(L"正在打包成单文件...");
                if (!cur.empty()) {
                    const size_t bs = cur.find_last_of(L'\\');
                    text += L"  ";
                    text += (bs == std::wstring::npos) ? cur : cur.substr(bs + 1);
                }
                return progress(total > 0 ? done * 100 / total : 0, text);
            };
            res->ok = seedrecover::PackSelfToSingleFile(
                AppDir(), out, stub, res->err, &res->count, cb);
            return res->ok ? 0 : (m_cancel.load() ? 2 : 1);
        },
        [this, out, res](int rc) {
            if (rc == 2) {
                SetStatus(Tr(L"已取消打包"));
                return;
            }
            if (!res->ok) {
                SetStatus(Tr(L"打包失败"));
                MessageBoxW(m_hWnd, (Tr(L"打包失败：") + U2W(res->err)).c_str(),
                            Tr(L"打包成单文件"), MB_OK | MB_ICONERROR);
                return;
            }
            unsigned long long sz = 0;
            WIN32_FILE_ATTRIBUTE_DATA fad = {};
            if (GetFileAttributesExW(out.c_str(), GetFileExInfoStandard, &fad))
                sz = ((unsigned long long)fad.nFileSizeHigh << 32) +
                     fad.nFileSizeLow;
            wchar_t msg[700] = {};
            swprintf(msg, 700,
                     Tr(L"已打包 %d 个文件 →\n%ls\n（%.1f MB）\n\n"
                        L"该单文件可选「文件→系统/系统→文件」，也可以直接当命令行用。"),
                     res->count, out.c_str(), sz / 1048576.0);
            SetStatus(Tr(L"打包完成"));
            MessageBoxW(m_hWnd, msg, Tr(L"打包成单文件"),
                        MB_OK | MB_ICONINFORMATION);
        });
}

// 解压：把当前程序目录复制到用户选的文件夹（跳过 logs）。
void CMainForm::ExtractSelfFlow() {
    if (m_busy) return;
    // 与 PackSelfFlow 互斥：只有单文件版需要「解压到文件夹」。
    if (!seedrecover::IsPortableRuntime()) {
        SetStatus(Tr(L"当前已是文件夹版，无需再解压"));
        return;
    }
    std::wstring dest;
    {
        IFileOpenDialog* pDlg = nullptr;
        HRESULT hr = CoCreateInstance(CLSID_FileOpenDialog, nullptr,
                                      CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&pDlg));
        if (FAILED(hr) || !pDlg) {
            SetStatus(Tr(L"文件夹对话框创建失败"));
            return;
        }
        DWORD opts = 0;
        pDlg->GetOptions(&opts);
        pDlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM |
                         FOS_PATHMUSTEXIST);
        pDlg->SetTitle(Tr(L"解压到文件夹（选目标目录）"));
        if (SUCCEEDED(pDlg->Show(m_hWnd))) {
            IShellItem* pItem = nullptr;
            if (SUCCEEDED(pDlg->GetResult(&pItem)) && pItem) {
                LPWSTR psz = nullptr;
                pItem->GetDisplayName(SIGDN_FILESYSPATH, &psz);
                if (psz) {
                    dest = psz;
                    CoTaskMemFree(psz);
                }
                pItem->Release();
            }
        }
        pDlg->Release();
    }
    if (dest.empty()) {
        SetStatus(Tr(L"已取消解压"));
        return;
    }
    struct ExtractResult {
        bool ok = false;
        std::string err;
        int count = 0;
    };
    auto res = std::make_shared<ExtractResult>();
    RunTask(
        Tr(L"正在解压到文件夹..."), /*indeterminate=*/false,
        [this, dest, res](const TaskProgressFn& progress) -> int {
            auto cb = [&](int done, int total, const std::wstring&) {
                return progress(total > 0 ? done * 100 / total : 0,
                                Tr(L"正在解压到文件夹..."));
            };
            res->ok = seedrecover::ExtractSelfToFolder(AppDir(), dest, res->err,
                                                      &res->count, cb);
            if (!res->ok) return m_cancel.load() ? 2 : 1;
            return 0;
        },
        [this, dest, res](int rc) {
            if (rc == 2) {
                SetStatus(Tr(L"已取消解压"));
                return;
            }
            if (!res->ok) {
                SetStatus(Tr(L"解压失败"));
                MessageBoxW(m_hWnd, (Tr(L"解压失败：") + U2W(res->err)).c_str(),
                            Tr(L"解压到文件夹"), MB_OK | MB_ICONERROR);
                return;
            }
            wchar_t msg[700] = {};
            swprintf(msg, 700,
                     Tr(L"已解压 %d 个文件到：\n%ls\n\n双击其中的 SeedRecoverUI.exe 即可运行。"),
                     res->count, dest.c_str());
            SetStatus(Tr(L"解压完成"));
            MessageBoxW(m_hWnd, msg, Tr(L"解压到文件夹"),
                        MB_OK | MB_ICONINFORMATION);
        });
}

void CMainForm::ExtractIsoFlow(const std::wstring& path) {
    if (m_busy) return;
    bool dialogFailed = false;
    const std::wstring iso = path.empty()?PickIsoFile(m_hWnd, &dialogFailed):path;
    if (iso.empty()) {
        SetStatus(dialogFailed ? Tr(L"文件对话框创建失败") : Tr(L"已取消提取"));
        if (dialogFailed)
            MessageBoxW(m_hWnd, Tr(L"文件对话框创建失败"),
                        Tr(L"从 ISO 中提取 ESD/WIM 文件"), MB_OK | MB_ICONERROR);
        return;
    }
    auto scanPtr = std::make_shared<IsoScanResult>();
    RunTask(
        Tr(L"正在读取 ISO 目录…"), /*indeterminate=*/true,
        [iso, scanPtr](const TaskProgressFn&) -> int {
            *scanPtr = ScanIsoForInstallImages(iso);
            return 0;
        },
        [this, iso, scanPtr](int rc) {
            if (m_cancel) {
                SetStatus(Tr(L"已取消读取 ISO 目录"));
                return;
            }
            if (rc != 0) {
                SetStatus(Tr(L"读取 ISO 目录失败，请重试"));
                return;
            }
            const IsoScanResult& scan = *scanPtr;
    LogInfo("GUI iso scan: " + W2U(iso) + " status=" +
            std::to_string(static_cast<int>(scan.status)) + " candidates=" +
            std::to_string(scan.candidates.size()) + " udf=" +
            (scan.hasUdf ? "yes" : "no") + " format=" +
            (scan.format == IsoFsFormat::Udf ? "udf" : "iso9660"));
    if (scan.status != IsoFindStatus::Ok || scan.candidates.empty()) {
        SetStatus(Tr(L"无法从该 ISO 提取镜像"));
        ShowIsoScanError(m_hWnd, iso, scan);
        return;
    }

    size_t chosen = 0;
    if (scan.candidates.size() > 1) {
        HMENU menu = ::CreatePopupMenu();
        if (!menu) return;
        for (size_t i = 0; i < scan.candidates.size(); ++i) {
            const std::wstring text = IsoCandidateMenuText(scan.candidates[i]);
            ::AppendMenuW(menu, MF_STRING, static_cast<UINT>(i + 1),
                          text.c_str());
        }
        POINT pt{};
        ::GetCursorPos(&pt);
        m_pickGuard = true;
        const int pick = ::TrackPopupMenu(menu, TPM_RETURNCMD | TPM_LEFTALIGN,
                                          pt.x, pt.y, 0, m_hWnd, nullptr);
        ::DestroyMenu(menu);
        m_pickGuard = false;
        if (pick <= 0 || static_cast<size_t>(pick) > scan.candidates.size()) {
            SetStatus(Tr(L"已取消提取"));
            return;
        }
        chosen = static_cast<size_t>(pick - 1);
    }
    const IsoImageCandidate& cand = scan.candidates[chosen];
    const unsigned long long required = IsoExtractRequiredBytes(cand.totalBytes);
    const IsoMediaKind media = ClassifyIsoMedia(iso);
    const PartitionInfo* target = nullptr;
    if (m_selPart >= 0 && static_cast<size_t>(m_selPart) < m_parts.size())
        target = &m_parts[static_cast<size_t>(m_selPart)];
    IsoDestination dest = SuggestIsoDestination(iso, required, target);
    if (!dest.ok) {
        std::wstring msg = Tr(L"没有可用的固定硬盘保存提取结果。\n");
        msg += Tr(L"请先连接一块有足够空间的硬盘（需要 ");
        msg += IsoSizeText(required);
        msg += Tr(L"）。");
        MessageBoxW(m_hWnd, msg.c_str(), Tr(L"从 ISO 中提取 ESD/WIM 文件"),
                    MB_OK | MB_ICONWARNING);
        SetStatus(Tr(L"没有可用的保存位置"));
        return;
    }

    std::wstring dir = dest.dir;
    for (;;) {
        unsigned long long freeBytes = 0;
        std::string detail;
        const bool writable = CheckIsoDestination(dir, required, &freeBytes,
                                                  &detail);
        std::wstring msg = Tr(L"镜像：") + cand.displayName + L"  " +
                           IsoSizeText(cand.totalBytes) + L"\n";
        msg += Tr(L"源介质：");
        msg += IsoMediaLabel(media);
        msg += Tr(L" → 建议保存位置：") + dir + L"\n";
        msg += Tr(L"需要空间：") + IsoSizeText(required) + Tr(L"；");
        if (writable)
            msg += Tr(L"可用：") + IsoSizeText(freeBytes);
        else
            msg += Tr(L"该位置不可写或空间不足");
        msg += L"\n";
        msg += Tr(L"提取完成后会自动填入主界面。");

        const int r = CConfirmDlg::Ask3(
            m_hWnd, Tr(L"从 ISO 中提取 ESD/WIM 文件"), msg, Tr(L"取消"),
            Tr(L"更改位置"), Tr(L"开始提取"), /*defaultIdx=*/2);
        if (r == 0) {
            SetStatus(Tr(L"已取消提取"));
            return;
        }
        if (r == 2) break;
        const std::wstring picked = PickIsoFolder(m_hWnd, dir);
        if (picked.empty()) {
            SetStatus(Tr(L"已取消提取"));
            return;
        }
        dir = picked;
    }

    unsigned long long freeBytes = 0;
    std::string detail;
    if (!CheckIsoDestination(dir, required, &freeBytes, &detail)) {
        std::wstring msg = Tr(L"保存位置不可写或空间不足：\n") + dir + L"\n";
        msg += Tr(L"需要空间：") + IsoSizeText(required);
        if (freeBytes != 0) msg += Tr(L"；可用：") + IsoSizeText(freeBytes);
        MessageBoxW(m_hWnd, msg.c_str(), Tr(L"从 ISO 中提取 ESD/WIM 文件"),
                    MB_OK | MB_ICONERROR);
        return;
    }

    const std::wstring outName =
        IsoDefaultOutputName(iso, cand.displayName);
    std::wstring outFirst = dir;
    if (!outFirst.empty() && outFirst.back() != L'\\' &&
        outFirst.back() != L'/')
        outFirst += L"\\";
    outFirst += outName;

    std::wstring existing;
    for (const auto& part : cand.parts) {
        const std::wstring path =
            IsoPartFileName(outFirst, part.partNumber);
        if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) {
            existing = path;
            break;
        }
    }
    bool overwrite = false;
    if (!existing.empty()) {
        std::wstring msg = Tr(L"目标位置已有文件：\n") + existing + L"\n\n" +
                           Tr(L"要覆盖它，还是改名保存？");
        const int r = CConfirmDlg::Ask3(
            m_hWnd, Tr(L"文件已存在"), msg, Tr(L"取消"), Tr(L"改名保存"),
            Tr(L"覆盖"), /*defaultIdx=*/0);
        if (r == 0) {
            SetStatus(Tr(L"已取消提取"));
            return;
        }
        if (r == 1) {
            const std::wstring renamed = IsoUniqueOutputFirst(
                dir, IsoOutputStem(iso), cand.displayName, cand.partCount);
            if (renamed.empty()) {
                MessageBoxW(m_hWnd, Tr(L"找不到可用的新文件名，请手动清理目标目录后重试。"),
                            Tr(L"从 ISO 中提取 ESD/WIM 文件"),
                            MB_OK | MB_ICONERROR);
                return;
            }
            outFirst = renamed;
        } else {
            overwrite = true;
        }
    }

    IsoExtractPlan plan;
    plan.isoPath = iso;
    plan.parts = cand.parts;
    plan.outputFirst = outFirst;
    plan.overwrite = overwrite;
    plan.totalBytes = cand.totalBytes;
    plan.format = cand.format;

    LogInfo("GUI iso extract start: " + W2U(iso) + " -> " + W2U(outFirst) +
            " bytes=" + std::to_string(cand.totalBytes) +
            " parts=" + std::to_string(cand.parts.size()) +
            " format=" + (cand.format == IsoFsFormat::Udf ? "udf" : "iso9660") +
            (overwrite ? " overwrite=yes" : ""));
    auto* outcome = new (std::nothrow) IsoProgressOutcome;
    if (!outcome) {
        MessageBoxW(m_hWnd, Tr(L"内存不足，无法开始提取。"),
                    Tr(L"从 ISO 中提取 ESD/WIM 文件"), MB_OK | MB_ICONERROR);
        return;
    }
    m_cancel = false;
    m_busy = true;
    UpdateMainAction();
    SetStatus(Tr(L"正在从 ISO 提取镜像…"));
    m_isoProgress = CreateIsoExtractProgress(m_hWnd, &m_cancel);
    if (!m_isoProgress) {
        m_busy = false;
        UpdateMainAction();
        delete outcome;
        MessageBoxW(m_hWnd, Tr(L"无法创建提取进度窗口。"),
                    Tr(L"从 ISO 中提取 ESD/WIM 文件"), MB_OK | MB_ICONERROR);
        SetStatus(Tr(L"提取失败"));
        return;
    }
    if (m_worker.joinable()) m_worker.join();
    try {
        m_worker = std::thread(
            [this, plan, outcome, progress = m_isoProgress,
             lastPost = ULONGLONG(0)]() mutable {
                IsoExtractResult result;
                std::string err;
                int rc = 1;
                try {
                    rc = ExtractIsoImage(
                        plan,
                        [this, progress, &lastPost](unsigned long long done,
                                                    unsigned long long total) {
                            if (m_cancel.load()) return true;
                            const ULONGLONG now = GetTickCount64();
                            if (now - lastPost < 200 && done < total)
                                return false;
                            lastPost = now;
                            auto* info = new (std::nothrow) IsoProgressInfo;
                            if (!info) return false;
                            info->done = done;
                            info->total = total;
                            info->percent =
                                total == 0
                                    ? 0
                                    : static_cast<int>(done * 100 / total);
                            if (info->percent > 100) info->percent = 100;
                            if (!::PostMessageW(progress, WM_ISO_PROGRESS, 0,
                                                reinterpret_cast<LPARAM>(info)))
                                delete info;
                            return false;
                        },
                        &result, err);
                } catch (const std::exception& e) {
                    rc = 1;
                    err = std::string("exception: ") + e.what();
                } catch (...) {
                    rc = 1;
                    err = "unknown exception";
                }
                outcome->rc = rc;
                outcome->error = err;
                outcome->extraction = result;
                if (rc == 0) {
                    try {
                        outcome->probeRc = ProbeExtractedIsoImage(
                            result.firstPath, outcome->indexes,
                            outcome->probeError);
                    } catch (const std::exception& e) {
                        outcome->probeRc = 1;
                        outcome->probeError =
                            std::string("exception: ") + e.what();
                    } catch (...) {
                        outcome->probeRc = 1;
                        outcome->probeError = "unknown exception";
                    }
                }
                if (!::PostMessageW(m_hWnd, WM_ISO_EXTRACT_DONE,
                                    static_cast<WPARAM>(rc),
                                    reinterpret_cast<LPARAM>(outcome)))
                    delete outcome;
            });
    } catch (...) {
        CloseIsoExtractProgress(m_isoProgress);
        m_isoProgress = nullptr;
        m_busy = false;
        UpdateMainAction();
        delete outcome;
        LogError("GUI iso extract: unable to create worker thread");
        MessageBoxW(m_hWnd, Tr(L"无法创建提取线程。"),
                    Tr(L"从 ISO 中提取 ESD/WIM 文件"), MB_OK | MB_ICONERROR);
        SetStatus(Tr(L"提取失败"));
    }
        });
}

LRESULT CMainForm::OnIsoExtractDone(WPARAM wParam, LPARAM lParam) {
    auto* outcome = reinterpret_cast<IsoProgressOutcome*>(lParam);
    CloseIsoExtractProgress(m_isoProgress);
    m_isoProgress = nullptr;
    if (m_worker.joinable()) m_worker.join();
    m_busy = false;
    UpdateMainAction();
    if (!outcome) return 0;

    const int rc = static_cast<int>(wParam);
    if (m_cancelling) {
        // CancelAndExit 正在等 m_busy 归零；这里不再弹结果框，交给它关闭。
        // 但提取若已经发布正式文件，不能谎称“已取消”。
        if (rc == 0 && !outcome->extraction.outputs.empty()) {
            SetStatus(Tr(L"提取已完成，文件已保留"));
            LogInfo("GUI iso extract: completed before cancel took effect; "
                    "file kept: " + W2U(outcome->extraction.firstPath));
        } else if (rc == 2 && !outcome->error.empty()) {
            SetStatus(Tr(L"提取已取消；临时文件需手动清理"));
            LogWarn("GUI iso extract: cancel cleanup failed: " +
                    outcome->error);
        } else {
            SetStatus(Tr(L"已取消提取（临时文件已删除）"));
        }
        delete outcome;
        return 0;
    }
    if (rc == 2) {
        if (!outcome->error.empty()) {
            std::wstring msg = Tr(L"提取已取消，但临时文件未能删除：\n") +
                               U2W(outcome->error);
            MessageBoxW(m_hWnd, msg.c_str(),
                        Tr(L"从 ISO 中提取 ESD/WIM 文件"),
                        MB_OK | MB_ICONWARNING);
            SetStatus(Tr(L"提取已取消；临时文件需手动清理"));
        } else {
            SetStatus(Tr(L"已取消提取（临时文件已删除）"));
        }
        LogInfo("GUI iso extract: cancelled");
        delete outcome;
        return 0;
    }
    if (rc != 0) {
        std::wstring msg = Tr(L"提取失败：");
        msg += outcome->error.empty() ? Tr(L"未知错误")
                                      : U2W(outcome->error);
        MessageBoxW(m_hWnd, msg.c_str(), Tr(L"提取失败"),
                    MB_OK | MB_ICONERROR);
        SetStatus(Tr(L"提取失败"));
        LogWarn("GUI iso extract failed: " + outcome->error);
        delete outcome;
        return 0;
    }

    const std::wstring outFirst = outcome->extraction.firstPath;
    if (outcome->probeRc != 0) {
        std::wstring msg = Tr(L"文件已提取到：\n") + outFirst +
                           L"\n\n" + Tr(L"但 wimlib 无法读取该镜像：") +
                           U2W(outcome->probeError) +
                           Tr(L"\n\n文件已保留，未填入主界面。");
        MessageBoxW(m_hWnd, msg.c_str(), Tr(L"提取完成但镜像不可用"),
                    MB_OK | MB_ICONWARNING);
        SetStatus(Tr(L"已提取文件，但镜像无法读取"));
        LogWarn("GUI iso extract probe failed: " + outcome->probeError);
        delete outcome;
        return 0;
    }

    std::wstring msg = Tr(L"已提取：\n") + outFirst + L"\n";
    msg += Tr(L"文件大小：") + IsoSizeText(outcome->extraction.bytes) + L"\n";
    if (outcome->extraction.outputs.size() > 1)
        msg += Tr(L"分卷数：") +
               std::to_wstring(outcome->extraction.outputs.size()) + L"\n";
    msg += L"\n";
    msg += Tr(L"可用的镜像索引：");
    msg += L"\n";
    for (const auto& img : outcome->indexes)
        msg += std::to_wstring(img.index) + L": " + img.name + L"\n";

    if (m_flow.page!=wizard::Page::File || m_backupMode) OpenTask(wizard::Task::Install);
    m_wimPath = outFirst;
    SetImagePathEdit(m_wimPath);
    LoadWimImages(m_wimPath);
    SetStatus(Tr(L"已提取并载入镜像：") + outFirst);
    MessageBoxW(m_hWnd, msg.c_str(), Tr(L"提取完成"),
                MB_OK | MB_ICONINFORMATION);
    LogInfo("GUI iso extract done: " + W2U(outFirst) + " indexes=" +
            std::to_string(outcome->indexes.size()));
    delete outcome;
    return 0;
}


void CMainForm::ExportDriversFlow() {
    if (m_busy) return;
    // 2026-11-18 用户定稿：单文件版不直接导出驱动 —— 驱动要长期留在程序目录的
    // Drivers 文件夹里，而单文件版是临时解包到 %LOCALAPPDATA% 的，不能当永久家。
    // 先提示解压成文件夹版再导出；导出后可以再打包成单文件。
    if (seedrecover::IsPortableRuntime()) {
        if (CConfirmDlg::Ask2(
                m_hWnd, Tr(L"导出驱动"),
                Tr(L"驱动需要保存在程序目录的 Drivers 文件夹。\n"
                   L"请先用「工具箱 → 程序与诊断 → 把本程序解压到文件夹」。\n"
                   L"再运行解压后的 SeedRecoverUI.exe 导出。\n"
                   L"导出完成后，可以再「把本程序打包成单文件」。\n"
                   L"现在要解压到文件夹吗？"),
                Tr(L"取消"), Tr(L"解压到文件夹…"),
                /*defaultIsRight=*/false) == 1) {
            ExtractSelfFlow();
        } else {
            SetStatus(Tr(L"已取消导出驱动"));
        }
        return;
    }

    // PIT-206（用户 2026-11-01）：**导出之前先让用户选文件夹** ——
    // 程序自身是解压到 %LOCALAPPDATA% 的（临时性质），不能"悄悄"导在那里。
    const std::wstring root = seedrecover::DriversRoot();  // 默认建议位置
    std::wstring picked;
    {
        IFileOpenDialog* pDlg = nullptr;
        HRESULT hr = CoCreateInstance(CLSID_FileOpenDialog, nullptr,
                                      CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&pDlg));
        if (FAILED(hr) || !pDlg) {
            SetStatus(Tr(L"文件夹对话框创建失败"));
            return;
        }
        DWORD opts = 0;
        pDlg->GetOptions(&opts);
        pDlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM |
                         FOS_PATHMUSTEXIST);
        pDlg->SetTitle(Tr(L"选择驱动导出的文件夹"));
        {
            IShellItem* psi = nullptr;
            if (SUCCEEDED(SHCreateItemFromParsingName(root.c_str(), nullptr,
                                                      IID_PPV_ARGS(&psi))) &&
                psi) {
                pDlg->SetFolder(psi);
                psi->Release();
            }
        }
        if (SUCCEEDED(pDlg->Show(m_hWnd))) {
            IShellItem* pItem = nullptr;
            if (SUCCEEDED(pDlg->GetResult(&pItem)) && pItem) {
                LPWSTR psz = nullptr;
                pItem->GetDisplayName(SIGDN_FILESYSPATH, &psz);
                if (psz) {
                    picked = psz;
                    CoTaskMemFree(psz);
                }
                pItem->Release();
            }
        }
        pDlg->Release();
        if (picked.empty()) {
            SetStatus(Tr(L"已取消导出驱动"));
            return;
        }
    }

    SYSTEMTIME st = {};
    GetLocalTime(&st);
    wchar_t sub[80] = {};
    swprintf(sub, 80, L"\\boot-%04u%02u%02u-%02u%02u%02u", st.wYear, st.wMonth,
             st.wDay, st.wHour, st.wMinute, st.wSecond);
    const std::wstring dir = picked + sub;
    struct DriverExportResult {
        int rc = 1;
        int count = 0;
        std::wstring err;
    };
    auto res = std::make_shared<DriverExportResult>();
    RunTask(
        Tr(L"正在导出本机启动驱动..."), /*indeterminate=*/false,
        [this, dir, res](const TaskProgressFn& progress) -> int {
            res->rc = seedrecover::ExportBootCriticalDrivers(
                dir, &res->count, res->err,
                [&](int pct, const std::string& stage) {
                    return progress(pct, U2W(stage));
                });
            if (res->rc == 2) return 2;
            return res->rc;
        },
        [this, picked, root, dir, res](int) {
            if (res->rc == 2) {
                SetStatus(Tr(L"已取消导出驱动"));
                return;
            }
            if (res->rc != 0) {
                SetStatus(Tr(L"导出启动驱动失败"));
                MessageBoxW(m_hWnd,
                            (Tr(L"导出启动驱动失败：") + res->err).c_str(),
                            Tr(L"导出驱动"), MB_OK | MB_ICONERROR);
                return;
            }
            // 只有导到"自动目录"下，异机还原才会自动调用；否则提示用户手动指向。
            std::wstring lowPick = picked, lowRoot = root;
            for (auto& c : lowPick) c = (wchar_t)towlower(c);
            for (auto& c : lowRoot) c = (wchar_t)towlower(c);
            const bool autoUsed =
                lowPick.compare(0, lowRoot.size(), lowRoot) == 0;
            wchar_t msg[900] = {};
            if (autoUsed)
                swprintf(msg, 900,
                         Tr(L"已导出 %d 个硬盘（存储/输入）驱动到：\n%ls\n\n"
                            L"只含存储/输入类驱动，异机还原时将自动调用此驱动。"),
                         res->count, dir.c_str());
            else
                swprintf(msg, 900,
                         Tr(L"已导出 %d 个硬盘（存储/输入）驱动到：\n%ls\n\n"
                            L"该目录不在自动目录（%ls）内：异机还原时请把「驱动目录」"
                            L"指向它，或把它复制到自动目录。"),
                         res->count, dir.c_str(), root.c_str());
            SetStatus(Tr(L"启动驱动已导出"));
            MessageBoxW(m_hWnd, msg, Tr(L"导出驱动"),
                        MB_OK | MB_ICONINFORMATION);
        });
}

// 「镜像检查」= 完整校验（wimlib_verify_wim 全文件扫描，CLI 的 `verify` 命令同源）。
// 与备份收尾的 Probe（秒级快检，PIT-106）区分：这里用户显式要求，愿意等。
void CMainForm::StartVerifyImage() {
    if (m_busy) return;
    if (m_wimPath.empty() || !m_imageOk) {
        SetStatus(Tr(L"请先选择可用的镜像文件"));
        return;
    }
    // 大镜像（几十 GB）全量扫描要十几分钟，必须先讲清代价（默认项 = 取消）。
    // ⚠️ Ask2(owner, title, msg, ...) —— title 只能是**单行**（PIT-183）：
    // 2026-10-27 用户实测曾把整段提示写成 title，标题被裁成
    // 「将对整个镜像做完整性校验（逐字扫描）。几十GB的镜」且右边超出外框。
    if (CConfirmDlg::Ask2(
            m_hWnd, Tr(L"镜像检查"),
            Tr(L"将对整个镜像做完整性校验（逐字节扫描）。\n"
               L"几十 GB 的镜像可能需要十几分钟。\n"
               L"确定现在校验吗？"),
            Tr(L"取消"), Tr(L"开始校验"),
            /*defaultIsRight=*/false) != 1)
        return;
    m_busy = true;
    m_verifyMsg.clear();
    m_lastStageRaw.clear();
    m_lastStage = Tr(L"正在校验镜像...");
    SetStatus(m_lastStage);
    SetProgress(0);
    m_start = std::chrono::steady_clock::now();
    SetTimer(m_hWnd, 1, 1000, nullptr);
    UpdateMainAction();
    if (m_worker.joinable()) m_worker.join();
    m_cancel = false;
    try {
        m_worker = std::thread(&CMainForm::VerifyImageAsync, this);
    } catch (...) {
        LogError("GUI: unable to create image verification worker thread");
        m_busy = false;
        KillTimer(m_hWnd, 1);
        ShowProgress(false);
        UpdateMainAction();
        SetStatus(Tr(L"无法启动校验线程"));
    }
}

void CMainForm::VerifyImageAsync() {
    ::SetThreadPriority(::GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    const std::wstring img = m_wimPath;  // busy 期间 UI 已锁，这里只是取快照
    auto progressFn = [this](int pct, const std::string& stage) -> bool {
        if (m_cancel) return true;   // 返回 true = 请求中止（与其它 worker 同约定）
        auto now = std::chrono::steady_clock::now();
        auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                      now - m_lastProgressPost).count();
        const bool stageChanged = stage != m_lastStageRaw;
        if (ms < kProgressThrottleMs && pct < 100 && !stageChanged) return false;
        m_lastProgressPost = now;
        m_lastStageRaw = stage;
        PostMessage(WM_PROGRESS_UPDATE, (WPARAM)pct,
                    (LPARAM)new std::wstring(U2W(stage)));
        return false;
    };
    WimEngine wim;
    int rc = -1;
    if (wim.ok()) {
        std::wstring perr;
        bool ptmp = false;
        const std::wstring plain =
            seedrecover::ResolveImagePlain(img, progressFn, perr, &ptmp);
        if (!plain.empty()) {
            rc = wim.Verify(plain, progressFn);
            if (ptmp)
                seedrecover::ReleaseImagePlain(img);
        } else {
            m_verifyMsg = W2U(perr);
        }
    }
    if (rc == 0)
        m_verifyMsg.clear();
    else
        m_verifyMsg = W2U(WimEngine::ErrorString(rc));
    LogInfo("GUI verify rc=" + std::to_string(rc) +
            (m_verifyMsg.empty() ? "" : (" / " + m_verifyMsg)));
    ::PostMessageW(m_hWnd, WM_VERIFY_DONE, (WPARAM)rc, 0);
}
