// 九转还原：ops_staged（阶段 2 从 src/app/ops.cpp 机械拆分而来，逻辑未改）。
// 拆分动机：0.9.96 的 ops.cpp 约 4700 行，备份/暂存/就地/引导/卷操作全部
// 混在一个翻译单元里，无法按职责 review 或单测。本文件只搬代码，不改行为。
// 备份/还原共享操作层实现。语义对齐 CLI（Phase 2-4 已验证）与旧 C# 编排器。
#include "../common/i18n.h"
#include "../common/xpress.h"  // PIT-213：单文件载荷压缩
#include "ops.h"
#include "shortcut.h"
#include "swapleft.h"
#include "staged_identity.h"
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
#include "../common/portable_cache.h"  // Materialize（单文件按需物化）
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
#include "../wim/wim.h"
#include "../wim/wim_precheck.h"
#include "safety.h"
#include "selfdiag.h"
#include "imgsrc.h"

#include "ops_internal.h"

namespace seedrecover {


// ── B3（2026-11-06）：阶段拆分 ─────────────────────────────────────────────
// StageRestoreImpl 原本 1460 行，预检/就地/解压/契约/引导/收尾混在一个函数里。
// 这里按执行阶段拆成 6 个 static 函数，共享一份 StageCtx：
//   · 只搬代码：执行顺序、日志文本、返回码、契约字段均未改动；
//   · 每个阶段顶部把 ctx 里用到的字段起成本地别名，搬移后的语句逐字保留；
//   · 操作锁（OpLockGuard）留在 StageRestoreImpl，覆盖全部阶段（与拆分前一致）；
//   · 契约回滚守卫同样留在 StageRestoreImpl，作用域仍从"契约写完"到"成功收尾"。
struct StageCtx {
    StageCtx(const RestoreRequest& r, std::string& e, bool* nr, ProgressFn p,
             ErrAdvice* a, bool menu)
        : req(r), err(e), needReboot(nr), progress(p), adv(a), menuEntry(menu) {}

    RestoreRequest req;  // normalized execution policy; never mutate caller/UI state
    std::string& err;
    bool* needReboot;
    ProgressFn progress;
    ErrAdvice* adv;
    const bool menuEntry;

    // 预检 / 定位结果
    std::wstring imagePath;       // 实际使用的镜像（可能已被搬离目标分区）
    DiskInfo tdisk;
    PartitionInfo target;
    int espIndex = 0;             // ESP 子镜像 index（0 = 镜像里没有）
    int eaIndex = 0;              // EA 修复子镜像 index（0 = 镜像里没有）
    int reparseScan = -1;         // 重解析点预检：-1 未扫描 / 0 干净 / 2 不可用
    int efsScan = -1;             // EFS 预检：同上
    bool inPlace = false;         // 就地还原（不写契约、不部署引导、不重启）
    std::string inplaceWhy;       // 判定就地还原的依据（写日志用）

    // A 引擎暂存结果
    std::wstring swapNewDir;      // 目标盘根下的 ~new
    std::wstring espFixRel;       // 加密镜像已解出的 ESP 子镜像相对目录
    std::wstring eaFixRel;        // 加密镜像已解出的 EA 子镜像相对目录
    std::wstring exeDir;          // 契约目录（Q1 settle 后的新家）
    std::wstring logsDir;         // 本机日志目录
    int firmwareEntry = -1;       // actual option written on the selected ESP
};

static int RestorePreflight(StageCtx& c);
static int RestoreInPlace(StageCtx& c);
static int ExtractNewSystem(StageCtx& c);
static int WriteStagedContracts(StageCtx& c);
static int InstallStagedBoot(StageCtx& c);
static int FinishStagedTask(StageCtx& c);

// 契约回滚（PIT-126）：契约在引导层之前写，引导层失败 = 任务永远不会执行，
// 必须撤销两份契约（目标根 _seedre + restore-task.conf），否则 GUI 误判"已安装"、
// 目标根留一份 action=restore 的陈旧日志。RAII 覆盖"之后的任何失败返回"。
class StagedRollbackGuard {
public:
    explicit StagedRollbackGuard(bool repair, const wchar_t* guid, std::string& err)
        : repair_(repair), guid_(guid), err_(err), bootmgr_(bootLog_), firmware_(repair && IsUefiFirmware(), bootLog_) {
        ready_ = bootmgr_.Ready() && firmware_.Ready() && (!repair ||
            BcdReadBootsequenceValues(previousSequence_, bootLog_));
    }
    bool Ready() const { return ready_; }
    void Start() { started_ = true; }
    ~StagedRollbackGuard() {
        if (!armed_) return;
        std::string rlog;
        const bool fw = firmware_.Rollback();
        const bool mgr = bootmgr_.Rollback();
        const bool bcd = !started_ || !repair_ || (ready_ && BcdRestoreBootsequenceValues(previousSequence_, guid_, rlog));
        if (!fw || !mgr || !bcd) {
            LogWarn("startup rollback INCOMPLETE; do not reboot blindly: " + rlog);
            if (started_) err_ += std::string("\n") + Tr("启动设置未能完全恢复，请查看日志，确认启动顺序后再重启。");
        }
        int n = CleanupStrayContracts(rlog);
        DeleteMenuBinding();
        std::wstring dd = FindDataDrive();
        if (!dd.empty()) {
            DeleteFileW((dd + L"SeedRecover\\restore-task.conf").c_str());
            DeleteFileW((dd + L"SeedRecover\\restore-task.json").c_str());
        }
        LogWarn("boot layer failed -> staged contracts rolled back (" +
                std::to_string(n) + " stray removed)");
    }
    void Disarm() { firmware_.Commit(); bootmgr_.Commit(); armed_ = false; }

private:
    bool armed_ = true, ready_ = false, started_ = false;
    bool repair_;
    const wchar_t* guid_;
    std::string& err_;
    std::wstring previousSequence_;
    std::string bootLog_;
    BcdBootmgrTransaction bootmgr_;
    UefiBootTransaction firmware_;
};

// A 引擎残留门禁（就地与暂存共用，docs/23 §5）。
// 目标盘上的 ~old 只是"上一代备份"，不是阻碍。
// 用户 2026-11-09 真机：手上有 ~old 时（不管是自己保留的还是交接残留的），
// 还原一律被挡死，只能看不能装，最后被迫格式化整盘。交换本身必须先把 ~old
// 挪开才能把当前系统改名为 ~old，所以旧的这一代注定要被新的一代顶替 ——
// 这里只记日志，不再拦；真正的清理由救援层在交换时完成。
static bool SwapLeftoverGuard(const PartitionInfo& target, std::string& err) {
    if (target.letter.empty()) {
        err = Tr("目标分区无盘符，A 引擎无法解压");
        return false;
    }
    WaitSwapCleanup(target.letter[0]);  // 等启动期后台残留清理收尾
    DWORD a = GetFileAttributesW((target.letter + L":\\~old").c_str());
    if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY))
        LogInfo("swap leftover ~old present: will be replaced during swap "
                "(no longer blocks restore)");
    return true;
}

// 还原的两条"安装"模式（共用同一套检查与契约，只有"是否立即重启"不同）：
//   menuEntry=false：StageRestore —— 判定就地/暂存，暂存则设**单次启动**（BootNext/
//                    bootsequence），重启后自动执行；
//   menuEntry=true ：StageRestoreMenu —— 只写常驻契约 + 常驻启动项，**不设单次启动**，
//                    留给用户在开机菜单里自行选择（用户 2026-09-29 规格）。
int StageRestoreImpl(const RestoreRequest& req, std::string& err,
                     bool* needReboot, ProgressFn progress, ErrAdvice* adv,
                     bool menuEntry) {
    if (adv) *adv = ADV_NONE;
    if (needReboot) *needReboot = false;
    // H7：入口即取操作锁（RAII），让 A 引擎解压 ~new、格式化/清空、移镜像全部
    // 落在锁内；任何 return 路径都由 OpLockGuard 释放，不再手工配对。
    OpLockGuard opLock;
    if (!opLock.ok()) {
        err = Tr("已有备份/还原实例在运行");
        return 1;
    }
    StageCtx ctx{req, err, needReboot, progress, adv, menuEntry};
    auto cancelledAtBoundary = [&](int percent, const char* phase) {
        if (!progress || !progress(percent, phase)) return false;
        err = Tr("任务已在安全步骤边界停止；已准备目录保留，不会自动重启。");
        if (needReboot) *needReboot = false;
        ProgressDone("restore", "cancelled");
        return true;
    };
    if (cancelledAtBoundary(0, "preflight")) return 6;
    int rc = RestorePreflight(ctx);
    if (rc != 0) return rc;
    if (cancelledAtBoundary(0, "prepare")) return 6;
    if (ctx.inPlace) return RestoreInPlace(ctx);
    rc = ExtractNewSystem(ctx);  // 内部按 req.engine == "swap" 自行判断
    if (rc != 0) return rc;
    if (cancelledAtBoundary(98, "before-contract")) return 6;
    rc = WriteStagedContracts(ctx);
    if (rc != 0) return rc;
    // 契约此后已落盘：引导层及收尾阶段失败需回滚（repairBoot=false 时与拆分前一致不武装）。
    StagedRollbackGuard rollback(req.repairBoot, menuEntry ? RecoveryGuid() : TemporaryGuid(), err);
    if (!rollback.Ready()) {
        err = Tr("无法备份 BCD，未重新设置待执行任务的启动项");
        ProgressDone("restore", "failed");
        return 1;
    }
    rollback.Start();
    if (cancelledAtBoundary(99, "before-boot")) return 6;
    rc = InstallStagedBoot(ctx);
    if (rc != 0) return rc;
    if (cancelledAtBoundary(99, "before-finish")) return 6;
    rc = FinishStagedTask(ctx);
    if (rc != 0) return rc;
    rollback.Disarm();  // 成功：契约保留（菜单绑定 / 暂存任务）
    return 0;
}


