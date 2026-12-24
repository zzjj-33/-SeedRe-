#pragma once
// 备份/还原共享操作层：CLI 与 GUI 共用单一实现（AGENTS.md §4 模块职责）。
// 语义对齐旧 C# BackupOrchestrator/RestoreOrchestrator（已冻结契约）。
#include <functional>
#include <string>
#include <vector>

#include "../disk/disk.h"
#include "../wim/wim.h"
#include "advice.h"  // ErrAdvice / ErrorAdvice（M1 从本文件迁到 advice.h，留在命名空间同处）
#include "restore_plan.h"
#include "boot/resume.h"

namespace seedrecover {

struct BackupRequest {
    std::wstring source = L"C:/";  // 盘符根触发热备（snapshot+排除配置）
    std::wstring dest;             // 目标 WIM/ESD 全路径（必填）
    std::string compress = "fast"; // fast | maximum | recovery
    std::wstring name = L"Backup"; // 子镜像名
    bool append = false;           // true=追加到已有 WIM
    bool verify = false;           // true=写完后跑 wimlib_verify_wim
    bool snapshot = false;         // true=强制 VSS 快照（非盘符根也可用，如活动数据库目录）
    // true=**禁止** VSS 快照（冷备）：盘符根默认走 VSS 热备，但 PE / 离线卷 /
    // 挂载的 VHD 卷上 VSS 不可用（rc=89）→ 显式冷备（CLI --no-snapshot）。
    bool noSnapshot = false;
    int  cpuCap = 0;               // CPU 硬上限百分比（0=不限；1..100，见 common/cpucap.h）
    // true=把 ESP 分区并入主镜像（方案 C，用户 2026-09-30 规格 / 无忧 66 楼）：
    // ESP 作为同一文件里的子镜像（name="ESP"）一起写出；还原时由暂存契约
    // esp_index 定位、救援层恢复到 ESP 分区。无 ESP / 失败不致命（见 RunBackup：
    // 主镜像经 <dest>.stage 原子落盘，ESP 失败不损坏主镜像）。
    bool esp = false;
    // 加密备份（ZJENC1，docs/30）：非空 = 用该口令加密。输出文件名必须是 .zje
    // （GUI/CLI 负责把后缀改好），落盘后**不保留明文**。
    std::wstring password;
    // 备份准备阶段（VSS 建快照，早于 wimlib 进度回调）的取消检查：返回 true
    // 表示用户已选「终止并退出」。为空 = 不检查（CLI）。
    std::function<bool()> cancelled;
    // 用户选择“跳过这些文件并重试”时，把相对排除路径传给捕获配置。
    // 每行以反斜杠开头，例如 \Users\user\OneDrive\cache.bin。
    std::vector<std::wstring> excludeExtra;
    // 捕获因读取失败中止时，回传无法读取的绝对/快照路径（GUI 用于列清单）。
    // 可为空；只在失败路径写，主线程 join 后读取。
    std::vector<std::wstring>* unreadableOut = nullptr;
};

// 重启进内置救援层的冷备份（1.0.1.3）：源卷 = 运行中的系统分区，重启后由
// Linux 救援层只读采集到 dest。不是 PE/离线卷的 --no-snapshot 冷备（后者仍走
// RunBackup 的 noSnapshot）。dest 必须位于非源分区、本地固定盘。
struct ColdBackupRequest {
    int disk = 0;
    int part = 0;
    std::wstring dest;
    std::string compress = "fast";  // fast | maximum | recovery
    std::wstring name = L"Backup";
    bool esp = false;               // 预留：当前版本不合并 ESP，GUI 会先拒绝
    // 用户在确认框里明确同意覆盖同名目标镜像（2026-12-01）。只在目标当时
    // 已存在时置 true；救援层会在采集成功后替换它，失败则保留旧镜像。
    bool overwrite = false;
    // 发现旧任务/旧契约时是否允许继续（2026-12-06 用户定稿）：
    // GUI 先展示「取消 / 强行继续」，用户确认后置 true；冷备会先清掉旧契约
    // 再写本次任务。CLI/无人值守默认 false，保持 fail-closed。
    bool forceStrayContracts = false;
    // 暂存期间的取消检查（2026-12-02）：返回 true 表示用户已选「终止并退出」。
    // 任务写入后、武装启动入口前取消时，清理本次刚写的契约；武装完成后不能
    // 假装撤销，由 GUI 明确告知任务已保留。为空 = 不检查（CLI）。
    std::function<bool()> cancelled;
};

struct RestoreRequest {
    RestorePath path = RestorePath::Automatic;
    PreparationChoice preparation = PreparationChoice::Automatic;
    // Optional UI confirmation identity. Empty preserves existing CLI semantics.
    std::string confirmedTargetIdentity;
    std::wstring confirmedTargetVolume;
    std::wstring image;  // WIM 全路径
    int disk = 0;        // 目标磁盘号
    int part = 0;        // 目标分区号（1-based）
    int index = 1;       // 子镜像（1-based）
    bool repairBoot = true;
    // 还原引擎（0.7，docs/21/22/23）：""/"block" = B 引擎（Linux apply）；
    // "swap" = A 引擎（Windows 原生解压到 <目标>:\~new + Linux 仅改名交换）。
    std::string engine;
    // 备返（用户 2026-10-09 规格）：true = 交换后保留 ~old，往新系统桌面
    // 放管理 GUI 快捷方式 + 注入 RunOnce 让新系统**首启自动运行本程序**
    //（用户 2026-10-17 规格：先搬日志回程序目录，再弹「是否删除旧系统」）；
    // false = 开机 RunOnce 静默删 ~old。
    bool keepOld = false;
    // 目标已有 ~OLD 时的二选一（用户 2026-11-14）：
    //   true  = 保留以前的旧系统；当前系统不备份（交换时进 ~discard 后删除）
    //   false = 把当前系统保留成旧系统（旧 ~OLD 删除/让位）
    bool keepExistingOld = false;
    // H4（1.0）：还原前做**全量校验**（wimlib 读全文件，默认关闭）。
    // 默认只做毫秒级快速结构预检；打开后走 WimEngine::Verify，耗时与镜像大小成正比，
    // 跳过时日志/结果页会写明"镜像未校验"。
    bool verifyImage = false;
    // 异机还原（2026-10-21，0.9）：仅 Win10/11；A 引擎/PE 就地生效。
    // 最小化 = 启用 in-box 启动存储驱动；driverDir 非空 = 再注用户驱动包。
    bool universal = false;
    std::wstring driverDir;
    // 加密镜像口令（docs/30）。空 = 未提供（加密镜像会被拒绝并提示）。
    // 引擎矩阵：A 引擎（swap）/PE 就地还原支持；B 引擎（block）与常驻菜单拒绝。
    std::wstring password;
    // ── PIT-211（用户 2026-11-02）──
    // A 引擎：解压前先格式化目标分区（仅目标未被占用/PE 里可用）。
    bool formatSwap = false;
    // 就地还原：是否格式化目标分区。false = 保留文件系统、只清空内容（PIT-214）。
    bool formatTarget = true;
    // 就地还原：把旧系统整体移到 <目标>:\~old 再解压新系统（PIT-216，用户 2026-11-03）。
    // 与"格式化"互斥；需要约 1.5 倍空闲空间；之后可用「返回旧系统」回退。
    bool preserveOld = false;
    // B 引擎：Linux 侧 "format"（默认，mkntfs）或 "keep"（保留文件系统、清空内容）。
    std::string targetMode = "format";
    // 非空 = 还原后把计算机名改成它（离线改 SYSTEM 库；B 引擎交给首启助手）。
    std::wstring computerName;
    // 引导方式不匹配（BIOS 会话 + GPT 目标 / UEFI 会话 + MBR 目标）时是否继续。
    // 用户 2026-11-09 定案：不再硬拒绝 —— GUI 弹"我确认，仍要继续"（默认取消），
    // 用户确认后置 true；CLI 不设置 → 保持拒绝（无交互可确认）。
    bool allowBootPathMismatch = false;
};

// 备份。覆盖确认由调用方负责（CLI --yes / GUI 对话框）。
// 返回：0 成功；1 失败（err=原因 UTF-8）。
// adv（可选）：失败时给出**建议码**，供 ErrorAdvice 取"下一步怎么办"
//（M1：不再靠中文关键词猜，见 advice.h）。
int RunBackup(const BackupRequest& req, ProgressFn progress, std::string& err,
              ErrAdvice* adv = nullptr,
              std::vector<std::wstring>* skipped = nullptr);

// 重启进救援层冷备份：写 action=backup 契约 + 武装一次性启动入口。
// 成功返回 0 且 needReboot=true；源/镜像分区身份在重启前冻结。
int StageColdBackup(const ColdBackupRequest& req, std::string& err,
                    bool* needReboot, ProgressFn progress,
                    ErrAdvice* adv = nullptr);

// 就地还原不可行的原因码（M1：替代 GUI 里 `why.find("系统盘")` 这种中文子串匹配，
// 否则消息一翻译判定就失效）。文案仍由调用方决定（各自语言各自渲染）。
enum InPlaceReason {
    INPLACE_OK = 0,       // 可就地还原（不重启）
    INPLACE_NO_LETTER,    // 目标无盘符
    INPLACE_SYSTEM_DISK,  // 目标是正在运行的系统盘 → 必须重启脱机还原
    INPLACE_LOCKED,       // 卷被占用（锁不上）→ 必须重启
    INPLACE_OPEN_FAIL,    // 打开目标卷失败
    INPLACE_PE,           // PE 中放行
};

// 目标分区是否可以**就地还原**（不重启）？
// 供调用方（GUI 的确认框文案、CLI 的提示）决定"要不要说重启"——
// StageRestore 内部调用的是同一个函数，两处不会漂移（PIT-072）。
// 判据：目标不是正在运行的系统盘，且能对目标卷加独占锁（FSCTL_LOCK_VOLUME）。
bool CanRestoreInPlace(const PartitionInfo& target, std::string& why,
                       InPlaceReason* reason = nullptr);

// 给常见失败配一句"下一步怎么办"（P8）。CLI 打印、GUI 弹窗都会附上它。
// 实现已迁到 advice.h / advice.cpp（**按建议码取词**，不再匹配消息文本）。

// 还原前**空间预检**（P1）：镜像的**未压缩**内容大小 vs 目标分区大小。
// 必须在"格式化之前"拦下，否则会出现"数据没了、系统也没装上"（先格式化再 apply）。
// 返回：0 = 够（或无法判定 → 不阻断，让流程继续）；1 = 空间不足（err=给用户看的说明）。
int CheckRestoreSpace(const std::wstring& imagePath, int index,
                      const PartitionInfo& target, std::string& err);

// 还原。**两种执行方式自动选择**（PIT-064）：//   * 目标分区**没被占用**时（在 PE 里、或目标是别的分区）→ 就地还原：格式化 +
//     apply + 修引导，**不重启**（needReboot=false）；
//   * 目标被占用（还原正在运行的系统盘）→ 暂存任务 + 重启进 Linux 救援层执行
//     （§2 禁令1），needReboot=true。
// 返回：0 成功；1 失败；4 安全门禁拒绝；7 系统已写入但引导未完成；
// 8 系统已写入但异机准备未完成。7/8 仍非零，CLI 对外映射为通用失败 1。
// err 说明具体阶段；不能把 7/8 当“尚未写盘”或直接重复还原。
// adv（可选）：失败时给出建议码（空间不足/半截镜像/镜像在目标分区内/权限…）。
int StageRestore(const RestoreRequest& req, std::string& err,
                 bool* needReboot = nullptr, ProgressFn progress = nullptr,
                 ErrAdvice* adv = nullptr);

// 一键重试（P3 / PIT-148，用户 2026-10-14 规格）：从 <exeDir>\restore-task.conf
// 重建 RestoreRequest（按 target_offset/size/serial 匹配当前磁盘表）并重新
// StageRestore。**只用于 A/B 类失败**（未动目标 / 引导未验证，判定见
// common/rescue_decision.h::RescueStepRetryable）—— C 类（mkntfs/apply 已动盘）
// 救援层已自动重试 ×2，此处 fail-closed 不提供。
// keep_old 不在 conf 原设计里（PIT-148 起新增），老 conf 缺键按 false。
// 返回：0 成功（*needReboot 由 StageRestore 决定）；1 失败（err=原因）；
//       2 conf 缺失/action 非 restore（err=说明）；4 找不到目标盘（err=说明）。
// StageRestore结果原样保留，包括6取消、7/8已写入但后续未完成；不得压成普通失败。
int RetryStagedRestore(std::string& err, bool* needReboot = nullptr,
                       const std::function<bool()>& cancelled = {},
                       ProgressFn progress = {});

// 安装/更新「一键还原菜单项」（用户 2026-09-29 规格）：
//   把当前选中的 **镜像 + 目标分区** 写成**常驻任务契约**（目标分区根 `_seedre*.log`
//   + 软件目录 `restore-task.conf`），并部署救援环境 + **常驻**启动项
//   （UEFI 写固件启动项、BIOS 写 BCD 实模式扇区项）。
//   与 `StageRestore` 的区别：**不重启、不设单次启动**（不写 BootNext / bootsequence），
//   留给用户在开机菜单里自行选择；进入救援层后按契约把镜像还原到目标分区。
//   与 `StageRestore` 共用同一套安全检查与契约写入（只是模式不同），不会漂移。
// 返回：0 成功；1 失败；2 参数错（缺镜像 / 目标无盘符）；4 危险目标被拒；5 镜像不可用。
// progress（2026-10-18 新增）：与 StageRestore 同款进度回调（菜单安装要走完整
//   ~new 解压 + 引导层部署，GUI 异步化后经它上报进度/阶段）。
int StageRestoreMenu(const RestoreRequest& req, std::string& err,
                     ProgressFn progress = nullptr, ErrAdvice* adv = nullptr);

// 清除绑定目标/代次的根契约与来源匹配的~new；不全盘扫描，不碰~old。
// 未能确认归属的数据保留，keep回传原因；读/删失败不报完成。
bool CleanupMenuStaging(std::string& log, std::wstring* keep = nullptr,
    const std::string* expectedBinding = nullptr);
// References -> staging -> binding. A failed/cancelled step keeps later data;
// false also forbids deleting the program itself.
bool RemoveRecoveryMenu(std::string& log, std::wstring* keep = nullptr,
                        const std::function<bool()>& cancelled = {});
// Remains discoverable after a partially deleted binding; the GUI must still
// offer explicit cleanup/retry even when the contract cannot be read anymore.
bool HasInstalledMenu();

// ── 返回旧系统（PIT-139，2026-10-13，方案 C）─────────────────────────
// A 引擎 keepOld 备返的撤销。**必须重启进 Linux 救援层完成目录反向交换** ——
// 在 Windows 里改名正在运行的系统树（根 -> ~new、~old -> 根）不可回滚，
// 救援层里没有进程占用，纯同卷改名、秒级、可中断续做（见 docs/23 §5）。
// Windows 侧只做：暂存契约(action=returnold) + 无条件部署引导层 + 单次启动 +
// 写待执行标记 + 返回 needReboot=true（调用方负责 shutdown /r）。
// 前置：目标根有完整旧系统 `~old\Windows` 且根有完整新系统 `\Windows`；
//       软件目录不得位于目标盘（否则程序会把自己搬走）。
// 返回：0 成功；1 失败（err=原因）；4 前置不满足（err=说明，此时应让用户
//       改选「删除旧系统」，或先在别处运行本程序）。
// allowBootPathMismatch：同 RestoreRequest（GUI 已让用户确认"仍要继续"）。
int StageReturnOld(const PartitionInfo& target, std::string& err,
                   bool* needReboot = nullptr,
                   bool allowBootPathMismatch = false);

// ── Q1「先落盘后搬家」（用户 2026-10-18）────────────────────────────────────
// 还原确认后、写契约/格式化之前调用：程序家目录所在物理盘 == 目标盘时，
// 静默整包复制到安全分区 + 日志跟过去（不 re-exec：当前进程照旧跑完本次操作，
// 副本供还原后的下次使用）。触发范围仅还原/返回旧系统；备份不搬。
// target = 目标分区（用其 diskIndex/letter）；force 时软件在系统盘/目标盘上也搬。
//   force（用户 2026-11-09 需求 3）：软件在**系统盘 / 目标盘**上时也要搬（不再要求
//   "exe 盘 == 目标盘"）；候选分区同时排除系统盘与目标盘。GUI 在确认框之后、
//   暂存之前调用；失败只记日志 + noSafeDrive，不阻断还原（与原有语义一致）。
// 返回：checked=是否已判定；moved=已复制到安全分区；noSafeDrive=在目标盘上但
//       找不到安全分区（仅此情况弹警告）；newHome=moved 时的新家目录。
// retainOnTarget（返回旧系统专用）：没有其它固定盘时，把程序副本保留在
//   <目标>:\SeedRecover\_app —— zjswap-undo.sh 的反向交换不会搬走/删除 SeedRecover，
//   因此副本可存活；正向还原仍不使用该分支，避免把副本误当成安全家。
struct SettleResult {
    bool checked = false;
    bool moved = false;
    bool noSafeDrive = false;
    std::wstring newHome;
    std::string detail;  // 一行摘要（写日志/取证）
};
SettleResult SettleHome(const PartitionInfo& target, bool force = false,
                        bool retainOnTarget = false);
const SettleResult& LastSettleResult();

// ── 需求 2/3（用户 2026-11-09）：镜像/软件的"重启后可读"保障 ──────────────
// 镜像是否放在**重启进救援层后读不到**的位置（光盘 / U盘 / 网络 / UNC）。
// 就地还原（Windows 自己读镜像）不受此限；只有"暂存+重启"与常驻菜单需要复制。
bool ImageNeedsLocalCopy(const std::wstring& image);
// 把镜像复制到本地固定盘目录（destDir 不存在会自动建；同名**不覆盖**，改名
// name_1.ext）。destDir 建议：软件目录\images（软件目录安全时）或
// <数据盘>\SeedRecover\images（软件目录在系统盘/目标盘时）。
// progress：同 ProgressFn（返回 true = 用户请求中止）。
// 返回：0 成功（*out = 副本全路径）；1 失败（*err = 用户可读原因）；2 已中止。
int CopyImageToLocalDir(const std::wstring& src, const std::wstring& destDir,
                        ProgressFn progress, std::wstring* out,
                        std::string* err);

// 目标根是否具备「返回旧系统」的条件（纯只读探测，不写任何东西）。
// 供 GUI/CLI 决定按钮态与确认框文案；与 StageReturnOld 内部同一判据，不会漂移。
bool DetectReturnOldCapability(const PartitionInfo& target, bool* hasOldTree,
                               bool* hasRootTree, std::string& detail);

// 便捷入口（CLI）：按磁盘号/分区号定位后调 StageReturnOld。
// disk/part 都 < 0 时自动找「根有 \Windows 且 ~old\Windows 也在」的第一块固定盘。
int StageReturnOldByDiskPart(int disk, int part, std::string& err,
                             bool* needReboot = nullptr);

// 读取"已安装菜单项"绑定的镜像/目标（供 GUI 显示与"是否与当前选择一致"判断）。
// 数据源：<exeDir>\restore-task.conf（StageRestore/StageRestoreMenu 写的副契约）。
// 返回 false = 没有绑定信息（未安装，或软件目录不是可写位置）。
bool ReadMenuBinding(std::wstring* imagePath, int* imageIndex,
                     unsigned long long* targetOffset,
                     unsigned long long* targetSize);

// 删除"菜单绑定"副契约（<exeDir>\restore-task.conf|json）：「删除菜单 / 清除
// 引导项」时必须一起删 —— 否则 ReadMenuBinding 仍判"已安装"，按钮回不到
// 「安装菜单」（用户 2026-10-05 实测 bug）。
void DeleteMenuBinding();

// ── A 引擎（0.7）空间预检（用户 2026-10-09 规格，docs/22 §1.1）────────
// 需要空闲 ≥ 解压内容量 + pagefile.sys + swapfile.sys + hiberfil.sys
//            + 余量（内容×10% + 2GB）。
// 策略：够 → 直接开始（不问）；临界/不确定 → 上层弹一次让用户确认。
struct SwapSpaceEstimate {
    unsigned long long content = 0;    // 镜像未压缩内容量（调用方传入）
    unsigned long long pagefile = 0;   // 目标盘当前实际大小（读不到按 0）
    unsigned long long swapfile = 0;
    unsigned long long hiberfil = 0;
    unsigned long long slack = 0;      // 内容×10% + 2GB
    unsigned long long required = 0;   // 合计
    unsigned long long freeBytes = 0;  // 目标盘当前空闲
    bool enough = false;               // free >= required
    bool certain = true;               // 空闲值读取成功（false=让用户确认）
};
bool EstimateSwapSpace(const PartitionInfo& target,
                       unsigned long long imageContentBytes,
                       SwapSpaceEstimate& out);

// 供 GUI 在**确认框之前**预判 A 引擎空间（用户 2026-10-20 规格）：
// 用镜像未压缩内容量 + EstimateSwapSpace（内容+页文件+余量 vs 目标盘可用）。
// 返回 true = 已判定（out.enough 有效；freeBytes==0 视为读不到，不据此拦截）；
// false = 无法判定（镜像大小读不到等）→ 调用方按"够"处理、保持原行为。
bool QuerySwapSpace(const std::wstring& imagePath, int index,
                    const PartitionInfo& target, SwapSpaceEstimate& out);
struct RestorePreparationEstimate {
    SwapSpaceEstimate fresh;
    PreparationAvailability availability;
    bool preparedDataReusable = false;
    std::string preparedKey;
    unsigned long long reuseRequired = 0;
    bool needsPreparation = false;
    std::string detail;
};
std::string RestorePreparationKey(const RestoreRequest& req);
bool QueryRestorePreparation(const RestoreRequest& req,
    const PartitionInfo& target, RestorePreparationEstimate& out);

// 本次还原/装菜单该走哪套引导链（PIT-092）：UEFI 固件 **且** 目标盘 GPT →
// UEFI/ESP；否则（含"UEFI 固件 + MBR 盘"）BIOS/GRUB4DOS。GUI 用它给
// "安装菜单成功"的提示选对说法（UEFI=开机按快捷启动键选固件启动项（键名按
// 品牌识别，见 common/bioskey）；
// BIOS=开机菜单里选 SeedRecover 条目）—— 与 StageRestoreImpl 内部同一函数，
// 不会漂移（PIT-072 同款做法）。
bool UseUefiBootFor(const PartitionInfo& target);

// 修复引导（docs/15 · P5）：给**已经坏的机器**用 —— 不重装即可修好引导。
//   disk < 0 / part <= 0 → 不限制该项；disk=0 是有效的首盘。
//   自动候选不唯一时明确拒绝，GUI 使用选中的系统盘或让用户选择。
//   否则用指定的 磁盘号/分区号（分区必须有盘符）。
// 流程：定位系统盘 → 找 ESP（GUID → mountvol → FAT 回退）→ 模板/空间预检 →
//       bcdboot（缺失时用随包引导资产）→ 产物断言；BIOS 另补 PBR/MBR 代码。
// 返回：0 成功；1 失败（msg 为 UTF-8，含分区表摘要等诊断）。
int RepairBoot(int disk, int part, std::string& msg);
std::vector<PartitionInfo> FindBootRepairCandidates(const std::vector<DiskInfo>& disks,
                                                  int disk = -1, int part = -1);
// The confirmed GUI/retry target cannot change between attempts.
int RepairBoot(const PartitionInfo& target, const std::string& identity, std::string& msg,
               const std::function<bool()>& cancelled = {});

// 「更多功能 → 整理启动菜单（本程序与固件残留）」（用户 2026-11-14 第 3 条）：
// 只处理**当前运行系统**的 BCD（BIOS = <系统盘>:\Boot\BCD，UEFI = ESP 的
// \EFI\Microsoft\Boot\BCD）：删除本程序自己的恢复/临时/固定 loader 项，
// 合并同一个 C:\Windows 的标准 Windows 重复项；第三方/自定义 loader 保留，
// displayorder 原顺序不变；磁盘上的 grldr/menu.lst/SeedRecover 不动。
// 返回：0 成功；1 失败（msg 含原因/回读结果）；removed = 实际删除条数。
int ConsolidateBootMenuNow(int& removed, std::string& msg,
                           const std::function<bool()>& cancelled = {});

// 「安装到启动」前的能力扫描（2026-10-28 用户规格：先「扫描」再决定要不要
// 「解压」）。判断该镜像能否**只靠 Linux 救援层**还原（block 引擎，Windows 侧
// 不解压）——只读镜像元数据（秒级、不动任何分区）：
//   返回 true  = 可以在救援层直接还原（安装时无需解压）；
//   返回 false = 需要先在 Windows 侧解压（A 引擎），原因见 badReparse/encrypted
//                （重解析点个数 / EFS 加密文件个数）；err 只在读不出镜像时给原因。
bool CanRestoreInLinuxOnly(const std::wstring& image, int index,
                           size_t* badReparse, size_t* encrypted,
                           std::string& err);

// ── 「被安全软件拦截」的结构化信号（2026-10-28，用户规格）──────────
// 火绒/360 会拦本进程写引导区/启动项（实测：`bootsect` 这类微软签名工具放行，
// 我们自己的进程一律 ERROR_ACCESS_DENIED）。GUI 要据此弹「请退出防护 → 重试」，
// 而不是让用户自己猜。**不靠解析提示文案**（文案会翻译/改动），用线程局部标志：
//   · 每次操作前 ResetBootBlocked()；
//   · 操作结束（同一线程）TakeBootBlocked() 取走并清零。
// 目前会置位的点：BootWriteBlockedHint()（BCD/固件变量写失败）、
// RepairBoot 的 PBR 写入失败、EnsureNtfsBootRegion 失败。
void ResetBootBlocked();
bool TakeBootBlocked();

// ── 暂存任务"数据面"自检（PIT-198，2026-11-01 用户规格）──────────────
// 光看 logs\pending-restore.txt 只能证明"曾经暂存过"，**证明不了现在还能执行**。
// 按 action/engine 检查目标契约和准备数据；swap 需要带镜像身份的 ~new，
// block 不需要 ~new，returnold 检查旧系统。解压内容量不等于镜像容器文件长度。
// 未能确认完整时只报告状态，不擅自清理待执行任务或临时启动项。
enum class StagedTaskState {
    None,        // 没有待执行标记
    Ok,          // 对应任务类型的准备数据与启动条件完整
    MissingNew,  // 对应任务准备数据缺失 / 身份不符
    NoContract,  // 目标盘根找不到 _seedre*.log
    NoBootEntry  // UEFI 临时启动项不在了
};
StagedTaskState CheckStagedTaskState(std::string* detail = nullptr, int* firmwareEntry = nullptr);
// Explicit user action: verify then re-arm existing task; never restage/reboot.
int ArmExistingStagedTask(std::string& err, BootResumeSnapshot& before,
                          const std::function<bool()>& cancel = {});
bool UndoExistingStagedArm(BootResumeSnapshot& before, std::string& err);

// 清掉失效暂存留下的痕迹（陈旧 _seedre 契约 + UEFI 临时启动项），返回清除项数。
int CleanupStaleStagedTask();

// ── 自我打包 / 解包（PIT-207，用户 2026-11-01：GUI「更多功能>>」里随时可用）──
// PackSelfToSingleFile：把 appDir 打成"自解压单文件"（容器格式与
//   tools/portable-pack.py 一致：stub + [ZJF4 压缩 / ZJF1 原样条目]… + ZJEND + [ZJFT|u64]）；
//   stub 取自 <appDir>\bootfiles\portable-stub.exe（随包分发）。
// ExtractSelfToFolder：把 appDir 复制到 destDir（跳过 logs/.zj-stamp/单文件自身）。
// progress(done,total,current) 在 worker 线程调用；返回 false = 用户取消。
using SelfPackProgressFn =
    std::function<bool(int, int, const std::wstring&)>;
bool PackSelfToSingleFile(const std::wstring& appDir,
                          const std::wstring& outFile,
                          const std::wstring& stubPath, std::string& err,
                          int* fileCount,
                          const SelfPackProgressFn& progress = {});
bool ExtractSelfToFolder(const std::wstring& appDir,
                         const std::wstring& destDir, std::string& err,
                         int* fileCount,
                         const SelfPackProgressFn& progress = {});

}  // namespace seedrecover
