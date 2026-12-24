#pragma once
#include <functional>
#include <string>
#include <vector>

// 备份前置检查：卷影复制服务（VSS）（用户 2026-09-26 规格）：
// 热备依赖 Windows VSS 卷影快照；服务被禁用/缺失时 wimlib 只报
// rc=89 "Unable to create a filesystem snapshot"（只字不提服务名），
// 用户完全无从下手。这里提前检查：
//   · 能启动就启动（记录原状态）；
//   · 起不来（禁用/缺失/超时/WoW64）→ err = 多行中文处理指引，阻断在动数据之前；
//   · 备份结束（成功/失败）把我们启动的服务停回原状（"完成后关闭"）。
// 实测（2026-09-27，Windows 11 dev 机）：
//   · vss=禁用 或 swprv=禁用 → 备份必报 rc=89 失败（两者都是硬依赖，一个都不能少）；
//   · 两服务「停止/手动」（Windows 默认态）→ wimlib 自己能拉起，但**跑完不关**
//     （留 Running 残留，与"完成后关闭"的规格不符，所以由我们自己管生命周期）；
//   · 32 位程序跑在 64 位系统上 → wimlib.h 明文 VSS 快照不支持 WOW64，必失败。
namespace vss {

class HotBackupIncident;

class BackupGuard {
public:
    BackupGuard() = default;
    ~BackupGuard();
    BackupGuard(const BackupGuard&) = delete;
    BackupGuard& operator=(const BackupGuard&) = delete;

    bool Ensure(std::wstring& err, HotBackupIncident* incident = nullptr);
    // 只收尾实际启动且仍可核对的实例；共享 VSS 忙时不干预服务。
    void Finish(bool leaveRunning = false);

private:
    unsigned long startedPid_[2] = {};
};

// 自有 VSS 请求器：不依赖 wimlib 内置的 GUID_NULL 单一路径。
// 优先 Microsoft provider + writer-aware，失败后依次回退 writerless、
// 默认 provider + writer-aware、默认 provider + writerless；
// 成功后把 shadow device path 映射成源目录，交给 wimlib 以 snapshot=false 捕获。
struct ProbeResult {
    std::wstring mode;
    bool ok = false;
    long hresult = 0;
    std::wstring devicePath;
    std::wstring error;
};

class Snapshot {
public:
    Snapshot();
    ~Snapshot();
    Snapshot(const Snapshot&) = delete;
    Snapshot& operator=(const Snapshot&) = delete;

    bool Create(const std::wstring& source, std::wstring& shadowSource,
                std::wstring& err,
                const std::function<bool()>& cancelled = {},
                HotBackupIncident* incident = nullptr);
    bool CreateMode(const std::wstring& source, bool writerAware,
                    bool microsoftProvider, std::wstring& shadowSource,
                    std::wstring& err);
    // Same as CreateMode, but with an explicit VSS_BACKUP_TYPE (VSS_BT_COPY /
    // VSS_BT_FULL). Kept as a separate entry point so existing callers/tests
    // keep the copy-backup default.
    bool CreateModeType(const std::wstring& source, bool writerAware,
                        bool microsoftProvider, long backupType,
                        std::wstring& shadowSource, std::wstring& err,
                        bool useContext = true, bool gatherWriters = true,
                        bool bootableSystemState = true,
                        HotBackupIncident* incident = nullptr);
    // 成功写完镜像才报告 BackupComplete；失败或取消中止自己的请求。
    void Reset(bool backupCompleted = false);

    bool valid() const;
    const std::wstring& devicePath() const;
    bool writerAware() const;
    bool microsoftProvider() const;
    long lastHresult() const;
    bool shouldLeaveServicesRunning() const { return leaveServicesRunning_; }

private:
    struct Impl;
    Impl* impl_;
    bool leaveServicesRunning_ = false;
};

bool Probe(const std::wstring& source, std::vector<ProbeResult>& results,
           std::wstring& err);

std::wstring BuildSnapshotSource(const std::wstring& devicePath,
                                 const std::wstring& relative);

// 已知 VSS 失败码对应的中文处理建议；无对应项返回空串。
// 纯函数，便于单测覆盖文案与 0x8004230F/0x80042316 的分流。
std::wstring HresultHint(long hr);

// 进程级 COM 安全初始化（VSS/WMI 共用；重复调用安全）。
void EnsureComSecurity();

// 兼容回退：WMI Win32_ShadowCopy.Create（默认 provider，卷影在 WMI/系统
// 提供程序进程里创建，绕开本进程的 COM 安全/令牌差异）。成功后 RAII 删除。
class WmiSnapshot {
public:
    WmiSnapshot() = default;
    ~WmiSnapshot();
    WmiSnapshot(const WmiSnapshot&) = delete;
    WmiSnapshot& operator=(const WmiSnapshot&) = delete;

    bool Create(const std::wstring& source, std::wstring& shadowSource,
                std::wstring& err);
    bool valid() const { return !devicePath_.empty(); }
    const std::wstring& devicePath() const { return devicePath_; }
    const std::wstring& providerId() const { return providerId_; }
    const std::wstring& shadowId() const { return shadowId_; }

private:
    std::wstring shadowId_;
    std::wstring devicePath_;
    std::wstring providerId_;
};

// 2026-12-02：进程被强杀时 WMI 卷影无法走析构；创建成功即把 ShadowID 落到
// 日志家。下次启动/再次冷备前凭标记删除残留，避免卷影长期占用空间。
void CleanupPendingWmiSnapshot();

}  // namespace vss
