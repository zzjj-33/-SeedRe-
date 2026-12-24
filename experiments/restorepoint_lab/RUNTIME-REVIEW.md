# 运行中库区测试评审与下一步建议

评审日期：2026-12-10。评审对象：[TEST-HANDOFF.md](TEST-HANDOFF.md) 的“下一轮优先做什么”第 1 项。
本轮只做隔离实验和取证，没有改产品代码、没有安装驱动、没有出包。

## 结论先行

**按启动前封存固定区段分流的同卷可见池，在运行中不能保证安全。**

四个真实来宾场景中，库文件被移动、截断、删除重建或同路径换区段后：

- 新库内容都只写进工作层，复位后的可见库不包含这次更新；
- 移动、截断、删除重建还把普通文件写进了原持久库区；
- 冷启动后 `VisiblePoints.bin` 读到的是普通文件内容或旧库内容，不是这次提交的新库。

因此，当前静态分流不能只靠“启动前核对一次区段”就接入 Windows 系统盘。同卷可见池若继续，必须增加运行时保护：固定库文件身份和区段、每次 I/O 复核、未知即停。保护未实现前，不应在 Windows 系统盘上试。

单盘 B 切换/续做协议已由 `bcheck.py` 在独立夹具中通过（见 [README](README.md) 和 [TEST-HANDOFF](TEST-HANDOFF.md)）；它验证的是切换任务与启动门禁，不是同卷运行中的池区保护，因此本页的优先级 1 不变。

## 测了什么

环境与边界：

- QEMU + 真实 Linux 来宾，TCG，无网卡；
- 一次性 64 MiB NTFS 数据卷，不是系统盘，不透传物理盘；
- 卷上有一个可见的 64 KiB `VisiblePoints.bin` 和普通文件；
- 宿主侧 `SplitDisk` 在启动前核对库文件唯一数据区段，之后按固定偏移把库区 I/O 送持久底图、其余 I/O 送工作层；
- 每个场景单独一张全新底图，冷启动只读核对；
- 这不是 Windows 驱动、真实断电或 100 GB C 盘证据。

四个场景：

| 场景 | 来宾运行中的动作 | 想回答的问题 |
|---|---|---|
| `runtime-move` | `VisiblePoints.bin` 改名为 `FormerPool.bin`，新建同名库文件；向旧文件写普通数据，向新库写新内容 | 普通写入会不会落进旧库区？新库写入会不会丢？ |
| `runtime-truncate` | 库文件截断为 0，再建 64 KiB 普通填充文件，最后重建库文件 | 释放出的旧库区会不会被普通文件复用？ |
| `runtime-delete` | 删除库文件，再建 64 KiB 普通填充文件，最后重建库文件 | 删除重建是否同样危险？ |
| `runtime-realloc` | 复制库到临时文件，删除原库，再改名回 `VisiblePoints.bin`，写普通填充文件和新库内容 | 路径和文件名不变、只换区段，是否会被发现？ |

## 实测结果

证据根目录：

```text
temp/bench/restorepoint-lab/vm-b8b13a1a2d03/
  runtime-summary.json
  runtime-move-serial.log
  runtime-verify-serial.log
  ...
```

各场景目录：

```text
temp/bench/restorepoint-lab/vm-b329b93b964d/   # move
temp/bench/restorepoint-lab/vm-5daafb7a3a54/   # truncate
temp/bench/restorepoint-lab/vm-b361da4cea08/   # delete
temp/bench/restorepoint-lab/vm-0af380d0e80c/   # realloc
```

每个目录都有：场景串口日志、冷启动只读串口日志、QMP 记录、`io.json`、`scenario.json`。

### 字节级结果

原库区偏移：35,651,584（LCN 8704，64 KiB）。
移动场景中新库区偏移：35,717,120（LCN 8720）。
换区段场景中填充文件偏移：35,782,656。

| 场景 | 冷启动后库区内容 | 普通写入进旧库区 | 新库内容在底图 | 复位后可见库 |
|---|---|---|---|---|
| move | 普通文件内容 + 旧库尾部 | **是**，普通标记在 35,651,584 | 否，只在工作层 | `poolcorrupt` |
| truncate | 64 KiB 普通填充文件 | **是**，填充文件占用 35,651,584 | 否，只在工作层 | `filler` |
| delete | 64 KiB 普通填充文件 | **是**，填充文件占用 35,651,584 | 否，只在工作层 | `filler` |
| realloc | 旧库内容未变 | 否，填充文件落在 35,782,656 | 否，只在工作层 | `poolbase`（旧库） |

四个场景中：

- 库区外的底层字节逐字节未变；
- 分流 I/O 统计都是 0 错误；
- 来宾都完成了真实复位，冷启动只读核对通过；
- `FormerPool.bin` 和 `Filler.bin` 在复位后都不存在，说明它们只存在于工作层。

### 关键串口证据

移动场景结束后，来宾卸载卷并用 `ntfscluster` 读到的当前库区为：

```text
RP_NTFS_MAP_BEGIN
Dump: /VisiblePoints.bin
             VCN     LCN     Length
               0     8720       16
RP_NTFS_MAP_END
```

而启动前封存的是 LCN 8704。路径没变、文件名没变，区段已经从 8704 换到 8720。

冷启动只读核对：

```text
RP_NTFS_POOL_MATCH:poolcorrupt
RP_NTFS_FORMER:no
RP_NTFS_FILLER:no
RP_NTFS_POOL_SIZE:65536
```

`poolcorrupt` 的构造是“普通文件前 4 KiB + 旧库后 60 KiB”，来宾读到的正是这个内容，说明普通文件写入确实覆盖了持久库区。

