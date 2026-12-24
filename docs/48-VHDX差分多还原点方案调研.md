# 秒级多还原点方案调研（VHDX 差分链 / VSS / 扇区驱动）

> 文档类别：设计参考（2026-12-03）。接续 docs/46 的 VSS 结论，回答“机房还原式多还原点”
> 能做到什么程度、哪条路线值得做、怎么验证。
> **不代表已实现或已验收**；没有 POC 的结论一律标“未验”。
>
> **2026-12-03 追加（机房边界）**：用户明确机房不能接受 VHDX 在断电下的链损坏风险。
> 因此本文第 4/5 节的 VHDX 模式**降级为“可干净关机/非机房”场景**；机房改为
> 服务器侧 ZFS/VM 快照或无盘/网络镜像，或自研“带日志的独立 overlay 驱动”。
> 开源代码搜索结果与断电安全设计见第 9、10 节。
>
> **2026-12-10 独立实验**：三模式及自动点轮转的原型见
> [独立实验模块](../experiments/restorepoint_lab/README.md)。机房目标不要求额外分区，
> 第 10 节的独立分区只是一种早期假设；实验的虚拟盘/点库隔离不等于已证明裸机同 C 存放。
>
> **同日后续定稿**：本地机房独立实验采用[方案 B：当前点落在原卷，跨点离线写差异](../experiments/restorepoint_lab/DESIGN-B.md)。仅手动管理点，取消每次重启保存；以下选型和三模式试验保留作历史参考。

## 1. 结论先说

1. **论坛的 VSS 方案不能作为客户端产品的基础。** Windows 10/11 客户端的 `vssadmin`
   没有 `Create Shadow` / `Revert Shadow`；微软 API
   `IVssBackupComponents::RevertToSnapshot` 明确写着
   “Minimum supported client: None supported”，只有 Server 支持。论坛 PE 靠把
   `ProductType` 改成 `ServerNT` 解锁，这不是可发布依赖（docs/46 已定）。
2. **真正接近“机房还原卡”的软件路线只有两类：**
   - **VHDX 差分链 + 原生启动**：系统跑在 VHDX 里，母盘只读，每个还原点是一个子盘；
     创建/切换是元数据操作，秒级；不需要内核驱动；可以有多个还原点、分支、
     甚至放在第二块盘。代价是改变系统运行形态（不能休眠/BitLocker，链要管理）。
   - **扇区级快照驱动**（RollBack Rx / 还原卡）：保留现有物理安装，3 秒级快照、
     多个还原点、重启后秒级回滚；但需要自研并签名内核驱动，兼容性/安全启动/杀软
     风险大，超出当前“不自研块级驱动、不引入未签名内核组件”的边界。
   - **微软 UWF 写过滤**：官方“拦截写入到 overlay”的实现，单基线、重启丢弃
     （可配持久化 overlay），只支持 Enterprise/Education/IoT；适合“每次重启回到
     同一状态”，**不是多还原点**。
3. **现有“预解压 + 改名交换”仍是通用、低风险的快速还原**：准备是分钟级，最后切换
   是秒级；要做多个还原点，就是多份完整 `~new` 树，空间换时间，不改变启动形态。
4. **推荐分层，不押单一方案：**
   - 普通用户/现有机器：继续 WIM/ESD + 暂存交换；需要多个本地点时，做“多个预解压点”。
   - 机房/实验室（Win10/11、固定硬件、不需要 BitLocker/休眠）：先做 **VHDX 差分链
     “还原点模式”POC**，验证通过后作为**可选安装模式**，不替代现有路径。
   - 长期：若必须在现有物理安装上做到“不重启快照 + 多还原点”，才评估签名扇区驱动；
     不要现在开工。
5. **比论坛 VSS 好在哪：** 客户端可用、不伪造 SKU、多还原点/分支、跨重启保留、
   点可以放第二块盘、能启动任意点；**不如 VSS 的地方：** VSS 能在运行中捕获，
   VHDX 创建点要靠重启冻结，且系统必须跑在 VHDX 里。

## 2. 关键事实核查

### 2.1 VSS 在客户端 Windows 的真实边界

- 本机 Windows 10 19044 实测 `vssadmin /?` 只有：
  `Delete Shadows`、`List Providers`、`List Shadows`、`List ShadowStorage`、
  `List Volumes`、`List Writers`、`Resize ShadowStorage`；
  **没有 `Create Shadow`，也没有 `Revert Shadow`**。
- 微软文档 `IVssBackupComponents::RevertToSnapshot`：
  “This method is only supported on Windows Server operating systems.”
  最低支持客户端为 **None supported**；Server 2003 SP1/2008 起支持。
