# 芥子还原｜本地多还原点实验：测试交接

工作区：`D:\Prog\_Project\SeedRe`。当前分工：Codex 负责独立模块的设计、代码和故障修正；OpenCode 负责按下列步骤运行例行验收、保留失败现场、回传证据，不改源码或判据。先读项目 [AGENTS.md](../../AGENTS.md)、[实验说明](README.md)和[验收清单](../../docs/42-整改验收与观察清单.md) §103。

> 接手先读[用户定稿的方案 B 和断电判据](DESIGN-B.md)。[运行中换位评审](RUNTIME-REVIEW.md)的反例仍有效；旧原型的自动建点、五点轮转和早期选型建议不再是交付目标。

## 给 OpenCode：B0 五个 NTFS 参考状态（2026-12-11）

只在项目根逐项执行；任何一步非零即停止并回传，**不改代码、不清盘、不增加超时**。不要取正在用的虚拟盘或重复上轮 17 场景。

```powershell
$py = 'D:\Prog\ProgIDE\Python\Python313\python.exe'
& $py -B -m unittest discover -s experiments/restorepoint_lab -p 'test_*.py'
# 上一步通过后再运行；不要并发启动同一批测试。
& $py -B experiments/restorepoint_lab/b_reference.py create
# 只把刚才打印的 vm-... ID 原样填入（不是路径，也不要选“最新目录”）。
& $py -B experiments/restorepoint_lab/b_reference.py verify <本次运行ID>
```

前置：已安装的 7-Zip、项目工具目录的 QEMU、项目已有的只读内核和初始内存盘；至少 **928 MiB** 宿主可用空间（含 512 MiB 保留量）。六次来宾启动，每次至多 120 秒；五张 64 MiB 参考盘加一张仅用于同名换位的反例。它们是宿主的比对样本，不是六个还原点；来宾用预期的父镜像摘要和本次专用设备标识复核后才挂载。宿主不挂盘、不接物理盘、不修复脏卷。

回传本次 `vm-…`、模块回归摘要、`inputs.json`、`result.json` 和只读复核命令的退出码。通过应同时有五个具名视图、创建/扩展/释放的簇、换位反例被拒、5→2 和 2→4 两份按扇区生成的清单在内存中逐字节重建目标盘，以及 `REFERENCE-VERIFIED`。失败时回传最后一个阶段及其串口/QMP/阶段 JSON，不把缺失结果报为通过；不要上传 RAW。**干净参考盘的 2→4 差异清单不是从旧脏卷发起 2→4 实际成功。**

## 历史：2026-12-10 由 Codex 完成的协议验收（无需在本轮重跑）

该轮只测独立模块的 Linux/QEMU 单盘协议，不是产品安装或 100 GB 实装测试。开发侧及整套验收状态见 [docs/42 §103](../../docs/42-整改验收与观察清单.md)。按原 120 秒时限，双强停专项已在[第一张](../../temp/bench/restorepoint-lab/vm-e041184c1834/result.json)和[第二张新盘](../../temp/bench/restorepoint-lab/vm-b932d3b50b5a/result.json)各自完成；另用独立 NTFS 读取器从两张原盘不挂载地回读了五点、系统、哨兵和两个控制槽（[证据](../../temp/evidence/restorepoint-vm-qa-4723a55ada1e/pair-readback.json)）。专项不代替全矩阵。旧 15 场景复跑只完成前 10 个，第 11 个双强停在第三次启动无串口、120.212 秒超时，剩下 4 个未执行。保留[原阶段记录](../../temp/bench/restorepoint-lab/vm-59f79357fdd9/switch-half-75d47a.json)；不回填旧结果或认定旧超时根因。

从项目根逐行运行；每次创建新现场，不要并发跑或用长超时掩盖原故障。单次双强停预检要求宿主至少 1.625 GiB 空闲，完整矩阵单轮要求 5.625 GiB（含 512 MiB 宿主余量）。保留多轮现场还需额外空间；不足时停止，不清理旧盘。此处是**测试宿主**空间，不是产品 C 盘五点容量测量：