// 阶段 1：入参/引擎组合/镜像可用性/目标定位/安全门禁/就地判定/引导路径前置。
// 全部只读检查，任何失败都在**写盘之前**返回。
static int RestorePreflight(StageCtx& c) {
    RestoreRequest& req = c.req;
    std::string& err = c.err;
    ProgressFn progress = c.progress;
    ErrAdvice* adv = c.adv;
    const bool menuEntry = c.menuEntry;
    std::wstring& imagePath = c.imagePath;
    DiskInfo& tdisk = c.tdisk;
    PartitionInfo& target = c.target;
    int& espIndex = c.espIndex;
    int& eaIndex = c.eaIndex;
    int& reparseScan = c.reparseScan;
    int& efsScan = c.efsScan;
    bool& inPlace = c.inPlace;
    std::string& inplaceWhy = c.inplaceWhy;
    if (req.image.empty()) {
        err = Tr("缺少镜像路径");
        return 1;
    }
    // The caller may pass a relative path, an extended path, or a path through a
    // junction on another drive.  Establish its actual location before any
    // source/target comparison, and keep encrypted-image passwords under the
    // resolved spelling as well.
    {
        ExistingPathIdentity image;
        std::string detail;
        if (!ReadExistingPathIdentity(req.image, image, detail) || image.directory) {
            err = std::string(Tr("无法确认镜像文件的实际位置，已在写盘前中止：")) +
                  detail;
            LogError(err);
            return 4;
        }
        const std::wstring cachedPassword = GetImagePassword(req.image);
        req.image = image.accessPath;
        if (!cachedPassword.empty()) SetImagePassword(req.image, cachedPassword);
    }
    if (req.engine.empty()) req.engine = "swap";
    // 0.05) 引擎取值与「引擎 × 备返」组合校验（docs/24 P1-1/P1-2，2026-10-11）：
    //   ① --engine 只认 swap/block/空（空=默认 swap）——防手滑值写进契约后
    //      在救援层被缺省成另一种引擎（静默换承诺）；
    //   ② 备返（keepOld，保留旧系统 ~old）由 A 引擎的改名交换实现；B 引擎
    //      （--engine block）会 mkntfs 格式化目标分区，旧系统必然消失 ——
    //      静默组合 = 用户以为有保护其实没有 → 拒绝（fail-closed）。
    //      当前前端组合不可达（GUI 恒 A、CLI 无 keepold 旗标），属防御性拦截。
    if (!req.engine.empty() && req.engine != "swap" && req.engine != "block") {
        err = Tr("--engine 仅支持 swap（默认，A 引擎）或 block（B 引擎兜底），"
                 "收到未知值已中止，未动目标分区。");
        LogError(err);
        return 2;
    }
    if (req.keepOld && req.engine != "swap") {
        err = Tr("备返（保留旧系统）仅支持默认 A 引擎：--engine block 会格式化"
                 "目标分区并丢弃旧系统。请改用默认引擎，或取消备返。");
        LogError(err);
        AppendHistory("restore-rejected", req.image, req.image, 0,
                      "keepOld requested with block engine");
        return 4;
    }
    // 0.02) 加密镜像（ZJENC1，docs/30 §9 引擎矩阵）：
    //   · A 引擎（swap，Windows 侧解压 ~new）/ PE 就地还原 → 支持；
    //   · B 引擎（block）→ **支持**：暂存阶段由 Windows 解密到同卷临时明文，
    //     契约指向它、救援层用完即删（2026-10-29 用户要求 A/B 双路）；
    //   · 常驻菜单（menuEntry）→ **拒绝**（开机阶段没人能输密码）。
    // 口令只放内存（imgsrc 的进程表），不写日志/契约。
    const bool encImage = ImageIsEncrypted(req.image);
    if (encImage) {
        if (!req.password.empty())
            SetImagePassword(req.image, req.password);
        // 菜单也支持加密镜像：B 引擎在救援层用 dm-crypt 映射（开机输口令），
        // A 引擎的 ~new 是 Windows 侧解好的，Linux 不读镜像。
        if (GetImagePassword(req.image).empty()) {
            err = Tr("这是加密镜像，需要先输入密码");
            LogError(err);
            return 4;
        }
    }
    // 0) 镜像可用性**快检**（秒级，PIT-057 + PIT-106）：只拒绝"上次没写完/
    //    不完整"的镜像（否则 Linux 侧 apply rc=84，而目标分区已被格式化 →
    //    开机黑屏）；**不做全量扫描**（大镜像十几分钟，用户无法忍受）。
    {
        std::wstring why;
        if (ImageProbe(req.image, why) != 0) {
            if (adv) *adv = ADV_INCOMPLETE;
            err = Tr("镜像不可用，请重新备份：");
            err += W2U(why);
            LogError(err);
            return 5;
        }
    }
    // 0.1) H4（1.0）：**快速结构预检**（毫秒级）——格式化/写盘前的强制前置。
    //      只拦"不完整/被截断/拷贝中断"（头魔数+版本、XML 可解析、资源表不越界、
    //      完整性表存在性）；不承诺发现块级损坏（那要显式全量校验）。
    {
        std::wstring why;
        if (ImageQuickPrecheck(req.image, why) != 0) {
            if (adv) *adv = ADV_INCOMPLETE;
            err = Tr("镜像结构预检未通过（可能拷贝不完整）：");
            err += W2U(why);
            LogError(err);
            AppendHistory("restore-rejected", req.image, req.image, 0,
                          "quick precheck failed");
            return 5;
        }
        LogInfo("quick precheck: pass");
    }
    // 0.5) 子镜像检查（方案 C，用户 2026-09-30 规格 + PIT-122 EA 子镜像）：
    //   ① 名含 "ESP" 的子镜像 = ESP 分区备份，**不能单独当系统还原** → 拒绝
    //      （GUI 弹框 / CLI 打印，退出码 4；在一切写盘动作之前）；"ZJEA" 同理；
    //   ② 顺带从镜像**内容**发现 ESP / EA 子镜像 index（esp_index / ea_index，
    //      0=没有）写进契约，救援层 apply 完主系统后按需恢复 ESP、投放 EA 修复。
    espIndex = 0;
    eaIndex = 0;
    {
        std::vector<ImageDesc> imgs;
        const int eff = req.index < 1 ? 1 : req.index;
        if (ImageList(req.image, imgs) != 0) {
            // Probe 刚过 → 这里失败几乎不可能；按 0 处理（不恢复 ESP/不投 EA）
            LogWarn("ListImages failed; esp/ea restore disabled");
        } else {
            // M1（1.0）：ESP/EA 子镜像必须与**本次选中的系统子镜像**配对。
            // 0.9.96 取镜像里第一个 ESP/ZJEA，多份备份追加进同一 WIM 后会把
            // 上一次的 ESP 恢复到本次系统上。追加顺序固定为
            // 系统 → ESP → ZJEA（见 ops_backup），所以配对规则 = 紧跟其后、
            // 遇到下一个系统镜像就停止。
            int pairedEsp = 0;
            int pairedEa = 0;
            for (const auto& d : imgs) {
                if (d.index <= eff)
                    continue;
                if (pairedEsp == 0 &&
                    d.name.find(L"ESP") != std::wstring::npos)
                    pairedEsp = d.index;
                if (pairedEa == 0 &&
                    d.name.find(L"ZJEA") != std::wstring::npos)
                    pairedEa = d.index;
                if (d.name.find(L"ESP") == std::wstring::npos &&
                    d.name.find(L"ZJEA") == std::wstring::npos)
                    break;  // 下一个系统镜像 → 本次会话的子镜像已结束
            }
            for (const auto& d : imgs) {
                if (d.name.find(L"ESP") != std::wstring::npos) {
                    if (d.index == eff) {
                        err = Tr("子镜像「") + W2U(d.name) +
                              Tr("」是 ESP 分区备份，不能单独还原为系统。还原系统"
                                 "时会自动把 ESP 一并还原；请选择系统子镜像。");
                        LogError(err);
                        AppendHistory("restore-rejected", req.image, req.image, 0,
                                      "esp image selected as restore target");
                        return 4;
                    }
                }
                if (d.name.find(L"ZJEA") != std::wstring::npos) {
                    if (d.index == eff) {
                        err = Tr("子镜像「") + W2U(d.name) +
                              Tr("」是扩展属性（EA）修复数据，不能单独还原为"
                                 "系统；请选择系统子镜像。");
                        LogError(err);
                        AppendHistory("restore-rejected", req.image, req.image, 0,
                                      "ea image selected as restore target");
                        return 4;
                    }
                }
            }
            espIndex = pairedEsp;
            eaIndex = pairedEa;
            if (espIndex > 0)
                LogInfo("esp subimage paired with system #" +
                        std::to_string(eff) + ": index=" +
                        std::to_string(espIndex));
            if (eaIndex > 0)
                LogInfo("ea subimage paired with system #" +
                        std::to_string(eff) + ": index=" +
                        std::to_string(eaIndex));
        }
    }
    // 0.7) 镜像内容预检（I-1，2026-10-06 实测定稿；docs/19 批次 G + 2026-11-06）
    //   **完整系统镜像必须同时有**：
    //     `\Windows\system32\winload.exe`   （Win7+ 的加载器）
    //     `\Windows\System32\config\SYSTEM` （目标系统的注册表）
    //   缺 winload = Vista 以前（XP/2003/2000/98）/ 安装源 / 残镜像；
    //   有 winload 但缺 SYSTEM = 安装源（install.wim/esd）或只含部分文件的
    //   合成镜像 —— 还原后必然 0xc000000f，用户会当成产品 bug。两者都在
    //   **写契约/重启之前**拒绝。
    //   ⚠️ 判据只看 wimlib 元数据目录表，不靠文件名/大小猜；**查询失败一律
    //   放行**（加密容器等），宁可交给救援层兜底，也不把合法镜像挡在门外。
    //   ⚠️ 救援层还有同款兜底（双保险；老契约/绕过此检查时仍安全）。
    {
        const int eff = req.index < 1 ? 1 : req.index;
        bool winload = false;
        bool hasSystem = false;
        const bool winloadKnown = ImageHasWinload(req.image, eff, &winload) == 0;
        const bool systemKnown = ImageHasSystemHive(req.image, eff, &hasSystem) == 0;
        switch (ClassifySystemImage(winloadKnown, winload, systemKnown, hasSystem)) {
        case SystemImageKind::kNotWin7Plus:
            err = Tr("该镜像不是 Windows 7 及以上的系统镜像（缺少 "
                     "\\Windows\\system32\\winload.exe；Vista 以前系统 / 安装源"
                     "/ 不完整镜像均不支持还原），已中止，未动目标分区。");
            LogError(err);
            AppendHistory("restore-rejected", req.image, req.image, 0,
                          "not a win7+ system image (no winload.exe)");
            return 4;
        case SystemImageKind::kNotRestorable:
            err = Tr("该镜像不是可还原的系统镜像（缺少 "
                     "\\Windows\\System32\\config\\SYSTEM：安装源镜像（如 "
                     "install.wim/esd）、只含部分文件的合成镜像都不支持还原），"
                     "已中止，未动目标分区。");
            LogError(err);
            AppendHistory("restore-rejected", req.image, req.image, 0,
                          "not a restorable system image (no config/SYSTEM)");
            return 4;
        case SystemImageKind::kOk:
            break;
        }
    }
    // 0.9) 异机还原前置检查（2026-10-21，0.9）：仅 Win10/11；只允许 Windows
    //      侧路径（A 引擎 / PE 就地）；x64 镜像需 64 位环境（DISM 才能服务）。
    if (req.universal) {
        if (menuEntry) {
            err = Tr("「安装菜单」不支持异机还原（菜单项在 Linux 救援层执行，"
                     "无法注入启动驱动）。请直接执行还原并勾选异机还原。");
            LogError(err);
            return 4;
        }
        int major = 0, minor = 0;
        bool img64 = false;
        std::wstring uerr;
        const int eff2 = req.index < 1 ? 1 : req.index;
        if (ProbeImageOs(req.image, eff2, &major, &minor, &img64, uerr) != 0) {
            err = Tr("异机还原：无法读取镜像内的系统版本（") + W2U(uerr) + Tr("）");
            LogError(err);
            return 1;
        }
        if (!IsUniversalOsSupported(major, minor)) {
            err = Tr("异机还原仅支持 Windows 10/11（镜像版本 ") +
                  std::to_string(major) + "." + std::to_string(minor) +
                  Tr("）。Win7/8.1 请使用同机还原、PE 就地还原或新装系统。");
            LogError(err);
            AppendHistory("restore-rejected", req.image, req.image, 0,
                          "universal restore requires Win10/11");
            return 4;
        }
        if (img64 && !IsHost64()) {
            err = Tr("异机还原：镜像是 64 位，但当前环境不是 64 位"
                     "（DISM 无法服务 x64 镜像）。请在 64 位 PE/系统中运行。");
            LogError(err);
            return 4;
        }
        if (!req.driverDir.empty()) {
            int n = 0;
            if (!ValidateDriverFolder(req.driverDir, &n, uerr)) {
                err = Tr("异机还原：驱动文件夹无效（") + W2U(uerr) + Tr("）");
                LogError(err);
                return 4;
            }
            LogInfo("universal: driver pack inf count=" + std::to_string(n));
        }
        LogInfo("universal: image OS " + std::to_string(major) + "." +
                std::to_string(minor) +
                (img64 ? " x64" : " x86") + ", engine=" +
                (req.engine.empty() ? "block" : req.engine));
    }
    // 0.8) Linux 侧无法还原的内容预检（1019 案 F5 + W2；**仅 B 引擎/block**）：
    //   B 引擎重启进 Linux 救援层用 wimlib（NTFS-3G 块模式）apply，有两类内容
    //   还原不了，都会在 **mkntfs 之后**才暴露：
    //   ① 特定重解析点（PIT-135 + 1019 修订：非微软 tag、junction 落非目录
    //      文件等）→ apply rc=58 中止（目标半成品、系统没了）。
    //   ② EFS 加密文件（W2，2026-10-19 实测）→ apply **rc=0 但文件变 0 字节**
    //      （wimlib 只打 "Ignoring EFS-encrypted data"），静默数据丢失。
    //   只读元数据扫描（非微软/junction 零误报子集 + ENCRYPTED 属性）命中即
    //   拒绝 —— 此时还没动任何分区。A 引擎（swap）由 Windows 侧 libwim 解压
    //   （EFS/重解析点都能写回），无需检查。
    //   结果随任务写进契约（reparse_scan / efs_scan：0=干净/2=不可用），救援层
    //   据此决定是否走"契约认证"快路径（W1/W2；老契约缺键 → 救援层自行扫描）。
    reparseScan = -1;
    efsScan = -1;
    // 注意：engine 为空 = 文档里的默认 B 引擎（block）——不能只认字面量 "block"，
    // 否则 CLI 不传 --engine 时既跳过 EFS/重解析点预检、也跳过下面的解密。
    if (req.engine != "swap" && !encImage) {
        WimEngine eng;
        std::vector<std::wstring> bad;
        size_t encrypted = 0;
        const int eff = req.index < 1 ? 1 : req.index;
        int frc =
            eng.ScanImageForLinuxRestore(req.image, eff, bad, &encrypted);
        if (frc == 0 && !bad.empty()) {
            err = Tr("镜像里含 Linux 恢复环境无法写回的重解析点（如「") +
                  W2U(bad[0]) +
                  Tr("」）—— 用「重启后清空还原」会中止并留下半成品。请改选「先解压"
                     "再重启」，或进 PE 模式就地还原；也可用新版软件重新备份后再试。");
            LogError("image has unsettable reparse point(s): " +
                     W2U(bad[0]) + " (" + std::to_string(bad.size()) +
                     " found; rejected before touching target)");
            AppendHistory("restore-rejected", req.image, req.image, 0,
                          "image has unsettable reparse point (Linux apply "
                          "would fail; PIT-135)");
            return 4;
        }
        if (frc == 0 && encrypted > 0) {
            err = Tr("镜像里含 EFS 加密文件（") + std::to_string(encrypted) +
                  Tr(" 个），Linux 恢复环境无法还原其内容（还原后这些文件会是"
                     "空的）。请改选「先解压再重启」，或进 PE 模式就地还原。");
            LogError("image has EFS-encrypted entries: " +
                     std::to_string(encrypted) +
                     " (rejected before touching target; Linux apply would "
                     "restore them empty)");
            AppendHistory("restore-rejected", req.image, req.image, 0,
                          "image has EFS-encrypted files (Linux apply would "
                          "restore empty files; W2)");
            return 4;
        }
        if (frc != 0) {
            reparseScan = 2;  // 扫描不可用 → 救援层兜底自行判定（fail-closed）
            efsScan = 2;
            LogWarn("linux-restore precheck skipped rc=" + std::to_string(frc) +
                    " (rescue layer will verify)");
        } else {
            reparseScan = 0;  // 已扫描且干净 → 救援层走契约认证快路径
            efsScan = 0;
        }
    }
    // 1) 定位目标分区与所在磁盘
    bool found = false;
    const auto currentDisks = EnumerateDisks();
    for (const auto& d : currentDisks) {
        if ((int)d.index != req.disk)
            continue;
        for (const auto& p : d.parts) {
            if ((int)p.partNumber != req.part)
                continue;
            tdisk = d;
            target = p;
            found = true;
        }
    }
    if (!found) {
        // L1：固定格式串拼接（译文不再当 printf 格式串）。
        err = Tr("找不到目标分区 磁盘");
        err += std::to_string(req.disk);
        err += Tr(" 分区");
        err += std::to_string(req.part);
        return 1;
    }
    const auto targetIdentity = BuildStagedTargetIdentity(target, tdisk.serial);
    if (targetIdentity.empty()) {
        err = Tr("无法取得目标分区的可靠身份（磁盘序列号、GPT 分区 GUID 或 MBR 磁盘签名均不可用），已在写盘前中止；请检查磁盘连接与驱动后重试。");
        LogWarn("target identity unavailable: no GUID, MBR signature or hardware serial");
        return 4;
    }
    {
        PartitionInfo confirmed;
        std::string detail, serial;
        const auto& expected = req.confirmedTargetIdentity.empty() ? targetIdentity : req.confirmedTargetIdentity;
        const bool identityOk = FindUniqueStagedTarget(expected,
            currentDisks, confirmed, detail) && confirmed.diskIndex == target.diskIndex &&
            confirmed.partNumber == target.partNumber &&
            (req.confirmedTargetVolume.empty() ||
             _wcsicmp(req.confirmedTargetVolume.c_str(), target.volumeName.c_str()) == 0) &&
            ReadUniqueStagedValue(expected, "target_disk_serial", serial) &&
            (serial.empty() || _wcsicmp(U2W(serial).c_str(), tdisk.serial.c_str()) == 0);
        if (!identityOk) {
            err = detail.rfind("multiple ", 0) == 0
                ? Tr("目标分区身份不再唯一，已在写盘前中止；请断开具有相同身份的克隆磁盘后重新选择。")
                : Tr("目标分区与确认时的身份不一致或不再唯一，已在写盘前中止；请刷新后重新选择。");
            if (detail.empty()) detail = "confirmed partition number, volume mapping or hardware serial changed";
            LogWarn("confirmed target changed: " + detail);
            return 4;
        }
    }
    LogInfo("target identity verified: " + W2U(StagedPartitionIdentity(target)) +
            " off=" + std::to_string(target.offsetBytes) + " size=" + std::to_string(target.sizeBytes));
    // 1b) 软件/镜像若在目标分区（会被格式化）上 → 镜像移动、软件复制到数据盘。
    //     放在 <数据盘>\SeedRecover\（持久保留，不参与还原后清理），绝不丢用户镜像。
    imagePath = req.image;
    {
        std::wstring dataDrive = FindDataDrive(target.letter.empty() ? 0 : target.letter[0]);
        wchar_t tgtLetter = target.letter.empty() ? 0 : target.letter[0];
        std::wstring keep = dataDrive.empty() ? L"" : dataDrive + L"SeedRecover";
        // Compare actual volume identities, not the path's first letter.
        bool imageOnTarget = false;
        std::string identityDetail;
        if (!RestoreImageIsOnTarget(target, imagePath, imageOnTarget,
                                     identityDetail)) {
            if (adv) *adv = ADV_IMAGE_IN_TARGET;
            err = std::string(Tr("无法确认镜像与目标分区的实际位置，已在写盘前中止：")) +
                  identityDetail;
            return 4;
        }
        // 8) 镜像在目标分区 → 必须移走，否则还原时被一起格式化掉
        if (imageOnTarget) {
            if (keep.empty()) {
                if (adv) *adv = ADV_IMAGE_IN_TARGET;
                err = Tr("镜像在目标分区内，且找不到可存放它的数据盘；请先手动移走镜像");
                return 4;
            }
            CreateDirectoryW(keep.c_str(), nullptr);
            // A pre-existing SeedRecover directory can itself be a junction back
            // into the target.  Verify the destination after creating/opening it.
            ExistingPathIdentity destination, targetVolume;
            if (!ReadExistingPathIdentity(keep, destination, identityDetail) ||
                !destination.directory ||
                !ReadExistingPathIdentity(target.letter + L":\\", targetVolume,
                                          identityDetail) ||
                ComparePathVolumes(destination, targetVolume) !=
                    PathVolumeRelation::Different) {
                if (adv) *adv = ADV_IMAGE_IN_TARGET;
                err = Tr("镜像搬迁目录仍在目标分区内或无法确认位置；请先手动移走镜像");
                return 4;
            }
            keep = destination.accessPath;
            size_t sl = imagePath.find_last_of(L"\\/");
            std::wstring fn =
                sl == std::wstring::npos ? imagePath : imagePath.substr(sl + 1);
            std::wstring dst = keep + L"\\" + fn;
            // M6（1.0）：数据盘 ~备份 里已有同名镜像时**不覆盖**（0.9.96 用
            // MOVEFILE_REPLACE_EXISTING 静默替换，等于悄悄删掉用户旧备份）。
            // 改名成 name_1.wim、name_2.wim …，并把最终名字告诉用户。
            {
                const std::wstring base = dst;
                int n = 1;
                while (GetFileAttributesW(dst.c_str()) != INVALID_FILE_ATTRIBUTES) {
                    const size_t dot = fn.find_last_of(L'.');
                    const std::wstring stem =
                        dot == std::wstring::npos ? fn : fn.substr(0, dot);
                    const std::wstring ext =
                        dot == std::wstring::npos ? L"" : fn.substr(dot);
                    dst = keep + L"\\" + stem + L"_" + std::to_wstring(n) + ext;
                    ++n;
                }
                if (dst != base)
                    LogWarn("image move: target exists, using " + W2U(dst));
            }
            LogInfo("image on target partition; moving to " + W2U(dst));
            if (!MoveFileExW(imagePath.c_str(), dst.c_str(), MOVEFILE_COPY_ALLOWED)) {
                err = Tr("镜像在目标分区内，搬到数据盘失败（空间不足？）；请先手动移走镜像");
                if (adv) *adv = ADV_SPACE;  // 旧关键词版命中的也是"空间不足"（保留原建议）
                return 4;
            }
            if (ImageIsEncrypted(imagePath))
                SetImagePassword(dst, GetImagePassword(imagePath));
            imagePath = dst;
        }
        // 7) 软件在目标分区 → SettleHome（Q1「先落盘后搬家」）：静默整包复制到
        //    安全分区 + 日志跟过去（不 re-exec：当前进程照旧跑完本次操作）。
        //    2026-11-14 用户第 1 条：候选必须穷举所有有盘符的固定分区；一个都
        //    放不下就**停止并提示**，不继续、更不能进 Linux 去格式化目标。
        std::wstring exeDir0 = ExeDir();
        if (ShouldSettleHome(exeDir0, tgtLetter)) {
            const SettleResult sr = SettleHome(target);
            if (!sr.moved) {
                err = Tr("程序副本就在本次还原的目标分区上，但找不到有足够空间的其它固定分区来存放它。已中止：未格式化、未暂存、不会进入重启还原。请腾出空间或接入一块固定磁盘后重试。");
                err += "\n";
                err += sr.detail;
                LogError("settle failed before write: " + sr.detail);
                if (adv) *adv = ADV_SPACE;
                return 4;
            }
        }
    }
    // 2) 安全门禁（fail-closed，§11）
    std::string reason = CheckRestoreTarget(target, imagePath, adv);
    if (!reason.empty()) {
        err = reason;
        return 4;
    }
    // 2.05) 目标盘健康（PIT-086，用户 2026-09-26）：坏盘 → 记日志（**展示**由 GUI 弹框 /
    //       CLI 打印负责；这里不阻断 —— 与 BitLocker 一致，取不到 SMART 也放行）。
    {
        std::string hw = CheckDiskHealth((int)target.diskIndex);
        if (!hw.empty())
            LogWarn("target disk health: " + hw);
    }
    // 2.1) 空间预检（P1）：镜像未压缩大小 vs 目标分区大小。
    //      必须在这里（**格式化之前**）拦下 —— 否则会出现"数据没了、系统也没装上"。
    //      就地还原与"暂存+重启"两条路都从这一点过，所以放在分支之前。
    {
        std::string spErr;
        if (CheckRestoreSpace(imagePath, req.index, target, spErr) == 1) {
            err = spErr;
            if (adv) *adv = ADV_SPACE;
            LogError("space precheck failed: " + spErr);
            return 1;
        }
    }
    // 2.15) H4（1.0）：**全量校验是显式入口**（GUI 勾选「还原前校验镜像」/
    //       CLI --verify-image），默认关闭。跳过的必须在日志里写明"镜像未校验"，
    //       结果页同样提示，不允许悄悄放过；开启时显示进度（wimlib 回调带速率/ETA）。
    //       硬约束：无论开或关，这一步都必须在**任何格式化/写盘之前**完成。
    if (req.verifyImage) {
        std::wstring vpath = imagePath;
        bool vtmp = false;
        if (ImageIsEncrypted(imagePath)) {
            std::wstring perr;
            vpath = ResolveImagePlain(imagePath, progress, perr, &vtmp);
            if (vpath.empty()) {
                if (adv) *adv = ADV_INCOMPLETE;
                err = Tr("加密镜像解密失败：") + W2U(perr);
                LogError(err);
                return 5;
            }
        }
        ProgressUpdate("verify", 0, "start");
        WimEngine veng;
        const int vrc = veng.Verify(vpath, progress);
        if (vtmp) ReleaseImagePlain(imagePath);
        if (vrc != 0) {
            if (adv) *adv = ADV_INCOMPLETE;
            err = Tr("镜像全量校验未通过，已中止（目标分区尚未改动）：");
            err += std::to_string(vrc);
            LogError(err);
            AppendHistory("restore-rejected", req.image, imagePath, 0,
                          "full verify failed");
            return 5;
        }
        LogInfo("image-verify: full pass");
    } else {
        LogWarn("image-verify: skipped (explicit opt-in off) — 镜像未校验");
    }
    // 2.2) 就地还原 vs「暂存+重启」**必须在 A 引擎解压之前判定**（2026-10-12
    //      问题 4）：旧顺序是先解压 ~new（几分钟）再判就地，而 PE / 非系统盘
    //      目标走就地 → 接着 format 把刚解压的 ~new 一起格式化掉、再整镜像
    //      apply 第二遍 —— 表现为"100% 后停 16 秒、又从 1% 跑到 100%"
    //      （同一遍镜像解了两遍）。就地时整段 swap（解压/备返/RunOnce）跳过。
    const bool canInPlace = !menuEntry && CanRestoreInPlace(target, inplaceWhy);
    if (!ResolveRestorePath(menuEntry ? RestorePath::Staged : req.path,
                            canInPlace, inPlace)) {
        err = Tr("目标占用状态发生变化，无法按已确认的就地方式还原；未改为重启还原，请重新确认。");
        return 4;
    }
    LogInfo(std::string("restore path: ") +
            (inPlace ? "in-place" : (menuEntry ? "menu-entry" : "staged-reboot")) +
             (inplaceWhy.empty() ? "" : " (" + inplaceWhy + ")"));
    if (inPlace) {
        const InPlacePreservePolicy policy = ResolveInPlacePreservePolicy(
            req.keepOld, req.preserveOld, req.formatTarget);
        req.preserveOld = policy.preserveOld;
        req.formatTarget = policy.formatTarget;
        if (req.preserveOld) {
            // A CLI --keep-old and the GUI preservation checkbox express the
            // same intent.  Never quietly fall through to format on this path.
            const DWORD windows = GetFileAttributesW(
                (target.letter + L":\\Windows").c_str());
            if (windows == INVALID_FILE_ATTRIBUTES ||
                !(windows & FILE_ATTRIBUTE_DIRECTORY)) {
                err = Tr("目标分区没有可确认的旧系统，无法按保留旧系统方式还原；已中止，未格式化。");
                return 4;
            }
            SwapSpaceEstimate space{};
            if (!QuerySwapSpace(imagePath, req.index, target, space) ||
                !space.enough) {
                if (adv) *adv = ADV_SPACE;
                err = Tr("保留旧系统所需的空闲空间不足或无法确认；已中止，未格式化。请释放空间后重试。");
                LogError(err);
                return 4;
            }
            LogInfo("in-place preserve policy: keep old tree; formatting disabled; "
                    "free=" + std::to_string(space.freeBytes) +
                    " required=" + std::to_string(space.required));
        }
    } else if (ImageNeedsLocalCopy(NormalizeResolvedPath(imagePath))) {
        // GUI placement already copies external images.  Other callers must
        // not stage an optical/USB/network path that cannot survive reboot.
        // In-place restore can read those media directly and is not restricted.
        err = Tr("暂存还原需要本地固定盘上的镜像。请先把光盘、U盘或网络镜像复制到本地盘，再开始还原；就地还原不受此限制。");
        LogError("staged restore rejected before extraction: source not on local fixed drive");
        return 4;
    }
    // 日常还原（暂存+重启）与常驻菜单是**两套名字、两套清理路径**（用户
    // 2026-11-09 定案）：不再因为装了常驻菜单而中止，只记日志；还原后若菜单
    // 失效，用户可在主界面重装。
    if (!inPlace && !menuEntry && HasInstalledMenu()) {
        LogInfo("daily restore while persistent menu installed: continue "
                "(menu may need reinstall afterwards)");
    }
    // 异机还原只能走 Windows 侧路径：暂存的 B 引擎（Linux apply）没有 DISM。
    if (!inPlace && req.universal && req.engine != "swap") {
        err = Tr("异机还原不支持「重启后清空还原」（B 引擎在 Linux 里执行，无法注入"
                 "启动驱动）。请改选「先解压再重启」——不需要进 PE。");
        LogError(err);
        return 4;
    }

    // 2.25) 暂存路径的会话前置（Q2，2026-10-18）：就地还原任何组合放行；
    //       「暂存+重启」/菜单项依赖重启后固件沿当前同一种方式引导。两种不匹配
    //       组合：用户 2026-11-09 定案 —— 不再硬拒绝。GUI 已弹"我确认，仍要继续"
    //       （默认取消），确认后 allowBootPathMismatch=true 才走到这里；CLI 不设置
    //       → 保持拒绝（无交互可确认）。
    if (!inPlace) {
        switch (CheckStagedBootPath(IsUefiFirmware(),
                                     DiskStyleOf(target.diskIndex))) {
            case StagedBootPath::BiosSessionGptTarget:
                if (!req.allowBootPathMismatch) {
                    err = Tr("当前系统以传统(CSM/Legacy)方式启动，但目标盘是 GPT——"
                             "重启后可能进不了恢复环境。解决：① 进 BIOS 把启动模式"
                             "改成 UEFI（关闭 CSM）后重试；或 ② 用 UEFI 模式启动的 "
                             "PE/U 盘就地还原（不用重启）。");
                    LogError("staged boot path rejected: BIOS session + GPT target");
                    return 4;
                }
                LogWarn("staged boot path mismatch allowed by user: BIOS session + "
                        "GPT target");
                break;
            case StagedBootPath::UefiSessionMbrTarget:
                if (!req.allowBootPathMismatch) {
                    err = Tr("当前系统以 UEFI 方式启动，但目标盘是 MBR——重启后可能"
                             "进不了恢复环境。解决：① 进 BIOS 打开 CSM/Legacy 后重试；"
                             "或 ② 用 Legacy 模式启动的 PE/U 盘就地还原（不用重启）。");
                    LogError("staged boot path rejected: UEFI session + MBR target");
                    return 4;
                }
                LogWarn("staged boot path mismatch allowed by user: UEFI session + "
                        "MBR target");
                break;
            case StagedBootPath::Ok:
                break;
        }
    }
    return 0;
}