- 论坛方案在 PE 里改 `HKLM\SYSTEM\CurrentControlSet\Control\ProductOptions\ProductType`
  为 `ServerNT` 来解锁这些命令。它能工作，但属于 SKU 伪装；会影响激活/授权/其他组件，
  不能写进产品发布依赖（docs/46 §2、§5.3）。
- 结论：**VSS 可以用于“备份读取源”/数据卷的旧版本浏览，不能作为系统卷回滚的产品能力。**
  即使创建快照成功，客户端也没有受支持的整卷回退接口。

### 2.2 VHDX 差分盘 + 原生启动

- 微软《Deploy Windows with a VHDX (Native Boot)》：
  - Win10/11 原生启动只支持 `.vhdx`（不支持 `.vhd`）。
  - VHDX 类型有 fixed / dynamic / differencing；**差分盘被标注为“仅建议开发/测试”**。
  - 限制：**不支持休眠**（睡眠可以）；**BitLocker 不能加密存放 VHDX 的主机卷，
    也不能加密 VHD 内的卷**；页面文件在 VHDX 外创建；主机卷必须是基本磁盘；
    VHDX 不能嵌套；约 512 个 VHDX 附加上限；2022-11 后的更新会因
    `Zone.Identifier`（网络来源标记）阻止启动。
- Win7 原生 VHD 启动支持 fixed/dynamic/differencing，但**只有 Enterprise/Ultimate**
  能启动，且**只支持 BIOS，不支持 UEFI**；Win7 不支持 VHDX 原生启动。
  所以 VHDX 还原点模式只能覆盖 Win10/11；Win7 仍走现有路径。
- 社区项目 **layered-system**（MIT，Alpha）用 VHDX 差分链 + `diskpart`/`dism`/
  `bcdboot`/`bcdedit` 做树状系统管理，声称“创建/切换秒级、只存增量”。
  它的设计文档给出了可行流程，但项目很新（2025-11 创建）、无正式发布；
  **只能作为可行性参考，不能直接当生产依赖**。
- 差分盘的实际风险：
  - 动态/差分 VHDX 在灾难性断电时比固定盘更容易损坏（微软原文）；
  - 子盘依赖父链，父盘缺失/改名/被合并会断链；
  - 合并中间节点会让它的兄弟/后代断链（社区已踩坑）；
  - Windows Update、驱动安装、杀软写入都会让子盘增长；更新是否稳定需要实测。

### 2.3 其他路线

| 路线 | 事实 | 对本产品的意义 |
|---|---|---|
| Windows 11 时间点还原（Point-in-Time Restore） | 整机快照，默认约 24h 一个点，最多保留 72h，从 WinRE 还原；Win11 26H2 起默认开启 | 微软自己验证了“整机时间点”方向，但仅 Win11、保留短、不可定制，不能当产品方案 |
| RollBack Rx | 扇区级驱动，官方称 3 秒快照、最多 6 万个还原点、重启回滚 | 这就是“还原卡”架构；闭源，不能抄；说明无驱动做不到“运行中快照” |
| Deep Freeze / Reboot Restore Rx | 以单一基线/重启还原为主；多还原点通常要 RollBack Rx 这类扇区快照 | 不能拿来做“多还原点” |
| WIM/ESD 全量/增量 | 文件级，可跨盘/换机，分钟级 | 保留为外部备份/灾难恢复，不做“秒” |
| 预解压 + 改名交换（现有） | 解压分钟级，最后改名秒级；多点=多份树 | 通用、低风险；空间换时间 |

### 2.4 微软的写过滤：UWF / EWF / FBWF

这就是“把写操作拦截到内存/另一个地方”的官方实现：

- **UWF（Unified Write Filter）**：Windows 10/11 可选功能，拦截对受保护卷的写入，
  重定向到 **虚拟 overlay**；默认重启/访客注销即丢弃。
- Overlay 可配置为 **RAM** 或 **DISK**（磁盘 overlay 落在 `uwfswap.sys`）；
  1803 起还有 **persistent overlay**，可让 overlay 数据跨重启保留。
- 官方限制：**Home/Pro 不支持**，只有 Enterprise / Education / IoT Enterprise 支持；
  不支持 Storage Spaces；必须关闭快速启动；受保护卷最大 16TB；
  Windows Update/杀软要用 **servicing mode** 或文件/注册表排除。
- 本机实测：Windows 10 IoT Enterprise LTSC 2021（`IoTEnterpriseS`）的
  `Client-UnifiedWriteFilter` 功能**存在但默认禁用**，`uwfmgr.exe` 未安装；
  需要 `DISM /Online /Enable-Feature /FeatureName:Client-UnifiedWriteFilter` 并重启。
