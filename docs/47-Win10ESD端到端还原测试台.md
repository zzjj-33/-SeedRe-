# Win10 ESD 端到端还原测试台（QEMU）

> 文档类别：当前证据 + 工具说明。记录 2026-12-03 建立的「真实 ESD + 真实产品」QEMU 测试台、
> 已完成场景、失败现场位置与恢复步骤。
> 本文件不是产品验收总表：产品实施看 docs/41，产品验收与未验看 docs/42。
> **当前状态：暂停，等待宿主机重装到 19044.7850「无更新」版并启用 WHPX 后继续。**

## 1. 目的与范围

用真实 Win10 ESD 镜像和随包发布的 `SysRecover.exe` / `SysRecoverUI.exe`，在 QEMU 客户机里
跑用户平常会遇到的还原/装机路径，而不是只跑一条正常流程：

| 路径 | 执行方式 |
|---|---|
| 第二块空盘（非运行系统） | 就地还原，不重启，不进 Linux 救援层 |
| 还原正在运行的系统（A 引擎） | 暂存解压 `~new` → 重启进 Linux 救援层改名交换 → 新系统首启 |
| 还原正在运行的系统（B 引擎 block） | 暂存契约 → 重启进 Linux 救援层直接 apply ESD |
| GUI 默认路径 | 拖入 ESD → 主按钮 → 默认确认 → 同上 |
| 失败注入 | 暂存后删镜像 / 破坏契约身份 → 救援层应拒绝并回到旧系统 |

不写宿主磁盘，不改宿主的 BCD/引导；源 ESD 只读，复制到虚拟数据盘使用。

## 2. 结论摘要（截至 2026-12-03 15:07）

| 场景 | 状态 | 实测耗时 | 结论 |
|---|---|---|---|
| `cli-inplace-idx1` | **通过** | TCG 17.3 min + 引导 35 min | ESD→就地还原→目标盘独立启动到桌面 |
| `cli-inplace-idx2` | **通过（到 OOBE）** | WHPX 6.2 min | 还原 `RC=0`、目标盘可引导；index 2 为非 Admin 镜像，停在建账户界面 |
| `cli-swap-self-keep` | **通过** | WHPX 7.0 min（另有 60 min 宿主睡眠） | A 引擎换名交换完成，`~old` 保留，新系统启动到桌面 |
| `cli-block-self` | **通过** | WHPX 16.9 min + 首启验证约 27 min | B 引擎 Linux apply 完成，新系统独立启动到桌面；首启约 20 分钟 |
| `gui-swap-self` | 自动化待修 | — | 盘序变化后未选中目标分区，主按钮坐标失效；产品 GUI 可启动/加载镜像，但完整路径未验 |
| `cli-swap-self-nokeep` | **通过** | WHPX 16.7 min + 独立启动 5.3 min | A 引擎 `keep_old=0`；首启清理 `~old` 拖慢矩阵窗口，独立启动到桌面 |
| `cli-fail-missing` | **未完成（测试台）** | WHPX 60.4 min | 暂存卡在 `before-contract`，无 RESET；不是产品结论 |
| `cli-fail-identity` | **未判定** | WHPX 13.5 min | 已注入 `target_guid`+serial，2 次 RESET；最终仍启动 logo，自目标救援日志未收集，拒绝未被证明 |

已确认 **5 条通过**：就地还原 idx1/idx2、A 引擎 keep/nokeep、B 引擎 block。
`gui-swap-self` 与两个失败注入**未判定/未完成**（测试台脚本/路径问题），不能算产品通过，
也不能据此宣布产品失败。WHPX 下 `-cpu max`/`-cpu host` 会让客户机在解压约 174 秒时硬复位，
已改用 `qemu64`。

## 3. 测试台构成

### 3.1 宿主与模拟器

