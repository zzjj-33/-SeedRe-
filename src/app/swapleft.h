#pragma once
// A 引擎残留检测与分流（0.7，用户 2026-10-09 规格）：
//   程序运行时检测上次遗留的 <盘>:\~new / ~old ——
//     · 隔了较久（≥24h）→ 直接删除（记日志）；
//     · 刚发生的 → 接着处理（完整 ~new 复用免重解压；~old 补做清理）；
//     · 拿不准（交换中断态）→ 问用户（GUI 弹框 / CLI 询问）。
// 决策表见 docs/23 §5；纯逻辑 DecideSwapLeftover 与磁盘 IO 分离。
#include <functional>
#include <cstdint>
#include <cwchar>
#include <string>
#include <vector>

namespace seedrecover {

// PIT-282: a choice belongs to this concrete old tree, never to all future restores.
enum class OldSystemChoice { Missing, Pending, Keep, KeepSilent, Delete, DeleteSelf, Invalid };
struct OldSystemRecord {
    OldSystemChoice choice = OldSystemChoice::Missing;
    std::string createdVersion = "unknown";
    std::string softwareVersion = "unknown";
};
inline int OldSystemDialogDefault(const OldSystemRecord& r) {
    return r.choice == OldSystemChoice::Missing ? 2 : 0;
}
OldSystemRecord ParseOldSystemRecord(const std::string& text);
std::string BuildOldSystemRecord(OldSystemChoice choice, const std::string& createdVersion);
OldSystemRecord ReadOldSystemRecord(const std::wstring& oldRoot);
bool WriteOldSystemRecord(const std::wstring& oldRoot, OldSystemChoice choice,
                         std::string& detail, std::uint32_t volume = 0,
                         std::uint64_t file = 0, bool newlyCreated = false);
bool OldSystemFilesAvailable(const std::wstring& oldRoot);
// Explicit deletion only, pinned to the scanned generation. No preserve/automatic callers.
bool WriteOldSystemDeletionRecord(const std::wstring& oldRoot, OldSystemChoice choice,
    std::string& detail, std::uint32_t volume, std::uint64_t file);
bool RepairOldSystemRecordAccess(const std::wstring& oldRoot, std::uint32_t volume,
    std::uint64_t file, std::string& detail);

enum class SwapLeftAction {
    Delete,   // 直接删除（过期 / 已证明是交换完成后的垃圾）
    Reuse,    // 近期完整 ~new：还原时复用，免重解压（接着处理）
    Redo,     // 近期不完整 ~new：还原时自动删除重新解压（启动期只记日志）
    AskUndo,  // 拿不准（~old 交换中断态）：问用户 撤销搬回 / 保留不动
    AskCleanup,  // ~old 已不具备可启动系统：说明清理状态并让用户选择
    Keep,     // 已明确保留且不再提示；仅主动的返回旧系统入口可使用
};

struct SwapLeftInfo {
    wchar_t drive = 0;                     // 盘符（如 L'C'）
    bool isNew = false;                    // true=~new / false=~old
    bool hasMarker = false;                // ~new/.zj-done 存在
    unsigned long long markerContent = 0;  // 标记里的 content= 字节
    long ageHours = -1;                    // 距最近活动小时数；-1=无法判定（按"刚发生"保守处理）
    bool rootIntact = false;               //（~old）根下有 Windows 目录
    bool siblingNew = false;               //（~old）同盘 ~new 仍在
    bool rescueOk = false;                 //（~old）根下 SeedRecover-status.txt result=OK
    bool keepOldMarker = false;            //（~old）.zj-keepold 标记存在（备返模式）
    bool oldWindows = false;                //（~old）存在 Windows 目录，可作为返回候选
    OldSystemRecord oldRecord;
    std::uint32_t oldVolume = 0;
    std::uint64_t oldFile = 0;
    bool deleteRequested = false;          //（~old）根下 .zj-old-del-request 存在：
                                           // 救援层 rm+改名都删不掉 → 委托 Windows
                                           // 自动删除（登记开机 SYSTEM 任务重试）
    bool bootCleanupGuard = false;          // 根下 .zj-old-boot-cleanup：曾进入开机清理
    bool bootCleanupScheduled = false;      // 状态文件确认 SYSTEM 任务登记成功
    bool bootCleanupScheduleFailed = false; // 状态文件确认任务登记失败
    bool bootCleanupRunFailed = false;     // 已执行，但仍有残留
    bool newDeleteRequested = false;       //（~new）根下 .zj-new-del-request 存在：
                                           // 交换成功后 ~new 删不掉 → 委托 Windows
                                           // 自动删除（删除优先于复用/过期判断）
};

struct SwapLeftVerdict {
    SwapLeftAction action = SwapLeftAction::Redo;
    std::string reason;  // 日志/排障用（ASCII，不进 UI）
};

// 残留超过该小时数视为过期（用户 2026-10-09 定：24 小时）
constexpr long kSwapLeftStaleHours = 24;

// 纯策略（不碰磁盘）。ageHours<0 视为"刚发生" → 不走"过期直接删"。
SwapLeftVerdict DecideSwapLeftover(const SwapLeftInfo& i,
                                   long staleHours = kSwapLeftStaleHours);

// 删除收尾记账归一（beta.6，P3）：目录已消失 = 子树实际删净 → 失败计数清零
// （中间 rmdir 失败、补删标记后又成功，不能留着旧 fail）；目录仍在 = 至少一项
// 没删掉 → fail 至少 1。保证"界面结果 == 落盘计数"，不忽略也不虚报。
long NormalizeDeleteFail(long fail, bool dirStillThere);

// 扫描全部固定盘的 ~new / ~old（属性级检查，毫秒级）
std::vector<SwapLeftInfo> ScanSwapLeftovers();

// PIT-253：保留/中断旧系统与可丢弃残留必须分开。保护容器永不自动清理，
// 也不参与正向/反向交换；旧版本留在 .zj-trash/old-* 的内容同样一律保留。
constexpr wchar_t kRecoveryProtectionDir[] = L".zj-rollback";
// Read-only management view; no automatic or whole-container deletion.
std::vector<std::wstring> RecoveryArchiveFoldersAtRoot(const std::wstring& root);
std::vector<std::wstring> ScanRecoveryArchiveFolders();

struct RecoveryTrashEntry {
    std::wstring name;
    bool isDirectory = false;
    bool isReparsePoint = false;
    bool probeComplete = false;  // 属性/保护性子项查询失败时必须保留
    bool hasRecoveryData = false;
};

// 运行期与单测共用的纯策略：PE、未知系统盘、其他离线盘都不自动清理。
bool CanAutoCleanTrash(bool isPe, wchar_t targetDrive, wchar_t runningDrive);
// 只允许来源明确的 new-<日期>-<时间> 且无恢复数据的目录；old-*、未知名、
// 重解析点、探测失败一律保留，不能以“没有 Windows”推断旧目录是垃圾。
bool CanDeleteRecoveryTrashEntry(const RecoveryTrashEntry& entry);

// 仅清理当前正在运行的 Windows 所在盘上的安全垃圾；失败留待下次启动重试。
// 停用旧版整容器 rd /s 开机任务，禁止它绕过上面的逐项保护判据。
void CleanupTrashContainers();
void CleanupTrashContainersAsync();  // GUI 启动期用（不卡开窗）

// 克隆（备返）后首次进入新系统：任一固定盘根 ~old\.zj-keepold 存在 → true。
// 单次属性查询（不读文件），供「先搬旧日志进程序目录、再问是否删旧系统」的
// 顺序判断用（用户 2026-10-17 规格）——主窗初始化期调用，必须够快。
bool CloneFirstBootPending();

// 单盘探测 ~new（还原暂存时判定能否复用）：找到返回 true
bool ProbeSwapNew(wchar_t drive, SwapLeftInfo& out);

// 删除进度回调（ok=已删文件数, fail=失败数, taken=靠夺权删掉的数）
using DeleteProgressFn = std::function<void(long ok, long fail, long taken)>;

// 同步删除（带 busy 登记，WaitSwapCleanup 可等）+ 记日志。
// progress 非空时每删约 200 个文件回调一次（大树删除可显示进度）。
void DeleteSwapLeftover(const SwapLeftInfo& i,
                        DeleteProgressFn progress = nullptr);
// 后台线程删除（GUI 启动期用，避免大树删除卡住开窗）
void DeleteSwapLeftoverAsync(const SwapLeftInfo& i);
// 等某盘的后台删除收尾（还原暂存进 swap 分支前调用，防并发踩踏）
void WaitSwapCleanup(wchar_t drive);

// ⚠️ 已移除 `UndoSwapLeftover`（PIT-139，2026-10-13）：它是「返回旧系统」的
// 旧实现，根因两条 —— ① 根下同名一律 conflict 且 `return conflict==0 &&
// failed==0`，一有同名就恒 false，而实际上**一个字节都没搬**（零还原 + 误报
// 成功边界）；② 语义错配：docs/23 §5 的 AskUndo 决策表针对的是**交换中断、根
// 已空缺**的场景，而 keepOld 是**交换成功**、根下仍是当前系统 —— 在 Windows 里
// 改名正在运行的系统树不可回滚。
// 取代者：`ops::StageReturnOld`（写 action=returnold 契约）→ 重启 → Linux 救援层
// 的 `bootfiles/zjswap-undo.sh` 做目录反向交换（那台机器上没有进程占用）。

// 上次 DeleteSwapLeftover 是否因权限/占用没删完、已登记"下次开机由 SYSTEM
// 计划任务删除"（2026-10-30）。UI 用它把"删除未完全成功"说得更准确。
bool LastDeleteBootCleanupScheduled(wchar_t drive);

// 仅登记开机 SYSTEM 清理，不在当前进程递归删除。幂等；会留下可诊断的
// request/guard/state 标记，删除成功后由任务自行清除。
bool ScheduleSwapLeftoverCleanupAtBoot(const SwapLeftInfo& i,
                                       std::string& detail);
// Explicit keep/return cancels only this generation's approved cleanup job.
bool CancelSwapLeftoverDeletion(const SwapLeftInfo& i, std::string& detail);
// Internal SYSTEM worker: job binds a concrete no-follow ~old directory identity.
int ExecuteOldCleanupJob(const std::wstring& jobPath, std::string& detail);
inline bool OldCleanupIdentityMatches(const std::wstring& root,
    std::uint32_t expectedVolume, std::uint64_t expectedFile,
    std::uint32_t actualVolume, std::uint64_t actualFile, bool reparse) {
    return root.size() == 7 && ((root[0] >= L'A' && root[0] <= L'Z') ||
        (root[0] >= L'a' && root[0] <= L'z')) && root.substr(1) == L":\\~old" &&
        expectedVolume != 0 && expectedFile != 0 && !reparse &&
        expectedVolume == actualVolume && expectedFile == actualFile;
}

inline std::wstring OldCleanupJobId(std::uint32_t volume, std::uint64_t file) {
    wchar_t id[100]{};
    std::swprintf(id, 100, L"%08lx-%016llx", static_cast<unsigned long>(volume),
                  static_cast<unsigned long long>(file));
    return id;
}
inline bool OldCleanupJobPathMatches(const std::wstring& path,
    std::uint32_t volume, std::uint64_t file) {
    const auto slash = path.find_last_of(L"\\/");
    return slash != std::wstring::npos &&
        path.substr(slash + 1) == OldCleanupJobId(volume, file) + L".conf";
}
// Quote one argument for Windows command-line parsing, including nested /tr.
inline std::wstring CleanupQuoteArg(const std::wstring& value) {
    std::wstring result = L"\"";
    size_t slashes = 0;
    for (wchar_t c : value) {
        if (c == L'\\') { ++slashes; continue; }
        result.append(c == L'"' ? slashes * 2 + 1 : slashes, L'\\');
        slashes = 0; result += c;
    }
    result.append(slashes * 2, L'\\');
    return result + L"\"";
}

}  // namespace seedrecover