- **关键边界：UWF 只有一份 overlay，没有“多个还原点”**。它适合“每次重启回到同一基线”
  的机房/ kiosk，不适合“回到上周三/上周五不同状态”。要多个点，必须有**多层 overlay**
  或 **VHDX 差分链**；UWF 本身不暴露“把当前 overlay 存成一个点”的接口。
- 只写 RAM 的 overlay 在掉电时直接丢失（本次笔记本没电就是例子）；磁盘 overlay
  可以跨重启保留，但仍是一份状态，不是多点备份。

因此，用户设想的“拦截写入 → 转存到别处 → 还原/转存”方向是对的，但：
**单层转存 = UWF/EWF 的单基线；多层转存 = 扇区级快照驱动（RollBack Rx 那类）；
虚拟盘层转存 = VHDX 差分链。** 三者不是一回事。

### 2.5 VHDX 的 CPU / 内存 / IO / 兼容性开销（估算，待 POC）

- **CPU**：原生 VHDX 启动不是虚拟机，没有 VM exit/指令翻译；开销来自
  `Vhdmp.sys` 的块映射 + NTFS + 存储栈。固定 VHDX 的映射接近“文件偏移加法”，
  开销通常很小；动态/差分盘每次写入要查 BAT、分配新块、更新元数据，
  随机 4K 写和 fsync 会更明显。**估算：固定盘个位数百分比；差分盘随机写
  可能到 5–15%，顺序读写接近原生；链越深越慢。必须实测。**
- **内存**：VHDX 驱动只占少量非分页池；BAT 大小随虚拟容量/块大小增长
  （30GB/2MB 块约 120KB；1TB 约 4MB；64TB 约 256MB），差分盘再加父链查找。
  客户机内存不因 VHDX 增加；页面文件按原生启动要求放在 VHDX 外的主机分区，
  所以主机分区要预留“页面文件 + 子盘增长”的空间。
- **程序运行效率**：顺序大文件接近原生；大量小文件/随机写、数据库、编译、
  杀软扫描会更吃亏；动态/差分盘长期使用会碎片化；VHDX 的 TRIM 透传能力
  需要实测（影响 SSD 垃圾回收和寿命）。建议母盘固定、链深控制在 5 以内、
  VHDX 目录排除杀软/搜索索引、定期离线合并/整理。
- **兼容性**：不支持休眠（睡眠可以）；BitLocker 不能加密宿主卷或 VHD 内卷；
  宿主卷必须是基本磁盘；不能嵌套 VHDX；不支持 SMB；2022-11 后的更新会因
  `Zone.Identifier` 阻止启动；Windows Update/恢复环境/OEM 一键还原可能不认；
  Win7 只支持 VHD（Ent/Ult，BIOS）；UEFI/Secure Boot 需单独验证。
- **可靠性**：差分盘断电/蓝屏可能损坏当前子盘；父盘只读 + 其他点通常仍可启动。
  机房场景建议 UPS/干净关机，并把母盘 + 关键点定期复制到第二块盘/外部。

## 3. 方案对比

| 方案 | 秒备份 | 秒还原 | 多还原点 | 保留现有系统形态 | 跨盘/换机 | Win7 | 依赖 | 主要风险 |
|---|---|---|---|---|---|---|---|---|
| VSS 卷影 + revert（论坛） | 是（需 Server/伪 SKU） | 是 | 是（受卷影空间限制） | 是 | 否 | 需 PE 验证 | Server SKU / ProductType 伪装 | 客户端不受支持；同卷；整卷丢弃；不防盘损 |
| UWF 微软写过滤 | 重启丢弃；可配持久化 overlay | 是（重启） | **否，单基线** | 是 | 否 | 否（Win7 仅 Embedded EWF） | Enterprise/Education/IoT | SKU 限制；更新要 servicing；RAM overlay 掉电丢 |
| 预解压 + 改名交换（现有） | 否（分钟） | 是（改名秒级） | 是（每点一份完整树，费空间） | 是 | 镜像可换机 | 支持 | 无 | 准备时间；空间 |
| **VHDX 差分链 + 原生启动** | **是（创建子盘秒级，但需重启冻结）** | **是（切换子盘 + 重启）** | **是（链/树，增量存储）** | **否（系统跑在 VHDX）** | 点文件可复制，换机需驱动验证 | 仅 VHD（Ent/Ult），BIOS | 原生启动 + BCD | 不能休眠/BitLocker；断电链损；更新/合并复杂 |
| 扇区级快照驱动（RollBack Rx/还原卡） | 是（3 秒，无需重启） | 是（秒级+重启） | 是（成千上万） | 是 | 否 | 视产品 | 内核驱动/签名 | 蓝屏/兼容性/安全启动/杀软；闭源不可抄 |
| Windows 11 时间点还原 | 自动（24h） | 分钟级（WinRE） | 72h 内 | 是 | 否 | 否 | Win11 | 保留短；不可定制 |
| WIM/ESD 全量/增量 | 否 | 分钟级 | 是（多索引） | 是 | 是 | 支持 | 无 | 慢；占空间 |

