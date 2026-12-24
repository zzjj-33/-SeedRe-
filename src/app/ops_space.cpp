// 九转还原：ops_space（阶段 2 从 src/app/ops.cpp 机械拆分而来，逻辑未改）。
// 拆分动机：0.9.96 的 ops.cpp 约 4700 行，备份/暂存/就地/引导/卷操作全部
// 混在一个翻译单元里，无法按职责 review 或单测。本文件只搬代码，不改行为。
// 备份/还原共享操作层实现。语义对齐 CLI（Phase 2-4 已验证）与旧 C# 编排器。
#include "../common/i18n.h"
#include "../common/xpress.h"  // PIT-213：单文件载荷压缩
#include "ops.h"
#include "shortcut.h"
#include "swapleft.h"
#include "universal.h"

#include <windows.h>

#include <cstdio>
#include <cstdlib>
#include <cwctype>
#include <vector>

#include "../boot/bcd.h"
#include "../boot/bootfix.h"
#include "../boot/bootpath.h"
#include "../boot/bootself.h"
#include "../boot/grub.h"
#include "../boot/task.h"
#include "../boot/uefi.h"
#include "../common/ea.h"
#include "../common/crypt.h"
#include "../common/logger.h"
#include "../common/pathutil.h"
#include "../common/cpucap.h"
#include "../common/process.h"
#include "../common/progress.h"
#include "../common/refscan.h"
#include "../common/relocate.h"
#include "../common/selfarch.h"
#include "../common/singleton.h"
#include "../common/vss.h"
#include "../common/version.h"
#include "../disk/disk.h"
#include "../disk/mbrcode.h"
#include "../wim/exclude.h"
#include "safety.h"
#include "selfdiag.h"
#include "imgsrc.h"
#include "common/file_copy.h"
#include "staged_identity.h"

#include "ops_internal.h"

