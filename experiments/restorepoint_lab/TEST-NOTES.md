# 秒还原 / 单盘 B 实验：测试方法与坑（2026-12-10）

> 本文件记录本轮独立实验的可复用测试方法、失败现场和产品侧踩坑。
> 原始证据在 `temp/bench/restorepoint-lab/` 的 `result.json`、串口/QMP 日志；
> 大型 `.raw`/`.qcow2`/`.vhd` 可以按方法重新生成，清理时只删这些大文件，保留日志。
> 这不是 Windows 驱动、真实断电或 100 GB 系统盘的通过记录。

## 1. 单盘 B 夹具方法

- 一张 256 MiB 可写 raw 盘：64 MiB FAT32 启动区（GRUB4DOS + 内核 + 自定义
  initramfs）+ 约 191 MiB NTFS C 区；五个 1 MiB 样本点、双控制槽、一个系统
  数据文件和 `pool/manifest` 都在 C 区。
- `b-guest.sh` 是来宾侧唯一协议执行者：启动记录、点库、意图、重做、完成标记、
  启动门禁都在同一张盘；宿主不提供内核/初始内存盘，也不改启动菜单。
- `bcheck.py` 只做三件事：准备夹具、在命名串口检查点用 QEMU QMP 强停来宾、
  重新启动同一张盘并核对最终数据。每次运行新建
  `temp/bench/restorepoint-lab/vm-<ID>/`。
- 常用命令：

```powershell
$py = 'D:\Prog\ProgIDE\Python\Python313\python.exe'
& $py -B -m unittest discover -s experiments/restorepoint_lab -p 'test_*.py'
& $py -B experiments\restorepoint_lab\bcheck.py --timeout 120
& $py -B experiments\restorepoint_lab\bcheck.py --timeout 120 --scenario no-host-double-cut
```

- 场景：`before-intent`、`half`、`flushed`、`done`、`torn-gen`、`unmount-fail`、
  `bad-point`、`reinit`、`resume-cut`、`no-refresh`、`no-host-double-cut`、
  `stale-done`、`forge-torn`、`control-corrupt`、`identity`。
- 通过判据不是“进程退出 0”：必须同时有目标点/活动点、五点摘要、非目标对照、
  控制记录状态、启动分区摘要和（需要时）`B_STOP`/`B_FAIL` 串口标记。

## 2. 本轮新增的安全回归

1. **旧完成记录 + 新记录代次不可读**：`torn-gen` 先制造有效 done，再写入
   `gen` 不可读的新 switching 记录。下一启必须 `B_STOP:record-torn`，不能把
   旧的 done 当成新任务完成。实现上 `parse_slot` 记录 `S_PRESENT`，`read_best`
   对“存在但无效”的控制槽一律停写。
2. **建点摘要 / 坏点**：`prepare` 写 `pool/manifest`（每点 SHA256 + 校验和）；
   `bad-point` 篡改点 2 后切换，必须在写意图/系统数据前 `B_STOP:point-corrupt`。
3. **重复初始化**：已初始化盘再收到 `prepare`，必须 `B_STOP:already-prepared`，
   不重新格式化；`prepare` 先只读挂载检查 `pool/format`。
4. **成功后卸载失败**：`unmount-fail` 在 `B_DONE:published` 后制造 `umount`
   `Resource busy`。宿主判定 `operation_ok()` 为 false（`B_FAIL` 覆盖成功标记），
   不允许把这次操作当成功。
5. **无宿主双强停**：`no-host-double-cut` 第一次半写强停，第二次在续做
   `B_SWITCH:RESUME` 强停；宿主不写启动菜单，第三次续做完成，第四次用原
   GRUB 菜单收尾并放行第 2 点；启动分区摘要全程不变。

## 3. 遇到的坑（按重要性）

### 3.1 QEMU `-serial file:` 有缓冲，检查点会“看不见”

- 现象：来宾已经打印 `B_SWITCH:RESUME` 并 `sleep 120`，宿主轮询串口文件却
  一直看不到，最后超时；日志在 QEMU 被杀后才出现。
- 方法：宿主 `_wait_for_guest` 需要**精确整行**匹配；先打印一行不带参数的
  `B_SWITCH:RESUME`，再打印明细；随后写 8 KiB 串口填充并 `sync`，把 QEMU
  文件 chardev 的缓冲冲出去，宿主才能及时看到并强停。