| 项 | 值 |
|---|---|
| 宿主系统 | Windows 10 IoT Enterprise LTSC 2021 19044.7850（2026-12-03 重装，无更新版） |
| 逻辑 CPU | 4 |
| QEMU | 11.1.1，`D:\Prog\ProgIDE\Qemu\bin\qemu-system-x86_64.exe` |
| 可用加速器 | `tcg`、`whpx`（已启用：`HypervisorPresent=True`） |
| 默认加速参数 | `tcg,thread=multi,tb-size=512`；快速跑用 `ZJ_ACCEL=whpx` |
| 覆盖方式 | 环境变量 `ZJ_ACCEL`（例：`set ZJ_ACCEL=whpx`） |
| CPU 模型 | WHPX 下默认 `-cpu qemu64`；可用 `ZJ_CPU` 覆盖。本机 `max`/`host` 会在解压约 174 秒时复位，勿用 |
| 运行盘位置 | 默认 `runs\`；可用 `ZJ_RUNS` 指到空间更大的盘 |

### 3.2 镜像

| 项 | 值 |
|---|---|
| 源 ESD | `D:\Software\System\20240229Win10不忘初心LTSC2021_19044.4046.esd`（约 1.24 GB，只读） |
| Win11 ESD | `D:\Software\System\20260718Win11不忘初心25H2_26200.8875.esd`（index 1/2 约 5.91 GB，只读） |
| 解析方式 | `esd_run.resolve_esd()` 用通配 `D:\Software\System\20240229*.esd`；Win11 GPT 场景显式传 `esd_source` 与 `data-win11.vhd` |
| index 1 | Windows 10 企业版 LTSC（Admin），用于客户机基线、`cli-inplace-idx1` |
| index 2 | Windows 10 企业版 LTSC（非 Admin），用于 `cli-swap-self-keep` 等 |
| 数据盘副本 | `fixtures\data.vhd` 内 `images\win10.esd` |

### 3.3 虚拟盘

| 角色 | 文件 | 格式 | 容量 | 序列号 | 盘位 |
|---|---|---|---|---|---|
| 客户机系统盘 | `runs\<场景>\guest.qcow2`（`guest-base.qcow2` 的 overlay） | qcow2 | 30 GB 虚拟 | `QEMU-GUEST-0001` | `ide.0/unit=0`，`bootindex=1` |
| 目标盘（第二块盘） | `runs\<场景>\target.vhd`（`target-template.vhd` 副本） | vpc | 30 GB 动态 | `QEMU-TARGET-0001` | `ide.0/unit=1` |
| 数据盘 | `fixtures\data.vhd`（4 GB 动态；场景脚本每次重写） | vpc | 4 GB 动态 | `QEMU-DATA-0001` | `ide.1/unit=0` |

客户机内盘序（已实测，与本表一致）：disk 0 = 系统 C:，disk 1 = 目标 E:，disk 2 = 数据 D:。
`SysRecover.exe list` 与 PowerShell 两路读数一致。

盘位必须显式写 `bus/unit`，否则 QEMU 会报 `IDE unit 1 is in use`。

### 3.4 客户机基线

`fixtures\guest-base.qcow2`（5.03 GB）由 `make-guest.ps1` 从 ESD index 1 离线应用后创建，
`repair-guest.ps1` / `fix_base.py` 做过首启修复，当前状态：

- 机器名 `desktop-ucfmn2f`，`Administrator` 自动登录（`AutoAdminLogon=1`、空密码、
  `AutoLogonCount=500`、`ForceAutoLogon=1`）；`bcdedit /timeout 3`。
- `C:\zj\` 内含真实产品：`x64\SysRecover.exe`、`x64\SysRecoverUI.exe`，
  以及场景调用的 `C:\zj\SysRecover.exe` 入口。
- `C:\zj\bootfiles\`：`grldr`、`grldr.mbr`、`vmlinuz-zjrestore`（11.58 MB）、
  `initramfs-zjrestore.cpio.gz`（16.65 MB）、`bcd`、`sb`。
- 自动启动：`HKLM\...\Run` 的 `zjtest=C:\zj\run.cmd`。

启动链（场景脚本靠它自动执行）：

```
C:\zj\run.cmd
  → 扫盘符 D–J 找 zj-data.tag
  → 调 <数据盘>:\runner.cmd <盘符>:
      → 写 run-log.txt（ver / whoami）
      → 等 24 秒让桌面稳定
      → call <数据盘>:\scenario.cmd