namespace seedrecover {

// 目标分区是否**未**被占用（可以就地写）？—— 对外可见（ops.h），因为 GUI/CLI 要用它
// 决定提示文案（"需不需要重启"）；StageRestore 内部用的是同一个函数，不会漂移。
// 判据（用户规格）：不是正在运行的系统盘，且能对该卷加独占锁 ——
// FSCTL_LOCK_VOLUME 会因"卷上有打开的文件/句柄"而失败。
// 能就地写 → 直接还原（PE 里 / 还原到非系统盘）；否则走暂存 + 重启 + Linux。
bool CanRestoreInPlace(const PartitionInfo& t, std::string& why,
                       InPlaceReason* reason) {
    // reason：给调用方一个**稳定码**来选显示文案（GUI 确认框原来靠
    // `why.find("系统盘")` 匹配中文子串，消息一翻译就失效 —— PLAN §14 M1）
    auto setr = [&](InPlaceReason r) { if (reason) *reason = r; };
    if (t.letter.empty()) {
        setr(INPLACE_NO_LETTER);
        why = Tr("目标分区没有盘符（无法就地写）");
        return false;
    }
    wchar_t winDir[MAX_PATH] = {};
    if (GetWindowsDirectoryW(winDir, MAX_PATH) &&
        SameDrive(winDir[0], t.letter[0])) {
        setr(INPLACE_SYSTEM_DISK);
        why = Tr("目标是正在运行的系统盘（必须重启后脱机还原）");
        return false;
    }
    // 用户规格（2026-09-23）：**PE 里只要目标不是正在运行的系统盘，就应该就地还原**，
    // 不重启也不提示重启。PE 下目标分区通常并没被真正使用，但 FSCTL_LOCK_VOLUME 仍
    // 可能因各种句柄失败 → 会误判成"必须重启"（用户实测踩到）。所以 PE 下直接放行；
    // 正常 Windows 仍用卷锁判定，只有真的锁不上（分区被占用、无法就地还原）才提示重启。
    if (IsWinPE()) {
        why = Tr("在 PE 中运行（目标非运行系统盘）→ 就地还原");
        // PE 下 FSCTL_LOCK_VOLUME 常因各种句柄失败 → 不能据此判"必须重启"（会把 PE
        // 误判成"要重启"，用户实测踩到）。所以**放行**，但仍**试一下锁**：锁不上只记
        // warn 继续（而不是拒绝）——这样格式化/wimlib 真失败时日志里有线索（问题清单 M-04）。
        std::wstring peDev = L"\\\\.\\" + t.letter + L":";
        HANDLE peH = CreateFileW(peDev.c_str(), GENERIC_READ | GENERIC_WRITE,
                                 FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                 OPEN_EXISTING, 0, nullptr);
        if (peH == INVALID_HANDLE_VALUE) {
            LogWarn("PE: 打开目标卷失败 err=" + std::to_string(GetLastError()) +
                    "，仍尝试就地还原");
        } else {
            DWORD peRet = 0;
            if (DeviceIoControl(peH, FSCTL_LOCK_VOLUME, nullptr, 0, nullptr, 0,
                                &peRet, nullptr)) {
                DeviceIoControl(peH, FSCTL_UNLOCK_VOLUME, nullptr, 0, nullptr, 0,
                                &peRet, nullptr);
            } else {
                LogWarn("PE: 目标卷加锁失败（可能有句柄占用）err=" +
                        std::to_string(GetLastError()) +
                        "，仍尝试就地还原；若格式化/写入失败请先排除占用");
            }
            CloseHandle(peH);
        }
        setr(INPLACE_PE);
        return true;
    }
    std::wstring dev = L"\\\\.\\" + t.letter + L":";
    HANDLE h = CreateFileW(dev.c_str(), GENERIC_READ | GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        setr(INPLACE_OPEN_FAIL);
        why = Tr("打开目标卷失败 err=") + std::to_string(GetLastError());
        return false;
    }
    DWORD ret = 0;
    BOOL locked = DeviceIoControl(h, FSCTL_LOCK_VOLUME, nullptr, 0, nullptr, 0,
                                  &ret, nullptr);
    if (locked)
        DeviceIoControl(h, FSCTL_UNLOCK_VOLUME, nullptr, 0, nullptr, 0, &ret,
                        nullptr);
    CloseHandle(h);
    setr(locked ? INPLACE_OK : INPLACE_LOCKED);
    why = locked ? Tr("目标分区未被占用") : Tr("目标分区正被使用（有打开的文件或句柄）");
    return locked != FALSE;
}
// 还原前空间预检（P1）—— 见 ops.h。**必须在格式化之前**调用。
int CheckRestoreSpace(const std::wstring& imagePath, int index,
                      const PartitionInfo& target, std::string& err) {
    unsigned long long bytes = 0;
    // 加密镜像走容器 meta（不解密正文）；普通镜像走 wimlib。两者同一口径。
    int rc = ImageContentSize(imagePath, index < 1 ? 1 : index, &bytes);
    if (rc != 0 || bytes == 0) {
        LogError("space precheck: cannot read image size (rc=" +
                 std::to_string(rc) + ") -> skip");
        return 0;  // 读不到大小 → 不阻断
    }
    // 内容量（已扣掉硬链接重复部分）+ 10% + 300MB（NTFS 元数据/目录索引/$LogFile 等开销）
    unsigned long long need = bytes + bytes / 10 + (300ull << 20);
    unsigned long long have = target.sizeBytes;
    char buf[320];
    snprintf(buf, sizeof(buf),
             "space precheck: content %.1f GB, need ~%.1f GB, target %.1f GB",
             bytes / 1073741824.0, need / 1073741824.0, have / 1073741824.0);
    LogInfo(buf);
    if (have && need > have) {
        // L1：数值先格式化，再用固定文本拼接（译文不再当格式串）。
        char needG[32], haveG[32];
        snprintf(needG, sizeof(needG), "%.1f", need / 1073741824.0);
        snprintf(haveG, sizeof(haveG), "%.1f", have / 1073741824.0);
        err = Tr("目标分区空间不足：镜像解压后约需 ");
        err += needG;
        err += Tr(" GB（已含余量），但目标分区只有 ");
        err += haveG;
        err += Tr(" GB。\n请换更大的目标分区，或改用更小的镜像。");
        return 1;
    }
    return 0;
}

// ── Q1「先落盘后搬家」（用户 2026-10-18）────────────────────────────────────
// 还原确认后、写契约/格式化之前调用：程序家目录所在物理盘 == 目标盘时，
// 静默整包复制到安全分区 + 日志跟过去（不 re-exec：当前进程照旧跑完本次操作，
// 副本供还原后的下次使用）。触发范围仅还原/返回旧系统；备份不搬。
// 静态变量：同一进程内只判一次（RetryStagedRestore 再次调用时直接返回上次结果）。
namespace {
SettleResult g_settleResult;
}

SettleResult SettleHome(const PartitionInfo& target, bool force,
                        bool retainOnTarget) {
    // A cached failure must not block a later forced retry in the same process
    // (e.g. the user plugged a USB disk or created a data partition).
    if (g_settleResult.checked &&
        !((force || retainOnTarget) && !g_settleResult.moved))
        return g_settleResult;
    if (g_settleResult.checked) g_settleResult = SettleResult{};

    g_settleResult.checked = true;
    const int targetDiskIndex = static_cast<int>(target.diskIndex);

    // 程序目录不在固定盘（PE 的 X:\ RAM 盘 / 光盘）→ 无需搬迁
    std::wstring exeDir = ExeDir();
    if (exeDir.empty() || exeDir.size() < 2 || exeDir[1] != L':') {
        g_settleResult.detail = "exe dir not on a fixed drive -> no settle";
        return g_settleResult;
    }
    wchar_t exeLetter = (wchar_t)towupper(exeDir[0]);

    // 单文件（便携）运行：真正的程序是 ZJ_PORTABLE_SOURCE 指向的单文件；
    // `%LOCALAPPDATA%` 里的 app 只是**可再生的解压缓存**。只要单文件不在目标
    // 分区，缓存被还原覆盖不影响程序（下次双击单文件会重新解压），不需要也不
    // 应该强制搬 0.4GB 缓存（2026-11-15 现场：单盘 C:/D:，程序在 D:，缓存解压
    // 到 C:，旧逻辑把 C: 当“程序的家”而误报“没有其它固定分区”）。
    {
        const std::wstring portableSrc = PortableSourcePath();
        if (PortableSourceOutsideTarget(portableSrc,
                                        target.letter.empty() ? 0 : target.letter[0])) {
            g_settleResult.moved = true;
            g_settleResult.newHome = exeDir;
            g_settleResult.detail =
                "portable source outside target: " + W2U(portableSrc);
            LogInfo("settle: " + g_settleResult.detail +
                    " (cache is disposable; no copy needed)");
            return g_settleResult;
        }
    }
    const int exeDiskIndex = VolumeDiskIndex(exeLetter);

    LogInfo("settle: exe=" + W2U(exeDir) + " exeLetter=" +
            std::string(1, (char)exeLetter) + " targetLetter=" +
            (target.letter.empty() ? std::string("(none)")
                                   : std::string(1, (char)towupper(target.letter[0]))) +
            " targetDisk=" + std::to_string(targetDiskIndex) +
            " exeDisk=" + std::to_string(exeDiskIndex) +
            " force=" + (force ? "1" : "0"));

    // 取不到程序目录盘号 → 不搬（fail-open，不阻断还原）
    if (exeDiskIndex < 0) {
        g_settleResult.detail = "cannot resolve exe disk index -> no settle";
        return g_settleResult;
    }

    // 程序目录不在目标盘 → 无需搬迁。
    // force（需求 3）：软件在系统盘/目标盘上都搬 —— 调用方已判定，这里不再挡。
    if (!force && (targetDiskIndex < 0 || exeDiskIndex != targetDiskIndex)) {
        g_settleResult.detail = "exe dir not on target disk -> no settle";
        return g_settleResult;
    }
    if (force)
        LogInfo("settle(force): exe=" + W2U(exeDir) + " exeDisk=" +
                std::to_string(exeDiskIndex) + " targetDisk=" +
                std::to_string(targetDiskIndex) +
                " -> copying app to another fixed drive");

    // 程序目录在目标盘上 → 找安全分区（排除目标盘 + 系统盘优先非系统）
    DWORD mask = GetLogicalDrives();
    std::vector<RelocateSlot> candidates;
    wchar_t winDir[MAX_PATH] = {};
    GetWindowsDirectoryW(winDir, MAX_PATH);
    wchar_t sysLetter = winDir[0];
    const unsigned long long needBytes = AppTreeSize() + (300ull << 20);
    // 构建候选列表：所有可写固定盘，**只排除目标分区本身**（2026-11-14 用户
    // 第 1 条 + 2026-11-15 现场纠正：还原只动目标分区，同一块物理盘上的其它
    // 分区完全可以放程序副本，不能因为"同盘"就判成没空间）。光驱/可移动/
    // 网络盘由 DRIVE_FIXED 过滤掉。
    std::vector<std::wstring> probeDirs;  // 记录探针建的目录，选完后清理未选中的
    std::string availDetail;
    for (wchar_t c = L'A'; c <= L'Z'; ++c) {
        if (!(mask & (1u << (c - L'A'))))
            continue;
        if (!IsSettleCandidateDrive(c, exeLetter,
                                    target.letter.empty() ? 0 : target.letter[0])) {
            LogFileInfo(std::string("settle-candidate ") + (char)c +
                        ": skipped (self/target)");
            continue;
        }
        wchar_t root[4] = {c, L':', L'\\', 0};
        if (GetDriveTypeW(root) != DRIVE_FIXED) {
            LogFileInfo(std::string("settle-candidate ") + (char)c +
                        ": skipped (not fixed, type=" +
                        std::to_string((int)GetDriveTypeW(root)) + ")");
            continue;
        }
        // 快速可写探针
        std::wstring probeDir = std::wstring(root) + L"SeedRecover";
        CreateDirectoryW(probeDir.c_str(), nullptr);
        probeDirs.push_back(probeDir);
        const std::wstring probeFile = BuildSettleProbeFile(probeDir);
        HANDLE ph = CreateFileW(probeFile.c_str(), GENERIC_WRITE, 0, nullptr,
                                CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY |
                                                    FILE_FLAG_DELETE_ON_CLOSE,
                                nullptr);
        if (ph != INVALID_HANDLE_VALUE) {
            CloseHandle(ph);
            ULARGE_INTEGER av = {};
            unsigned long long avail = 0;
            if (GetDiskFreeSpaceExW(root, &av, nullptr, nullptr))
                avail = av.QuadPart;
            candidates.push_back(RelocateSlot{c, avail});
            char one[96];
            snprintf(one, sizeof(one), " %c:=%.1fGB", (char)c,
                     avail / 1073741824.0);
            availDetail += one;
        } else {
            LogFileInfo(std::string("settle-candidate ") + (char)c +
                        ": skipped (probe write failed err=" +
                        std::to_string(GetLastError()) + ")");
        }
    }

    const wchar_t chosen = SelectRelocateDriveWithSpace(
        candidates, needBytes, sysLetter, exeLetter);

    // 清理未选中候选盘上的空探针目录（避免在无关盘上留 SeedRecover 残迹）
    for (const auto& pd : probeDirs) {
        wchar_t pdLetter = pd[0];
        if (chosen != 0 && pdLetter == chosen)
            continue;  // 选中的保留（后续还要用它放整包）
        RemoveDirectoryW(pd.c_str());  // 只删空目录；有内容时静默失败
    }
    if (chosen == 0) {
        // Single-disk / single-partition machines (very common) have no second
        // fixed drive.  For "return to old system" we can still keep a copy of
        // the program on the target itself: zjswap-undo.sh excludes SeedRecover
        // from the root -> ~new move, so <target>:\SeedRecover\_app survives the
        // reverse swap.  This only applies to return-old; a forward restore
        // still refuses to pretend the copy is safe.
        if (retainOnTarget && !target.letter.empty()) {
            const std::wstring targetRoot = target.letter + L":\\";
            const std::wstring destRoot = targetRoot + L"SeedRecover\\_app";
            if (_wcsicmp(exeDir.c_str(), destRoot.c_str()) == 0) {
                SetLogHomeOverride(destRoot);
                g_settleResult.moved = true;
                g_settleResult.newHome = destRoot;
                g_settleResult.detail = "already retained on target " + W2U(destRoot);
                LogInfo("settle: " + g_settleResult.detail);
                return g_settleResult;
            }
            CreateDirectoryW((targetRoot + L"SeedRecover").c_str(), nullptr);
            ULARGE_INTEGER avail = {};
            if (GetDiskFreeSpaceExW(targetRoot.c_str(), &avail, nullptr, nullptr) &&
                avail.QuadPart < needBytes) {
                char buf[220];
                snprintf(buf, sizeof(buf),
                         "settle: target-retain not enough space: need=%.1fGB avail=%.1fGB",
                         needBytes / 1073741824.0, avail.QuadPart / 1073741824.0);
                g_settleResult.noSafeDrive = true;
                g_settleResult.detail = buf;
                LogWarn(buf);
                return g_settleResult;
            }
            if (CopyDir(exeDir, destRoot)) {
                SetLogHomeOverride(destRoot);
                g_settleResult.moved = true;
                g_settleResult.newHome = destRoot;
                g_settleResult.detail = "retained on target " + W2U(destRoot);
                LogInfo("settle: " + g_settleResult.detail);
                return g_settleResult;
            }
            g_settleResult.noSafeDrive = true;
            g_settleResult.detail = "retain on target copy failed: " + W2U(destRoot);
            LogWarn("settle: " + g_settleResult.detail);
            return g_settleResult;
        }
        g_settleResult.noSafeDrive = true;
        char buf[320];
        if (candidates.empty()) {
            snprintf(buf, sizeof(buf),
                     "no other fixed partition with a drive letter (need %.1fGB free)",
                     needBytes / 1073741824.0);
        } else {
            snprintf(buf, sizeof(buf),
                     "no fixed drive with enough free space: need %.1fGB, candidates:%s",
                     needBytes / 1073741824.0, availDetail.c_str());
        }
        g_settleResult.detail = buf;
        LogWarn("settle: " + g_settleResult.detail +
                " (exe dir will be lost with target)");
        return g_settleResult;
    }

    // 复制整包 + 日志 到 <chosen>:\SeedRecover\（注意行尾不能有 \，会吞下一行）
    std::wstring destRoot = std::wstring(1, chosen) + L":\\" + kRecoveryDir;
    CreateDirectoryW(destRoot.c_str(), nullptr);

    // 空间检查（选择时已按同一 needBytes 过滤，这里再核一次实际值）
    ULARGE_INTEGER avail = {};
    std::wstring availPath = std::wstring(1, chosen) + L":\\";
    if (GetDiskFreeSpaceExW(availPath.c_str(), &avail, nullptr, nullptr) &&
        avail.QuadPart < needBytes) {
        g_settleResult.noSafeDrive = true;
        char buf[160];
        snprintf(buf, sizeof(buf),
                 "settle: not enough space on %c: need=%.1fGB avail=%.1fGB",
                 (char)chosen, needBytes / 1073741824.0,
                 avail.QuadPart / 1073741824.0);
        g_settleResult.detail = buf;
        LogWarn(buf);
        return g_settleResult;
    }

    LogInfo("settle: copying app tree + logs to " + W2U(destRoot));
    bool copyOk = CopyDir(exeDir, destRoot);
    if (!copyOk) {
        g_settleResult.noSafeDrive = true;
        g_settleResult.detail = "copy to " + W2U(destRoot) + " failed";
        LogWarn("settle: CopyDir to " + W2U(destRoot) + " failed");
        return g_settleResult;
    }

    // 日志也跟过去（当前进程继续写原位置，但 LogBaseDir 从此返回新家）
    std::wstring srcLogs = LogBaseDir() + L"\\logs";
    std::wstring dstLogs = destRoot + L"\\logs";
    CreateDirectoryW(dstLogs.c_str(), nullptr);
    CopyDir(srcLogs, dstLogs);

    // 设置日志根覆盖 + 返回结果
    SetLogHomeOverride(destRoot);
    g_settleResult.moved = true;
    g_settleResult.newHome = destRoot;
    g_settleResult.detail = "copied to " + W2U(destRoot);
    LogInfo("settle: done, new home = " + W2U(destRoot));
    return g_settleResult;
}

const SettleResult& LastSettleResult() { return g_settleResult; }

// ── 需求 2（用户 2026-11-09）：镜像在光盘/U盘/网络上 → 先复制到本地盘 ─────
// 背景（2026-11-09 现场）：镜像在 UDF 光驱 E:，重启后 ISO 不再挂载，救援层
// /dev/sr0 mount=FAIL，三轮扫描后 image not found；网络镜像同理（救援层无网络）。
// 就地还原（Windows 自己读镜像）不受此限 —— 只有"暂存+重启"/常驻菜单需要复制。
bool ImageNeedsLocalCopy(const std::wstring& image) {
    if (image.empty())
        return false;
    const MediaKind k = ClassifyMedia(image);
    if (k == MediaKind::Unknown)
        return false;  // 判不出来 → 保持原行为，不额外打扰用户
    return MediaNeedsLocalCopy(k);
}

namespace {

bool EnsureDirTree(const std::wstring& dir) {
    if (dir.empty())
        return false;
    const DWORD a = GetFileAttributesW(dir.c_str());
    if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY))
        return true;
    const size_t pos = dir.find_last_of(L"\\/");
    if (pos != std::wstring::npos && pos >= 2)
        EnsureDirTree(dir.substr(0, pos));
    CreateDirectoryW(dir.c_str(), nullptr);
    const DWORD a2 = GetFileAttributesW(dir.c_str());
    return a2 != INVALID_FILE_ATTRIBUTES && (a2 & FILE_ATTRIBUTE_DIRECTORY);
}

