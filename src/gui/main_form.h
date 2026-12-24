#pragma once
#include "disk/disk.h"
#include "disk/partinit.h"
// 主窗口（经典 Duilib WindowImplBase）。
// 关键：所有 C++ 标准头必须在 StdAfx.h 之前（PIT-012②：min/max 宏与
// libstdc++ <algorithm>/<functional> 模板冲突）。
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwctype>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "boot/resume.h"
#include "worker_cancel.h"
#include "wizard.h"
namespace wizard { struct View; }

#include "StdAfx.h"

#include "common/sysinfo.h"  // SystemDescription（备份信息/默认文件名）
#include "app/advice.h"       // ErrAdvice（worker 建议码回传；头文件零依赖，可单独 include）
#include "app/imgsrc.h"       // ImageDesc（镜像子列表后台结果）
#include "app/swapleft.h"     // SwapLeftInfo（删除后备系统后台扫描）

// 只按引用传（不 include app/ops.h，避免把 std 头带进 Duilib 之前的顺序问题）；
// 完整定义在主窗体 .cpp 里可见。
namespace seedrecover {
struct RestoreRequest;
struct RestorePreparationEstimate;

// 2026-12-02：启动菜单状态只读快照。UI 线程只读它，BCD/固定盘扫描在后台。
struct BootMenuUiSnapshot {
    bool valid = false;
    bool installed = false;
    bool hasBinding = false;
    bool hasOldSystems = false;
    bool returnOldReady = false;
    bool portable = false;
    std::wstring boundImage;
    int boundIndex = 1;
    unsigned long long boundOffset = 0;
    unsigned long long boundSize = 0;
};

// 2026-12-02：镜像子列表读取结果（由 worker 堆分配，UI 线程接管）。
struct WimListResult {
    unsigned generation = 0;
    std::wstring path;
    int rc = -1;
    std::vector<ImageDesc> images;
};

// 「反馈」链接的网址（唯一定义在 main_form_notice.cpp 的 kSiteUrl）。
// ApplyModeUi 用它拼 tooltip，避免皮肤与代码各抄一份。
const wchar_t* FeedbackUrl();
}

using namespace DuiLib;

// 自定义 WM_APP 消息：worker 线程 → 主线程 UI 更新
// ⚠️ 必须从 WM_APP+10 起，禁止用 WM_APP+1 —— Duilib 的 CPaintManagerUI 内部
// 用 WM_APP+1 做**异步通知泵**（PostAsyncNotify → PostMessage(WM_APP+1, 0, 0)，
// 消费点在 WindowImplBase::HandleMessage 更深处的 m_PaintManager.MessageHandler）。
// 曾与 WM_PROGRESS_UPDATE 撞车：我们先截获并把它的 lParam=0 当 wstring* 解引用
// → 空指针崩溃（combo 第二次重建触发延迟清理时实测，PIT-096）。
// 顺带影响：撞车前 Duilog 的异步通知也从未被泵过（标志位卡死）。
#define WM_PROGRESS_UPDATE (WM_APP + 10)  // wParam=pct, lParam=ptr to std::wstring
#define WM_TASK_COMPLETE   (WM_APP + 11)  // wParam=rc (0=成功)
// 跨进程查询：返回 1 = 正在执行备份/还原任务（拒绝被关闭），0 = 空闲。
// 由新启动的实例发给已有实例（main_win.cpp 的单实例流程），同权限下可通。
#define WM_SR_QUERY_BUSY   (WM_APP + 12)
// EN_SETFOCUS 后延迟弹「搜索结果」下拉（见 HandleMessage 同名分支，PIT-097）。
#define WM_OPEN_PICK_MENU  (WM_APP + 13)
// 「日志」按钮：支持包导出完成（worker → 主线程，lParam = SupportBundle*）。
#define WM_SUPPORT_DONE    (WM_APP + 14)
// 启动时检查救援层失败回执（黑匣子）：见 ShowRescueFailureNotice。
#define WM_CHECK_RESCUE    (WM_APP + 15)
// 启动后置工作（问题 2，用户 2026-10-12 规格："USB 盘插入时启动 20 秒才出
// 界面，要把检查挪到界面显示之后"）：InitWindow 只建窗，这几件事 PostMessage
// 过来后**在后台线程**做，做完再 PostMessage 结果回主线程。
//   WM_STARTUP_LAZY：起后台线程（diag.txt/list.txt + 部署痕迹收集 + 散件清理
//                    + 磁盘枚举）——这三样都可能被慢速 USB2 设备卡住。
//   WM_PARTS_READY ：lParam = new std::vector<DiskInfo>，线程枚举完成 → 主线程
//                    用它填分区下拉（handler 里 delete 接管所有权）。
#define WM_STARTUP_LAZY    (WM_APP + 16)
#define WM_PARTS_READY     (WM_APP + 17)
// P3（PIT-148）「一键重试」worker 完成：wParam=rc, lParam=needReboot(0/1)；
// 失败原因在 m_retryErr（worker 线程写、主线程读，PostMessage 前已落成员）。
#define WM_RETRY_DONE      (WM_APP + 18)
// 「安装/删除菜单」worker 完成（2026-10-18）：原来装/删菜单在 UI 线程**同步**跑
// ~5 秒（写 28MB 救援载荷 + 双读 CRC 校验），Windows 判定"无响应"（幽灵窗）；
// 现在改为 worker + 进度：wParam=rc, lParam=install(0/1)；失败原因在 m_menuErr。
#define WM_MENU_DONE       (WM_APP + 19)// 新硬盘分区向导（2026-10-20）：worker 完成，wParam=rc；错误在 m_initErr。
#define WM_PART_INIT_DONE  (WM_APP + 23)
// 「修复引导」worker 完成：wParam=rc；说明在 m_fixMsg。
#define WM_FIXBOOT_DONE    (WM_APP + 24)
// 「镜像检查」（完整校验，2026-10-27）worker 完成：wParam=rc(0=通过)；
// 说明在 m_verifyMsg。放在「更多功能>>」菜单里（原「异机」勾选框位置）。
#define WM_VERIFY_DONE     (WM_APP + 25)
// 「安装到启动」的能力扫描（2026-10-28 用户规格：扫描/解压/取消 三选）：
// worker 完成，wParam=1 表示"可在救援层直接还原"；明细在 m_scanBad/m_scanEnc。
#define WM_MENU_SCAN_DONE  (WM_APP + 26)