## 4. VHDX 还原点模式：建议的 POC 设计

### 4.1 磁盘布局

```text
物理盘
├─ ESP（FAT32，现有 BCD/bootmgr；VHDX 启动项写这里）
└─ 数据/系统分区（NTFS，基本磁盘）
   └─ \ZJRESTORE\VHDX\
      ├─ base.vhdx        固定大小、只读、干净母盘
      ├─ points\
      │  ├─ 0001.vhdx     差分盘（parent=base 或上一节点）
      │  └─ 0002.vhdx
      └─ points.json      父链、时间、大小、BCD GUID、校验值
```

- 系统分区在 VHDX 内；BCD 在物理 ESP；页面文件放物理分区（原生启动要求）。
- 母盘固定大小（避免动态盘断电损坏）；子盘差分增长。
- 关闭休眠；BitLocker 关闭；主机分区必须是基本磁盘。

### 4.2 还原点生命周期（关键语义）

1. **初始安装**：从 ESD/WIM 建 `base.vhdx` → `bcdboot` 到 ESP → 启动 base →
   创建第一个工作子盘并设为默认。
2. **创建还原点**：
   - 以当前活动子盘为 parent，`diskpart create vdisk file=... parent=...`（秒级）；
   - 给新子盘写 BCD 项，`bcdedit /bootsequence {guid}`；
   - 重启。重启后旧活动盘不再被写，成为**冻结的还原点**；新子盘继续工作。
   - **诚实说明**：点内容是“重启时的状态”，不是点击瞬间；运行中不重启的热快照
     需要驱动。
3. **回滚/切换**：
   - 选中某个历史点，创建它的“检出子盘”（checkout child），设为下次启动；
   - 重启进入；原点保持只读，不被改写；这就是分支。
4. **删除/合并**：
   - 只允许删叶子；删 BCD 项 + 文件，回收空间。
   - 合并中间节点必须离线做，且会让兄弟/后代断链；需要先备份、先确认，
     不做自动合并。
5. **空间与配额**：显示母盘 + 各子盘实际占用；低于阈值阻止创建新点；
   不自动删点。

### 4.3 引导与修复

- 每个子盘一个 BCD 项；`displayorder` 保留顺序；`timeout` 给用户选择；
  产品设置 `bootsequence` 只生效一次。
- BIOS：`bcdboot ... /f BIOS`，`winload.exe`；UEFI：`/f UEFI`，`winload.efi`；
  VHDX 内分区表按固件选择 MBR/GPT。
- 启动失败回退：默认项指向 base 或最近可用点；产品启动时扫描父链/BCD，
  标记 missing_parent / missing_bcd，并提供修复。
- BCD 损坏时仍走现有 BIOS bootsector → GRUB4DOS → Linux 救援层，恢复 BCD 备份；
  这是 VHDX 模式必须一起验证的路径。

### 4.4 产品集成边界

- 只作为**新安装模式**（“还原点模式（实验）”），不改造现有物理安装；
  现有用户仍走 WIM/ESD + 交换。
- 不替代外部镜像：VHDX 点在本地盘，盘坏/换机仍靠 ESD/WIM。
- Win7 不进入该模式（VHD 仅 Ent/Ult，BIOS）。
- 契约新增 `points.json`/manifest，不改现有 WIM/ESD 契约字段；日志/进度仍按现有家目录。
- GUI：还原点列表（时间、父点、占用、状态）、“创建还原点并重启”、
  “从该点启动（新建工作分支）”、“删除叶子点”；危险操作二次确认。
- 卸载/迁移：删除 BCD 项、保留/导出 VHDX、提供“合并回物理盘”的独立工具；
  不在首版承诺一键迁回。

## 5. POC 计划（复用现有 QEMU ESD 测试台）

现有 `temp/bench/esd-e2e` 已能在 QEMU 里跑真实 ESD、真实产品、BIOS/WHPX；
VHDX POC 不需要动宿主。

### Phase 0（半天）

1. 给客户机加一块 40GB 数据盘（动态 VHD）。
2. 在客户机 D: 建 25GB 固定 `base.vhdx`，分区/格式化，DISM 应用 ESD index 1。
3. `bcdboot` 写到客户机 ESP，添加 BCD 项；重启进 VHDX 系统。
4. 记录：创建耗时、首次启动时间、桌面可用性、页面文件位置。