## 为什么这不是测试误判

- 来宾侧在写入后做了读回：旧文件头部、新库内容、普通基线文件都核对过；
- 宿主侧在 QEMU 退出后逐字节检查底图和工作层，不依赖来宾自报；
- 冷启动只读启动重新挂载底图，确认复位后的文件系统视图与底图字节一致；
- 移动场景的旧区段仍被 `FormerPool.bin` 持有，新库只能分配在别处，因此“新库写入落在工作层”是结构性的，不是偶然；
- 截断/删除场景中，填充文件确实复用了刚释放的库区，说明 NTFS 分配器会这样做；
- 换区段场景中库文件路径没变，因此只按路径或文件名做身份检查不够；
- 底图库区外字节未变，说明分流器没有越界写，问题是**启动前封存的区段在运行中失效后没有被复核**。

## 对现有交接文档的修正

1. “下一轮优先做什么”第 1 项已完成，结论是否定的：当前静态分流不能避免运行中误写。
2. 原来的“同卷 NTFS 分流试验”只证明了启动前布局一致时的隔离，不证明运行中布局变化后的安全；两者不能互相替代。
3. “五个样本点”仍然只是五个样本点，不是五个可启动的完整系统点；本轮结果不改变这一点。
4. UWF 仍未判定；本轮没有重跑 UWF。
5. 本轮没有证明 Windows 驱动、Windows 启动期接管、真实断电、TRIM 或 100 GB C 盘容量。

## 建议下一步

### 优先级 1：先定义“运行时保护契约”，不要直接写 Windows 驱动

需要把下面几条写成可失败的原型验收，而不是口头约定：

- 库文件在运行中只能由持有租约的写入者按已封存区段写；
- 文件被移动、截断、删除、复制替换或重新分配时，必须在写入旧区段前被拒绝；
- 检测不到当前分配状态时，未知即停，不能按旧区段继续写；
- 普通 I/O 不能写进任何历史库区；
- 库 I/O 不能静默落在工作层；
- 复位后所有已承诺保留的点仍可读，未完成的新点允许不出现；
- 每个失败场景都要检查旧库和非库数据，不能只看返回值或报错文本。

实验室里可以先做“契约和检测逻辑”的原型，例如来宾侧租约代理加宿主侧布局查询；但它只能证明契约，不能证明 Windows 驱动可行。**不要把这层原型说成 Windows 已安全。**

### 优先级 2：提交中断矩阵可以独立继续

交接单第 2 项（数据未刷完、目录已发布未回收、回收中断、容量用尽）不依赖运行时保护，可以继续做。它能回答“已承诺的点会不会因提交中断损坏”，但不解决同卷运行中换位问题。

### 优先级 3：Windows 只在保护契约通过后做

真正接入 Windows 系统盘需要过滤驱动/启动期组件，涉及 WDK、签名、Secure Boot、Fast Startup、TRIM、BitLocker 等。建议在保护契约实验通过前不启动这条线。若决定投入，先做最小 minifilter 原型，只验证“拒绝库文件换位 + 未知即停”，不要一开始就做完整多点驱动。

### 如果不想投入驱动

同卷可见池就没有可接受的运行时保护。此时应重新取舍：

- 独立分区/独立卷放点库：保护边界清楚，但违反当前“不增加预留分区”的用户要求；
- VHDX/差分链、UWF：前面已判定不适合多点/裸机要求；
- 自研日志结构驱动：仍然需要驱动和签名，绕不开同一类投入。

这个取舍需要用户决定，不应由实验自行默认。

## 给 Codex 的阅读顺序

1. 先读 [TEST-HANDOFF.md](TEST-HANDOFF.md) 和本文件；
2. 读 [runtimecheck.py](runtimecheck.py)、[ntfs-guest.sh](ntfs-guest.sh) 和 [splitcheck.py](splitcheck.py)；
3. 打开 `runtime-summary.json` 和四个 `scenario.json`，核对 `sealed_after`、`pool_marker_in_*`、`reset.pool_matches`；
4. 需要复跑时：

```powershell
Set-Location 'D:\Prog\_Project\SeedRe'
$py = 'D:\Prog\ProgIDE\Python\Python313\python.exe'
$env:PYTHONUTF8 = '1'
& $py -B .\experiments\restorepoint_lab\runtimecheck.py
```

5. 在动手改代码前，先确认用户是否批准投入运行时保护/驱动；没有批准就只做契约实验，不碰系统盘。

## 不要做的事

- 不要把这轮 Linux 来宾结果说成 Windows 驱动结论；
- 不要在未加运行时保护前把同卷点库接到 Windows 系统盘；
- 不要为了让测试变绿而放宽字节级检查或删除失败现场；
- 不要把 `runtimecheck.py` 的 `UNSAFE` 结论改成产品通过/失败结论；
- 不要在没有用户决定的情况下默认选择“独立分区”或“继续自研驱动”。

## 本轮改动与验证

- 新增 `experiments/restorepoint_lab/runtimecheck.py`；
- 新增 `experiments/restorepoint_lab/test_runtimecheck.py`；
- `ntfs-guest.sh` 增加 `runtime-move`、`runtime-truncate`、`runtime-delete`、`runtime-realloc`、`runtime-verify` 五个阶段；
- `README.md`、`TEST-HANDOFF.md`、`docs/42` §103 已写入本轮结论和未验边界；
- 自动回归 38 项通过，`check-docs` 通过，shell 语法通过（当时 38 项；加入单盘切换与安全判据后现 53 项）；
- 未改产品代码、未递增版本、未出包。