// 阶段 2a：就地还原 —— 到此直接执行（不写契约、不部署引导、不重启）。
static int RestoreInPlace(StageCtx& c) {
    const RestoreRequest& req = c.req;
    std::string& err = c.err;
    bool* needReboot = c.needReboot;
    ProgressFn progress = c.progress;
    std::wstring& imagePath = c.imagePath;
    PartitionInfo& target = c.target;
    int& espIndex = c.espIndex;
    int& eaIndex = c.eaIndex;
    const bool inPlace = c.inPlace;
    const std::string& inplaceWhy = c.inplaceWhy;
    // ── 就地还原：到此直接执行（不写契约、不部署引导、不重启）────────────
    if (inPlace) {
        if (req.engine == "swap" && !SwapLeftoverGuard(target, err))
            return 4;
        ProgressUpdate("restore", 0, "start");
        LogInfo("restore stage image=" + W2U(imagePath) + " disk=" +
                std::to_string(req.disk) + " part=" + std::to_string(req.part));
        LogInfo(std::string("restore mode: in-place (") + inplaceWhy + ")");
        const ULONGLONG t1 = GetTickCount64();
        // 加密镜像：就地还原是 Windows 侧读 → 解密到同卷临时明文（用完即删）。
        // 放在"镜像搬出目标分区"之后，避免临时明文被格式化掉。
        std::wstring plainImage = imagePath;
        bool plainTemp = false;
        if (ImageIsEncrypted(imagePath)) {
            std::wstring perr;
            plainImage = ResolveImagePlain(imagePath, progress, perr, &plainTemp);
            if (plainImage.empty()) {
                err = W2U(perr);
                ProgressDone("restore", "failed");
                return 1;
            }
        }
        int rc = RunDirectRestore(req, target, plainImage, espIndex, eaIndex,
                                  err, progress);
        if (plainTemp)
            ReleaseImagePlain(imagePath);
        if (needReboot)
            *needReboot = false;
        AppendHistory("restore-inplace", req.image,
                      target.letter.empty() ? L"?" : target.letter + L":",
                      GetTickCount64() - t1, rc == 0 ? "ok" : RestoreFailureStatus(rc));
        return rc;
    }
    return 0;
}


// PIT-292：A 引擎首启清理脚本正文见 ops_util.cpp 的 BuildSwapCleanupCmd
// （放到 ops_util 是为了让 tests/unit_tests.cpp 能直接断言脚本覆盖范围）。
// 写清理脚本 + 启动文件夹入口（新系统首次登录执行，跑完自删）。
static bool InstallSwapCleanup(const std::wstring& newDir, bool deleteOld,
                               std::string& log) {
    const std::wstring cmdPath =
        newDir + L"\\Windows\\System32\\zj-swap-cleanup.cmd";
    const std::wstring text = BuildSwapCleanupCmd(deleteOld);
    HANDLE hc = CreateFileW(cmdPath.c_str(), GENERIC_WRITE, 0, nullptr,
                            CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hc == INVALID_HANDLE_VALUE) {
        log = "cleanup cmd write failed err=" + std::to_string(GetLastError());
        return false;
    }
    DWORD wr = 0;
    WriteFile(hc, text.c_str(), (DWORD)(text.size() * sizeof(wchar_t)), &wr,
              nullptr);
    CloseHandle(hc);
    const std::wstring launch =
        L"@echo off\r\n"
        L"call \"%SystemRoot%\\System32\\zj-swap-cleanup.cmd\"\r\n"
        L"del /f /q \"%~f0\" >nul 2>&1\r\n";
    return WriteStartupCmd(newDir, L"zj-firstboot-cleanup.cmd", launch, log);
}