### Phase 1（2–3 天）

1. 在 VHDX 系统里创建子盘、写 BCD、`bootsequence`、重启；确认旧盘冻结。
2. 修改系统（装软件/改注册表/写文件）→ 切回父点/另一子盘 → 确认回滚。
3. 链深 3/5/10 的启动时间与子盘增长。
4. 断电注入：QMP 直接 quit、强制关机；重复 10 次，统计子盘/父链损坏率。
5. Windows Update（累积更新/驱动）在子盘上的成功率与体积增长。
6. UEFI/Secure Boot（另建 UEFI 客户机）与 BIOS 各跑一遍。
7. 删除叶子/合并中间节点/断链修复。
8. （可选对照）在 Enterprise/IoT 客户机启用 UWF：RAM overlay、DISK overlay、
   持久化 overlay 各测一遍，记录重启还原、掉电、Windows Update servicing 行为；
   验证“单基线”与“多还原点”的差距。

### Phase 2（1 周，仅当 Phase 1 过关）

- 产品原型：安装模式、点管理、BCD 修复、空间配额、日志/契约。
- 评估是否值得进入正式排期。

### 通过门槛

- 断电注入后父盘/其他点仍可启动；损坏只影响当前子盘；
- Windows Update 有可复现的通过/失败结论；
- 链深 5 内启动时间可接受（目标不超过物理启动的 1.5 倍）；
- BCD 修复路径可走通；
- 不要求 BitLocker/休眠（若要求，直接判不适用）。

## 6. 和论坛方案比，好在哪、没好在哪

**更好：**

- 客户端 Windows 可用，不伪造 `ProductType`；
- 多个还原点、分支、可保留任意历史点；
- 点可以放在第二块盘，降低“系统盘坏=全没”的风险（仍不是异地备份）；
- 不依赖卷影存储限额，不受“最旧卷影自动删除”影响；
- 能直接启动任意点，不要求 PE/独占卷回退。

**没更好：**

- VSS 能在系统运行时创建快照；VHDX 创建点要重启冻结，不能“点一下立即定格”；
- VHDX 改变了系统运行形态，不能休眠/BitLocker，更新和链管理更复杂；
- 无驱动的“秒”是“元数据秒级 + 一次重启”，不是“零重启”。

## 7. 最终建议

1. **不采用 VSS revert 作为系统回滚**；保留 docs/46 的结论。
2. **VHDX 差分链只用于“可干净关机/非机房”场景**（开发机、办公室、可配 UPS 的少量机器）。
   机房断电频繁，不把 VHDX 作为机房主方案；若用，必须 UPS + 干净关机 + 母盘/关键点
   外部备份，并接受“当前子盘可能损坏、回退其他点”的语义。
3. **机房优先选服务器侧、断电安全的开源路线**：
   - Proxmox VE + ZFS/VM 快照（Windows 作为 VM，ZFS 原子快照、秒级回滚、多还原点）；
   - FOG / Clonezilla 网络镜像（多镜像、PXE 部署、分钟级，服务器侧不受客户端断电影响）；
   - 有条件的 iSCSI + ZFS LUN 快照/无盘（更高集成度，见第 9 节）。
   这些方案改变部署形态（VM/网络），但能真正做到“断电安全 + 多还原点”。
4. **本地裸机多还原点**：没有成熟开源可直接用；只能基于 SysRestoreDriver 这类
   卷过滤骨架，重做成“独立 overlay + 日志 + 原子提交”的多层快照驱动。这是
   独立产品线级别的投入，不是几周功能；见第 9、10 节。
5. **本地裸机单基线**（每次重启回同一状态）：Enterprise/Education/IoT 可用 UWF；
   其他版本可用 SysRestoreDriver 方向，但要先解决签名、性能、断电一致性。
6. 短期继续现有 WIM/ESD + 预解压交换；多还原点用多份预解压树（空间换时间），
   不改变启动形态。
7. 对外文案只承诺已验证的结果；POC 前不写“支持秒级多还原点”。

## 8. 未验清单

- VHDX 差分盘在本项目 QEMU/Win10/11 上的原生启动（社区项目声称可行，我方未复现）；
- 断电/蓝屏后的链完整性、Windows Update 成功率、链深性能；
- UEFI/Secure Boot、4Kn、BitLocker 关闭前提、第二块盘存放；
- BCD 修复、合并/断链修复、卸载/迁回物理盘；
- Win7 VHD（Ent/Ult）是否需要单独支持；
- 真实 SSD/HDD、杀软、域环境、网吧还原卡共存。