// 复制镜像完成后，worker 把**副本路径**交回 UI 线程（2026-11-10 评审 R4）：
// lParam = worker new 出来的 std::wstring*，handler 接管所有权。
// 以前 worker 直接写 m_wimPath（跨线程写 std::wstring 是 UB），且 500ms 兜底
// 定时器会把界面里的旧路径回写，等于把副本路径冲掉 —— 故改为消息回传。
#define WM_IMAGE_PATH_UPD  (WM_APP + 27)
#define WM_PENDING_CHECKED (WM_APP + 28)
#define WM_PENDING_ARMED   (WM_APP + 29)
#define WM_CLEANUP_STATUS  (WM_APP + 30)
#define WM_RESTORE_PREFLIGHT (WM_APP + 31)
#define WM_FIXBOOT_TARGETS_READY (WM_APP + 32)
// Automatic update check finished with an available release. lParam owns an
// UpdateInfo* allocated by the lazy worker; the UI handler deletes it.
// Keep this distinct from WM_CONSOLIDATE_DONE: 1.0.1.76 reused WM_APP+33,
// so the consolidate completion was consumed as an update notice and the
// progress bar never closed.
#define WM_UPDATE_AVAILABLE (WM_APP + 39)
// 「更多功能 → 整理启动菜单（本程序与固件残留）」worker 完成：wParam=rc；
// 说明在 m_consolidateMsg，删除条数在 m_consolidateRemoved。
#define WM_CONSOLIDATE_DONE (WM_APP + 33)
static_assert(WM_UPDATE_AVAILABLE != WM_CONSOLIDATE_DONE,
              "WM_APP message IDs must be unique");
// 「从 ISO 中提取 ESD/WIM」worker 完成：wParam=rc；lParam = new IsoProgressOutcome
// （handler 接管并 delete；见 gui/iso_progress_dlg.h）。
#define WM_ISO_EXTRACT_DONE (WM_APP + 34)
// 通用后台任务（打包/解包/搜索/导出驱动）：worker → UI 线程
#define WM_TASK_STATUS      (WM_APP + 35)  // lParam = new std::wstring*
#define WM_GENERIC_DONE     (WM_APP + 36)  // wParam = rc
// 2026-12-02：启动菜单状态后台快照；lParam = new BootMenuUiSnapshot
#define WM_BOOT_STATUS_READY (WM_APP + 37)
// 2026-12-02：镜像子列表后台读取；wParam = generation，lParam = WimListResult*
#define WM_WIM_LIST_DONE    (WM_APP + 38)
// main_win.cpp 提供（用户 2026-11-14 第 4 条）：
//   · 自删除 = 删程序文件/本程序日志 + 桌面快捷方式；目录内用户文件保留，
//     只有目录已空时才移除目录（普通自删只删桌面快捷方式）。
//   · 删除日志 = logs 目录里除当前会话外的日志。
// 返回 false = 删除助手没有启动，不能向用户显示“已删除/将删除”。
bool SeedRecoverSelfDeleteScoped(HWND owner, bool strongest);
void SeedRecoverClearLogs(HWND owner);

namespace seedrecover {
struct SwapLeftInfo;
}
// 删除指定 ~old/~new 残留（带进度窗口）；返回 true = 目标目录已实际消失。
bool SeedRecoverDeleteSwapLeftWithProgress(HWND owner,
                                          const seedrecover::SwapLeftInfo& it);

namespace seedrecover {
struct PartitionInfo;
struct SupportBundle;
struct DiskInfo;
enum class PartitionStyle;
}

class CMainForm : public WindowImplBase {
public:
    CMainForm();
    virtual ~CMainForm() override;