struct CopyProgressCtx {
    ProgressFn fn;  // 可空（CLI 无进度）→ 只做同步复制
};

// CopyFileEx 进度回调（注意：返回值不是 bool，是 PROGRESS_CONTINUE/CANCEL）。
DWORD CALLBACK ImageCopyProgress(LARGE_INTEGER total, LARGE_INTEGER done,
                                 LARGE_INTEGER, LARGE_INTEGER, DWORD, DWORD,
                                 HANDLE, HANDLE, LPVOID data) {
    auto* ctx = static_cast<CopyProgressCtx*>(data);
    if (!ctx || !ctx->fn)
        return PROGRESS_CONTINUE;
    const unsigned long long t = (unsigned long long)total.QuadPart;
    const unsigned long long d = (unsigned long long)done.QuadPart;
    int pct = t ? (int)(d * 100 / t) : 0;
    if (pct > 99)
        pct = 99;  // 100% 留给调用方在"复制成功"后上报
    if (ctx->fn(pct, "image-copy"))
        return PROGRESS_CANCEL;
    return PROGRESS_CONTINUE;
}

}  // namespace

int CopyImageToLocalDir(const std::wstring& src, const std::wstring& destDir,
                        ProgressFn progress, std::wstring* out,
                        std::string* err) {
    if (out)
        out->clear();
    if (src.empty() || destDir.empty()) {
        if (err)
            *err = Tr("镜像路径或目标目录为空");
        return 1;
    }
    WIN32_FILE_ATTRIBUTE_DATA fad = {};
    if (!GetFileAttributesExW(src.c_str(), GetFileExInfoStandard, &fad)) {
        if (err)
            *err = std::string(Tr("读不到镜像文件（文件不存在或介质已移除）：")) +
                   W2U(src);
        LogError("image-copy: source unreadable " + W2U(src));
        return 1;
    }
    const unsigned long long size =
        ((unsigned long long)fad.nFileSizeHigh << 32) | fad.nFileSizeLow;
    if (!EnsureDirTree(destDir)) {
        if (err)
            *err = std::string(Tr("无法创建目录：")) + W2U(destDir);
        LogError("image-copy: cannot create dir " + W2U(destDir));
        return 1;
    }
    // 空间检查：镜像大小 + 512MB 余量
    const unsigned long long need = size + (512ull << 20);
    {
        const std::wstring root =
            destDir.size() >= 3 ? destDir.substr(0, 3) : destDir;
        ULARGE_INTEGER avail = {};
        if (GetDiskFreeSpaceExW(root.c_str(), &avail, nullptr, nullptr) &&
            avail.QuadPart < need) {
            char buf[200];
            snprintf(buf, sizeof(buf),
                     "not enough space on %s: need=%.2fGB avail=%.2fGB",
                     W2U(root).c_str(), need / 1073741824.0,
                     avail.QuadPart / 1073741824.0);
            LogWarn(std::string("image-copy: ") + buf);
            char msg[220];
            snprintf(msg, sizeof(msg),
                     "%s %.2f GB / %.2f GB", Tr("目标盘空间不足：需要"),
                     need / 1073741824.0, avail.QuadPart / 1073741824.0);
            if (err)
                *err = msg;
            return 1;
        }
    }
    std::wstring dst;
    LogInfo("image-copy: " + W2U(src) + " -> directory " + W2U(destDir) + " size=" +
            std::to_string(size) + " media=" + MediaKindTag(ClassifyMedia(src)));
    CopyProgressCtx ctx{progress};
    DWORD e = ERROR_SUCCESS;
    if (!CopyFileUnique(src, destDir, progress ? ImageCopyProgress : nullptr,
                         progress ? &ctx : nullptr, dst, e)) {
        if (e == ERROR_REQUEST_ABORTED) {
            LogInfo("image-copy: aborted by user");
            return 2;
        }
        char buf[128];
        snprintf(buf, sizeof(buf), "CopyFileEx failed err=%lu", (unsigned long)e);
        LogError(std::string("image-copy: ") + buf);
        if (err)
            *err = std::string(Tr("复制镜像失败（详见日志）：")) + W2U(destDir);
        return 1;
    }
    if (progress)
        progress(100, "image-copy");
    LogInfo("image-copy: done " + W2U(dst));
    if (out)
        *out = dst;
    return 0;
}