```powershell
$py = 'D:\Prog\ProgIDE\Python\Python313\python.exe'
$bench = '.\experiments\restorepoint_lab\bcheck.py'
& $py -B $bench --timeout 120 --scenario no-host-double-cut
# 第一轮通过后，再在全新现场重复上一行；任一轮失败就停，保留现场。
& $py -B $bench --timeout 120 --scenario missing-slot --scenario damaged-prepare --scenario bad-point
# 专项均通过再跑原有 15 项 + 2 个新增反例；不要合并不同运行的通过数。
& $py -B $bench --timeout 120
```

Windows NTFS 测试宿主还可用 `--compact-evidence`。完整矩阵此模式预检为 2.875 GiB，仍保留 512 MiB 宿主余量、母盘、活动盘、观察盘和后续需要的半写场景盘的完整空间。仅在当前场景验毕、原盘将不再被后续场景使用时对该普通 RAW 文件启用 NTFS 压缩；不改路径或逻辑大小，不使用外部父盘。整盘 SHA-256 压缩前后须相同，单盘实际存储不得超过 64 MiB；不满足就保留现场并停止。已存在的历史运行不作处理。该选项只节省测试证据存储，不能用作产品容量或速度证据。

本版已取得[单批 17 场景结果](../../temp/bench/restorepoint-lab/vm-2746c6001afd/result.json)和[原始阶段的独立判读](../../temp/evidence/restorepoint-vm-qa-4723a55ada1e/matrix-audit.json)。77 个阶段内 8 次拒写、1 次刻意注入的卸载失败，均符合各自预期。该批未触发真正的 `force-rw`；不能从这份报告推出任意脏卷均可恢复。[独立终盘回读](../../temp/evidence/restorepoint-vm-qa-4723a55ada1e/matrix-readback.json)和[NTFS 元数据基线](../../temp/evidence/restorepoint-vm-qa-4723a55ada1e/metadata-baseline.json)另存，不是完整 Windows 还原点。

**最新脏卷专项：完成 5→2，不等于能接着做 2→4。** [旧故障盘的两个副本](../../temp/bench/restorepoint-lab/vm-13e79000d473/result.json)取自同一份字节；旧入口复现等待，新入口真实触发受限强挂，再强停后仍完成原任务。原盘未写，[独立终盘回读](../../temp/evidence/restorepoint-vm-qa-4723a55ada1e/dirty-final-readback.json)确认五点、2 号系统、非目标哨兵及两代控制记录。随后在终盘新副本上，[普通切到 4 号被拒](../../temp/bench/restorepoint-lab/vm-8a7338b82c00/result.json)：当时没有 Windows 接管，也没有先修 NTFS。拒绝阶段未改盘。不要用放宽强挂或手工清 dirty 位来重跑。

[卷标志只读检查器](b_volume_health.py)只读已关闭的指定 256 MiB 实验 RAW；签名字节取自准备记录，而非从待查盘反推。示例（工作目录仍为项目根）：

```powershell
& $py -B .\experiments\restorepoint_lab\b_volume_health.py vm-13e79000d473 current-on-old-ntfs.raw --mbr-bytes c0151d5b
```

该例预期返回 1 并输出 `copies-disagree`（主 1、镜像 0）。0 退出只表示两份可判读且同为 0 或同为 1；其它标志、分歧、损坏和不支持的布局不返回 0。**任何退出码均不授权挂载或写盘。** [七份原盘对照](../../temp/evidence/restorepoint-vm-qa-4723a55ada1e/volume-copies.json)同时用独立 NTFS 流读取器交叉核对，整盘摘要与历史证据相符。[复核脚本](../../temp/evidence/restorepoint-vm-qa-4723a55ada1e/volume-copies-audit.py)不启动 VM。后续的小卷须让文件创建、删除和扩展真的改变分配，逐点核对可见点库的文件身份、实际簇和分配位图；再在新副本复验第二次普通切点。两道门槛不互相替代。

做五点元数据夹具前，可用[两视图所有权反例](../../temp/evidence/restorepoint-vm-qa-4723a55ada1e/allocation-witness.json)校验判据。文件号 29 的旧区仍被分配、内容也与现在的库相同，但现在的库是文件号 30，在另 16 个簇上。只比较旧簇的占用位或内容，这个反例都不会报错。