```

`runner.cmd` 和 `scenario.cmd` 由 `esd_run.prepare()` 在每次场景开始前重写到数据盘，
所以同一套基线可以跑不同场景。

## 4. 目录与文件

全部在 `D:\Prog\_Project\SeedRe\temp\bench\esd-e2e\`（§19.1 的 bench，豁免清理）：

| 文件 | 作用 |
|---|---|
| `esd_run.py` | 主脚本：建夹具、写 runner/scenario、起 QEMU、QMP 事件/截图、收集证据 |
| `matrix.py` | 场景矩阵；`--status` / `--pending` / 指定场景名 |
| `preflight.py` | 宿主/夹具/加速器/挂载自检；重装后先跑它 |
| `reclaim.py` | 列出或释放单场景的大盘（只删 `guest.qcow2`/`target.vhd`，保留证据） |
| `smoke.py` | 只读链路验证（产品 `list` + diskpart），已通过，可留作回归 |
| `verify_boot.py` | 把还原后的目标盘当唯一启动盘，验证能进桌面 |
| `judge.py` | 汇总证据，不自动判过 |
| `make-guest.ps1` | 从 ESD 建客户机系统盘（默认 index 1） |
| `repair-guest.ps1` | 修自动登录、删 RunOnce、写 `C:\zj\run.cmd` |
| `fix_base.py` / `boot_base2.py` | 基线首启与关机验证 |
| `guest\gui-self.ps1` | GUI 自动化（从 `tools\vmtest\e2e\auto-a.ps1` 派生，路径改为 `C:\zj` + `images\win10.esd`） |
| `guest\fail-missing.ps1` | 暂存后删除数据盘 ESD |
| `guest\fail-identity.ps1` | 改写契约/日志里的 `target_disk_serial` 为 `WRONG-XXXX` |
| `fixtures\guest-base.qcow2` | 已装好的 Win10 客户机基线（5.03 GB，**不可删**） |
| `fixtures\data.vhd` | 含 ESD 副本与场景脚本的数据盘（1.26 GB，**不可删**） |
| `fixtures\target-template.vhd` | 30 GB 空 NTFS 目标盘模板（0.05 GB，**不可删**） |
| `fixtures\guest-build.vhdx` | 建基线时的原始 VHDX（4.85 GB，重建基线时才需要） |
| `runs\<场景>\` | 单次运行现场：`shots\`、`logs\guest\`、`logs\target\`、`timeline.json`、`summary.json` |
| `results.json` | 矩阵累计结果（`status`、`minutes`、`accel`、`target_has`） |

## 5. 场景矩阵与判读

判读标准（`judge.py` 文件头，也写在这里避免误读）：

| expect | 成立条件 |
|---|---|
| `inplace-ok` | 命令 `RC=0`；目标盘有 `Windows`+`bootmgr`+`Boot\BCD`；客户机正常关机；`verify_boot` 到桌面 |
| `swap-ok` | 命令 `RC=0`；2 次 RESET（暂存重启、交换后重启）；最终画面是新系统桌面 |
| `block-ok` | 命令 `RC=0`；救援层真实 apply 了 ESD；2 次 RESET；到桌面 |
| `rescue-fail` | 暂存 `RC=0`；2 次 RESET；最终画面是旧系统；救援日志写明拒绝原因 |

| 场景 | index | 目标 | 关键参数 | expect |
|---|---|---|---|---|
| `cli-inplace-idx1` | 1 | disk 1 | `--no-keep-old`，不重启 | `inplace-ok` |
| `cli-inplace-idx2` | 2 | disk 1 | `--no-keep-old`，不重启 | `inplace-ok` |
| `cli-swap-self-keep` | 1 | disk 0 | `--keep-old --reboot` | `swap-ok` |
| `cli-swap-self-nokeep` | 1 | disk 0 | `--no-keep-old --reboot` | `swap-ok` |
| `cli-block-self` | 1 | disk 0 | `--engine block --no-keep-old --reboot` | `block-ok` |
| `gui-swap-self` | 1 | disk 0 | GUI 拖入 + 主按钮 + 默认确认 | `swap-ok` |
| `cli-fail-missing` | 1 | disk 0 | 暂存成功后删 ESD，再重启 | `rescue-fail` |
| `cli-fail-identity` | 1 | disk 0 | 暂存成功后破坏契约序列号，再重启 | `rescue-fail` |

时长上限：自还原场景 `max_min=120`（block 150），第二次 RESET 后观察 `post_reset2_min=12`。
WHPX 下 index 1 新系统约几分钟到桌面；index 2 会停在 OOBE，不作为桌面验证场景。

## 6. 运行方法

```bat
cd /d D:\Prog\_Project\SeedRe\temp\bench\esd-e2e