    virtual CDuiString GetSkinFolder() override;
    virtual CDuiString GetSkinFile() override;
    virtual LPCTSTR GetWindowClassName(void) const override;
    virtual void InitWindow() override;
    virtual void Notify(TNotifyUI& msg) override;
    virtual LRESULT HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam) override;
    // pre-message filter 覆写（WindowImplBase::OnCreate 已把 this 注册为
    // pre-message filter，WinImplBase.cpp:275，虚分派先到我们）：拦 Ctrl+Tab
    // 切模式 —— 裸 Tab 在 PreMessageHandler 的 switch 里就被 SetNextTabControl
    // 吃掉（UIManager.cpp:671-676），HandleMessage 永远收不到，只能在这层拦。
    virtual LRESULT MessageHandler(UINT uMsg, WPARAM wParam, LPARAM lParam,
                                   bool& bHandled) override;
    // 自绘控件注入点（未知 UIClass 回落到这里，见 ui_skin.h 头部注释）
    virtual CControlUI* CreateControl(LPCTSTR pstrClass) override;

private:
    friend class WizardGuiTest;
    // 分区下拉填充：磁盘表由调用方传入（启动时来自后台线程的 WM_PARTS_READY，
    // 省掉在 UI 线程上重复 EnumerateDisks —— 问题 2，2026-10-12）。
    void PopulatePartitions(const std::vector<seedrecover::DiskInfo>& disks);
    // 启动后置工作（后台线程体，见 WM_STARTUP_LAZY）：diag/痕迹收集/清理/枚举。
    // showUsb 在起线程时定格；gen 用来丢弃过期的磁盘枚举结果（USB 开关竞态）。
    void StartupLazyWork(bool showUsb, unsigned gen);
    // 2026-12-02：启动菜单状态后台快照；UI 只读缓存，不直接跑 bcdedit/扫固定盘。
    void RequestBootMenuStatusRefresh();
    void InvalidateBootMenuStatus();
    void ApplyBootMenuStatus(seedrecover::BootMenuUiSnapshot* snapshot);
    // 2026-12-02：镜像子列表后台工作线程；代次号丢弃过期结果。
    void EnsureWimListWorker();
    void WimListWorkerMain();
    void DispatchWimListRequest();
    void ApplyWimListResult(seedrecover::WimListResult* result, unsigned gen);
    // 2026-12-02：空盘检测后台完成后，在 UI 线程继续打开向导。
    void ContinueInitDiskWizard(std::vector<seedrecover::EmptyDiskInfo> empties,
                                std::vector<seedrecover::DiskInfo> disks);
    // 2026-12-03：删除后备旧系统前的扫描也放到后台，完成后再确认。
    void ContinueDeleteBackupSystems(std::vector<seedrecover::SwapLeftInfo> oldSystems);
    // 跨不同 DPI 显示器：按新比例重建 Duilib 控件树，并恢复用户已选状态。
    // 忙碌/模态/取消中保持当前界面，避免在写盘步骤中拆控件。
    void ReloadSkinForDpi(int dpi, const RECT& suggested);
    void BrowseWimFile();
    void BrowseSaveFile();
    // 「搜索」按钮（还原模式）：扫附近目录的 .esd/.wim（imgsearch.cpp），把最新一个
    // 填入第一步输入框；结果留在 m_searchHits 供点输入框时下拉选择。
    void OnSearchImages();
    void ShowImagePickMenu();   // 输入框获得焦点 → TrackPopupMenu 列 m_searchHits
    void HandleDroppedFiles(WPARAM wParam);  // WM_DROPFILES：拖入的镜像填进第一步
    void LoadWimImages(const std::wstring& path, int restoreIndex = -1);
    // 当前子镜像的元数据（与 m_imgIdx 平行）；找不到返回 nullptr。
    // 只读 WIM XML，不抽取文件、不解密镜像。
    const seedrecover::ImageDesc* SelectedImageDesc() const;
    // 仅凭 WIM XML 判断当前子镜像是否为 32 位 Win7；元数据缺失返回 false。
    bool SelectedImageIsWin7X86() const;
    // 路径一旦变化，先清掉上一份镜像的可用态/索引/下拉；避免手改成无效路径
    // 后仍显示旧镜像，或 A→B→A 时跳过重新读取 A。2026-12-02。
    void InvalidateImageSelection();
    void StartRestore();   // UI 校验 + 确认 → StartRestoreAsync
    void ContinueRestore();
    void OnRestorePreflight();
    // 需求 2/3（用户 2026-11-09）：重启进救援层前，把镜像（光盘/U盘/网络/目标盘）
    // 和软件自身（系统盘/目标盘）先放到本地固定盘。返回 false = 用户拒绝复制镜像
    // （本次不继续）。staged=true 才问"复制镜像"（就地还原是 Windows 自己读镜像）。
    bool PrepareRestorePlacement(const seedrecover::PartitionInfo& part,
                                 bool staged);
    // StartRestore 里的两段确认框（拆出以便阅读；文案/行为不变）。
    // 返回 false = 用户取消；选项结果直接写进下面的 m_* 成员。
    bool AskRebootRestoreConfirm(const seedrecover::PartitionInfo& part,
                                 bool universal,
                                 const std::wstring& bootNote);
    bool AskInPlaceRestoreConfirm(const seedrecover::PartitionInfo& part,
                                  const std::wstring& logNote,
                                  const std::wstring& bootNote);
    // 32 位 Windows 7 + GPT：只提示、不阻断，默认「取消」。返回 false = 用户取消。
    // silent=true（静默还原）不弹框，只记日志，仍按原流程继续。
    bool AskWin7X86GptWarning(bool win7x86, bool targetIsGpt, bool silent);
    void StartBackup();    // UI 校验 + 确认 → StartBackupAsync
    // 增量备份（2026-10-28 用户规格，docs/31）：入口在「更多功能>>」，
    // 把当前分区的新状态作为**新时间点追加**到已存在的 .wim/.esd（同文件多快照）。
    void StartIncrementalBackup();
    // 重启后备份：写 action=backup 契约 → 重启进内置救援层 → 只读采集。
    // 返回 true = 已暂存任务并会重启，false = 校验未通过或用户取消。
    bool StartColdBootBackup(bool skipConfirm = false);
    void StartColdBootBackupAsync();
    // 热备份在 VSS 服务/快照创建阶段失败时，自动改用「重启后备份」或
    // 「备份不重启」（按源分区决定）；true = 已接管这次失败。
    bool TryColdFallbackAfterSnapshotFailure();
    // 备份/增量共用的 worker 启动段（起线程前定格参数，避免 UI 改动漂移）。
    void BeginBackupWorker(const std::wstring& source, const std::wstring& dest,
                           const std::string& compress,
                           const std::wstring& name, bool esp, bool append,
                           const std::wstring& password = std::wstring(),
                           bool noSnapshot = false);
    void StartRestoreAsync();  // worker 线程：StageRestore
    void StartBackupAsync();   // worker 线程：RunBackup
    // 还原引擎选择（2026-10-14 用户规格：确认框三选）：
    //   "swap"  = 先解压再重启（A 引擎，Windows 解压 + Linux 交换，可返回旧系统）
    //   "block" = 重启后清空还原（B 引擎，Linux 直写，C 盘内容全丢）
    // 由 StartRestore 在确认框里选定，StartRestoreAsync 消费。
    std::string m_restoreEngine = "swap";
    // PIT-211：确认框里的选项（A 引擎先格式化 / B 引擎 format|keep / 改机器名）
    bool        m_formatSwap = false;
    std::string m_targetMode = "format";
    bool        m_formatTarget = true;  // 就地还原是否格式化（false=只清空内容）
    bool        m_preserveOld = false;   // 就地还原：旧系统移到 ~old
    std::wstring m_computerName;
    bool        m_restoreKeepOld = false;  // swap 时 true=保留 ~old 可返回；block 恒 false
    bool        m_keepExistingOld = false;  // 旧任务兼容字段；2026-12-09 起新任务恒为 false（旧系统只保留一个）
    // 引导方式不匹配时用户已确认"仍要继续"（默认取消；CLI 无此确认，保持拒绝）
    bool        m_allowBootMismatch = false;
    bool        m_confirmNeedReboot = true;
    bool        m_restoreUniversal = false;
    bool        m_restoreSilent = false;
    bool        m_reusePrepared = false;
    // 已确认镜像为 32 位 Windows 7（WIM 元数据或后台读 ntoskrnl/winload 得到）。
    // 只在目标为 GPT 时进入警告；worker 写、UI 线程 join 后读。
    bool        m_restoreImageWin7X86 = false;
    std::wstring m_restoreWarnings;
    std::wstring m_placementNote;
    std::wstring m_restoreDrivers;
    seedrecover::PartitionInfo m_restoreTarget;
    std::string m_restoreTargetIdentity;
    bool m_restoreTargetGpt = false;
    std::unique_ptr<seedrecover::RestorePreparationEstimate> m_restoreEstimate;
    // 需求 2/3（2026-11-09）：UI 线程决定、worker 线程执行（避免界面卡死）。
    bool         m_copyImage = false;      // 镜像要先复制到本地盘
    std::wstring m_copyImageSrc;           // 源（光盘/U盘/网络/目标盘上的镜像）
    std::wstring m_copyImageDir;           // 目标目录（副本名在 worker 里按不覆盖规则定）
    bool         m_selfSettle = false;     // 软件在系统盘/目标盘 → 先整包复制到别的盘
    wizard::State m_flow;
    bool m_rendering = false, m_partsScanning = true, m_pe = false, m_portable = false;
    std::wstring m_reviewed;
    std::wstring m_defaultNote;
    void UpdateDefaultNote();
    void ShowResult(bool partial=false, bool staged=false, const std::wstring& path={});
    bool m_partial=false, m_staged=false;
    std::wstring m_resultPath;
    void UpdateElapsedTime();
    int m_defaultPart = -1;
    std::vector<seedrecover::DiskInfo> m_diskSnapshot;
    std::vector<std::wstring> m_partModels;
    std::vector<bool> m_partUsb;
    void OpenTask(wizard::Task task);
    void ChangePage(wizard::Page page);
    void SyncWizardState();
    wizard::View WizardView();
    void ClearReview();
    bool ValidateOptions();
    void OnWizardRow(int index, const RECT& pos);
    void RunToolCommand(int cmd, POINT point = {});
    void ApplyModeUi();
    void UpdateMainAction();
    // 空闲态状态栏 = 当前模式说明（切 Tab 与"镜像加载成功"共用，见 main_form.cpp）。
    void SetIdleStatus();
    std::wstring& ActivePath() {
        return m_backupMode ? m_backupPath : m_wimPath;
    }
    void SetImagePathEdit(const std::wstring& p);
    // 从界面（原生 EDIT 子窗口）回读镜像路径 → 同步 m_wimPath、必要时解析镜像、刷新按钮。
    // 供 EN_CHANGE 与 500ms 兜底定时器共用（用户 2026-09-23：手输/粘贴后按钮不亮）。
    void SyncImagePathFromUi();
    // 备份模式：按第一步的文件后缀挑「格式」下拉（.wim → .wim(正常大小)）。
    void SyncFormatFromPath();
    // ★ 2026-09-30 用户规格：换「类型」→ 同步改文件名后缀（只改后缀，其余不动）。
    void SyncPathExtFromFormat();
    // 「限制CPU」下拉 → m_cpuCap；备份中改了会立即作用到正在跑的任务。
    void ApplyCpuCapFromUi();
    void StartConsolidateBootMenu();
    void OnConsolidateDone(int rc);
    // 用户 2026-11-14 第 4 条：「更多功能」里的自删除与删除日志。
    void StrongSelfDeleteFlow();
    // 2026-11-28 用户定稿：独立删除保留的旧系统（后备恢复系统 ~old）。
    void DeleteBackupSystemFlow();
    void ClearLogsFlow();
    void ToggleBootMenu();       // 「安装到启动」按钮（UI 线程：确认 → StartMenuToggle）
    // 「更多功能>>」下拉（2026-10-27 用户规格）：原「异机」勾选框、「修复引导」、
    // 原「清除菜单」、新增「镜像检查」四个入口收进这里。用原生 TrackPopupMenu
    // （与 ShowImagePickMenu 同款），不改皮肤结构。
    // 「设置开机热键…」：UEFI 固件启动项的热键（Key####，F1–F12/Delete/Esc）。
    // 固件读写可能阻塞数秒：能力查询/占用检查/写入都走 RunTask 脉冲进度，
    // UI 线程只负责弹菜单与结果框（2026-12-07 用户要求加进度条）。
    void ShowHotkeyMenu(const POINT& pt);
    void OpenHotkeyMenu(const POINT& pt, int bootNum, int current);
    void ApplyHotkeyChoice(int bootNum, int keyIndex);
    // 自绘菜单消息（WM_MEASUREITEM/WM_DRAWITEM）：让原生弹出菜单跟随当前
    // DPI 字号，而不是系统默认小字。返回 true = 已消费。
    bool HandleMenuMessage(UINT msg, WPARAM wParam, LPARAM lParam);
    // 移除启动还原菜单（原 RepairBootBtn 的逻辑）：确认 → 异步删引导层 + 绑定契约。
    void ClearBootMenuEntry();
    // 镜像检查（完整校验）：worker 里跑 WimEngine::Verify，完成走 WM_VERIFY_DONE。
    void StartVerifyImage();
    // 导出本机启动关键驱动（2026-10-30）：pnputil 按 Class GUID 过滤，只导
    // 存储/输入类，输出到用户选的目录（默认 <程序目录>\Drivers）。
    // 2026-11-18 用户定稿：单文件版不直接导出 —— 提示先「解压到文件夹…」，
    // 在文件夹版里导出到其 Drivers 下；导出后可再「打包成单文件…」。
    void ExportDriversFlow();
    // PIT-207：把自己打包成单文件 / 解压到文件夹（「更多功能>>」）
    void PackSelfFlow();
    void ExtractSelfFlow();
    // 1.0.0.96：更多功能 → 从 ISO 中提取 ESD/WIM（选 ISO → 候选 → 目录/空间 →
    // 带百分比进度与取消 → wimlib 校验 → 填主界面镜像框）。
    void ExtractIsoFlow(const std::wstring& path = {});
    void VerifyImageAsync();
    void StartMenuToggle(bool install,
                         const std::string& engine = "swap");  // 异步入口
    // 「安装到启动」→「扫描」（2026-10-28 用户规格）：先只读检查镜像能否
    // **只靠救援层**还原（block 引擎），能就免解压安装，不能就提示改用「解压」。
    void StartMenuScan();
    void OnMenuScanDone(bool linuxOnly);
    void MenuToggleAsync(bool install,
                         const seedrecover::RestoreRequest& req);  // worker 线程体
    void OnMenuDone(int rc, bool install);  // worker 完成回主线程（WM_MENU_DONE）
    void RefreshBootMenuBtn();   // 按是否已安装刷新按钮文字
    // 「日志」按钮（2026-10-03 用户规格）：一键收集 各盘日志 + explorer 转储 +
    // 事件日志 → 打包到桌面；结果框只提供完成/打开日志目录，不再改安全模式。
    void ExportSupportFlow();
    void OnSupportDone(seedrecover::SupportBundle* r);
    // 启动时（收集完 diag/list/痕迹后）检查救援层失败回执（用户 2026-10-04
    // 规格 2）：有未报告的失败 → 弹 3 行提示，「打开日志文件夹」直达 collected。
    void ShowRescueFailureNotice();  // P3（PIT-148）：A/B 类失败 → Ask3 + 一键重试
    // 启动兜底：safeboot 仍被置位（上一轮进了安全模式且自动退出没跑成）。
    void ShowSafeBootExitNotice();
    // N20 批2（④）：救援层回滚成功后写的"上次任务未完成"标记，读到即提示并自删。
    void ShowPendingTaskNotice();
    void CheckPendingTaskFlow();
    void OnPendingTaskChecked(int state);
    void OnPendingTaskArmed(int rc);
    void ShowBackupCompleted(const std::wstring& message, const std::wstring& output);
    std::string m_pendingError;
    std::wstring m_pendingSummary;
    seedrecover::BootResumeSnapshot m_pendingBootBefore;
    bool m_pendingArming = false;
    bool m_atomicBackupCancel = false; // UI-thread policy; reset on completion, never infer from a stale path.
    bool m_stagingWorkerActive = false; // current operation, not a stale page/selection flag
    seedrecover::StoppedCompletion m_stoppedCompletion = seedrecover::StoppedCompletion::Stopped;
    // 启动兜底：装了常驻菜单、但重启后没有任何新回执 → "菜单未被引导执行"。
    void ShowMenuRescueNotice();
    void StartRetryStagedRestore();  // 一键重试 worker 入口（读 conf → StageRestore）
    bool RebootNow();  // true = 已发起重启（PE 走 wpeutil）
    bool AskBusyClose();          // 忙时关闭：true = 用户选了「终止并退出」
    // BitLocker 提醒（有加密卷时提醒"没密钥则数据无法恢复"）：true = 继续
    bool AskBitLockerWarning(const std::vector<std::wstring>& vols);
    // 目标盘健康警告（PIT-086）：坏盘 → 弹框（默认**取消**=安全项）；取不到 SMART 直接放行。
    bool AskDiskHealthWarning(int diskIndex);
    void CancelAndExit();         // 中止 worker → 清理未完成镜像 → 关窗
    void CleanupIncompleteOutput();
    bool IsSilent();   // 「静默模式」勾选态
    bool IsEspChecked();   // 「ESP」勾选态（备份专属，2026-09-30：ESP 并入主镜像）
    void SetStatus(const std::wstring& text);
    void SetProgress(int pct);
    // 进度条（+百分比）只在任务执行中显示；静止时整行状态栏让给状态文字（见 .cpp）。
    void ShowProgress(bool show);
    // 异机驱动注入阶段：主进度已 100%，用独立小进度条做"仍在工作"提示。
    void ShowPostProgress(bool show);
    // 通用后台任务：indeterminate=true 用脉冲条（搜索），否则百分比进度。
    // work 在 worker 线程执行；progress(pct,text) 回主线程刷新，返回 false 表示取消。
    using TaskProgressFn = std::function<bool(int, const std::wstring&)>;
    using TaskWorkFn = std::function<int(const TaskProgressFn&)>;
    void RunTask(const std::wstring& status, bool indeterminate, TaskWorkFn work,
                 std::function<void(int)> done = {});
    LRESULT OnGenericTaskDone(WPARAM wParam);
    // Single-file automatic update (latest.json + resumable download + helper).
    void CheckForUpdatesManual();
    void CheckUpdatesInBackground();
    void PromptDownloadUpdate();
    void StartUpdateDownload();
    void PromptApplyUpdate();
    bool PrepareUpdateTarget(std::wstring& error);
    LRESULT OnUpdateAvailable(WPARAM wParam, LPARAM lParam);
    std::function<void(int)> m_taskDone;
    void OnProgressUpdate(int pct, const std::wstring& stage);
    void OnImagePathUpdated(const std::wstring& p);
    void OnTaskComplete(int rc);
    // HandleMessage 里按消息族拆出的处理段（纯搬移，判定条件/返回值不变）。
    void HandleTooltipMessage(UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT HandleImagePathEditMessage(UINT msg, WPARAM wParam);
    LRESULT HandleTimerMessage(WPARAM wParam);
    LRESULT OnRetryDone(WPARAM wParam, LPARAM lParam);
    LRESULT OnInitPartDone(WPARAM wParam);
    LRESULT OnFixBootDone(WPARAM wParam);
    LRESULT OnVerifyDone(WPARAM wParam);
    LRESULT OnIsoExtractDone(WPARAM wParam, LPARAM lParam);
    // 2026-10-20：新硬盘分区向导（第二步分区下拉为空时直接打开）与「修复引导」。
    void OpenInitDiskWizard();
    // 修复引导（2026-10-28）：confirm=false 用于「被安全软件拦截 → 重试」的二次进入
    // （重试时不再重复确认框，直接开跑）。
    void StartRepairBoot(bool confirm = true);
    void OnFixBootTargetsReady();
    // 异机还原（2026-10-21，0.9）：勾选框状态。
    bool IsUniversalChecked();
    int  BackupFmt() const;  // combo 0/1/2
    std::wstring ElapsedText() const;  // 已用 mm:ss / h:mm:ss
    // 拆分后跨 TU 共用的小工具（定义在 main_form.cpp；纯静态、不碰窗口状态）。
    static std::wstring FormatGb(uint64_t bytes);
    static std::wstring TimestampName();
    static std::wstring TimestampDate();
    static std::wstring StageCn(const std::wstring& s);

    bool m_backupMode = false;
    bool m_needReboot = true;  // 还原：true=已暂存需重启；false=已就地完成（PIT-064）
    // Single-file update state. The ready file is the downloaded package next
    // to the original portable EXE; it is not executed until after restart.
    bool m_updateAvailable = false;
    bool m_updateReady = false;
    bool m_updateCheckStarted = false;
    std::wstring m_updateVersion;
    std::wstring m_updateAssetName;
    std::wstring m_updateAssetUrl;
    std::wstring m_updateSha;
    std::wstring m_updateNotes;
    std::wstring m_updateFilePath;
    unsigned long long m_updateSize = 0;
    bool m_imageOk = false;    // 还原模式：当前镜像可读/可用（否则主按钮保持灰）
    std::wstring m_wimPath;       // 还原镜像
    std::wstring m_backupPath;    // 备份保存位置（与还原路径分离）
    // 备份加密（docs/30）：非空 = 下次备份写成 .zje 容器（只在本进程内存里）。
    std::wstring m_backupPassword;
    // H4（1.0）：还原前全量校验（「更多功能>>」里的勾选项；默认关）。
    bool m_restoreVerifyImage = false;
    // M12：显式显示 USB 设备（含 USB 外接硬盘；默认隐藏，避免误选）。
    bool m_showUsb = false;
    // 备份页「更多功能>>」：冷备开关（PE/离线卷不创建 VSS 快照）。
    bool m_backupCold = false;
    // true = 本次 worker 是「冷备份并重启」；成功后自动重启，不弹普通备份完成框。
    bool m_coldReboot = false;
    bool m_coldTaskRetained = false;  // 冷备已武装但用户终止 UI，提示走冷备专用文案
    std::wstring m_lastLoadedWim;  // 上次已解析过子镜像的路径（避免手动输入时反复解析）
    seedrecover::SystemDescription m_sysDesc;  // 运行中系统的描述（InitWindow 里取）
    int m_selPart = -1;
    int m_selImageIndex = 1;
    // 「限制CPU」下拉当前值（0=不限，25/50/75=整机 CPU 百分比上限，见 cpucap.h）
    int m_cpuCap = 0;
    std::vector<int> m_imgIdx;
    // 与 m_imgIdx 平行：子镜像名称/大小/架构/版本（WIM XML，只读）。
    std::vector<seedrecover::ImageDesc> m_imgDesc;
    int              m_wimRestoreIndex = -1;  // 跨 DPI 重载后要恢复的子镜像
    std::vector<seedrecover::PartitionInfo> m_parts;
    // 与 m_parts 平行：每个候选分区所在磁盘的分区表风格（GPT/MBR）。
    // 2026-10-20：第三步确认框按"当前启动方式 + 目标风格"给提示（只提示不阻止）。
    std::vector<seedrecover::PartitionStyle> m_partStyles;
    std::vector<std::wstring> m_partSerials;
    // 新硬盘分区向导 / 修复引导 的 worker 回传（主线程读）。
    std::wstring m_initErr;
    std::string m_initLog;
    std::string m_fixMsg;
    std::vector<seedrecover::PartitionInfo> m_fixCandidates;
    std::vector<std::string> m_fixIdentities;
    seedrecover::PartitionInfo m_fixTarget;
    std::string m_fixIdentity;
    // 2026-10-28：本次「修复引导」/「安装到启动」的失败是否由安全软件拦写引起
    // （worker 线程里 TakeBootBlocked() 取走，done 消息回主线程后据此弹「重试」）。
    bool m_fixBlocked = false;
    bool m_menuBlocked = false;
    // 2026-11-14「整理启动菜单」worker 回传（主线程读）。
    std::string m_consolidateMsg;
    int m_consolidateRemoved = 0;
    std::string m_verifyMsg;   // 镜像检查结果说明（worker 写、主线程读）
    // 1.0.0.96 ISO 提取进度窗（modeless；worker 完成后由 handler 关闭）。
    HWND m_isoProgress = nullptr;
    std::vector<std::wstring> m_searchHits;  // 最近一次「搜索」结果（修改时间新→旧）
    bool m_pickGuard = false;   // 下拉选择菜单重入防护（EN_SETFOCUS → TrackPopupMenu）

    // worker 线程
    std::thread       m_worker;
    std::thread       m_startWorker;  // 启动后置工作线程（问题 2；析构里 join）
    // 2026-12-02：启动菜单状态快照 / 镜像子列表后台读取。
    seedrecover::BootMenuUiSnapshot m_bootUi;
    std::thread       m_bootStatusWorker;
    std::atomic<bool> m_bootStatusLoading{false};
    std::thread       m_wimListWorker;
    std::mutex        m_wimListMu;
    std::condition_variable m_wimListCv;
    std::wstring      m_wimListPendingPath;
    unsigned          m_wimListPendingGen = 0;
    std::wstring      m_wimListDebouncePath;
    unsigned          m_wimListDebounceGen = 0;
    bool              m_wimListStop = false;
    std::atomic<unsigned> m_wimListGen{0};
    bool              m_wimListLoading = false;
    // 磁盘枚举代次：启动线程与「显示 USB 设备」都可能枚举；只有最后一次结果
    // 能填下拉，避免慢枚举晚到覆盖新结果（2026-12-02）。
    unsigned          m_partsGen = 0;
    std::atomic<bool> m_cancel{false};
    std::atomic<bool> m_busy{false};
    std::atomic<bool> m_cancelling{false};  // 「终止并退出」流程已启动（防重入/重复弹框）
    int               m_lastRc = 0;
    std::wstring      m_workerSource;   // StartBackupAsync 用：源路径
    std::wstring      m_workerDest;     // StartBackupAsync 用：目标路径
    int               m_workerDisk = -1;  // 冷备份并重启用：源磁盘/分区
    int               m_workerPart = 0;
    std::string       m_workerCompress; // StartBackupAsync 用：压缩方式
    std::wstring      m_workerName;     // StartBackupAsync 用：子镜像名
    std::wstring      m_workerPassword; // StartBackupAsync 用：加密口令（空=不加密）
    int               m_workerCpuCap = 0;  // StartBackupAsync 用：CPU 上限（起线程前定格）
    bool              m_workerEsp = false;
    bool              m_workerNoSnapshot = false;  // 冷备：不创建 VSS 快照
    bool              m_workerColdOverwrite = false; // 冷备：已确认覆盖同名目标
    bool              m_workerColdForceStray = false; // 冷备：用户选择强行继续（清旧任务）
    // 增量备份（追加到已有镜像）：true = 本次走 wimlib append（多时间点）。
    bool              m_workerAppend = false;
    // 增量完成后回主线程显示用：第 N 个时间点 + 合计字节数。
    int               m_backupTimepoints = 0;
    unsigned long long m_backupTotalBytes = 0;
    std::vector<std::wstring> m_skippedFiles; // StartBackupAsync 用：是否把 ESP 并入主镜像
    std::vector<std::wstring> m_unreadableFiles; // 捕获失败时无法读取的文件（相对路径）
    std::vector<std::wstring> m_backupSkipPaths; // 用户选择跳过并重试的排除项
    int               m_backupRetryCount = 0;    // 跳过并重试次数上限
    std::string       last_err_;        // worker 错误回传
    seedrecover::ErrAdvice last_adv_ = seedrecover::ADV_NONE;  // worker 建议码回传
    // P3（PIT-148）「一键重试」worker 错误回传（PostMessage 前已落成员，
    // 主线程 WM_RETRY_DONE 读 —— 不传指针，避免生命周期问题）。
    std::string       m_retryErr;
    // 装/删菜单 worker 回传（2026-10-18，同上：成员回传、不传指针）。
    std::string       m_menuErr;
    // 清除菜单时"~new 无法确认归属、已保留"的提示（beta.14，PIT-240）。
    std::wstring      m_menuKeep;
    // 「安装到启动」扫描结果（2026-10-28）：能否只靠救援层还原 + 原因计数。
    size_t            m_scanBad = 0;
    size_t            m_scanEnc = 0;
    bool              m_scanThenSwap = false;  // 用户选了「解压」→ 先扫描再决定
    // 「安装到启动」同样会把镜像还原到目标盘；32 位 Win7 + GPT 的警告结果
    // 由 WIM 元数据或 StartMenuScan 后台探测回传（worker 写、UI join 后读）。
    bool              m_menuWin7X86 = false;
    bool              m_menuInstall = false;  // 本次操作是装(true)还是删(false)
    // 进度节流（100ms）
    std::chrono::steady_clock::time_point m_lastProgressPost;
    // 最近一次**真正发出**的阶段原串（worker 线程写）：阶段名一变就放行、不再
    // 被 100ms 节流吞掉 —— 否则 100% 后 100ms 内的收官标记（verify/probe）会丢，
    // 状态栏冻在上一阶段（PIT-098）。
    std::string m_lastStageRaw;
    std::chrono::steady_clock::time_point m_start{};
    std::wstring m_lastStage;  // WM_TIMER 刷新「已用」时复用
    std::wstring m_lastStatus; // 最近一条状态文字（进度条显隐后要按新宽度重新收放）
    bool m_postBusy = false;   // 异机驱动注入阶段的小进度条正在跑
    int  m_postPulse = 0;      // 小进度条的循环值（0..100）
    static constexpr int kProgressThrottleMs = 100;
    HWND m_tipHwnd = NULL;   // 自管 tooltip（Duilib TTM_ADDTOOL 失败，见 PIT-089）
    TOOLINFO m_tipInfo{};
    std::wstring m_tipText;  // 当前 tooltip 文本（lpszText 要求存活到 SETTOOLINFO 之后）
    HFONT m_menuFont = NULL; // 「更多功能」自绘菜单字体（按 DPI 缩放）
};