- 坑：只打印带 `wrote=...` 的行，`stop_marker` 用前缀匹配不生效；只 sleep 2 秒
  不够，缓冲仍可能没刷出。

### 3.2 强停后 NTFS 变脏，读写挂载失败

- 现象：第二次强停落在续做写盘后，第三次启动 `mount_rw` 报
  `Volume is dirty and "force" flag is not set`，来宾直接 `B_FAIL:mount-rw`。
- 方法：`mount_rw` 先普通 `-o rw`，失败后用 `-o rw,force` 重试，并打印
  `B_MOUNT:force-rw`；随后仍要由 manifest/控制记录核对，不能因为挂载成功就
  直接放行。
- 注意：`force` 是测试/救援恢复路径，不代表生产可以忽略脏卷；真实驱动仍需
  独立的日志/恢复策略。

### 3.3 hostcut 标志与“标记复活”

- 方法：第一次半写切断前在点库写 `pool/resume-cut`，第二次续做在
  `B_SWITCH:RESUME` 前删除并 `sync`，再打印检查点；第三次启动看不到标志，
  就不会再等宿主。
- 坑：如果删除后没有在填充/睡眠前 `sync`，强停会让删除丢失，标志“复活”，
  第三次启动又停在检查点等 120 秒。`sync` 必须在宿主可强停的窗口之前。

### 3.4 成功标记不是最终成功

- 现象：`B_DONE:published` 已经打印，紧接着第二次 `umount` 失败。
- 方法：宿主收集 `B_FAIL:*`，任何失败都覆盖成功标记；`operation_ok` 只在
  “有完成标记且无 B_FAIL”时为真。测试的 `allow_fail` 只用于负向场景，
  不能放宽正常场景。

### 3.5 单盘全矩阵的状态

- 聚焦场景（`torn-gen`、`bad-point`、`reinit`、`unmount-fail`、
  `no-host-double-cut`）已分别通过；15 场景全矩阵在无宿主场景的第三次启动
  仍出现过一次 120 秒空串口超时（脏 NTFS + 串口缓冲/强停时序），因此
  **没有宣称 15 场景全矩阵 PASS**。
- 失败现场的 `result.json`/串口日志保留：`vm-0362c6e9dcef`、
  `vm-59f79357fdd9`；成功聚焦现场保留：`vm-f4e7857e1b16` 等。
- 大 raw 盘已删除；需要复现时重新跑 `bcheck.py` 生成。

## 4. 产品侧坑（1.0.1.76 → 1.0.1.79）

1. **消息 ID 冲突**：`WM_UPDATE_AVAILABLE` 和 `WM_CONSOLIDATE_DONE` 都是
   `WM_APP + 33`，整理启动菜单完成消息被自动更新消费，进度条不停。修复为
   `WM_APP + 39` + `static_assert`；以后新增 `WM_APP` 消息必须查重。
2. **冷备重解析点**：冷备镜像含
   `Windows\servicing\Sessions\Sessions.back.xml` 的重解析点，Windows A 引擎
   写回报 `STATUS_INVALID_PARAMETER` / rc=58。冷备脚本和热备排除表都加入
   该路径；旧镜像先试“扫描后安装”，不行就重新冷备。
3. **菜单“解压并安装”不能跳过扫描**：linux-only 镜像要先用救援层扫描后安装；
   “解压并安装”也先扫描，能走救援层时自动改走救援层，并明确提示。
4. **备份取消的目标要看路径**：反馈日志里 16:57:05 的 `rc=76` 是另一个
   热备目标 `C:\ProgramData\...esd`，不是用户后来安装用的
   `D:\20261210Win10.19045备份.wim`；排查时必须先对齐镜像路径。

## 5. 清理原则

- 可删：`temp/scratch` 的一次性日志/脚本/中转包；`temp/bench` 里可再生成的
  `.raw`/`.qcow2`/`.vhd` 大文件；旧的 1.0.1.76/77/78 交付副本。
- 保留：`temp/bench/**/result.json`、串口/QMP、`temp/evidence` 取证、
  `用户反馈`、`D:\Software\System` 用户镜像/VM 库、当前 1.0.1.79 交付。
- 不用“删除全部 temp”清场；先核对路径和大文件类型，再按清单删除。