// ── A 引擎空间预检（用户 2026-10-09 规格，docs/22 §1.1）────────────────
bool EstimateSwapSpace(const PartitionInfo& target,
                       unsigned long long imageContentBytes,
                       SwapSpaceEstimate& out) {
    out = SwapSpaceEstimate{};
    out.content = imageContentBytes;
    if (target.letter.empty())
        return false;
    std::wstring root = target.letter + L":\\";
    auto fsz = [&](const wchar_t* name) -> unsigned long long {
        WIN32_FILE_ATTRIBUTE_DATA fad = {};
        if (!GetFileAttributesExW((root + name).c_str(), GetFileExInfoStandard,
                                  &fad))
            return 0;
        ULARGE_INTEGER u;
        u.HighPart = fad.nFileSizeHigh;
        u.LowPart = fad.nFileSizeLow;
        return u.QuadPart;
    };
    out.pagefile = fsz(L"pagefile.sys");
    out.swapfile = fsz(L"swapfile.sys");
    out.hiberfil = fsz(L"hiberfil.sys");
    out.slack = imageContentBytes / 10 + (2ull << 30);  // 内容×10% + 2GB
    out.required =
        out.content + out.pagefile + out.swapfile + out.hiberfil + out.slack;
    ULARGE_INTEGER freeAvail = {}, total = {}, totalFree = {};
    if (GetDiskFreeSpaceExW(root.c_str(), &freeAvail, &total, &totalFree))
        out.freeBytes = freeAvail.QuadPart;
    else
        out.certain = false;
    out.enough = out.freeBytes >= out.required;
    // 不够（或读不到空闲）→ 不确定：上层弹一次让用户确认（用户规格：
    // "够 → 直接开始；不确定的让用户自己确认"）。
    if (!out.enough)
        out.certain = false;
    return true;
}