- **双强停**：第一次切断后不刷新菜单；第二次须在续写真正发生后切断。直到第四次启动，相邻两阶段的整盘摘要须首尾相接，启动分区摘要不变。第三次完成的是第一次登记的**同一任务**；第三、四次不能再见 `B_CUT` 或 `B_SWITCH:RESUME`。第四次才收尾并给出第 2 点放行标记（不是真 Windows 启动）。最后独立核对 5 点、目标和非目标哨兵。
- **写盘门禁**：`missing-slot` 在系统数据仍完全匹配旧完成记录的情况下去掉新意图槽；须 `record-missing`。损坏卷标识后再次准备须 `prepare-not-blank`；坏目标点须在任何读写挂载前拒绝。三者均不得放行或改动该拒绝阶段的盘摘要。预期只有已绑定的全零新夹具能被首次格式化。
- **脏卷**：区分“普通挂载成功”与“真的进入 force 路径”。对已核验的在途任务或收尾，只有本次挂载新增、可识别且无其他异常的脏卷诊断才允许强挂。另保留实际走到 `B_MOUNT:force-rw` 的串口和任务号；若本轮未触发则标未验。读写失败或核验失败不能改成强挂或手工改盘来放行。
- **证据**：回传新现场的 `run-inputs.json`、`result.json` 和出问题的阶段 JSON、`*-firmware.log`、`*-serial.log`、`*-qmp.jsonl`。阶段 schema 2 分开记 `transition_ok` 和 `operation_status`；`guest-failed`、`timeout` 不能当成功。固件输出、内核输出、`B_INIT`、最后一个来宾标记是不同观测；无输出本身不能定根因。专项通过标 `PARTIAL`（只跑了所选场景）；整套完成才可记全矩阵通过。脚本捕获到异常时会列出通过、失败和未执行项；若宿主自身突然停机未写出总结果，按未完成处理。
- 验证菜单只安装到一次性观察副本，原场景盘保持原入口；观察正常完成后移除副本，失败时保留。发现问题请交回现场和复现步骤，不改源码、启动菜单、判据或既有证据。独立验收通过后再安排含 NTFS 元数据的卷，不安装 Windows 驱动、不接入原软件。

## 用户要的效果

- 学校机房和个人用户；现有 C 盘约 100 GB，系统占 15–45 GB 时希望保留五个本地还原点。不增加预留分区，不靠隐藏文件或未受文件系统管理的空闲扇区存点；空间要可见、可解释。100 GB 能否容纳五点要测真实改动量，不能按小样本承诺。
- B 方案只分保护和真正不保护，点由管理员手动保存、选择和删除；可从旧点建分支，不自动轮转。原型的 `plain` 只是保留工作层，不能算已完成退出保护。学生机的机器名、IP、MAC 归机房控制软件管理，教师端切点后仍能否正确识别需另验。
- 常规重启以额外约 5–20 秒为对照；首次跨点允许分钟级，建点允许比还原慢。普通使用或复位中断后应能再启动复位；未完成的新点可以不出现，已承诺保留的点不能因此损坏。网络还原不在这轮范围。

## 已有结果：不要扩大结论