## 9. 开源代码搜索结果（2026-12-03）

按“块级拦截、多还原点、断电安全、可二次开发”四项筛选，结果如下。

| 项目 | 许可 | 形态 | 多还原点 | 断电安全 | 评价 |
|---|---|---|---|---|---|
| **SysRestoreDriver**（qhencoder） | Apache-2.0 | C/WDK 卷过滤驱动，COW 重定向到空闲扇区，重启还原 | **否，单基线** | **不足**：作者只做了一次异常断电测试，README 明确警告强制断电可能损坏文件系统 | **最接近**；代码小、无第三方依赖、有架构文档和性能数据；但 v0.1、未签名、性能损失大 |
| Steadier State（7heMC） | MIT | 批处理 + VHD 差分，原生 VHD 启动 | 单快照（回滚/保留） | VHD 差分，断电有风险 | 老项目（2016–2018），Win7/8/10；只适合参考 |
| Layered System（hamflx） | MIT | Rust/Tauri，VHDX 差分链 + BCD | **是** | VHDX 差分，断电有风险 | Alpha；多还原点/分支设计可参考，不适合机房 |
| Microsoft Windows-driver-samples | MIT | 存储/文件过滤驱动样例 | 否 | 取决于实现 | 只提供框架，不是成品 |
| UWF（微软） | 闭源内置 | 卷写过滤，RAM/DISK overlay，重启丢弃 | **否，单基线** | 基卷不被改写，相对安全 | 仅 Enterprise/Education/IoT；适合“重启回同一状态” |
| Proxmox VE + ZFS | AGPL / CDDL | Windows 作为 VM，ZFS 快照/克隆 | **是** | **是**（ZFS COW + 校验；仍需 UPS/硬件刷盘） | 成熟、开源、秒级回滚；改变为 VM 形态 |
| FOG Project | GPL | PXE 网络镜像部署 | **是**（多镜像） | **是**（服务器侧） | 机房常用；分钟级，不是秒级 |
| Clonezilla / DRBL | GPL | 镜像克隆 / 无盘 | **是**（多镜像） | **是**（服务器侧） | 成熟；分钟级 |
| OpenZFS on Windows / WinBtrfs | CDDL / LGPL | 文件系统驱动，支持快照/子卷 | 是 | 是（文件系统级） | **Windows 不能从这些文件系统启动**，不能做系统盘回滚 |
| Comodo Time Machine | Freeware | 扇区快照 | 是 | 未知 | 因与 RollBack Rx 的源码纠纷下架，**不要碰** |
| RollBack Rx / Deep Freeze | 闭源 | 扇区驱动 / 写过滤 | RollBack Rx 是，Deep Freeze 单基线 | 商业实现 | 只能参考架构，不能抄 |

### 9.1 SysRestoreDriver 的关键事实

- 卷上层过滤，拦截所有块级写入（含 NTFS 元数据），把已占用扇区的写重定向到
  “保护开启时 `$Bitmap` 认为空闲”的扇区；重启后映射表丢失，NTFS 回到开启时视图。
- **单基线**：没有“点”的概念；只有“保护开启/关闭”，重启回开启时状态。
- 性能（作者 CDM 实测，60GB NVMe）：
  - SEQ Q1 1MiB 读 **−41%**、写 **−59%**；
  - RND Q32 4KiB 写 **−47%**；
  - 4KiB Q1 读写损失 <6%。
- 内存：扇区位图 256MB/TB；典型 200GB 系统盘 + 5GB 写入约 70–100MB 非分页池。
- 断电：作者在 Win11 23H2 做过一次异常断电测试通过；但 README 明确说
  “`$Bitmap` 处于重定向视图，强制断电可能导致文件系统损坏”。这不够机房标准。
- 未签名：需要 testsigning；生产要 EV 证书 + 微软签名/WHQL。
- 仅 NTFS，Win10/11 实测；Win7/8.1 理论兼容未测。

### 9.2 结论

- **没有成熟的开源“本地裸机 + 多还原点 + 断电安全”扇区驱动可以直接用。**
- SysRestoreDriver 是最好的**骨架/参考**，但它只解决“单基线重启还原”，
  且存储模型（重定向到同卷空闲扇区）本身不是为断电一致性设计的。
- 要做多还原点，必须把它改成“**独立 overlay + 多层快照 + 日志/原子提交**”；
  这是驱动研发项目，不是改几十行代码。
- 机房场景更现实的成熟开源路径是**服务器侧**：Proxmox/ZFS、FOG/Clonezilla、
  iSCSI/ZFS 无盘。它们断电安全、多还原点，但改变部署形态。

## 10. 断电安全的本地多还原点：建议设计