// 供 GUI 在确认框之前预判 A 引擎空间（用户 2026-10-20 规格）：
// "开始前直接显示 需要 X GB / 可用 Y GB；够就不提示，不够才禁用 A 引擎按钮"。
bool QuerySwapSpace(const std::wstring& imagePath, int index,
                    const PartitionInfo& target, SwapSpaceEstimate& out) {
    out = SwapSpaceEstimate{};
    unsigned long long bytes = 0;
    int rc = ImageContentSize(imagePath, index < 1 ? 1 : index, &bytes);
    if (rc != 0 || bytes == 0)
        return false;  // 读不到大小 → 无法判定（按"够"继续，与原行为一致）
    return EstimateSwapSpace(target, bytes, out);
}

std::string RestorePreparationKey(const RestoreRequest& req) {
    return "keep_old=" + std::to_string(req.keepOld ? 1 : 0) +
        "\nuniversal=" + std::to_string(req.universal ? 1 : 0) +
        "\ndrivers=" + W2U(req.driverDir) + "\ncomputer_name=" + W2U(req.computerName);
}

bool QueryRestorePreparation(const RestoreRequest& req,
    const PartitionInfo& target, RestorePreparationEstimate& out) {
    out = {};
    if (!QuerySwapSpace(req.image, req.index, target, out.fresh)) return false;
    out.availability.freshEnough = out.fresh.enough;
    out.reuseRequired = req.universal ? (2ull << 30) : (256ull << 20);
    out.availability.reuseEnough = out.fresh.freeBytes >= out.reuseRequired;
    ExistingPathIdentity source;
    if (target.letter.empty() || req.formatSwap ||
        !ReadExistingPathIdentity(req.image, source, out.detail)) return true;
    const auto newRoot = target.letter + L":\\~new";
    std::string markerText;
    StagedImageMarker marker;
    if (!ReadStagedTextFile(newRoot + L"\\.zj-done", markerText, out.detail) ||
        !ParseStagedImageMarker(markerText, marker, out.detail)) return true;
    const auto state = InspectStagedPreparation(newRoot,
        source, req.index, out.fresh.content, marker.preparationKey, out.detail);
    out.preparedDataReusable = state != PreparationState::Invalid;
    out.preparedKey = marker.preparationKey;
    out.availability.reusable = out.preparedDataReusable && out.preparedKey == RestorePreparationKey(req);
    out.needsPreparation = state == PreparationState::NeedsPreparation;
    // Existing extracted bytes are already allocated. Reserve working room for
    // contracts/boot files and driver servicing rather than another full tree.
    return true;
}

}  // namespace seedrecover