python preflight.py               :: 夹具/加速器/PowerShell/VHD 挂载自检
python matrix.py --status          :: 看已完成/待跑
python matrix.py --pending         :: 只列未完成
python matrix.py cli-block-self    :: 跑单个
python matrix.py                   :: 按 ORDER 跑全部
python judge.py cli-block-self     :: 汇总该场景证据
python reclaim.py                  :: 看哪些场景占用大；--apply 名字 才删
```

单独验证一块还原后的目标盘能否启动：

```bat
python verify_boot.py --disk runs\cli-inplace-idx1\target.vhd --name cli-inplace-idx1 --max-min 35
```

切换加速器（不改代码）：

```bat
set ZJ_ACCEL=whpx
:: WHPX 默认 -cpu qemu64，勿改 max/host（本机会复位）
:: 若报 kernel-irqchip 相关错误，再试 whpx,kernel-irqchip=off
```

日志：`logs\<场景>.log` 是驱动脚本输出；客户机侧证据在
`runs\<场景>\logs\guest\cmd-restore.txt`（产品完整输出）与 `run-log.txt`（runner 时序）。

## 7. 已完成场景证据：`cli-inplace-idx1`

客户机内真实命令与输出（节选，`logs\guest\cmd-restore.txt`）：

```
target identity verified: mbr:4c4b8aac off=1048576 size=32210157568
space precheck: content 4.6 GB, need ~5.3 GB, target 30.0 GB
restore path: in-place (目标分区未被占用)
format.com rc=0 / 快速格式化 30.0 GB 完成
extract 100% 12.9 MB/s 已用 08:43
BIOS BCD invalid -> rebuild: bootmgr=0 bcd=0 bcdedit=0 winload=0
bcdboot (BIOS) rc=0
actual BCD store backed up: E:\Boot\BCD -> ...bak
windows-loader: verified; third-party entries kept; description=Windows 10
pbr: already Microsoft (code=ok cont=ok), no write
mbr: keep existing boot code (440B non-zero)
in-place restore done (no reboot needed)
RC=0
```

目标盘事后核对（`summary.json`）：`Windows`、`bootmgr`、`Boot\BCD` 均在；
无 `~old`/`~new`（符合就地还原）。`verify_boot.py` 单独启动该 VHD 后，
2026-12-03 15:04:24 到达可用桌面（`runs\cli-inplace-idx1-boot\shots\final.png`），
自动登录成功。

实测耗时（TCG）：客户机开机→桌面约 4–5 分钟；ESD 解压 8 分 43 秒；单场景合计 17.3 分钟；
目标盘独立启动到桌面约 35 分钟（含 OOBE 两次重启）。

### 7.1 `cli-inplace-idx2`（WHPX + qemu64）

同一路径换 index 2：`RC=0`，目标盘 `Windows`/`bootmgr`/`Boot\BCD` 齐全，0 次 RESET，
客户机正常关机；整轮 6.2 分钟。单独启动目标盘可进入 Windows，但 index 2 是非 Admin 镜像，
停在“谁将会使用这台电脑”的 OOBE 建账户界面（`runs\cli-inplace-idx2-boot\shots\f021_0949s.png`），
不再要求自动进桌面。

同一场景在 `-cpu max` / `-cpu host` 下各失败一次：解压到 24–29%、约 174 秒时客户机硬复位，
随后再次复位（第二张截图已是 SeaBIOS）。失败现场保留在
`runs\cli-inplace-idx2-whpx-max-fail\`、`runs\cli-inplace-idx2-whpx-host-fail\`（大盘已回收，日志/截图仍在）。

### 7.2 `cli-swap-self-keep`（WHPX + qemu64，A 引擎）

暂存阶段（客户机侧）：`restore path: staged-reboot`，解压 100%（1 分 29 秒，126 MB/s），
`bootsequence verified`，`restore staged, reboot to execute`，`RC=0`。

救援层（`logs\rescue\ZJRESTORE\logs\zjrestore-debug.log`）：

```
ZJ: engine=swap
ZJ: target identity ... verdict=ok-guid
SWAP: marker ok
SWAP: post-swap verify ok (Windows\System32\winload present)
SWAP: keep_old=1 -> ~old retained
SWAP: swap done (old tree kept at ~old)
ZJ: install bootfix files (\bootmgr + \Boot)
ZJ: bootfix BCD+bootmgr verified on target
ZJ: RESTORE DONE: /dev/sda1 (index 1)
```

QMP 记录 2 次 RESET（212.8 s、248.1 s）。交换后的系统在 17:41 之后表面“卡在启动 logo
一小时”，实际是宿主 17:41:40 进入睡眠（Kernel-Power 42/107）；关闭睡眠后把同一块
`guest.qcow2` 单独启动，407 秒到达桌面（`runs\cli-swap-self-keep-post-boot\shots\f009_0407s.png`，
18:51:04，产品 GUI 正常）。因此本场景按**通过**记录，有效耗时约 7 分钟，不是 67 分钟。

### 7.3 `cli-block-self`（WHPX + qemu64，B 引擎）

救援层日志（`logs\rescue\ZJRESTORE\logs\zjrestore-debug.log`）：

```
ZJ: engine=block
ZJ: target identity /dev/sda1 ... verdict=ok-guid
ZJ: apply done
ZJ: boot cleanup: deployed (A-engine-style helper via startup folder)
ZJ: bootfix BCD+bootmgr verified on target
ZJ: RESTORE DONE: /dev/sda1 (index 1)
```

QMP 记录 2 次 RESET（124.0 s、266.8 s）；矩阵 16.9 分钟结束，12 分钟观察窗到期时
新系统仍在启动 logo。把 B 引擎还原后的 `guest.qcow2` 单独启动，
19:31:50 到达桌面（`runs\cli-block-self-post-boot\shots\f019_0859s.png`）。
说明 B 引擎的首启明显慢于 A 引擎（约 20 分钟），矩阵观察窗已从 12 调到 25 分钟。

### 7.4 未判定/未完成：失败注入与 GUI

- `cli-fail-identity`：23:19 的注入已实际修改 `C:\restore-task.conf`、
  `C:\_zjresy032319.log`、`D:\ZJRESTORE\restore-task.conf`（`target_guid=mbr:deadbeef`、
  serial=WRONG-XXXX），随后 2 次 RESET；但最终截图仍在 Windows 启动 logo，
  自目标分区的救援日志没有进入 `logs/rescue`，**无法证明救援层拒绝**。
  需要补：自目标运行也收集 `C:\_zjresy*.log` / `ZJRESTORE-status.txt`，
  或单独启动该 overlay 核对。
- `cli-fail-missing`：暂存阶段停在 `before-contract` 60 分钟，无 RESET，
  客户机桌面留下一个 cmd 窗口；未执行到删镜像/救援层。需要重跑并抓产品
  卡住位置（不是“产品失败”结论）。
- `gui-swap-self`：图像加载成功，但盘序变为“数据盘 Disk 0、系统盘 Disk 1”后，
  自动化的目标分区选择未生效，主按钮点击坐标也按旧窗口尺寸，未打开确认框。
  产品 GUI 本身可启动并加载镜像；完整 GUI 还原路径未验。

**2026-12-04 已补自动化（尚未重跑）：**

- `collect_self.py`：单独启动完成后的 overlay，用数据盘脚本收集
  `C:\_zjresy*.log`、`ZJRESTORE-status.txt`、`C:\ZJRESTORE\logs\*` 和契约；
  `matrix.py` 对 `cli-fail-identity` 设置 `self_logs=True`，跑完自动收集。
- `prepare()`：每场景清空数据盘上的 `ZJRESTORE`/`ZJRESTORE-logs`，缺镜像自动从只读源恢复。
- `no_reset_timeout_min=20`：失败注入如果 20 分钟没有 RESET 就收尾取证，不再空等 60 分钟。
- `gui-self.ps1`：按实际 client 尺寸缩放设计坐标；先点选目标分区，等待产品日志
  `part=1` 后再点主按钮；不再假设 `m_selPart=0`。

**尚未重跑的原因（2026-12-04 交付轮）：** 客户机 `C:\zj\SysRecover.exe` 是基线镜像里
的旧构建，重跑只验证测试脚本/救援层，不会覆盖本次 ESP BCD 冷备份修复；本轮优先交付
`1.0.1.32`，三条场景保留在下次会话重跑。重跑前先按 `reclaim.py` 释放
`cli-inplace-idx1`/`cli-swap-self-nokeep` 的大盘（D: 仅约 15GB 空闲）。

## 8. 已知问题与限制

1. **TCG 很慢**：`Get-Disk`/`Get-Volume`/`Get-Partition`（CIM）在客户机内要 9 分钟以上。
   场景脚本已改用 `diskpart`，不要再把 PowerShell CIM 放回自动流程。
2. **QEMU 写的 vpc/vhdx 可能无法 `Mount-DiskImage`**（`0xc03a001a`）。数据盘/目标盘模板是
   `diskpart` 建的所以能挂；qemu 写过的目标盘 `target.vhd` 实测可挂载取证。若换格式需重验。
3. **关机瞬间截图失败**（`WinError 10054`）属正常：客户机已关机，QEMU 随后自行退出。
4. **救援层无串口输出**：生产 `menu.lst` 仅 `console=tty0`，只能靠 VGA 截图和目标盘日志判断。
5. **宿主挂载依赖 PowerShell**：`esd_run.mount_vhd` 用 `Mount-DiskImage`。若重装成精简系统，
   先确认 `powershell.exe` 存在，否则需改成 diskpart 实现。
6. **空间紧张**：自还原场景会把 5–12 GB 写进 `guest.qcow2` overlay，单个预计需要
   12–15 GB 可用空间。当前 D: 只剩约 17.6 GB，只够跑一个；跑下一个前用
   `python reclaim.py --apply <上一个场景>` 释放该场景的 `guest.qcow2`/`target.vhd`
   （`logs/`、`shots/`、`summary.json` 保留），或用 `ZJ_RUNS` 把运行盘指到更大的盘。
7. **场景目录会被重建**：`prepare()` 默认删除同名 `runs\<场景>`。要保留现场先改名或设 `keep`。
8. **QEMU 默认在客户机关机后退出**，`run_scenario` 以 `proc.poll()` 结束；不要重复加超时杀进程。
9. **WHPX 的 CPU 模型**：本机用 `-cpu max` 或 `-cpu host` 时，客户机在 ESD 解压约 174 秒
   （24–29%）会硬复位并重启，重复两次一致；换 `-cpu qemu64` 后同一场景完整通过。
   `esd_run.py` 已把 WHPX 默认模型设为 `qemu64`，不要随手改回 `max`。
10. **一次 RESET 会报成两条 QMP 事件**：`run_scenario` 已按 3 秒窗口去重；非重启场景
    一旦出现 RESET 视为异常，30 秒后收尾，不再空等满时长。
11. **宿主睡眠会暂停 QEMU**：2026-12-03 17:41 宿主进入睡眠，场景表面“卡在启动 logo
    一小时”，实际是整机挂起。长场景前必须接通电源并关闭睡眠：
    `powercfg /change standby-timeout-ac 0`、`...-dc 0`（本次已设）。
12. **客户机盘号不稳定**：同一套虚拟盘曾出现 `Disk 0=4GB 数据盘、Disk 1=30GB 系统盘`
    （另一次是系统 0、目标 1、数据 2）。场景脚本已改为用 PowerShell 按 `C:` 盘符和
    `ZJTARGET` 卷标解析磁盘号；不要再硬编码 `--disk`。传错盘号时产品会按身份拒绝，
    不会误写，但场景会白跑。
13. **B 引擎首启更慢**：Linux apply 本身约 2 分钟，但新系统首次启动约 20 分钟才到桌面；
    `post_reset2_min` 已从 12 调到 25，太短会误判为卡死。

## 9. 宿主机重装后的恢复清单

### 9.1 重装与 WHPX

目标系统：`【不忘初心】Windows10_LTSC2021_19044.7850_X64_无更新[纯净精简版][2.87G]（2026.11.25）.esd`。
离线实测该镜像有 122 个可选功能，`HypervisorPlatform`、`Microsoft-Hyper-V-All` 均在，
`/Enable-Feature /FeatureName:HypervisorPlatform /All` 成功；对照的两个「深度精简版」
（1.70G / 1.69G）只有 35 个功能，`HypervisorPlatform` 与 Hyper-V 组件包被整段删除，
启用返回 `0x800F080C`，**不能用**。

装完执行：

```bat
DISM /Online /Enable-Feature /FeatureName:HypervisorPlatform /All /NoRestart
bcdedit /set hypervisorlaunchtype auto
shutdown /r /t 0
```

重启后验证：

```bat
DISM /Online /Get-FeatureInfo /FeatureName:HypervisorPlatform
powershell -c "(Get-CimInstance Win32_ComputerSystem).HypervisorPresent"
```

期望 `状态: 已启用`、`True`。若仍为 False，先查固件 VT-x 与 `hypervisorlaunchtype`。

### 9.2 接回测试台

1. 确认 `D:\Prog\ProgIDE`（QEMU/Python）仍在；`powershell.exe` 可用。
   重装后 `python` 可能不在 PATH，用完整路径
   `D:\Prog\ProgIDE\Python\Python313\python.exe`，或按 AGENTS §0.3 设置 PATH。
2. 确认 `temp\bench\esd-e2e\fixtures\` 三个资产未丢：
   `guest-base.qcow2`、`data.vhd`、`target-template.vhd`。
3. 检查 `results.json` 是否仍在（`matrix.py --status` 应显示 1/8 done）。
4. 先跑 `python preflight.py`：它检查 QEMU/加速器/PowerShell/ESD/夹具/空间，
   并做一次 VHD 挂载往返；有 FAIL 不要开跑。
5. 设加速器，先用 `smoke.py` 验证客户机能在该加速器下启动并枚举磁盘，
   再跑剩余场景：

```bat
set ZJ_ACCEL=whpx
cd /d D:\Prog\_Project\SeedRe\temp\bench\esd-e2e
python smoke.py
python matrix.py --status
python matrix.py --pending
```

6. 每个场景结束后用 `judge.py <场景>` 对证据，再决定是否记通过。
7. Win11 与 UEFI/Secure Boot 是后续独立批次，不在本矩阵内。

## 10. 未验边界

- 仅 BIOS + TCG（WHPX 待宿主重装后补测），未覆盖 UEFI/Secure Boot。
- 仅 Win10 LTSC 2021 19044.4046 这一份 ESD；Win11 与其它镜像未测。
- 自还原（A 引擎 swap、B 引擎 block）、GUI 默认路径、两类失败注入**均未执行**。
- 未做真实固件/真实硬件验收；QEMU 结果不能替代实机结论。
- 本轮证据已登记 docs/42 §65；docs/41 未改（没有产品实施变化）。
  矩阵跑完后按 §17.2 的 C 档要求补全未验边界与最终结果。
- 没有产品代码改动，本轮不递增版本、不出包。

## 11. 变更记录

| 日期 | 变更 |
|---|---|
| 2026-12-03 | 建立测试台；跑通 `smoke` 与 `cli-inplace-idx1`（含目标盘独立启动）；因宿主需重装暂停 |