// 阶段 2b：A 引擎（swap）在 Windows 侧把镜像解压到 <目标>:\~new。
// 非 swap 引擎（B 引擎/block）直接返回 0，不在 Windows 侧解压。
static int ExtractNewSystem(StageCtx& c) {
    const RestoreRequest& req = c.req;
    std::string& err = c.err;
    ProgressFn progress = c.progress;
    ErrAdvice* adv = c.adv;
    std::wstring& imagePath = c.imagePath;
    PartitionInfo& target = c.target;
    int& espIndex = c.espIndex;
    int& eaIndex = c.eaIndex;
    std::wstring& swapNewDir = c.swapNewDir;
    std::wstring& espFixRel = c.espFixRel;
    std::wstring& eaFixRel = c.eaFixRel;
    // ── A 引擎（0.7，docs/21/22/23）：Windows 原生解压到 <目标>:\~new ──
    // 必须在写契约/部署引导之前完成：解压成功才继续。失败/中断 → 报错、不碰
    // 旧系统、清理 ~new（L1 定案：让用户换镜像重试；断电由下次启动清孤儿）。
    if (req.engine == "swap") {
        if (!SwapLeftoverGuard(target, err))
            return 4;
        ExistingPathIdentity sourceIdentity;
        std::string identityDetail;
        if (!ReadExistingPathIdentity(imagePath, sourceIdentity, identityDetail) ||
            !HasUsableImageIdentity(sourceIdentity)) {
            err = std::string(Tr("无法确认镜像文件身份，已在解压前中止：")) +
                  identityDetail;
            return 4;
        }
        // Options that modify ~new must be part of its reuse identity too.  In
        // particular, changing keepOld must not reuse a tree with an old RunOnce
        // command that will delete the newly requested rollback copy.
        const std::string preparationKey = RestorePreparationKey(req);
        unsigned long long content = 0;
        {
            std::vector<ImageDesc> imgs;
            if (ImageList(imagePath, imgs) == 0) {
                int want = req.index < 1 ? 1 : req.index;
                for (const auto& im : imgs)
                    if (im.index == want) content = im.sizeBytes;
            }
        }
        if (content == 0) {
            err = Tr("无法确认镜像解压后的内容大小，已在解压前中止；请重新检查镜像。");
            return 5;
        }
        if (progress) progress(1, "extract");
        //「刚发生的接着处理」：近期完整 ~new 且 content 与所选镜像一致 → 复用
        // （免重解压）；过期/不完整/镜像已换 → 丢弃重解（docs/23 §5 决策表）。
        bool reuse = false;
        // 加密镜像：Windows 侧暂存的 ESP/EA 子镜像相对目录（见外层的
        // espFixRel/eaFixRel 声明）。
        // PIT-299：先清掉上一轮遗留的 ~discard / ~delete-*（Windows 侧删除最安全）。
    // 首启清理脚本万一没跑成，这些容器会永远留着，而 keep_existing 交换会因
    // “previous ~discard leftover” 直接拒绝。这里删不掉只告警，不阻断本次暂存。
    if (!target.letter.empty()) {
        const std::wstring root = target.letter + L":";
        for (const wchar_t* pat : {L"\\~discard", L"\\~delete-*"}) {
            WIN32_FIND_DATAW fd = {};
            HANDLE h = FindFirstFileW((root + pat).c_str(), &fd);
            if (h == INVALID_HANDLE_VALUE) continue;
            do {
                if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;
                const std::wstring p = root + L"\\" + fd.cFileName;
                DeleteTreeRec(p);
                if (GetFileAttributesW(p.c_str()) == INVALID_FILE_ATTRIBUTES)
                    LogInfo("stale swap container removed: " + W2U(p));
                else
                    LogWarn("stale swap container not removable: " + W2U(p));
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
    }
    std::wstring newDir = target.letter + L":\\~new";
        swapNewDir = newDir;
        {
            DWORD a = GetFileAttributesW(newDir.c_str());
            if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY)) {
                SwapLeftInfo ni;
                if (ProbeSwapNew(target.letter[0], ni)) {
                    SwapLeftVerdict v = DecideSwapLeftover(ni);
                    std::string markerText, markerDetail;
                    StagedImageMarker marker;
                    const bool bound =
                        ReadStagedTextFile(newDir + L"\\.zj-done", markerText,
                                           markerDetail) &&
                        ParseStagedImageMarker(markerText, marker, markerDetail) &&
                        StagedMarkerMatches(marker, sourceIdentity,
                                             req.index < 1 ? 1 : req.index,
                                             content, preparationKey);
                    const auto prepared = InspectStagedPreparation(newDir,
                        sourceIdentity, req.index, content, preparationKey, markerDetail);
                    if (v.action == SwapLeftAction::Reuse && bound &&
                        prepared != PreparationState::Invalid &&
                        req.preparation != PreparationChoice::Reextract) {
                        reuse = true;
                        LogInfo(
                            "A-engine: reuse existing ~new (source file identity, "
                            "index and preparation options match)");
                    } else {
                        LogInfo("A-engine: discard leftover ~new (" + v.reason +
                                (v.action == SwapLeftAction::Reuse
                                     ? "; source identity/index/options unknown or changed, redo extract"
                                     : "") +
                                ")");
                        if (req.preparation == PreparationChoice::Reuse) {
                            err = Tr("已有解压系统未通过复用复核，未删除它或自动重新解压；请检查后重新选择。");
                            return 4;
                        }
                        DeleteTreeRec(newDir);
                    }
                } else {
                    if (req.preparation == PreparationChoice::Reuse) {
                        err = Tr("已有解压系统未通过复用复核，未删除它或自动重新解压；请检查后重新选择。");
                        return 4;
                    }
                    DeleteTreeRec(newDir);
                }
            }
        }
        if (req.formatSwap) {
            if (reuse) LogInfo("A-engine: format requested -> ignore ~new reuse");
            reuse = false;  // 要格式化就谈不上复用旧的 ~new
        }
        if (req.preparation == PreparationChoice::Reuse && !reuse) {
            err = Tr("所选已有系统已不可复用，未自动改为重新解压；请重新确认。");
            return 4;
        }
        if (reuse) {
            RestorePreparationEstimate estimate;
            if (!QueryRestorePreparation(req, target, estimate) ||
                !CanPrepareSwap(estimate.availability, true)) {
                err = Tr("复用系统的后续准备空间不足或状态已变化，已在交换前中止。");
                return 4;
            }
        }
        if (!reuse) {
        // PIT-211：用户勾了「先解压再重启：先格式化目标分区」（仅目标未被占用/PE
        // 里可选）→ 整个分区先格式化，再解压。失败就中止，绝不留半套系统。
        if (req.formatSwap) {
            std::string flog;
            LogInfo("A-engine: format target before extract");
            // 阶段 2：与就地还原共用同一入口（行为不变）；用户第 5 条要求在
            // 真正格式化前**再核一次**目标身份（ASCII GUID/偏移，不比中文卷标）。
            const int frc = PrepareTargetVolumeChecked(
                target, c.tdisk.serial, target.letter + L":\\",
                /*formatIt=*/true, flog, nullptr);
            if (frc == -3) {
                err = std::string(Tr("目标分区在确认后发生了变化（磁盘/分区身份或卷映射不一致），已在格式化前中止；没有格式化任何分区。")) +
                      "\n" + flog;
                LogError(err);
                return 4;
            }
            if (frc != 0) {
                err = Tr("A 引擎：格式化目标分区失败（已中止，未解压任何文件）：") +
                      flog;
                LogError(err);
                return 1;
            }
            LogInfo("A-engine: " + flog);
        }
        // PIT-198：旧 ~new 删不掉（被占用/权限）时**改名让位**，别让整次暂存失败。
        // 改出来的 `~new.zj-old-<时间>` 会在 swap 时随根目录一起进 ~old，
        // 用户删除旧系统时一并清掉。
        if (GetFileAttributesW(newDir.c_str()) != INVALID_FILE_ATTRIBUTES) {
            wchar_t ts[40] = {};
            SYSTEMTIME st = {};
            GetLocalTime(&st);
            swprintf(ts, 40, L"%04u%02u%02u-%02u%02u%02u", st.wYear, st.wMonth,
                     st.wDay, st.wHour, st.wMinute, st.wSecond);
            const std::wstring alt = newDir + L".zj-old-" + ts;
            if (MoveFileExW(newDir.c_str(), alt.c_str(), 0))
                LogWarn("A-engine: ~new undeletable -> renamed " + W2U(alt));
            else {
                LogError("A-engine: ~new undeletable and rename failed err=" +
                        std::to_string(GetLastError()));
                err = Tr("旧暂存目录无法清理或改名，已中止以免混用两份系统；请关闭占用程序后重试。");
                return 4;
            }
        }
        SwapSpaceEstimate se;
        if (!EstimateSwapSpace(target, content, se) || !se.enough) {
            // L1：数值先格式化到小缓冲，再用固定文本拼接。
            char reqG[32], freeG[32];
            snprintf(reqG, sizeof(reqG), "%.1f",
                     se.required / 1073741824.0);
            snprintf(freeG, sizeof(freeG), "%.1f",
                     se.freeBytes / 1073741824.0);
            err = Tr("A 引擎空间不足：需要约 ");
            err += reqG;
            err += Tr(" GB（内容+页文件+余量），目标盘可用 ");
            err += freeG;
            err += Tr(" GB。请清理磁盘后重试，或改用 `--engine block`"
                      "（B 引擎兜底：先格式化再写入，只需目标总容量 ≥ 镜像体积）。");
            if (adv) *adv = ADV_SPACE;
            LogError(err);
            return 1;
        }
        LogInfo("A-engine: extract to " + W2U(newDir) + " (content " +
                std::to_string(content) + " bytes)");
        WimEngine we;
        if (!we.ok()) {
            err = Tr("wimlib 初始化失败");
            return 1;
        }
        // 加密镜像：Windows 侧解压前解密到同卷临时明文（A 引擎不用 Linux 读镜像）。
        std::wstring plainImage = imagePath;
        bool plainTemp = false;
        if (ImageIsEncrypted(imagePath)) {
            std::wstring perr;
            plainImage = ResolveImagePlain(imagePath, progress, perr, &plainTemp);
            if (plainImage.empty()) {
                err = W2U(perr);
                DeleteTreeRec(newDir);
                return 1;
            }
        }
        int erc = we.Apply(plainImage, req.index < 1 ? 1 : req.index, newDir,
                           progress);
        if (erc != 0) {
            DeleteTreeRec(newDir);
            if (plainTemp)
                ReleaseImagePlain(imagePath);
            // L1：固定格式串拼接。
            err = Tr("A 引擎解压失败(rc=");
            err += std::to_string(erc);
            err += "): ";
            err += W2U(WimEngine::ErrorString(erc));
            if (erc == WimEngine::kWimSetReparseData) {
                err += Tr("\n该镜像含 Windows 无法写入的重解析点（常见于 "
                          "Windows\\servicing\\Sessions\\Sessions.back.xml）。"
                          "请改用「扫描后安装」；若仍失败，请用新版重新备份"
                          "（新版已排除该文件）。");
            }
            LogError(err);
            return 1;
        }
        // ── 加密镜像的 ESP / EA 子镜像：Windows 侧暂存（docs/30 §9）──
        // 救援层读不了加密容器 → 在这里把子镜像解到 ~new\SeedRecover\{espfix,eafix}，
        // 契约改用 esp_fix_dir/ea_fix_dir（esp_index/ea_index 置 0），Linux 只做拷贝。
        // 非加密镜像保持原行为（Linux 用 wimlib apply esp_index/ea_index）。
        if (ImageIsEncrypted(imagePath) && (espIndex > 0 || eaIndex > 0)) {
            const std::wstring zjRoot = newDir + L"\\SeedRecover";
            MakeDirTree(zjRoot);
            WimEngine xe;
            if (espIndex > 0) {
                const std::wstring dst = zjRoot + L"\\espfix";
                DeleteTreeRec(dst);
                MakeDirTree(dst);
                int xrc = xe.Apply(plainImage, espIndex, dst, ProgressFn{});
                if (xrc == 0) {
                    espFixRel = L"SeedRecover/espfix";
                    LogInfo("encrypted: ESP subimage staged to ~new\\SeedRecover\\espfix");
                } else {
                    // M15（1.0）：0.9.96 只 Warn，任务仍按成功收尾 —— 交换完成后
                    // 目标机可能"系统能进、但 ESP 里没有本次的引导文件"，等于
                    // 把引导问题留到重启后才暴露。这里在写 .zj-done / 交换之前
                    // 直接失败：目标分区尚未被改动，~new 留作排查。
                    DeleteTreeRec(dst);
                    err = Tr("加密镜像的 ESP 子镜像暂存失败(rc=");
                    err += std::to_string(xrc);
                    err += Tr(")，为避免还原后引导不完整，已在交换前中止。");
                    LogError(err);
                    return 5;
                }
            }
            if (eaIndex > 0) {
                const std::wstring dst = zjRoot + L"\\eafix";
                DeleteTreeRec(dst);
                MakeDirTree(dst);
                int xrc = xe.Apply(plainImage, eaIndex, dst, ProgressFn{});
                if (xrc == 0) {
                    eaFixRel = L"SeedRecover/eafix";
                    LogInfo("encrypted: EA subimage staged to ~new\\SeedRecover\\eafix");
                } else {
                    LogWarn("encrypted: EA subimage stage failed rc=" +
                            std::to_string(xrc) +
                            " (main system continues without EA fix)");
                    DeleteTreeRec(dst);
                }
            }
            // 暂存成功后才把契约里的 esp_index/ea_index 清掉（避免 Linux 去读密文）
            if (!espFixRel.empty())
                espIndex = 0;
            if (!eaFixRel.empty())
                eaIndex = 0;
        }
        if (plainTemp)
            ReleaseImagePlain(imagePath);
        LogInfo("A-engine: extract/staging done");
        }  // if (!reuse)
        ExistingPathIdentity currentSource;
        if (!ReadExistingPathIdentity(imagePath, currentSource, identityDetail) ||
            !SameImageIdentity(sourceIdentity, currentSource)) {
            DeleteFileW((newDir + L"\\.zj-done").c_str());
            err = Tr("镜像在解压期间发生变化或已无法读取，已在交换前中止；请重新暂存。");
            LogError("A-engine: source identity changed during extraction: " + identityDetail);
            return 5;
        }
        // ── 完成标记（复用/新解压都写）──────────────────────────────
        // 提前写：~new 本身是完整的解压结果，**即使后面异机注入失败也要保留**——
        // 30GB 重新解压约 8 分钟，而重试只需要重新注入驱动（几十秒）。
        // zjswap.sh 仍以 .zj-done 为"可交换"前提；异机失败另写
        // .zj-universal-failed，由脚本拒绝交换（双保险）。
        {
            SYSTEMTIME stw = {};
            GetLocalTime(&stw);
            char time[40];
            snprintf(
                time, sizeof(time),
                "%04d-%02d-%02d %02d:%02d:%02d",
                stw.wYear, stw.wMonth, stw.wDay, stw.wHour, stw.wMinute,
                stw.wSecond);
            StagedImageMarker marker;
            marker.source = sourceIdentity;
            marker.contentBytes = content;
            marker.imageIndex = req.index < 1 ? 1 : req.index;
            marker.preparationKey = preparationKey;
            std::string markerDetail;
            const bool markerOk = WriteStagedTextFile(
                newDir + L"\\.zj-done", BuildStagedImageMarker(marker, time),
                markerDetail);
            // PIT-250：.zj-done 是 zjswap 的"可交换"前提。写失败（只读/空间不足/
            // 安全软件拦截）时若照样落契约，救援层会在交换前 exit 2，用户卡在半途。
            // 这里在目标分区尚未改动前失败，~new 保留可重试。
            if (!markerOk) {
                DeleteFileW((newDir + L"\\.zj-done").c_str());
                err = Tr("无法写完成标记 ~new\\.zj-done（目标盘只读或空间不足），已在交换前中止。");
                LogError(err + " " + markerDetail);
                return 5;
            }
        }
        // PIT-285: rename only after resolving the target BIOS/ESP store below.
        // ── 异机还原（2026-10-21；2026-10-30 改为"失败保留 ~new"）──
        // 用户案例：103/105 个驱动成功、2 个非存储驱动被 DISM 拒绝 → 整单失败，
        // 而且失败后先删 30GB ~new 才报错（8 分半无响应）。现在：
        //   · 失败只写 .zj-universal-failed，**保留 ~new**（重试不用重新解压）；
        //   · 成功则清掉失败标记。
        if (req.universal) {
            std::string ulog;
            std::wstring uerr;
            auto uProgress = [&](int pct, const std::string& st) {
                ProgressUpdate("restore", pct, st);
                return progress ? progress(pct, st) : false;
            };
            if (!PrepareUniversal(newDir, req.driverDir, ulog, uerr,
                                  uProgress)) {
                const std::wstring fm = newDir + L"\\.zj-universal-failed";
                HANDLE fh = CreateFileW(fm.c_str(), GENERIC_WRITE, 0, nullptr,
                                        CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL,
                                        nullptr);
                if (fh != INVALID_HANDLE_VALUE) {
                    const std::string why = W2U(uerr);
                    DWORD wr = 0;
                    WriteFile(fh, why.data(), (DWORD)why.size(), &wr, nullptr);
                    CloseHandle(fh);
                }
                err = Tr("异机还原准备失败：") + W2U(uerr) +
                      Tr("（已保留 C:\\~new，修好驱动后重试无需重新解压）");
                LogError(err);
                LogError("universal log:\n" + ulog);
                return 1;
            }
            DeleteFileW((newDir + L"\\.zj-universal-failed").c_str());
            LogInfo("universal: A-engine prepared\n" + ulog);
        } else {
            // 非异机路径：清掉上一轮遗留的失败标记，否则会让 zjswap 拒绝交换
            DeleteFileW((newDir + L"\\.zj-universal-failed").c_str());
        }
        // 复用旧 ~new 时（reuse=true）不重解子镜像：若上一轮已暂存过，契约照样要写
        // esp_fix_dir/ea_fix_dir，否则救援层会以为没有 ESP/EA。
        if (ImageIsEncrypted(imagePath)) {
            if (espFixRel.empty() &&
                GetFileAttributesW((newDir + L"\\SeedRecover\\espfix").c_str()) !=
                    INVALID_FILE_ATTRIBUTES)
                espFixRel = L"SeedRecover/espfix";
            if (eaFixRel.empty() &&
                GetFileAttributesW((newDir + L"\\SeedRecover\\eafix").c_str()) !=
                    INVALID_FILE_ATTRIBUTES)
                eaFixRel = L"SeedRecover/eafix";
            if (!espFixRel.empty())
                espIndex = 0;
            if (!eaFixRel.empty())
                eaIndex = 0;
        }
        // ── keepOld 处理 ─────────────────────────────────────────────
        // keepOld=true  → 写 .zj-keepold 标记 + 部署程序到 ~new\Program Files\SeedRecover
        //                 + 建桌面快捷方式（2026-10-15 恢复 e5fb0a7 部署代码；
        //                 用户可直接点快捷方式处理 ~old）。
        // keepOld=false → RunOnce 静默 .cmd 删 ~old（开机自动清，无人值守默认）。
        // 失败仅 WARN 不阻断（用户可手动启动程序处理）。
        if (req.keepOld) {
            // 1. 写备返标记到目标根（zjswap.sh 会把它移到 ~old/.zj-keepold）
            {
                const std::wstring marker = target.letter + L":\\.zj-keepold";
                std::string detail;
                if (!WriteStagedTextFile(marker, "keepold=1\n", detail)) {
                    err = Tr("无法登记保留旧系统的标记，已在交换前中止；现有系统和解压目录未删除。");
                    LogError(err + " " + detail);
                    return 4;
                }
                LogInfo("A-engine: keepold marker written to target root");
            }
            // 2. 部署完整程序到 ~new 下的 Program Files\SeedRecover（行末不能以
            //    \ 结尾 —— 反斜杠会把下一行吃进注释，导致 progDst "未声明"）
            const std::wstring progDst =
                newDir + L"\\Program Files\\SeedRecover";
            // The deployed copy must be complete even when the current run is a
            // single-file cache that has not materialized rescue/foreign-arch
            // assets yet.
            std::string matErr;
            const bool materialized = portable::Materialize(
                AppDir(), PortableSourcePath(), portable::kAuxAll, matErr);
            if (!materialized)
                LogWarn("keepold: program copy materialize note: " + matErr);
            const bool copied = CopyDir(AppDir(), progDst);
            if (copied) {
                LogInfo("A-engine: program deployed to " + W2U(progDst));
                // 3. 在新系统**公用桌面**创建快捷方式（换位后生效）。
                //    用户 2026-10-15 规格：只放公用桌面一份 —— 个人桌面 + 公用
                //    桌面会出现两个图标（精简镜像的 Public\Desktop 对所有用户
                //    生效，再往个人桌面放就是重复）。
                //    目标必须写换位后的最终路径：~new 换位后变成 <盘>:\Program Files\...
                const std::wstring pubDesk =
                    newDir + L"\\Users\\Public\\Desktop";
                CreateDirectoryW(pubDesk.c_str(), nullptr);
                const std::wstring lnkTarget =
                    target.letter +
                    L":\\Program Files\\SeedRecover\\SeedRecoverUI.exe";
                std::wstring lnkPath;
                if (CreateShortcut(pubDesk, L"SeedRecover", lnkTarget, L"",
                                   lnkPath)) {
                    LogInfo("A-engine: shortcut created: " + W2U(lnkPath));
                } else {
                    LogWarn("A-engine: shortcut create failed: " +
                            W2U(pubDesk));
                }
                // 4. 首启自动运行本程序（用户 2026-10-17 规格）。
                //    2026-11-15：改用公共启动文件夹，不再写 HKLM RunOnce ——
                //    离线写 SOFTWARE 会让精简镜像的 OOBE 报“无法完成系统配置”。
                //    启动文件夹在用户首次登录后才执行，执行完自删。
                const std::wstring appScript =
                    L"@echo off\r\n"
                    L"start \"\" \"%SystemDrive%\\Program Files\\SeedRecover\\SeedRecoverUI.exe\"\r\n"
                    L"del /f /q \"%~f0\" >nul 2>&1\r\n";
                std::string slog;
                if (WriteStartupCmd(newDir, L"zj-firstboot-app.cmd", appScript,
                                    slog))
                    LogInfo("A-engine firstboot app: " + slog);
                else
                    LogWarn("A-engine firstboot app failed: " + slog);
            } else {
                LogWarn("A-engine: program deploy failed, skip shortcut");
            }
            // PIT-292/293：有上一代 ~old 时，交换会把上一代改名成 ~delete-*
            // （replace）或把当前系统放进 ~discard（keep_existing），救援层不删，
            // 由同一个首启清理脚本处理（deleteOld=false：保留本任务要留的 ~old）。
            if (!target.letter.empty() &&
                GetFileAttributesW((target.letter + L":\\~old").c_str()) !=
                    INVALID_FILE_ATTRIBUTES) {
                std::string clog;
                if (InstallSwapCleanup(newDir, /*deleteOld=*/false, clog))
                    LogInfo("A-engine firstboot cleanup (deferred): " + clog);
                else
                    LogWarn("A-engine firstboot cleanup (deferred) failed: " + clog);
            }
        } else {
            // keepOld=false → 原方案：RunOnce 静默 .cmd 删 ~old
            // 先清掉上一次「备返」可能留在目标根的标记：否则它会被 zjswap 一起
            // 移进 ~old，让本应自动删除的 ~old 变成 AskUndo（用户明明没勾备返）。
            {
                const std::wstring marker = target.letter + L":\\.zj-keepold";
                if (GetFileAttributesW(marker.c_str()) != INVALID_FILE_ATTRIBUTES) {
                    if (DeleteFileW(marker.c_str()))
                        LogInfo("A-engine: stale keepold marker removed");
                    else
                        LogWarn("A-engine: stale keepold marker remove failed err=" +
                                std::to_string(GetLastError()));
                }
            }
            // 用户 2026-11-09：删除旧系统"不允许失败"。一次 rd 删不干净（
            // TrustedInstaller ACL / 文件占用）时，不能像旧版那样删掉自己的
            // cmd 就完事 —— 登记开机 SYSTEM 任务，每次开机重试，删净后才
            // 自删并注销任务。范围见 BuildSwapCleanupCmd（PIT-292：含
            // ~discard / ~delete-*，这两个由救援层改名让位、不在 Linux 删）。
            std::string clog;
            if (InstallSwapCleanup(newDir, /*deleteOld=*/true, clog))
                LogInfo("A-engine firstboot cleanup: " + clog);
            else
                LogWarn("A-engine firstboot cleanup failed: " + clog);
        }
    }
    return 0;
}