如果确定要走“本地裸机 + 多还原点 + 断电安全”，核心原则只有一条：

> **永远不修改受保护的基卷；所有写入进入独立的 overlay 存储，并用日志/原子根指针
> 保证崩溃后能回到最后一个完整还原点。**

建议架构：

1. **卷过滤驱动**：拦截读写；读按“当前层 → 父层 → 基卷”回溯；写只进当前层。
2. **独立 overlay 存储**：单独分区/第二块盘，预分配；不放在受保护卷的空闲扇区里，
   避免 `$Bitmap` 重定向视图和“删除文件导致空间锁死”的问题。
3. **块映射**：4K/64K 块，COW B-tree 或哈希 + 日志；每个块带校验；元数据双写/原子根。
4. **还原点**：把当前根原子封存为一个只读层，再开新根；点创建不需要复制数据。
5. **回滚**：把活动根指向目标点；刷新缓存，建议重启；基卷和旧点保持不变。
6. **断电恢复**：启动时重放日志；未提交的顶层丢弃；父层/已提交点仍可用。
7. **空间/性能**：层数上限、配额、叶子删除；块映射缓存、顺序合并、避免逐扇区锁；
   TRIM/SSD 透传要单独验证。
8. **一致性边界**：驱动级快照是“崩溃一致”，不保证应用/数据库一致；需要时先用 VSS
   静默，再封点。

可复用的现成部分：

- SysRestoreDriver 的 IRP 分发、`ProtectRanges`、状态文件、位图/映射骨架；
- Microsoft 驱动样例中的存储/过滤框架；
- ZFS/btrfs/qcow2 的 COW/日志设计思想（只学设计，不复制 GPL/CDDL 代码）。

必须自研/验证的部分：

- overlay 磁盘格式、日志与崩溃恢复；
- 多层读路径与缓存一致性；
- 驱动签名/WHQL、Secure Boot、Win7/10/11、杀软/ BitLocker/休眠/4Kn/RAID/NVMe；
- 性能（目标：顺序读写损失 <10%，随机 4K 损失 <15%）；
- 真实断电/蓝屏/坏道/空间耗尽注入。

工作量判断：这是**多人年**级别的内核存储项目；适合作为独立产品线立项，
不适合塞进当前 1.0 整改。若只是想尽快给机房一个可靠方案，优先选第 9 节的
服务器侧开源路线。

## 11. 选型对比：SysRestoreDriver vs UWF（明天讨论用）

前提：两者都只能做“**单基线**重启还原”，都不能直接满足“多个历史还原点”。
如果最终目标是多还原点，二者都只能作为“本地单基线层”，多点仍需 VHDX/服务器侧/
自研多层驱动。

| 维度 | UWF（微软内置） | SysRestoreDriver（开源） |
|---|---|---|
| 许可/来源 | 闭源内置，微软签名 | Apache-2.0，可改，但当前未签名 |
| 支持版本 | Win10/11 Enterprise/Education/IoT Enterprise | Win10/11 实测；Win7/8.1 理论未测 |
| 文件系统 | NTFS/FAT 等 | 仅 NTFS |
| 部署 | `DISM /Enable-Feature Client-UnifiedWriteFilter` + 重启 | 安装驱动 + testsigning（生产需 EV/WHQL） |
| 基线数量 | 1 | 1 |
| 多还原点 | 否 | 否（需自研多层） |
| 写入去向 | RAM 或 DISK overlay（`uwfswap.sys`）；可持久化 overlay | 同卷空闲扇区（重定向） |
| 断电安全 | 基卷不被改写，相对安全；overlay 可能丢，需实测 | README 明确警告强制断电可能损坏 FS；一次测试通过不等于安全 |
| 性能 | 官方驱动，RAM overlay 吃内存；DISK overlay 双写；无公开基准 | SEQ Q1 读 −41%/写 −59%；RND Q32 写 −47%；4K Q1 <6% |
| 内存 | RAM overlay 按配置占用；DISK overlay 占用少 | 位图 256MB/TB + 映射表；典型 70–100MB |
| 更新/维护 | servicing mode + 排除项；成熟流程 | 需关闭保护/重启/更新/再开；无在线 commit |
| 管理接口 | `uwfmgr`、WMI、CSP | MFC UI + IOCTL；需自行做服务/CLI |
| 适用场景 | 机房/教室/kiosk 单基线；Enterprise/IoT | 想二次开发、Win10/11 Pro/Home、单基线，或作为多层驱动骨架 |
| 主要风险 | SKU 限制；overlay 耗尽；更新流程复杂 | 蓝屏/兼容性/性能/断电/签名；v0.1 |

### 11.1 选择建议

