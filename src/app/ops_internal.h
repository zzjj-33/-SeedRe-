// 九转还原：ops 拆分后的跨模块内部声明（阶段 2 机械拆分产物）。
//
// 来源：0.9.96 的 src/app/ops.cpp 把这些辅助函数定义在匿名命名空间里（单一
// 翻译单元，天然内部可见）。按模块拆分后，它们需要跨翻译单元复用，因此统一
// 在这里声明、在对应模块里定义。
//
// 拆分阶段只迁移可见性；后续修复可以修改接口，但须同步全部调用点和回归。
// 本头文件不是“禁止行为改造”的约束；实现及当前状态见对应模块和 docs/41/42。
//
// 注意：只声明「已拆出模块」里的函数。若某函数仍留在 ops.cpp 的匿名命名空间，
// 这里重复声明会让匿名命名空间的隐式 using 与本声明形成二义性（重载解析冲突）。
#pragma once

#include <windows.h>

#include <string>

#include "../disk/disk.h"
#include "ops.h"
#include "../boot/esp_identity.h"
#include "../common/i18n.h"  // W2U/U2W 的唯一实现在这里

namespace seedrecover {

// ── ops_util.cpp ──
bool IsNetworkPath(const std::wstring& p);
std::wstring MenuFlagPath();
bool HasInstalledMenu();
void SetMenuFlag(bool installed);
std::wstring ExePath();
bool IsDir(const std::wstring& p);
// M9：长路径前缀（\\?\ / \\?\UNC\）；已带前缀或相对路径原样返回。
std::wstring LongPath(const std::wstring& p);
void DeleteTreeRec(const std::wstring& dir);
bool CopyDir(const std::wstring& src, const std::wstring& dst);
bool SameDrive(wchar_t a, wchar_t b);
void AppendHistory(const char* action, const std::wstring& image,
                   const std::wstring& target, unsigned long long ms,
                   const char* detail);

// ── ops_format.cpp ──
// 目标卷准备的唯一入口（格式化 / 只清空内容）。实现细节（FormatTargetVolume /
// WipeVolumeContents）留在 ops_format.cpp 内部，防止调用方绕过统一入口。
int PrepareTargetVolume(const std::wstring& root, wchar_t letter, bool formatIt,
                        std::string& log, std::string* rawOut);

// 写盘前的目标身份复核（用户 2026-11-14 第 5 条；实现在 ops_space.cpp）。
// 重新枚举磁盘，核对冻结的磁盘/分区/偏移/大小/GUID·MBR 签名/卷名/硬件序列号，
// 只比 ASCII 身份，不比较中文卷标。false → 调用方必须停止，不能继续格式化/写引导。
bool RecheckTargetBeforeWrite(const PartitionInfo& expected,
                              const std::wstring& expectedSerial,
                              const std::wstring& step, std::string& err);
// 同一条入口的带复核版本：先 RecheckTargetBeforeWrite("format/clear") 再调用
// PrepareTargetVolume。目标变了返回 -3（与 -1/-2 区分，便于上层文案）。
int PrepareTargetVolumeChecked(const PartitionInfo& target,
                               const std::wstring& expectedSerial,
                               const std::wstring& root, bool formatIt,
                               std::string& log, std::string* rawOut);

// ── ops_preserve.cpp ──
int PreserveOldSystem(const std::wstring& root, std::string& log);
void RollbackPreservedOld(const std::wstring& root, std::string& log);

// ── ops_boot.cpp ──
void EspDiagAppendAt(const std::wstring& dir, const std::string& text);
void EspDiagLine(const std::string& s);
void EspDiagVolumes();
PartitionStyle DiskStyleOf(uint32_t diskIndex);
bool MountEspByGuid(const std::wstring& volumeOrGuid, std::wstring& root,
                    std::string& log);
std::wstring FindEspDriveByLabel(const PartitionInfo& esp);
bool AcquireEspRoot(std::wstring& espRoot, bool& guidMatched, std::string& log,
                    int targetDisk = -1, EspIdentity* identity = nullptr);
bool BiosBcdLooksValid(wchar_t letter, std::string& detail);
bool ToolAvailable(const wchar_t* exe);
std::string BootWriteBlockedHint();
// 「更多功能 → 整理启动菜单（本程序与固件残留）」：当前运行系统的 BCD 去重
// （本程序条目 + 同一个 C:\Windows 的标准重复项）；第三方菜单与磁盘启动文件不动。
int ConsolidateBootMenuNow(int& removed, std::string& msg,
                           const std::function<bool()>& cancelled);

// ── ops_inplace.cpp ──
bool SetComputerNameOffline(const std::wstring& winDir, const std::wstring& name,
                            std::string& log);
bool InjectOfflineRunOnce(const std::wstring& newDir, const wchar_t* hiveName,
                          const wchar_t* valueName, const wchar_t* cmd,
                          DWORD type, const char* what);
bool InstallFirstBootCleanup(const std::wstring& newDir,
                             const std::wstring& exeDir, std::string& log);
// A 引擎改机器名：不再离线改目标 SYSTEM，改为新系统首启后由启动文件夹脚本执行。
bool InstallFirstBootRename(const std::wstring& newDir,
                            const std::wstring& name, std::string& log);
// 把脚本写进新系统的“所有用户→启动”文件夹（不写注册表，避免 OOBE 失败）。
bool WriteStartupCmd(const std::wstring& newDir, const wchar_t* fileName,
                     const std::wstring& script, std::string& log);
// PIT-292：A 引擎首启清理脚本正文（单测与写入共用同一份，防止两处漂移）。
// deleteOld=true 连 ~old 一起删；false 只删 ~discard / ~delete-*。
std::wstring BuildSwapCleanupCmd(bool deleteOld);
// PIT-293：目标盘已有 ~old 时的处置（单测与暂存共用同一份判定）。
//   disposition=""            → 没有上一代，按 keepOld 走默认流程
//   disposition="replace" → 上一代先改名 ~delete-*，当前系统进 ~old（唯一旧系统）
//   keep_existing 只是旧任务的兼容分支，2026-12-09 起新任务不再生成。
// keepOld 为 false 且没有上一代时，当前系统首启后删除（H4.5 默认）。
struct OldDispositionDecision {
    std::string disposition;
    bool keepOld = false;
};
OldDispositionDecision DecideOldDisposition(bool hasOld, bool keepOld,
                                            bool keepExistingOld);
// 还原前记录的开机菜单等待秒数，装好后在新系统首启时恢复。
bool InstallFirstBootTimeout(const std::wstring& newDir, int seconds,
                             std::string& log);
// StageRestoreImpl 在「PE 里放行」分支直接调用就地还原（0.9.96 同一翻译单元，
// ops.h 未导出；拆分后由本头文件承担跨模块声明）。
int RunDirectRestore(const RestoreRequest& req, const PartitionInfo& target,
                     const std::wstring& imagePath, int espIndex, int eaIndex,
                     std::string& err, ProgressFn progress);

}  // namespace seedrecover
