#pragma once
// 还原任务暂存：restore-task.json + restore-task.conf（key=value sidecar）
//             + 目标分区根目录 _seedre*.log（restore.sh 主契约）。
// 字段契约见 AGENTS.md §5，改字段需双端发版（contract_version=1）。
#include <cstdint>
#include <string>

namespace seedrecover {

struct RestoreTask {
    std::string taskId; // additive generation UUID; legacy tasks may omit it
    // 任务动作（PIT-139，2026-10-13）："restore"=还原（默认）；
    // "returnold"=返回旧系统（A 引擎 keepOld 备返的撤销，方案 C）——
    //   Windows 侧只暂存 + 部署引导 + 单次启动 + 重启，**目录反向交换一律在
    //   Linux 救援层完成**（Windows 里改名正在运行的系统树不可回滚，见 docs/23 §5）。
    // 只是**新增取值**、不是新增字段 → 增量键，不升 contract_version；
    // 旧救援层不认识 returnold 会落进 engine=swap → zjswap.sh 查不到 ~new/.zj-done
    // → exit 2 报"old system untouched"（fail-closed，绝不 mkntfs）。
    // "backup"=重启进救援层冷备份（1.0.1.3 新增，增量取值；旧救援层不认识
    // 会按 restore 处理，因此必须与新版救援载荷同包发布）。
    std::string action = "restore";
    std::wstring imagePath;      // 镜像绝对路径
    std::wstring imagePartGuid;  // 镜像所在分区 GUID（MBR 下可空）
    std::wstring imageRelPath;   // 镜像相对路径（正斜杠，供 Linux 侧）
    // 镜像所在分区的精确身份（增量键，不升 contract_version）：冷备份的目标
    // 镜像在重启前还不存在，Linux 侧无法靠"文件已存在"定位分区，必须用
    // offset/size（MBR 无 GUID 时也可用）或 GUID 找到目标分区。
    uint64_t imagePartOffset = 0;
    uint64_t imagePartSize = 0;
    int imageIndex = 1;
    // ESP 子镜像在镜像文件里的 index（方案 C，2026-09-30）：0=镜像里没有。
    // Windows 暂存时从镜像内容发现（名含 "ESP"），写进 conf + _seedre 日志；
    // 救援层 apply 完主系统后把该子镜像恢复到 ESP 分区（纯增量键，不升
    // contract_version：老任务缺键 → 救援层当 0 跳过，两边互相兼容）。
    int espIndex = 0;
    // EA 修复子镜像在镜像文件里的 index（PIT-122，2026-10-06）：0=镜像里没有。
    // Linux 侧 wimlib apply 丢 Windows EA（PIT-120）；备份时把带 EA 的文件
    // （路径+名字+值）打包成 eapack.dat 并入主镜像为子镜像 "ZJEA"；Windows
    // 暂存时从镜像内容发现后写进 conf + _seedre 日志；救援层把它连同补写器
    // 投放进目标并安装首启钩子（纯增量键，不升 contract_version，同 esp_index）。
    int eaIndex = 0;
    // 加密镜像（ZJENC1）专用：Windows 暂存阶段已把 ESP/EA 子镜像解到
    // **目标分区**的相对目录（Linux 救援层读不了加密容器，只做拷贝）。
    // 空 = 旧行为（救援层用 wimlib 直接 apply esp_index/ea_index）。
    // 增量键，不升 contract_version。
    std::wstring espFixDir;
    std::wstring eaFixDir;
    // 镜像文件字节数（1019 案，2026-10-19）：救援层"契约认证"用 —— 与暂存侧
    // 完全一致才走快路径（跳过救援层自带的重解析点扫描）。增量键。
    uint64_t imageSize = 0;
    // 暂存侧"不可写回重解析点"预检结果（1019 案）：-1=未扫描（老任务/A 引擎）；
    // 0=已扫描且干净（救援层信任并跳过重扫）；2=扫描不可用（救援层兜底自行
    // 扫描，fail-closed）。增量键，不升 contract_version（老任务缺键→救援层扫描）。
    int reparseScan = -1;
    // 暂存侧 EFS 加密内容预检结果（1019 案 W2，2026-10-19）：-1=未扫描
    // （老任务/A 引擎）；0=已扫描且干净；2=扫描不可用。语义同 reparseScan ——
    // 救援层 fast path 要求**两个键都是 0**（0.7.70 版 exe 只写 reparse_scan，
    // 缺 efs_scan → 救援层全量扫描，防"旧暂存证书"漏掉 EFS）。
    // Linux wimlib 无法还原 EFS（实测 apply rc=0 但加密文件变 0 字节）。
    // 增量键，不升 contract_version。
    int efsScan = -1;
    std::wstring targetGuid;     // GPT GUID or typed MBR signature mbr:XXXXXXXX + offset/size.
    uint64_t targetOffset = 0;
    uint64_t targetSize = 0;
    std::wstring targetDiskSerial;
    int targetDisk = 0;
    int targetPart = 0;
    std::string ptType = "mbr";  // mbr | gpt
    bool repairBoot = true;
    uint32_t partCount = 1;
    // 还原引擎（0.7，docs/23）：""/block = B 引擎（Linux apply）；swap = A 引擎
    // （救援层只做改名交换，不 apply —— 见 bootfiles/zjswap.sh）。
    std::string engine;
    // 备返（PIT-122 后 A 引擎保留 ~old）：true = 交换后保留 ~old + 管理快捷方式；
    // false = 开机 RunOnce 静默删 ~old。Windows 侧消费（PIT-148 一键重试用），
    // Linux 救援层不读 —— 增量键，不升 contract_version。
    bool keepOld = false;
    // 目标已有 ~OLD 时的处置（用户 2026-11-14，增量键）：
    //   keep_existing = 保留以前的旧系统；当前系统进 ~discard 后删除
    //   replace       = 当前系统保留成旧系统；以前的 ~OLD 删除
    //   空            = 没有旧 ~OLD（沿用 keep_old）
    std::string oldDisposition;
    // PIT-211：Linux 侧目标处理方式：format（默认 mkntfs）| keep（保留文件系统，
    // 清空内容后 apply）。增量键，不升 contract_version。
    std::string targetMode = "format";
    // 2026-12-04：常驻菜单入口标记（增量键，不升 contract_version）。
    // 1 = 契约由「安装到启动」写入，救援层首屏先给 5 秒菜单：
    //     回车/超时还原安装时选择的镜像，或按 2 选择其他镜像。
    // 0/缺省 = 一次性暂存任务，救援层直接执行，不等待。
    int menuEntry = 0;
    // PIT-211：还原后要设置的计算机名（B 引擎由首启助手落地；空 = 不改）。
    std::wstring computerName;
    // Windows retry metadata only; rescue ignores these additive keys.
    bool windowsUniversal = false;
    std::wstring windowsDriverDir;
    // _seedre 恢复日志附加字段（对齐旧 C# WriteRestoreLog，Phase 5 补）
    std::wstring targetDiskName;   // 磁盘型号
    uint64_t targetDiskSize = 0;   // 整盘字节数
    std::wstring targetFs;         // 目标文件系统（NTFS...）
    std::wstring targetVolLabel;   // 目标卷标
    std::wstring softwarePath;     // 本程序 exe 全路径
    // 诊断日志目录（PIT-059）：一般是软件所在目录；软件在目标盘/只读介质上时
    // 回退到数据盘 <数据盘>\SeedRecover。Linux 侧按它把日志写进去（成功后保留）。
    std::wstring softwareDir;
    // 冷备份专用（action=backup；增量键，restore/returnold 忽略）：
    // 压缩方式与 wimlib 的 fast/maximum/recovery 对齐；子镜像名；ESP 合并开关。
    std::string backupCompress = "fast";
    std::wstring backupName = L"Backup";
    bool backupEsp = false;
    // 冷备份目标当时已存在，且用户已在确认框里同意覆盖（增量键）。
    // 救援层只有此值为 1 才允许替换同名旧镜像；否则遇到同名文件直接失败。
    bool backupOverwrite = false;
};

// 写任务到 dir（json + conf 各一份）。成功返回 true。
// conf 含 image_path 键（restore.sh 第 7 步 get image_path 依赖）。
bool WriteRestoreTask(const std::wstring& dir, const RestoreTask& t,
                      std::string& log);

// —— 以下三个是**纯函数**（不碰文件系统），抽出来便于单元测试契约文本 ——
// 任务 sidecar（key=value，Linux restore.sh 读）。
std::string BuildTaskConf(const RestoreTask& t);
std::string CreateRestoreTaskId();
// 任务的 JSON 形态（同内容，供 Windows 侧/GUI 读）。
std::string BuildTaskJson(const RestoreTask& t);
// _seedre 恢复日志文本（主发现契约，AGENTS.md §5）。
// isoTimestamp 由调用方给（便于测试；生产用当前本地时间）。
std::string BuildRestoreLogText(const RestoreTask& t,
                                const std::string& isoTimestamp);

// 写 _seedre{日时分}.log 到目标分区根目录，写前先清同模式旧文件。
// letter=目标盘符（如 L"C"）。这是 restore.sh 的主发现契约：
// Linux 侧扫描各分区根目录，含 action=restore 的日志所在分区即还原目标。
// 目标根 conf 与日志必须全部写入、回读一致才返回 true。
// 失败返回 false（暂存流程应视为致命，缺日志则 Linux 侧找不到目标）。
bool WriteRestoreLog(wchar_t letter, const RestoreTask& t, std::string& log);
// 同一实现的目录入口，供隔离文件夹回归使用；生产由盘符入口传入真实卷根。
// 不枚举磁盘、不修改 BCD，仅写该目录里的目标契约。
bool WriteRestoreLogAtRoot(const std::wstring& root, const RestoreTask& t,
                           std::string& log);

// 清掉**所有固定盘/可移动盘根目录**上的旧契约文件
//（_seedre*.log / restore-task.conf / restore-task.json）——用户 2026-10-04
// 规格：暂存前清场，全系统只保留即将写入的唯一一份，杜绝救援层挑到别处残留
// 日志把目标指错（参照机日志实证过该劫持）。不碰 <盘>\SeedRecover\ 与软件目录。
// `onlyTaskId` 非空时只删除内容带同一 task_id 的本次任务文件；读不出/无法
// 确认归属的文件保留，供冷备取消/武装失败时精确撤回，不误删别的任务。
// 返回删除的文件数。
int CleanupStrayContracts(std::string& log,
                          const std::string& onlyTaskId = std::string());

// 只读：是否已存在根目录契约（待执行/残留任务）。firstPath 非空时返回第一份路径。
// 冷备份暂存前先用它拒绝覆盖已有任务，不先删后写。
bool HasStrayContracts(std::wstring* firstPath = nullptr);

// 从 restore-task.conf 文本里取一个键的值（第一个匹配；找不到 → 空串）。
// 纯逻辑（不碰文件系统），可单测。首字符 '#' 的行与空行跳过；值**不做 trim**
//（路径可能带空格），只去掉行尾 \r。
// 用途：GUI 判断"已安装的菜单项绑定的是哪个镜像/目标分区"（ops.cpp::ReadMenuBinding）。
std::string TaskConfGet(const std::string& confText, const std::string& key);

}  // namespace seedrecover