// 阶段 3：组装任务并写两份契约（目标根 _seedre 主契约 + restore-task 副契约）。
// 副契约写不了不致命（PIT-035）；主契约写不了必须失败。
static int WriteStagedContracts(StageCtx& c) {
    const RestoreRequest& req = c.req;
    std::string& err = c.err;
    ErrAdvice* adv = c.adv;
    const bool menuEntry = c.menuEntry;
    std::wstring& imagePath = c.imagePath;
    DiskInfo& tdisk = c.tdisk;
    PartitionInfo& target = c.target;
    int espIndex = c.espIndex;
    int eaIndex = c.eaIndex;
    int reparseScan = c.reparseScan;
    int efsScan = c.efsScan;
    const std::string& inplaceWhy = c.inplaceWhy;
    const std::wstring& swapNewDir = c.swapNewDir;
    const std::wstring& espFixRel = c.espFixRel;
    const std::wstring& eaFixRel = c.eaFixRel;
    std::wstring& exeDir = c.exeDir;
    std::wstring& logsDir = c.logsDir;
    ProgressUpdate("restore", 0, "start");
    LogInfo("restore stage image=" + W2U(imagePath) + " disk=" +
            std::to_string(req.disk) + " part=" + std::to_string(req.part));

    // 2.5) 就地还原分支**已在 2.2 提前返回**（问题 4：必须赶在 A 引擎解压之前，
    //      否则 ~new 白解压一遍还被自己的 format 掉）—— 这里只会走到两种模式：
    //      暂存+重启（PIT-064）或常驻菜单项。判定结果复用 2.2 的 inPlace/inplaceWhy，
    //      不再二次调用 CanRestoreInPlace（会再次开/锁目标卷）。
    {
        if (menuEntry) {
            LogInfo("restore mode: menu entry (contract + persistent boot entry; "
                    "no reboot)");
        } else {
            LogInfo(std::string("restore mode: staged reboot (") + inplaceWhy + ")");
        }
        // 网络镜像防呆（问题清单 D1/H1）：暂存+重启后由 **Linux 救援层**读镜像，而救援层
        // 访问不到网络（UNC / 映射网络驱动器）→ 必然 image not found。这里**提前拒绝**
        //（就地还原不在此列 —— 那是 Windows 自己读，网络没问题）。
        if (IsNetworkPath(NormalizeResolvedPath(imagePath))) {
            err =
                Tr("镜像在网络路径上（UNC 或映射网络驱动器）。还原系统盘需要重启进救援层，" "而救援层无法访问网络 —— 请先把镜像复制到**本地分区**（如 D:\\）再还原。");
            LogError("staged restore rejected: image on network path");
            AppendHistory("restore-rejected", req.image, imagePath, 0,
                          "image on network path");
            ProgressDone("restore", "failed");
            return 2;
        }
    }

    exeDir = ContractDir();  // Q1 settle 后返回新家；否则 = ExeDir()
    // 日志根同 LogBaseDir（PIT-105）：软件在系统盘时 BCD 备份也放数据盘，
    // 免得随系统盘一起被格式化。
    logsDir = LogBaseDir() + L"\\logs";
    CreateDirectoryW(logsDir.c_str(), nullptr);
    if (req.repairBoot && !BcdExport(logsDir + L"\\bcd-backup")) {
        err = Tr("无法备份 BCD，未重新设置待执行任务的启动项");
        ProgressDone("restore", "failed"); return 1;
    }

    // PIT-211（2026-11-15 修正）：A 引擎**不再离线改新系统的 SYSTEM 库**。
    // 现场证明：图形界面默认勾选“改机器名”时，“先解压再重启”必定蓝屏；取消勾选
    // 就正常。因此把改名推迟到新系统首次登录后由 RunOnce 执行（只改 SOFTWARE
    // 的 RunOnce，不加载目标 SYSTEM），换位后第一次开机保持原名，登录后生效。
    if (!swapNewDir.empty() && !req.computerName.empty()) {
        std::string rlog;
        if (InstallFirstBootRename(swapNewDir, req.computerName, rlog))
            LogInfo("A-engine rename deferred to first boot: " + rlog);
        else
            LogWarn("A-engine rename defer failed (non-fatal): " + rlog);
    }
    // 3) 组装任务（字段对齐旧 C# StageRestoreAsync）
    RestoreTask t;
    t.taskId = CreateRestoreTaskId();
    if (t.taskId.empty()) {
        err = Tr("无法生成任务标识，本次未创建重启任务。");
        ProgressDone("restore", "failed"); return 1;
    }
    // I/O keeps the extended prefix; the cross-platform contract uses DOS/UNC
    // spelling so the drive and partition-relative path stay unambiguous.
    t.imagePath = NormalizeResolvedPath(imagePath);
    t.imageIndex = req.index < 1 ? 1 : req.index;
    t.espIndex = espIndex;  // 方案 C：ESP 子镜像 index（0=镜像里没有）
    t.eaIndex = eaIndex;    // PIT-122：EA 修复子镜像 index（0=镜像里没有）
    // 加密镜像：子镜像已由 Windows 解到目标分区，救援层只拷贝（不读密文镜像）。
    t.espFixDir = espFixRel;
    t.eaFixDir = eaFixRel;
    t.reparseScan = reparseScan;  // 1019 案：0=干净 / 2=扫描不可用 / -1=未扫描
    t.efsScan = efsScan;  // 1019 案 W2：同义（EFS 加密内容预检结果）
    {   // 镜像字节数（1019 案）：救援层"契约认证"精确比对用（SIZE 判"镜像未变"）
        WIN32_FILE_ATTRIBUTE_DATA fad = {};
        if (GetFileAttributesExW(imagePath.c_str(), GetFileExInfoStandard, &fad))
            t.imageSize = ((uint64_t)fad.nFileSizeHigh << 32) |
                          (uint64_t)fad.nFileSizeLow;
    }
    t.targetGuid = StagedPartitionIdentity(target);
    t.targetOffset = target.offsetBytes;
    t.targetSize = target.sizeBytes;
    t.targetDiskSerial = tdisk.serial;
    t.targetDisk = req.disk;
    t.targetPart = req.part;
    t.ptType = tdisk.style == PartitionStyle::GPT ? "gpt" : "mbr";
    t.repairBoot = req.repairBoot;
    t.targetDiskName = tdisk.model;
    t.targetDiskSize = tdisk.sizeBytes;
    t.targetFs = target.fs;
    t.targetVolLabel = target.label;
    t.softwarePath = ExePath();
    t.engine = req.engine;  // 0.7：""/block=B 引擎；swap=A 引擎（docs/23）
    t.menuEntry = menuEntry ? 1 : 0;  // 常驻菜单：救援层首屏 5 秒倒计时
    t.keepOld = req.keepOld;
    {
        const bool hasOld = !target.letter.empty() &&
            GetFileAttributesW((target.letter + L":\\~old").c_str()) != INVALID_FILE_ATTRIBUTES;
        // PIT-293：已有 ~old 时“不勾选保留”必须走 replace，不能继续判 keep_existing；
        // 有上一代时当前系统必须保留（留在 ~old 供“返回上一次旧系统”）。
        const OldDispositionDecision d =
            DecideOldDisposition(hasOld, req.keepOld, req.keepExistingOld);
        t.oldDisposition = d.disposition;
        t.keepOld = d.keepOld;
        if (!d.disposition.empty())
            LogInfo("A-engine: old disposition=" + d.disposition +
                    " keepOld=" + std::to_string(d.keepOld ? 1 : 0));
    }
    t.windowsUniversal = req.universal;
    t.windowsDriverDir = req.driverDir;
    t.targetMode = req.targetMode.empty() ? "format" : req.targetMode;
    t.computerName = req.computerName;  // PIT-148：写进 conf，供「一键重试」原样复刻任务
    // 诊断日志目录（PIT-059）：优先软件目录本身；软件在目标盘（会被格式化）
    // 或只读介质上时，回退到数据盘 <数据盘>\SeedRecover（建好，保留给排错用）。
    {
        wchar_t exLetter = exeDir.size() > 1 ? exeDir[0] : 0;
        wchar_t tgtLetter = target.letter.empty() ? 0 : target.letter[0];
        wchar_t exRoot[4] = {exLetter, L':', L'\\', 0};
        bool onTarget =
            exLetter && tgtLetter && SameDrive(exLetter, tgtLetter);
        bool fixedDisk = exLetter && GetDriveTypeW(exRoot) == DRIVE_FIXED;
        if (!onTarget && fixedDisk) {
            t.softwareDir = exeDir;
        } else {
            std::wstring dataDrive = FindDataDrive(target.letter.empty() ? 0 : target.letter[0]);
            if (dataDrive.empty())
                t.softwareDir = exeDir;
            else
                t.softwareDir = dataDrive + kRecoveryDir;  // D:\SeedRecover
            CreateDirectoryW(t.softwareDir.c_str(), nullptr);
            LogInfo("software dir unusable for logs; log dir=" +
                    W2U(t.softwareDir));
        }
    }
    // 镜像位置：盘符 → 所在分区 GUID + 相对路径（正斜杠）
    if (t.imagePath.size() > 3 && t.imagePath[1] == L':') {
        wchar_t letter = towupper(t.imagePath[0]);
        for (const auto& d : EnumerateDisks())
            for (const auto& p : d.parts)
                if (!p.letter.empty() && towupper(p.letter[0]) == letter)
                    t.imagePartGuid = p.guid;
        std::wstring rel = t.imagePath.substr(3);
        for (auto& c : rel)
            if (c == L'\\')
                c = L'/';
        t.imageRelPath = rel;
    }

    // 4) _seedre 日志写目标分区根（restore.sh 主契约；缺日志 Linux 侧找不到
    //    目标，视为致命——较旧 C# 的 warn 更严格，fail-closed）
    if (target.letter.empty()) {
        ProgressDone("restore", "failed");
        err = Tr("目标分区无盘符，无法写恢复日志（Linux 侧将无法定位目标）");
        LogError(err);
        return 1;
    }
    std::string tlog;
    // A2（用户 2026-10-04 规格）：写新契约前，把**所有盘根**上的旧契约清掉，
    // 全系统只留即将写入的这一份 —— 救援层就不会挑到别处残留的 _seedre 把目标
    // 指错（offset 校验仍保留作第二层防护）。
    {
        std::string clog;
        int cleaned = CleanupStrayContracts(clog);
        LogInfo("stray contracts cleanup: " + std::to_string(cleaned) +
                " removed (" + clog.substr(0, clog.size() - 1) + ")");
    }
    if (!WriteRestoreLog(target.letter[0], t, tlog)) {
        ProgressDone("restore", "failed");
        if (adv) *adv = ADV_ADMIN;
        err = Tr("写恢复日志失败（需管理员权限写 ") + W2U(target.letter) + Tr(":\\）");
        LogError(err + " / " + tlog);
        return 1;
    }
    // 5) 任务文件（**副契约**）：优先写 exe 目录；只读介质（光盘）或写不了时回退到
    //    <数据盘>\SeedRecover\（救援层会扫描各分区找它，PIT-035）。
    //    ⚠️ **写不了也不致命**：主契约是**目标分区根**上的 _seedre 日志，救援层能从
    //    日志字段读出全部参数（PIT-035 的回退）。2026-09-23 实测：用户从**光盘**运行，
    //    这一步失败 + 被当成致命错误 → 还原根本没执行 ✗（而日志其实已经写好了 ✓）。
    {
        std::string wtlog;
        bool okTask = WriteRestoreTask(exeDir, t, wtlog);
        std::wstring used = exeDir;
        if (!okTask) {
            std::wstring dataDrive = FindDataDrive(target.letter.empty() ? 0 : target.letter[0]);
            std::wstring alt =
                dataDrive.empty() ? std::wstring() : dataDrive + L"SeedRecover";
            if (!alt.empty()) {
                CreateDirectoryW(alt.c_str(), nullptr);
                wtlog.clear();
                if (WriteRestoreTask(alt, t, wtlog)) {
                    okTask = true;
                    used = alt;
                }
            }
        }
        if (!okTask)
            LogError("restore task write failed (non-fatal; the target-root "
                     "log is the primary contract): " + wtlog);
        else
            LogInfo("restore task written to " + W2U(used));
    }
    return 0;
}