| 项目 | 已验证与边界 | 原始证据 |
|---|---|---|
| 点库和三种模式 | 32 项点库/重启回归通过；加上单盘协议等判据后全套 53 项通过。Linux 来宾直连点库共八次启动：还原回基线；自动保存产生新点；普通模式保留改动但不建点；另一次刷盘后强停 QEMU，重开回到基线。轮转、分支和部分提交失败还有独立回归。不是 Windows 驱动或实物断电。 | [三模式复测](../../temp/bench/restorepoint-lab/vm-b0667eff0a1c/result.json) |
| 同卷可见库 | Linux 来宾只有一个 64 MiB NTFS 数据卷；普通文件改动进工作层，64 KiB 可见的 `VisiblePoints.bin` 进入预分配库区。复位后普通文件恢复，库内容保留，底层库区外逐字节不变。新文件内容相同但占用位置变化时，**接通分流前**正确拒绝。工作层仍是宿主试验克隆，未验证运行中布局改变。 | [同卷分流](../../temp/bench/restorepoint-lab/vm-bbc7b9ce35d2/result.json) |
| 五点库与中断 | 来宾将七次样本保存写到同一个可见文件，保留第 3–7 点，第 7 点从第 3 点分支。第 8 点写完数据，刻意只写目录头 16 字节并刷盘，再强停来宾。只读重开后普通文件回基线，第 8 点没有发布；按 7、3、6、4、5 顺序读回，五点摘要全一致。**这是五个样本点，不是五个可启动的完整系统点。** | [五点恢复](../../temp/bench/restorepoint-lab/vm-15c36455baee/result.json)、[强停判据](../../temp/bench/restorepoint-lab/vm-15c36455baee/journal-cut.json) |
| 运行中库区 | 同一 64 MiB NTFS 数据卷，来宾运行中移动、截断、删除重建、同路径换区段。四个场景的新库内容都只在工作层，复位后可见库不含这次更新；移动、截断、删除重建的普通文件写入进入旧持久库区，冷启动后 `VisiblePoints.bin` 读到普通文件内容；库区外底层字节不变。**静态固定区段没有运行时身份校验，不能直接上系统盘。** | [运行中布局](../../temp/bench/restorepoint-lab/vm-b8b13a1a2d03/runtime-summary.json) |
| 单盘切换与续做 | 一张 256 MiB 可写 raw 盘自带 GRUB4DOS/FAT32 启动分区、五个 1 MiB 点、双控制槽和系统数据文件；Linux 来宾在 5→2 的意图前、半写 8/16 块、16/16 已刷未发布、完成已发布未收尾和续做中再次切断后，同一张盘都能续做并停在第 2 点。`no-refresh` 场景在切断后不改启动分区、连续两次冷启，第一次续做、第二次收尾放行第 2 点。五个点摘要和非目标对照不变；陈旧完成记录没有被误当成新任务的完成，撕写/控制损坏/身份不符停写。**不是 Windows 驱动、Windows 启动链、真实断电或完整 B0–B3 差异引擎。** | [单盘切换](../../temp/bench/restorepoint-lab/vm-a7f94ab9dfd7/result.json) |
| Win10 点库启动 | TCG 下从宿主点库启动并在来宾 C 盘写入、读回 `LESSON_A`。10 分钟时限内未完成正常重启，未生成相应自动点。旧对照中 QEMU 退出 0 也不能算来宾重启。30 GiB 虚拟盘导入约 4.94 GiB 内容只是此镜像导入结果，不能推算实际 C 盘容量或复位速度。 | [来宾文件检查点](../../temp/bench/restorepoint-lab/vm-711e122c48da/create-a-serial.log)、[导入数据](../../temp/bench/restorepoint-lab/vm-84c8c31c65e9/import.json) |
| Windows UWF | 软件模拟进入 DISM 的 UWF 功能查询步骤，整个首阶段 1200.409 秒超时，没有组件状态或来宾复位，后续阶段没运行。母盘摘要未变；宿主重启后用不挂盘的 QEMU 复探，WHPX 初始化仍失败。**UWF 未判定，不是“不支持”。** | [首阶段结果](../../temp/bench/restorepoint-lab/vm-03c40f54e28b/result.json)、[母盘摘要](../../temp/bench/restorepoint-lab/vm-03c40f54e28b/source.json) |

> 2026-12-10 新增 `torn-gen`、`bad-point`、`reinit`、`unmount-fail`、
> `no-host-double-cut` 聚焦判据；完整 15 场景矩阵仍有一次无宿主第三启超时，
> 未宣称全矩阵通过。测试方法、串口缓冲/脏 NTFS 等坑见
> [TEST-NOTES.md](TEST-NOTES.md)。

实现入口：`store.py`/`lab.py` 是 SQLite 点库和三模式编排；`localdisk.py` 为仅限宿主回环、单客户的临时虚拟块接口；`splitcheck.py`/`ntfs-guest.sh` 是固定区段试验；`runtimecheck.py` 在同一分流上做运行中换位；`bcheck.py`/`b-guest.sh` 是单盘 B 切换协议夹具；`pooljournal.py`/`journalcheck.py` 是同卷提交试验。小型日志用两个带校验的目录槽和七个样本槽，先刷正文再发布目录。**两份结构有效的目录所引用的槽都须避开复写**，即使其中一个目录因引用的数据坏而不能使用；否则重试相同数据可能让旧目录提前生效，已有回归覆盖。这不是量产格式。

## 怎样复现

在项目根按需选跑，不必为了接手把所有场景重跑一遍：