1. **目标机器是 Enterprise/Education/IoT，且只需要“重启回同一状态”** → 优先 **UWF**：
   微软签名、无需自研驱动、基卷不改写、断电相对安全；代价是单基线、更新要 servicing。
2. **目标机器是 Win10/11 Pro/Home，或必须自己掌控驱动/做二次开发** → 只能考虑
   **SysRestoreDriver 路线**；但当前版本不能直接上线，至少要补：签名、性能、
   断电一致性、状态文件防删、空间回收。
3. **需要多个历史还原点** → 两者都不够：
   - 可接受 VM/服务器 → Proxmox + ZFS 快照；
   - 可接受网络镜像 → FOG/Clonezilla；
   - 必须本地裸机 → 自研“独立 overlay + 日志 + 原子根”的多层驱动，
     SysRestoreDriver 只是骨架。
4. **Win7** → UWF 不支持（只有 Embedded EWF）；SysRestoreDriver 未实测；
   继续现有 WIM/ESD + 交换更稳。

### 11.2 明天需要先定的 5 件事

1. 目标 Windows 版本/ edition 分布（决定 UWF 是否可用）。
2. 只要单基线，还是必须多个历史点（决定是否直接排除两者）。
3. 断电是“允许回退到上一个完整点”，还是“绝不能丢当前会话”（决定日志/overlay 设计）。
4. 能否接受驱动签名/WHQL 的成本与周期。
5. 性能容忍度（顺序/随机写损失上限）和更新流程（servicing/停机窗口）。

## 12. 参考

- 本仓库：[docs/46-秒级备份还原方案调研与策划.md](46-秒级备份还原方案调研与策划.md)
- 无忧论坛 VSS 帖：<https://bbs.wuyou.net/forum.php?mod=viewthread&tid=451523>
- Microsoft：`IVssBackupComponents::RevertToSnapshot`
  <https://learn.microsoft.com/en-us/windows/win32/api/vsbackup/nf-vsbackup-ivssbackupcomponents-reverttosnapshot>
- Microsoft：Deploy Windows with a VHDX (Native Boot)
  <https://learn.microsoft.com/en-us/windows-hardware/manufacture/desktop/deploy-windows-on-a-vhd--native-boot>
- Microsoft：Boot to VHD/VHDX (Native Boot)
  <https://learn.microsoft.com/en-us/windows-hardware/manufacture/desktop/boot-to-vhd--native-boot--add-a-virtual-hard-disk-to-the-boot-menu>
- Microsoft：Windows 时间点还原
  <https://support.microsoft.com/zh-cn/windows/experience/backup-recovery/point-time-restore-for-windows>
- TechCommunity：Native VHD Support in Windows 7（fixed/dynamic/differencing）
  <https://techcommunity.microsoft.com/blog/virtualization/native-vhd-support-in-windows-7/381607>
- Layered System（MIT，VHDX 差分链参考实现）
  <https://github.com/hamflx/layered-system>
- 作者文章：VHDX 差分链“时光机”
  <https://hamflx.dev/posts/2025/11/31/layered-system>
- RollBack Rx（扇区级快照产品说明）
  <https://horizondatasys.com/rollback-rx-time-machine/rollback-rx-professional/>
- RollBack Rx vs Deep Freeze
  <https://horizondatasys.com/rollback-rx-vs-deep-freeze/>
- Microsoft：Unified Write Filter (UWF) feature
  <https://learn.microsoft.com/en-us/windows/configuration/unified-write-filter>
- Microsoft：UWF overlay location and size（RAM/DISK/persistent）
  <https://learn.microsoft.com/en-us/windows/configuration/unified-write-filter/uwfoverlay>
- Microsoft：Turn on UWF
  <https://learn.microsoft.com/en-us/windows/configuration/unified-write-filter/uwf-turnonuwf>
- SysRestoreDriver（Apache-2.0，NTFS 卷过滤重启还原）
  <https://github.com/qhencoder/SysRestoreDriver>
- Steadier State（MIT，VHD 差分单快照）
  <https://github.com/7heMC/SteadierState>
- Layered System（MIT，VHDX 差分链）
  <https://github.com/hamflx/layered-system>
- Microsoft Windows-driver-samples（MIT，驱动样例）
  <https://github.com/microsoft/Windows-driver-samples>
- Proxmox VE（AGPL，VM + ZFS 快照）
  <https://www.proxmox.com/>
- FOG Project（GPL，PXE 网络镜像）
  <https://fogproject.org/>
- Clonezilla（GPL，镜像克隆）
  <https://clonezilla.org/>
- WinBtrfs（LGPL，Windows Btrfs 驱动）
  <https://github.com/maharmstone/btrfs>