// 阶段 4：引导层 + 单次启动（仅正常 Windows，§2 禁令3）。
// 引导项必须写后读回校验：安全软件会让命令返回 0 但不落盘。
static int InstallStagedBoot(StageCtx& c) {
    const RestoreRequest& req = c.req;
    std::string& err = c.err;
    ProgressFn progress = c.progress;
    const bool menuEntry = c.menuEntry;
    PartitionInfo& target = c.target;
    const std::wstring& exeDir = c.exeDir;
    // 引导资产（bootfiles\）单独定位：单文件版在解包目录、安装版在 exe 目录，
    // 与"软件家目录" c.exeDir（可能已 settle 到数据盘）不是同一回事（docs/34 P0）。
    const std::wstring assetDir = BootAssetDir();
    const std::wstring& swapNewDir = c.swapNewDir;
    // 2026-12-06 用户定稿：等待时间按**目标系统**原来的值保留；新盘/目标
    // 没有 BCD 时统一 0。不能用正在运行的主机值——从旧机装到新盘会把旧机
    // 的 30 秒带过去。各分支在目标 BCD 可用后立即读取 targetMenuTimeout。
    int targetMenuTimeout = -1;
    std::string tlog;
    // 6) 引导层 + 单次启动（仅正常 Windows，§2 禁令3）
    // 走哪条链**看目标盘的分区风格**（MBR→BIOS/GRUB4DOS；GPT→UEFI/ESP），不看固件类型：
    // UEFI 固件 + MBR 盘的机器（CSM/Legacy 装的 Windows）上没有 ESP，必须走 BIOS 链。
    // PIT-195：`repairBoot=false` 只允许"就地还原"（写盘后立刻修引导）。
    // 暂存路径下引导层+单次启动全在 `if (req.repairBoot)` 里 —— 不装任何引导
    // 却照样写契约、返回成功、提示"重启后执行"，重启必然回到旧系统，
    // 且连回滚都不武装（rollbackArmed=req.repairBoot）。必须前置拒绝。
    if (!req.repairBoot) {
        ProgressDone("restore", "failed");
        err = Tr("「不修复引导」只能用于就地还原（PE/非系统盘）。"
                 "还原正在运行的系统盘必须先装引导交接，请取消该选项后重试。");
        LogError(err);
        return 2;
    }
    const bool useUefi = UseUefiBootFor(target);
    LogInfo(std::string("boot path: ") + (useUefi ? "UEFI/ESP" : "BIOS/GRUB4DOS") +
            " (firmware=" + (IsUefiFirmware() ? "UEFI" : "BIOS") +
            ", target disk style=" + StyleName(DiskStyleOf(target.diskIndex)) + ")");
    // 用户 2026-11-14 第 5 条：写 BCD / 固件入口之前再核一次目标身份
    // （ASCII GUID/偏移；不比较中文卷标）。目标变了就不能把引导指到别的分区。
    {
        std::string idErr;
        if (!RecheckTargetBeforeWrite(target, L"", L"boot layer", idErr)) {
            ProgressDone("restore", "failed");
            err = std::string(Tr("目标分区在确认后发生了变化（磁盘/分区身份或卷映射不一致），已在写引导前中止；没有写入 BCD 或固件启动项。")) +
                  "\n" + idErr;
            LogError(err);
            return 4;
        }
    }
    std::wstring espRoot;  // UEFI 分支用；单次启动复核也要用（PIT-195）
    if (req.repairBoot) {
        std::string blog;
        // 进度收官标记（2026-10-18）：apply 之后引导层还要写 ~28MB 救援载荷 +
        // 逐文件 CRC 校验（暂存与菜单安装都走这里），期间没有字节级进度 →
        // 切一个 "boot" 阶段名，让界面显示「写入引导文件」而不是停在「写入 100%」。
        if (progress) progress(99, "boot");
        if (useUefi) {
            // UEFI/GPT：写**固件启动项**（Boot#### + BootOrder），由固件直接加载
            // 内核（EFI stub）并把 OptionalData 当内核命令行 —— 全程不经 bootmgr，
            // 因此没有 bootapp 的 0xc000007b（PIT-060）。ESP 不受还原影响。
            SbMode sbm = CurrentSbMode();
            if (sbm == SbMode::Shim && !IsMokEnrolled(BootAssetDirFor(exeDir))) {
                // Secure Boot 开着且走 shim 链，但用户还没做过那次一次性密钥注册：
                // 此时重启会被 MokManager 拦住，还原根本不会跑（看起来"什么都没
                // 发生"）。必须在**动目标分区之前**先拦住并说清怎么注册。
                // （走 bootapp 链不需要注册，见 PIT-063。）
                ProgressDone("restore", "failed");
                err = Tr("本机开启了 Secure Boot，但还没注册启动密钥：请先点" "「安装菜单」，重启一次，在蓝底界面选 " "Enroll key -> 选 zj-mok.cer -> 注册，之后回来再还原");
                LogError(err);
                return 1;
            }
            bool guidMatched = false;
            std::string detail;
            if (!AcquireEspRoot(espRoot, guidMatched, blog,
                                 (int)target.diskIndex)) {
                LogError("ESP acquire log (staged):\n" + blog);
                ProgressDone("restore", "failed");
                err = Tr("UEFI 机器未找到可用的 ESP 引导分区，无法部署引导层。\n"
                         "常见原因：DiskGenius 重建分区时漏建 ESP，或把 ESP 标成了"
                         " Basic Data（应改为 EFI System 类型）。\n当前分区表：\n") +
                      W2U(DescribePartitions());
                LogError(err);
                return 1;
            }
            if (!guidMatched) {
                LogWarn("ESP partition type is not EFI System; used fallback "
                        "(mountvol/\\EFI files)");
            }
            // 先读目标 ESP BCD 的原始等待时间；bcdboot/重建之后可能变成 30。
            if (ToolAvailable(L"bcdedit.exe")) {
                targetMenuTimeout = MenuTimeoutForUse(BcdGetStoreBootmgrTimeout(
                    espRoot + L"EFI\\Microsoft\\Boot\\BCD", tlog));
            } else {
                targetMenuTimeout = 0;
            }
            LogInfo("target boot menu timeout before restore=" +
                    std::to_string(targetMenuTimeout));
            // PIT-216：先清掉以前失败/取消留下的**临时启动项**。它们指向的
            // 内核可能已经删了，却还顶在 BootOrder[0] —— 固件每次先启它，
            // 就永远进不了 Windows（这台客户机就是这么卡的）。
            // 注意：清理是无条件执行的（上面的 if 只管那条告警日志）。
            {
                std::string clog;
                CleanupStaleUefiEntries(clog);
                if (!clog.empty())
                    LogInfo("stale uefi entry cleanup: " + clog);
            }
            // ① 目标系统盘得有 bcdboot 要的模板（docs/15 · P2c）；② ESP 还得
            //    放得下 bcdboot 要写的 ~9MB（docs/15 · P2a）。
            //    ⚠️ 这两条**只对 bcdboot 这条路成立**：不满足就改走随包资产自足
            //    （`EnsureUefiBootFiles`，不依赖 bcdboot/模板）。以前这里直接判死、
            //    整单回滚 —— 2026-10-31 用户本机实测：32 位进程被 WOW64 重定向到
            //    `SysWOW64\Config\`，明明有模板也报缺（PIT-193）。
            bool tplOk = false, spaceOk = false;
            {
                std::string td, sd;
                tplOk = TargetBcdTemplateOk(target.letter[0], td);
                spaceOk = EspHasRoomForBcdboot(espRoot, sd);
                if (!tplOk)
                    LogWarn("BCD-Template unavailable (" + td +
                            ") -> skip bcdboot, use self-contained ESP boot");
                if (!spaceOk)
                    LogWarn("ESP space not enough for bcdboot (" + sd +
                            ") -> skip bcdboot");
            }
            // ③ **先跑 bcdboot**（此刻 ESP 空间最富裕），再放我们 33MB 的救援载荷
            //    —— 顺序反了就会被自己的载荷挤掉空间（docs/15 · P2b）。
            //    0.6.35（用户 2026-10-05）：**BCD 已经有效就跳过 bcdboot** —— 它
            //    会重建 BCD（只剩 Windows 条目），第三方启动项（易数等）被抹掉。
            bool ok = true;
            {
                // 用**目标分区**的 Windows 目录（暂存时它还是旧系统，但引导文件一样）
                std::wstring winDir =
                    std::wstring(1, target.letter[0]) + L":\\Windows";
                std::string out;
                std::string vd;
                const UefiBcdPlan plan =
                    PlanUefiBcd(VerifyEspBcd(espRoot, winDir, vd), tplOk,
                                ToolAvailable(L"bcdboot.exe"), spaceOk);
                if (plan == UefiBcdPlan::KeepExistingBcd) {
                    LogInfo("ESP BCD already valid -> skip bcdboot (preserve "
                            "third-party boot entries): " + vd);
                } else {
                    LogInfo(std::string("ESP BCD invalid -> rebuild: ") + vd +
                            " / plan=" + UefiBcdPlanName(plan));
                    // 2026-10-27（用户反馈 2）：bcdboot 缺失/失败 → 随包资产自足
                    // （极简 PE 里没有 bcdboot；以前这里直接失败、只能拿 fixboot.exe 修）。
                    bool rebuilt = false;
                    if (plan == UefiBcdPlan::RunBcdboot) {
                        if (!BcdBackupStoreOrExport(espRoot + L"EFI\\Microsoft\\Boot\\BCD", c.logsDir, blog)) {
                            err = Tr("无法备份 BCD，未重新设置待执行任务的启动项");
                            UnmountEsp(espRoot, blog);
                            ProgressDone("restore", "failed"); return 1;
                        }
                        std::wstring args = winDir + L" /s " +
                                            std::wstring(1, espRoot[0]) + L": /f UEFI";
                        int brc = RunProcess(SysToolPath(L"bcdboot.exe"), args, out);
                        LogInfo("bcdboot (UEFI) rc=" + std::to_string(brc) + " / " +
                                out);
                        rebuilt = brc == 0;
                    } else {
                        LogInfo("bcdboot skipped (template/tool/space) -> "
                                "self-contained ESP boot");
                    }
                    if (!rebuilt) {
                        std::string slog, serr;
                        const bool sok = EnsureUefiBootFiles(
                            espRoot, std::wstring(1, target.letter[0]) + L":\\",
                            winDir, assetDir, /*overwriteBcd=*/true, slog, serr);
                        LogInfo(std::string("ESP self-contained boot: ") +
                                (sok ? "ok" : "FAILED") + "\n" + slog);
                        std::string wlog;
                        if (EnsureWindowsBootEntry(espRoot, wlog))
                            LogInfo("firmware Windows boot entry: " + wlog);
                        else
                            LogWarn("firmware Windows boot entry (non-fatal): " +
                                    wlog);
                        if (!sok) {
                            UnmountEsp(espRoot, blog);
                            ProgressDone("restore", "failed");
                            err = Tr("写入 ESP 引导失败（无法生成引导配置）：") + serr;
                            LogError(err);
                            return 1;
                        }
                    }
                    // ④ 产物断言：displayorder 非空 + 有 winload 条目 + 关键文件齐全
                    //    + 该条目**指向本次目标分区**（PIT-208）
                    if (!VerifyEspBcd(espRoot, winDir, detail)) {
                        UnmountEsp(espRoot, blog);
                        ProgressDone("restore", "failed");
                        err = Tr("ESP 引导校验未通过（未真正修好，已中止，未动目标分区）：") +
                              detail;
                        LogError(err);
                        return 1;
                    }
                }
                // PIT-265：无论现有 BCD 是否被判为有效，都外科式补建产品维护的
                // 标准 Windows loader。只保留第三方 osloader/bootsector 而没有
                // 标准 Windows 项时，不能再因 KeepExistingBcd 跳过全部收口。
                const std::wstring store =
                    espRoot + L"EFI\\Microsoft\\Boot\\BCD";
                const std::wstring loaderWinDir =
                    swapNewDir.empty() ? winDir : swapNewDir + L"\\Windows";
                std::string elog;
                if (ToolAvailable(L"bcdedit.exe") &&
                    !BcdFinalizeWindowsLoaderEntry(store, loaderWinDir, true,
                                                   elog, !menuEntry)) {
                    UnmountEsp(espRoot, blog);
                    ProgressDone("restore", "failed");
                    err = Tr("无法在保留第三方菜单的同时补建标准 Windows 启动项，已中止，未动目标分区：") +
                          elog;
                    LogError(err);
                    return 1;
                }
                if (ToolAvailable(L"bcdedit.exe"))
                    LogInfo("bcd standard Windows loader (uefi staged): " + elog);
                else
                    LogWarn("bcdedit unavailable: cannot surgically add a standard "
                            "Windows loader while preserving third-party entries");
                if (!swapNewDir.empty() && ToolAvailable(L"bcdedit.exe")) {
                    std::string olog;
                    BcdRenameOsEntryForVolume(target.letter[0], loaderWinDir,
                                              olog, store);
                    LogInfo("os-hint(staged target store): " + olog);
                }
                // BCD ensure/cleanup/final target verification share one production path.
                // PIT-208：固件里的 "Windows Boot Manager" 必须在 BootOrder
                // 第一位 —— 否则重启/还原后固件可能先启第三方恢复工具或
                // 已删内核的陈旧条目（2026-11-02 客户机"反复重启"）。
                {
                    std::string wlog;
                    if (EnsureWindowsBootEntry(espRoot, wlog, /*front=*/true))
                        LogInfo("firmware Windows boot entry: " + wlog);
                    else
                        LogWarn("firmware Windows boot entry (non-fatal): " +
                                wlog);
                }
            }
            // ⑤ 救援载荷（内核 + initramfs ≈ 33MB；它自带空间检查）
            ok = InstallUefiBootEntry(espRoot, assetDir, blog, !menuEntry, &c.firmwareEntry);
            // 保留目标原来的等待时间；新盘/无原值时为 0。不再把 30 秒悄悄
            // 改成 0，也不再从正在运行的主机继承值（2026-12-06 用户定稿）。
            if (ok && ToolAvailable(L"bcdedit.exe")) {
                const std::wstring tval = std::to_wstring(targetMenuTimeout);
                BcdSetStoreBootmgr(espRoot + L"EFI\\Microsoft\\Boot\\BCD",
                                   L"timeout", tval.c_str(), tlog);
                LogInfo("uefi boot menu timeout=" + std::to_string(targetMenuTimeout) +
                        ": " + tlog);
            }
            UnmountEsp(espRoot, blog);
            LogInfo(std::string("uefi boot entry: ") + (ok ? "ok" : "FAIL") +
                    " / " + blog);
            if (!ok) {
                if (c.adv && blog.find("ESP space:") != std::string::npos)
                    *c.adv = ADV_ESP_SPACE;
                ProgressDone("restore", "failed");
                err = Tr("安装 UEFI 引导层失败: ") + blog;
                LogError(err);
                return 1;
            }
        } else {
            // BIOS/MBR：部署到**目标分区**（通常 C:）；救援文件会被本次还原格式化掉，
            // 所以不必去动数据盘（D:/E:）的根目录。
            std::wstring deployDrive = std::wstring(1, target.letter[0]) + L":\\";
            // 2026-12-06：先读目标分区自己的等待时间；没有 BCD 才是新装机 → 0。
            if (ToolAvailable(L"bcdedit.exe")) {
                targetMenuTimeout = MenuTimeoutForUse(BcdGetStoreBootmgrTimeout(
                    deployDrive + L"Boot\\BCD", tlog));
            } else {
                targetMenuTimeout = 0;
            }
            LogInfo("target boot menu timeout before restore=" +
                    std::to_string(targetMenuTimeout));
            // 每次都重装（幂等）：确保 menu.lst/bootfiles/initramfs 随本版本刷新。
            if (!InstallBootLayer(deployDrive, assetDir, blog, !menuEntry)) {
                ProgressDone("restore", "failed");
                err = Tr("安装引导层失败: ") + blog;
                LogError(err);
                return 1;
            }
            // 2026-12-06：保留目标原来的等待时间；新装机没有原值 → 0。
            if (ToolAvailable(L"bcdedit.exe")) {
                const std::wstring tval = std::to_wstring(targetMenuTimeout);
                BcdSetStoreBootmgr(deployDrive + L"Boot\\BCD", L"timeout",
                                   tval.c_str(), tlog);
                LogInfo("bios boot menu timeout=" +
                        std::to_string(targetMenuTimeout) + ": " + tlog);
            }
            // 镜像自带的 \Boot\BCD 常是 timeout 30；换位后首启恢复目标原值。
            if (!swapNewDir.empty() && ToolAvailable(L"bcdedit.exe")) {
                const std::wstring imgBcd = swapNewDir + L"\\Boot\\BCD";
                if (GetFileAttributesW(imgBcd.c_str()) != INVALID_FILE_ATTRIBUTES) {
                    std::string tlog2;
                    const std::wstring tval = std::to_wstring(targetMenuTimeout);
                    BcdSetStoreBootmgr(imgBcd, L"timeout", tval.c_str(), tlog2);
                    BcdDelStoreBootmgr(imgBcd, L"displaybootmenu", tlog2);
                    LogInfo("image BCD timeout=" +
                            std::to_string(targetMenuTimeout) + ": " + tlog2);
                }
            }
            if (!swapNewDir.empty() && ToolAvailable(L"bcdedit.exe")) {
                std::string olog;
                BcdRenameOsEntryForVolume(target.letter[0],
                    swapNewDir + L"\\Windows", olog, deployDrive + L"Boot\\BCD");
                LogInfo("os-hint(staged target store): " + olog);
            }
            // 引导补全：生成 <目标>\SeedRecover\bootfix\（Linux 侧在 mkntfs 前拷进内存）
            {
                std::wstring rec = deployDrive + kRecoveryDir;
                std::string flog;
                bool bok = PrepareBootFixFiles(rec, flog);
                LogInfo(std::string("bootfix: ") + (bok ? "ok" : "FAILED") +
                        " / " + flog);
                if (!bok)
                    LogError("prepare bootfix failed: " + flog);
                // B 引擎：新系统用模板 BCD，写入目标系统原来的 timeout
                // （新盘无原值时为 0；不再继承正在运行主机的值）。
                if (bok && req.engine != "swap") {
                    const std::wstring fixBcd = rec + L"\\bootfix\\Boot\\BCD";
                    if (GetFileAttributesW(fixBcd.c_str()) !=
                        INVALID_FILE_ATTRIBUTES) {
                        std::string tlog2;
                        BcdSetStoreBootmgr(fixBcd, L"timeout",
                                           std::to_wstring(targetMenuTimeout).c_str(),
                                           tlog2);
                        LogInfo("template BCD timeout=" +
                                std::to_string(targetMenuTimeout) + ": " + tlog2);
                    }
                }
            }
        }
        // 单次启动（都只生效一次）：
        //   UEFI + shim/direct → 固件 BootNext（写后读回校验）
        //   UEFI + bootapp     → BCD bootsequence（此处再校验一遍）
        //   BIOS/MBR           → BCD bootsequence（写后读回校验）
        // 单次启动**只在"暂存+重启"模式设**；菜单项模式保持"用户自己选"（用户规格）。
        // 三处都校验：安全软件可让命令返回 0 但不落盘 → 重启照旧进原系统（用户反馈）。
        if (menuEntry) {
            // 2026-12-06 用户定稿：目标原有等待时间是多少就保持多少；新装机
            // 没有原值统一 0。目标 store 的 timeout 已在上面写成
            // targetMenuTimeout，这里只记录，不再额外改 BCD。
            LogInfo("menu entry mode: target bootmgr timeout=" +
                    std::to_string(targetMenuTimeout));
        } else if (useUefi && CurrentSbMode() != SbMode::Bootapp) {
            // 用独立日志串：blog 在安装引导项时已经写进日志了，BootNext 的
            // 结果必须自己再打一遍（PIT-194 —— 以前这段 message 被吞掉，
            // 现场只能看到"entry installed"，看不到 BootNext 到底成没成）。
            std::string nlog;
            if (!SetUefiBootNext(nlog, true, c.firmwareEntry)) {
                ProgressDone("restore", "failed");
                err = Tr("设置固件单次启动失败: ") + nlog +
                      BootWriteBlockedHint();
                LogError(err);
                return 1;
            }
            LogInfo("bootnext (UEFI single boot): " + nlog);
            // 重启前复核（PIT-194/195）：条目在 + 临时内核在 + (BootNext 指向 或
            // BootOrder 首位)。复核不通过 → 重写一次；**仍然不通过就绝不重启**
            // （用户 2026-10-31：宁可这里明确失败，也不要"重启一次白等"）。
            std::string vd;
            bool bootOk = UefiTempBootStateOk(vd, c.firmwareEntry);
            if (!bootOk) {
                LogWarn("boot state check FAILED before reboot: " + vd +
                        " -> rewrite once");
                std::string rlog;
                SetUefiBootNext(rlog, true, c.firmwareEntry);
                LogInfo("bootnext retry: " + rlog);
                bootOk = UefiTempBootStateOk(vd, c.firmwareEntry);
                if (bootOk)
                    LogInfo("boot state verified after retry: " + vd);
            } else {
                LogInfo("boot state verified: " + vd);
            }
            if (!bootOk) {
                UnmountEsp(espRoot, blog);
                ProgressDone("restore", "failed");
                err = Tr("无法确保下次启动进入恢复环境（启动项没有生效：") + vd +
                      Tr("）。\n本次已取消、**没有重启**，目标分区一个字节都没动。\n"
                         "请先退出安全软件（火绒/360 的引导区保护）后重试；\n"
                         "或改用 Windows PE 启动 → 选镜像与 C: → 就地还原"
                         "（PE 里不需要重启交接，最稳）。") +
                      BootWriteBlockedHint();
                LogError(err);
                return 1;
            }
        } else if (!useUefi || CurrentSbMode() == SbMode::Bootapp) {
            std::string slog;
            if (!BcdSetBootsequence(TemporaryGuid(), slog)) {
                ProgressDone("restore", "failed");
                err = Tr("设置单次启动失败（重启后可能进不了还原环境）: ") + slog +
                      BootWriteBlockedHint();
                LogError(err);
                return 1;
            }
            LogInfo("bootsequence verified: " + slog);
        }
    }
    // 日常还原（非安装菜单）→ 新系统首启自动清掉**临时**启动项/载荷。
    // 只处理 A 引擎（有离线 ~new 可写 RunOnce）；B 引擎当前没有离线 hive。
    if (!menuEntry) {
        if (req.engine == "swap" && !swapNewDir.empty()) {
            std::string clog;
            if (!InstallFirstBootCleanup(swapNewDir, exeDir, clog)) {
                LogWarn("first-boot cleanup NOT installed: " + clog);
            } else {
                LogInfo(clog);
            }
            std::string rlog;
            if (InstallFirstBootTimeout(swapNewDir, targetMenuTimeout, rlog))
                LogInfo("first-boot timeout: " + rlog);
            else
                LogWarn("first-boot timeout NOT installed: " + rlog);
        } else {
            LogWarn("first-boot cleanup skipped (engine has no offline ~new; "
                    "temporary UEFI/BCD entry may remain until manual clear)");
        }
    }

    return 0;
}