```powershell
Set-Location 'D:\Prog\_Project\SeedRe'
$py = 'D:\Prog\ProgIDE\Python\Python313\python.exe'
$env:PYTHONUTF8 = '1'
& $py -B -m unittest discover -s experiments/restorepoint_lab -p 'test_*.py'
& $py -B .\experiments\restorepoint_lab\splitcheck.py
& $py -B .\experiments\restorepoint_lab\journalcheck.py
& $py -B .\experiments\restorepoint_lab\runtimecheck.py
& $py -B .\experiments\restorepoint_lab\bcheck.py
& $py -B .\experiments\restorepoint_lab\livecheck.py
```

- QEMU：`D:\Prog\ProgIDE\Qemu\bin\qemu-system-x86_64.exe`。Linux 试验用项目的 `bootfiles/vmlinuz-zjrestore` 和 `bootfiles/initramfs-zjrestore.cpio.gz`。每轮新建 `temp/bench/restorepoint-lab/vm-<ID>/`，保存串口、阶段结果、QMP 和 I/O 记录；保留失败现场。
- Windows 脚本是 `wincheck.py`（至少 24 GiB 工作空间）和 `uwfcheck.py`（至少 32 GiB）。使用既有只读试验母盘 `temp/bench/esd-e2e/fixtures/guest-base.qcow2`；来宾写入仅落临时点库或差分盘。额外指令盘不保存还原点。原有 TCG 用例已超时，先确认测试环境有所改善再复跑。UWF 四阶段为 `feature → prepare → capture → verify`；VSS 若可取证，单独记录，不把普通文件复制算作应用一致的整机备份。
- 重启通过须有阶段串口标记、QMP 的 `SHUTDOWN` 且 `guest=true, reason=guest-reset`，以及下次启动的预期回读；不以退出码或单条串口消息代替。预定强停要求明确的检查点、实际来宾中断及重新打开后的数据证据；和正常复位分开记。

## 下一轮优先做什么

按[开工规格](IMPLEMENTATION-B.md)逐项执行 B0–B3。普通文件上重做通过、从单盘读到标记、单盘双中断后能续做是三个不同结果，分别记证据。当前 `bcheck.py` 已把单盘协议判据跑通，但**不等于 B0–B3 完整实现**：没有共享块/分支点库、NTFS 差异清单、运行时工作层和 Windows 引导链。

上表的旧 10 场景与新版的无宿主改盘双强停不是同一门槛；本轮先执行本页顶部的独立验收。旧的 SQLite/固定区段原型仍不等同于 B；UWF 对照不是这个试验的前提。

### 旧原型交接时的建议（历史，不是 B 的实施顺序）

1. **先定义运行时保护契约（运行中库区测试已完成，结论是不安全）。** `runtimecheck.py` 在牺牲 NTFS 虚拟盘上试了移动、截断、删除重建和同路径换区段：四个场景的新库内容都只留在工作层，复位后丢失；移动、截断、删除重建的普通写入进入旧持久库区。下一步把“池文件身份 + 固定区段 + 每次 I/O 复核、未知即停”做成可失败的原型，并先证明移动/截断/删除/换位后普通 I/O 被拒绝或改道，旧库和非库数据不变。保护未实现前不推进 Windows 系统盘。
2. **再扩提交中断矩阵。** 用不同虚拟盘分别覆盖数据未刷完、目录已发布但还未回收、回收中断、容量用尽。记录最后一份完整目录及每个承诺保留点的摘要，验证不会提前淘汰、静默重建或挂错点；注明每次是程序故障注入、强停来宾还是真实掉电，不混用。
3. **有条件才补 Windows。** 在加速可用、确认支持 UWF 的干净来宾先跑完整 UWF 流程。另一条线只有通过库区保护后才上 Windows 系统盘**虚拟机**，用相同基线比较真实 15/30/45 GB 系统、五点不同改动、普通重启与首次跨点，分别记录占用和到同一个可用状态的时间。UWF 能复位不等于能建多个点；Linux 样本能读回不等于 Windows 可以跨点引导。

安全红线：只用隔离 VM 和新建夹具，不透传物理盘，不改宿主驱动、引导、虚拟化或系统设置，不搬改用户镜像库，不接入主程序或发布。每轮区分“通过、失败、未执行、环境未判定”，给出证据路径、母盘前后摘要、当前能支持的结论及尚未覆盖的范围。