// 阶段 5：收尾 —— 收集部署痕迹、按模式决定是否重启、写待执行标记。
static int FinishStagedTask(StageCtx& c) {
    const bool menuEntry = c.menuEntry;
    bool* needReboot = c.needReboot;
    const std::wstring& imagePath = c.imagePath;
    const PartitionInfo& target = c.target;
    const std::wstring& logsDir = c.logsDir;
    // 把本次部署到目标盘的痕迹收进 logs（用户 2026-10-03 规格）：盘根的
    // grldr/grldr.mbr/menu.lst/_seedre 日志 + SeedRecover\bootfix|scripts|logs + 清单。
    // 用户排错只需发 logs 文件夹（含这些 + diag.txt/list.txt + 救援日志）。
    CollectDeployArtifacts(logsDir + L"\\collected",
                           target.letter.empty() ? 0 : target.letter[0]);
    // ⚠️ 只有**菜单项模式**不重启；暂存+重启模式必须保留 needReboot=true，
    // 否则 GUI/CLI 走"就地完成"分支：显示"还原完成"且**不自动重启**（用户必须
    // 手动重启，看起来像"中途停止"）。此 bug 自 ≤0.6.4 起存在，0.6.21 修复：
    // 原来这里无条件 `*needReboot = false`，注释却写着"菜单项模式不重启"。
    if (menuEntry) {
        // 菜单模式自证（2026-11-06）：记下安装时刻。下次进 Windows 时，如果
        // "开机时间晚于安装时刻、但没有任何晚于安装时刻的新回执"，就明确提示
        // 「还原菜单未被引导执行」——菜单装上了 ≠ 救援层跑过，不能默认成功。
        // 重新安装会作废旧确认（.menu-ack），逼用户再看一次结论。
        {
            std::wstring md = LogBaseDir() + L"\\logs";
            CreateDirectoryW(md.c_str(), nullptr);
            DeleteFileW((md + L"\\.menu-ack").c_str());
            SYSTEMTIME st2 = {};
            GetLocalTime(&st2);
            char mk[64];
            snprintf(mk, sizeof(mk), "time=%04u-%02u-%02u %02u:%02u:%02u\n",
                     st2.wYear, st2.wMonth, st2.wDay, st2.wHour, st2.wMinute,
                     st2.wSecond);
            std::string detail;
            if (!WriteStagedTextFile(md + L"\\menu-install.txt", mk, detail)) {
                c.err = Tr("待执行标记未能完整保存，本次未完成暂存，请查看日志：") + detail;
                ProgressDone("restore", "failed"); return 1;
            }
        }
        SetMenuFlag(true);
        LogInfo("restore menu entry installed (contract written; boots into the "
                "rescue layer only if the user picks it)");
    } else {
        LogInfo("restore staged, reboot to execute");
        // 待执行标记（用户 2026-10-05 规格）：救援层是否真的跑过，用它与
        // SeedRecover-status.txt 的时间比较判断 —— 引导失败/开机断电导致"救援
        // **从未执行**"时，下次启动也会明确提示，而不是"什么都没发生"。
        // 只写"暂存+重启"路径；菜单安装不写（常驻菜单不是待执行任务）。
        {
            std::wstring md = LogBaseDir() + L"\\logs";
            CreateDirectoryW(md.c_str(), nullptr);
            std::string detail;
            if (!WritePendingRestoreMarker(md + L"\\pending-restore.txt", target.letter,
                                           imagePath, detail)) {
                c.err = Tr("待执行标记未能完整保存，本次未完成暂存，请查看日志：") + detail;
                ProgressDone("restore", "failed"); return 1;
            }
        }
    }
    if (needReboot) *needReboot = !menuEntry;
    AppendHistory(menuEntry ? "restore-menu" : "restore-staged", c.req.image,
        imagePath, 0, menuEntry ? "menu entry installed (no reboot)"
                               : "staged; actual result in rescue logs");
    ProgressDone("restore", "staged");
    return 0;
}

// 公开入口：默认 = 暂存+重启（单次启动）；menuEntry = 只装常驻菜单项。
int StageRestore(const RestoreRequest& req, std::string& err, bool* needReboot,
                 ProgressFn progress, ErrAdvice* adv) {
    return StageRestoreImpl(req, err, needReboot, progress, adv,
                            /*menuEntry=*/false);
}

int StageRestoreMenu(const RestoreRequest& req, std::string& err,
                     ProgressFn progress, ErrAdvice* adv) {
    bool needReboot = false;
    return StageRestoreImpl(req, err, &needReboot, progress, adv,
                            /*menuEntry=*/true);
}

// 2026-12-03：冷备取消/武装失败只撤回**本次 task_id** 的契约。
// 根目录用 CleanupStrayContracts(onlyTaskId) 精确过滤；软件目录/备用
// SeedRecover 不在它的扫描范围，单独按同一 task_id 删除。绝不按文件名
// 清理其它待执行任务。
static bool TaskTextBelongsToId(const std::string& text,
                                const std::string& taskId) {
    if (taskId.empty()) return false;
    if (TaskConfGet(text, "task_id") == taskId) return true;
    return text.find("\"task_id\":\"" + taskId + "\"") != std::string::npos;
}

static void RemoveOwnTaskFilesInDir(const std::wstring& dir,
                                    const std::string& taskId,
                                    std::string& log) {
    if (dir.empty() || taskId.empty()) return;
    for (const wchar_t* name : {L"restore-task.conf", L"restore-task.json"}) {
        const std::wstring path =
            dir + (dir.back() == L'\\' ? L"" : L"\\") + name;
        std::string text, detail;
        if (!ReadStagedTextFile(path, text, detail)) continue;
        if (!TaskTextBelongsToId(text, taskId)) {
            log += "kept other task file: " + W2U(path) + "\n";
            continue;
        }
        SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_NORMAL);
        if (!DeleteFileW(path.c_str()))
            log += "remove own task file failed: " + W2U(path) + "\n";
    }
}

static void RemoveColdTaskArtifacts(const std::string& taskId,
                                    const std::wstring& dataDrive,
                                    std::string& log) {
    if (taskId.empty()) return;
    std::string rootLog;
    CleanupStrayContracts(rootLog, taskId);
    log += rootLog;
    RemoveOwnTaskFilesInDir(ExeDir(), taskId, log);
    if (!dataDrive.empty())
        RemoveOwnTaskFilesInDir(dataDrive + L"SeedRecover", taskId, log);
}

// 重启进救援层的冷备份：不读取镜像、不解压、不写源卷；只写 action=backup
// 契约并武装一次性启动入口。救援层只读挂载源卷，把镜像写到预定位的目标分区。
int StageColdBackup(const ColdBackupRequest& req, std::string& err,
                    bool* needReboot, ProgressFn progress, ErrAdvice* adv) {
    if (needReboot) *needReboot = false;
    if (adv) *adv = ADV_NONE;
    OpLockGuard opLock;
    if (!opLock.ok()) {
        err = Tr("已有备份/还原任务在运行，冷备份未暂存");
        return 1;
    }
    if (IsWinPE()) {
        err = Tr("「重启后备份」只能在运行中的 Windows 里使用；PE/离线分区请用"
                 "--no-snapshot 直接备份。");
        return 2;
    }
    if (req.dest.empty()) {
        err = Tr("缺少冷备份目标镜像路径");
        return 2;
    }
    const std::wstring dest = NormalizeResolvedPath(req.dest);
    if (dest.size() < 4 || dest[1] != L':') {
        err = Tr("冷备份目标必须是本地盘符路径");
        return 2;
    }
    const wchar_t* dot = wcsrchr(dest.c_str(), L'.');
    if (!dot || (_wcsicmp(dot, L".wim") != 0 && _wcsicmp(dot, L".esd") != 0)) {
        err = Tr("冷备份目标必须是 .wim 或 .esd（不支持加密 .zje）");
        return 2;
    }
    if (PathOnSystemDrive(dest)) {
        err = Tr("冷备份镜像不能放在准备备份的系统分区；请选择另一个本地分区");
        return 4;
    }
    const auto disks = EnumerateDisks();
    bool foundSrc = false, foundDst = false;
    DiskInfo srcDisk{}, dstDisk{};
    PartitionInfo src{}, dst{};
    for (const auto& d : disks) {
        for (const auto& p : d.parts) {
            if ((int)d.index == req.disk && (int)p.partNumber == req.part) {
                srcDisk = d; src = p; foundSrc = true;
            }
            if (!p.letter.empty() && towupper(p.letter[0]) == towupper(dest[0])) {
                dstDisk = d; dst = p; foundDst = true;
            }
        }
    }
    if (!foundSrc || src.letter.empty() || !PathOnSystemDrive(src.letter + L":\\")) {
        err = Tr("冷备份源必须是当前正在运行的系统分区");
        return 4;
    }
    if (!foundDst || dst.letter.empty()) {
        err = Tr("找不到冷备份目标分区");
        return 4;
    }
    if (dstDisk.isRemovable || dstDisk.isUsb) {
        err = Tr("冷备份目标请使用本地固定分区（救援层重启后要能稳定访问）");
        return 4;
    }
    if (dst.offsetBytes == 0 || dst.sizeBytes == 0) {
        err = Tr("无法确认冷备份目标分区的精确身份，已阻止写盘");
        return 4;
    }
    const std::wstring destDir = ParentDir(dest);
    if (!destDir.empty() && !MakeDirTree(destDir)) {
        err = std::string(Tr("无法创建冷备份目标目录：")) + W2U(destDir);
        return 1;
    }
    LogInfo("cold backup stage begin: source=" + W2U(src.letter) + ": disk=" +
            std::to_string(srcDisk.index) + " part=" +
            std::to_string(src.partNumber) + " dest=" + W2U(dest));
    if (progress) progress(5, "backup-stage");
    // 2026-12-02：暂存阶段也响应用户取消。任务写入前直接停止；任务写入后、
    // 武装启动入口前取消时，删除本次刚写的契约，避免下次开机仍执行冷备份。
    const auto cancelled = [&]() {
        return req.cancelled && req.cancelled();
    };
    std::string coldTaskId;
    const std::wstring coldDataDrive =
        FindDataDrive(src.letter.empty() ? 0 : src.letter[0]);
    const auto cancelBeforeArm = [&]() {
        std::string clog;
        // 只有本次任务已经写过契约时才精确撤回它；第一次取消发生在
        // HasStrayContracts 之前，coldTaskId 为空时不得碰任何任务。
        if (!coldTaskId.empty())
            RemoveColdTaskArtifacts(coldTaskId, coldDataDrive, clog);
        if (!clog.empty()) LogInfo("cold backup cancel cleanup: " + clog);
        if (progress) progress(0, "cancelled");
        ProgressDone("backup", "cancelled");
        err = Tr("已取消冷备份暂存");
        return 6;
    };
    if (cancelled()) return cancelBeforeArm();
    ProgressUpdate("backup", 0, "start");
    std::wstring existingContract;
    if (HasStrayContracts(&existingContract)) {
        if (!req.forceStrayContracts) {
            const std::wstring msg =
                Tr(L"发现已有待执行任务或旧契约：") + existingContract +
                Tr(L"\n请先在「更多功能」查看/取消或处理该任务，再暂存冷备份；"
                   L"本次未删除任何任务。");
            err = W2U(msg);
            LogError("cold backup refused: existing contract " +
                     W2U(existingContract));
            return 3;
        }
        // 用户已在 GUI 明确选择「强行继续」：先清掉旧任务，再写本次任务。
        // 清理失败/仍有残留则停，避免救援层挑到旧契约。
        std::string clog;
        const int cleaned = CleanupStrayContracts(clog);
        LogInfo("cold backup force: cleaned " + std::to_string(cleaned) +
                " stray contract(s): " + clog);
        std::wstring still;
        if (HasStrayContracts(&still)) {
            err = Tr("旧任务文件仍在，无法安全开始本次冷备份：") + W2U(still);
            LogError("cold backup force: stray contract still present: " +
                     W2U(still));
            return 3;
        }
    }

    RestoreTask t;
    t.taskId = CreateRestoreTaskId();
    if (t.taskId.empty()) {
        err = Tr("无法生成冷备份任务标识，任务未暂存");
        return 1;
    }
    coldTaskId = t.taskId;
    t.action = "backup";
    t.imagePath = dest;
    t.imageIndex = 1;
    t.imagePartGuid = StagedPartitionIdentity(dst);
    t.imagePartOffset = dst.offsetBytes;
    t.imagePartSize = dst.sizeBytes;
    if (dest.size() > 3) {
        std::wstring rel = dest.substr(3);
        for (auto& c : rel) if (c == L'\\') c = L'/';
        t.imageRelPath = rel;
    }
    t.targetGuid = StagedPartitionIdentity(src);
    t.targetOffset = src.offsetBytes;
    t.targetSize = src.sizeBytes;
    t.targetDiskSerial = srcDisk.serial;
    t.targetDisk = req.disk;
    t.targetPart = req.part;
    t.ptType = srcDisk.style == PartitionStyle::GPT ? "gpt" : "mbr";
    t.repairBoot = true;
    t.engine = "block";
    t.keepOld = false;
    t.oldDisposition.clear();
    t.targetMode = "format";
    t.targetDiskName = srcDisk.model;
    t.targetDiskSize = srcDisk.sizeBytes;
    t.targetFs = src.fs;
    t.targetVolLabel = src.label;
    t.softwarePath = ExePath();
    t.softwareDir = ExeDir();
    t.backupCompress = req.compress.empty() ? "fast" : req.compress;
    t.backupName = req.name.empty() ? L"Backup" : req.name;
    t.backupEsp = req.esp;
    t.backupOverwrite = req.overwrite;

    std::string tlog;
    if (!WriteRestoreLog(src.letter[0], t, tlog)) {
        err = std::string(Tr("写冷备份任务日志失败（需要管理员权限写 ")) +
              W2U(src.letter) + Tr(":\\）");
        LogError(err + " / " + tlog);
        return 1;
    }
    std::string wtlog;
    bool okTask = WriteRestoreTask(ExeDir(), t, wtlog);
    if (!okTask) {
        std::wstring dataDrive = FindDataDrive(src.letter[0]);
        if (!dataDrive.empty()) {
            const std::wstring alt = dataDrive + L"SeedRecover";
            CreateDirectoryW(alt.c_str(), nullptr);
            wtlog.clear();
            okTask = WriteRestoreTask(alt, t, wtlog);
        }
    }
    if (!okTask) {
        err = Tr("写冷备份任务契约失败：") + wtlog;
        std::string clog;
        RemoveColdTaskArtifacts(t.taskId, coldDataDrive, clog);
        if (!clog.empty()) LogInfo("cold backup write-failure cleanup: " + clog);
        return 1;
    }
    LogInfo("cold backup: task contract written id=" + t.taskId);
    if (cancelled()) return cancelBeforeArm();
    // 2026-12-03：用 bcdedit /export 备份**当前活动库**，不再把
    // `%SystemDrive%\Boot\BCD` 是否存在当作“无需备份”。活动库可能在独立的
    // 系统保留分区；路径不存在时 BcdBackupStore 会返回“无旧库”，但实际
    // 修改的仍是活动库。导出失败就不武装。
    // 2026-12-04：运行中的 Windows 可能独占 ESP 上的 BCD hive，原始字节副本
    // 会失败，而 bcdedit 的活动库导出仍成功。冷备份的所有 BCD 修改都走
    // bcdedit，所以原始副本失败时用活动库导出作为回滚备份，不再直接拒绝武装。
    CreateDirectoryW((LogBaseDir() + L"\\logs").c_str(), nullptr);
    if (!BcdExport(LogBaseDir() + L"\\logs\\BCD-before-cold-backup")) {
        err = Tr("无法备份当前活动的 BCD，冷备份未武装启动入口；请先检查引导状态。");
        LogError("cold backup: live BCD export failed before arming");
        std::string clog;
        RemoveColdTaskArtifacts(t.taskId, coldDataDrive, clog);
        return 1;
    }
    LogInfo("cold backup: live BCD exported as rollback backup");
    if (cancelled()) return cancelBeforeArm();
    if (progress) progress(15, "backup-boot");
    const bool useUefi = UseUefiBootFor(src);
    std::string blog;
    BcdBootmgrTransaction bcdTxn(blog);
    UefiBootTransaction uefiTxn(useUefi, blog);
    bool bootOk = bcdTxn.Ready() && uefiTxn.Ready();
    if (!bootOk)
        blog += "boot transaction journal unavailable; refusing to arm\n";
    if (bootOk && useUefi) {
        std::wstring espRoot;
        bool guidMatched = false;
        // Use the target disk's ESP, not blindly mountvol /s (the firmware ESP
        // can be a different partition on multi-ESP/Lenovo machines).
        if (!AcquireEspRoot(espRoot, guidMatched, blog,
                            static_cast<int>(srcDisk.index))) {
            bootOk = false;
            blog += "cannot acquire target ESP for cold backup\n";
            LogError("cold backup: cannot acquire target ESP");
        } else {
            ULARGE_INTEGER espFree{}, espTotal{};
            if (GetDiskFreeSpaceExW(espRoot.c_str(), &espFree, &espTotal,
                                    nullptr)) {
                blog += "ESP space: free=" +
                        std::to_string(espFree.QuadPart >> 20) + "MB total=" +
                        std::to_string(espTotal.QuadPart >> 20) + "MB\n";
            }
            const std::wstring bcdPath =
                espRoot + L"EFI\\Microsoft\\Boot\\BCD";
            if (GetFileAttributesW(bcdPath.c_str()) == INVALID_FILE_ATTRIBUTES) {
                bootOk = false;
                blog += "target ESP has no Windows BCD; refusing to arm\n";
                LogError("cold backup: target ESP has no Windows BCD");
            } else if (!BcdBackupStoreOrExport(bcdPath,
                                               LogBaseDir() + L"\\logs", blog)) {
                bootOk = false;
                blog += "BCD backup failed on target ESP\n";
                LogError("cold backup: BCD backup failed before arming");
            } else {
                int firmwareEntry = -1;
                bootOk = InstallUefiBootEntry(espRoot, BootAssetDir(), blog,
                                              /*temporary=*/true, &firmwareEntry);
                if (bootOk && CurrentSbMode() != SbMode::Bootapp) {
                    std::string nlog;
                    bootOk = SetUefiBootNext(nlog, true, firmwareEntry);
                    blog += nlog;
                } else if (bootOk) {
                    bootOk = BcdSetBootsequence(TemporaryGuid(), blog);
                }
            }
            UnmountEsp(espRoot, blog);
        }
    } else if (bootOk) {
        const std::wstring deploy = std::wstring(1, src.letter[0]) + L":\\";
        // 文件级备份仍保留；但上面的 live export 才是活动库的权威备份。
        if (!BcdBackupStoreOrExport(deploy + L"Boot\\BCD",
                                    LogBaseDir() + L"\\logs", blog)) {
            bootOk = false;
            blog += "BCD store backup failed before arming\n";
            LogError("cold backup: BCD store backup failed before arming");
        } else {
            bootOk = InstallBootLayer(deploy, BootAssetDir(), blog,
                                      /*temporary=*/true);
            if (bootOk) bootOk = BcdSetBootsequence(TemporaryGuid(), blog);
        }
    }
    if (bootOk) {
        LogInfo(std::string("cold backup: boot entry armed (") +
                (useUefi ? "uefi" : "bios") + ")");
        bcdTxn.Commit();
        uefiTxn.Commit();
    } else {
        if (!bcdTxn.Rollback()) blog += "bootmgr rollback failed\n";
        if (!uefiTxn.Rollback()) blog += "firmware rollback failed\n";
        std::string dlog;
        if (!BcdDeleteActiveEntry(TemporaryGuid(), dlog))
            blog += "temporary BCD entry cleanup failed\n";
        blog += dlog;
    }
    if (!bootOk) {
        if (adv && blog.find("ESP space:") != std::string::npos)
            *adv = ADV_ESP_SPACE;
        err = std::string(Tr("无法武装冷备份启动入口：")) + blog +
              BootWriteBlockedHint();
        LogError(err);
        std::string clog;
        RemoveColdTaskArtifacts(t.taskId, coldDataDrive, clog);
        if (!clog.empty()) LogInfo("cold backup arm-failure cleanup: " + clog);
        return 1;
    }
    if (progress) progress(100, "backup-staged");
    ProgressDone("backup", "staged");
    AppendHistory("backup-cold-staged", dest, src.letter + L":", 0,
                  "staged; actual result in rescue logs");
    if (needReboot) *needReboot = true;
    LogInfo("cold backup staged: source=" + W2U(src.letter) + ": dest=" + W2U(dest));
    return 0;
}

}  // namespace seedrecover
