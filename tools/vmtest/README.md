# 芥子还原 / SeedRe QEMU 测试台（tools/vmtest）

> 2026-09-09 搭建；2026-09-17 换 Alpine 底座；2026-12-02 迁入 SeedRe，
> QEMU 改为独立自包含目录。
> 环境：MSYS2（`D:\Prog\ProgIDE\msys64`，mtools 等工具）+ QEMU 11.1.1
> （`D:\Prog\ProgIDE\Qemu`，bin/share 自包含）+ Python 3.13。

## 目前验证到哪一步

✅ GRUB4DOS 真实引导链：grldr.mbr → grldr → menu.lst → vmlinuz+initramfs
✅ 救援层（Alpine linux-lts 6.6.142 + 自写 `/init`）：控制台**有输出**（VGA/串口都行），
   存储驱动覆盖 SATA/AHCI/NVMe/UFS/MMC/各厂商 HBA/虚拟化（PIT-044~048）
✅ **普通还原演练**（`mk-drill.py` + `run-drill.ps1`）：找日志 → 找镜像 → mkntfs 快格 →
   wimlib apply → bootfix → 写微软引导区 → reboot；2026-12-02 在 SeedRe 工作区重跑，
   11/11 断言 PASS（含 ESP/EA 子镜像、B 引擎清理、reparse 预检）。
✅ **冷备份救援层演练**（`run-backup-drill.ps1`）：2026-12-02 `overwrite`/`reject`/
   `dest-identity` 三种模式 PASS（覆盖/拒绝/目标身份、`pagefile.sys` 排除、无
   `.zjtmp`/`.zjold.*` 残留）。
🟡 A 引擎 swap / 返回旧系统 / 自动回退 / A/B GUI E2E：脚本已迁入，本次未重跑；
   身份故障烟测 `identity-fault-smoke.py` 已 PASS。历史结果见 `docs/07`。

## 快速开始（普通还原演练）

```powershell
cd D:\Prog\_Project\SeedRe\tools\vmtest
D:\Prog\ProgIDE\Python\Python313\python.exe mk-drill.py
powershell -NoProfile -ExecutionPolicy Bypass -File run-drill.ps1 -Secs 220
```

成功标志：QEMU 自行退出（`-no-reboot`），`run-drill.ps1` 输出全部 PASS；
完整 `-nographic` 日志在 `logs/drill-*.log`。

`base/drill.raw` 布局（512B 扇区）：sda1 2048..206847（FAT32 引导链，兼作假 ESP）、
sda2 206848..1606847（**还原靶子**，故意先用 FAT32 格式化 → 走 mkntfs 路径）、
sda3 1606848..（FAT32，放 `images/test.wim` + `restore-task.conf`）。

## 其他演练

先按对应变量重建盘，再运行脚本；盘不重建就沿用现有 `base/drill.raw`。

| 目的 | 建盘变量 | 运行 |
|---|---|---|
| A 引擎 swap + ESP/EA | `ZJ_DRILL_ENGINE=swap` | `run-swap-drill.ps1` |
| 返回旧系统 | `ZJ_DRILL_UNDO=1` | `run-undo-drill.ps1` |
| 返回旧系统（中断续做） | `ZJ_DRILL_UNDORESUME=1` | `run-undo-drill.ps1 -Resume` |
| 镜像缺失自动回退 | `ZJ_DRILL_AUTORECOVER=1` | `run-autorecover-drill.ps1` |
| reparse 预检 | `ZJ_DRILL_REPARSE=cert\|stale\|oldcert\|reject` | `run-drill.ps1`（同时设 `ZJ_EXPECT_REPARSE`） |
| EFS 预检 | `ZJ_DRILL_EFS=1` | `run-drill.ps1`（同时设 `ZJ_EXPECT_EFS=observe\|reject`） |
| swap 大规模文件树 | `ZJ_DRILL_ENGINE=swap` + `ZJ_DRILL_BULK=N` | `run-swap-drill.ps1` |
| 目标身份故障 | 无需建盘 | `identity-fault-smoke.py` |
| 冷备份覆盖/拒绝/目标身份 | `ZJ_DRILL_BACKUP=reject\|overwrite\|dest-identity` | `run-backup-drill.ps1 -Mode <mode>`（脚本自行重建盘） |
| 主界面运行时校验 | 无需建盘 | `run-ui-check.ps1`（实际启动 GUI，25 项像素/颜色断言） |
| 全自动功能门禁 | 无需建盘 | `run-functional-check.ps1`（make check + 双 UI + 普通还原 + 冷备三模式） |
| A/B swap GUI E2E | `mk-dual.py`（21GiB） | `e2e/auto-a.ps1` / `e2e/auto-b.ps1` |
| 冷备（重启后备份）生产路径 | 真实 Win10 客户机 + ZJBACKUP VHD | `e2e/cold-backup/cold_probe.py`（见同目录 README） |
| Win7 x86 整机热备 | 真实 Win7 x86 guest + ZJBACKUP VHD | `e2e/win7-full-backup/win7_full_backup.py`（见同目录 README） |
| Win7 x86 冷备（重启后备份） | 真实 Win7 x86 guest + x86 探针 + ZJBACKUP VHD | `e2e/win7-cold-backup/win7_cold_backup.py`（见同目录 README） |

PowerShell 示例：

```powershell
$env:ZJ_DRILL_ENGINE = 'swap'
D:\Prog\ProgIDE\Python\Python313\python.exe mk-drill.py
powershell -NoProfile -ExecutionPolicy Bypass -File run-swap-drill.ps1
```

`run-drill.ps1` 的断言由环境变量选择：`ZJ_EXPECT_REPARSE`（默认 `scan`）和
`ZJ_EXPECT_EFS`（默认 `observe`）。`ZJ_DRILL_REPARSE=reject` 需要先一次性构建
`drill-images/reparse-test.wim`；`ZJ_DRILL_EFS=1` 需要 `drill-images/efs-test.wim`
（构建命令见 `mk-drill.py` 文件头）。

### 冷备份救援层演练（2026-12-02）

`run-backup-drill.ps1` 覆盖 `action=backup` 的救援层分支，两跳同一块盘：

1. 第一跳菜单带 `zjsetup=4`：`setup-swap.sh` 把 sda2 格成 NTFS，放
   `Windows/System32/ntoskrnl.exe`、`Users/TestUser/Documents/note.txt` 和根
   `pagefile.sys`（后者必须被 `[ExclusionList]` 排除）。
2. 第二跳按契约采集 sda2 → sda3 的 `images/test.wim`。sda3 在 mk-drill 时已放
   同名镜像，因此三种分支都可到达：

| `-Mode` | 契约 | 期望 |
|---|---|---|
| `overwrite` | `backup_overwrite=1` | 旧镜像被替换；新 WIM 可读、源文件内容正确、`pagefile.sys` 不在；无 `.zjtmp`/`.zjold.*` 残留 |
| `reject` | `backup_overwrite=0` + 同名镜像已存在 | `STEP=backup-target-exists`、rc=1；旧镜像字节不变；无 `.zjtmp` |
| `dest-identity` | `image_part_offset` 故意错 512 字节 | `STEP=backup-dest-identity`、rc=1；不写目标分区 |

脚本用日志标记（`setup done (mode=4)`、`backup image committed`、
`recover decision ... STEP=...`）推进，不靠固定长 sleep。2GB 演练盘没有
≥2GiB 的空闲分区，救援层按设计不写目标/镜像分区，因此 `SeedRecover-status.txt`
回执在本演练里不可用；失败步骤从控制台 `STEP=` 断言。

> 未验：真实 `.zjold.$$` 的 `mv` 失败/磁盘满回滚未注入；Windows 侧冷备取消、
> BCD 武装前后取消、真实 NTFS/机械盘/PE 仍未在本演练覆盖。

### 主界面运行时校验（2026-12-02）

`run-ui-check.ps1` 启动真实 GUI（默认 `dist\SeedRecover-Portable.exe`），
用 `PrintWindow` 截图后做 25 项像素断言，不再依赖人工看图：

- 客户端尺寸按当前 DPI 计算（192 DPI → 1500×824）；
- 上/左/右/下最外圈 1px 黑色；顶部内侧第一行已是顶栏内容，没有第二条
  2px 浅色内边；
- 页签背后是一枚整段灰色椭圆 `SegHost`，同时包住两枚 Tab；
- 第二步蓝块从标题下方 `y=390` 开始，不再覆盖「系统安装位置」标题；
- 上方/下方 30px 装饰条分别与 `skin/top-band.png` / `skin/bottom-band.png`
  的实际像素匹配，确认不是旧 23px 图或旧顶栏窄条；
- 状态文字与论坛链接均为 `#4A7B8B`、同一行，状态文字顶部在 782 附近
  （200%），对应 30px 上下装饰条布局；
- 「浏览」「搜索」按钮右侧留白亮度 ≥240，确认没有阴影；
- 点击「系统>文件」切换后，`esd(慢)` 的 `#244E61` 文字高度与「浏览系统
  镜像」一致（26px vs 26px）；
- 静默/同时备份ESP/不限速 三个文字的顶/底边差 ≤2px。

证据写到 `temp/evidence/ui-check-<stamp>/`（`restore.png`、`backup.png`、
`verify.txt`）。全部通过时退出码 0。

### 一键功能门禁

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File tools\vmtest\run-functional-check.ps1
```

依次执行 `make check`、源码构建 UI 校验、打包 GUI UI 校验、普通还原演练、
冷备 `overwrite/reject/dest-identity` 三模式，最后重建默认 `drill.raw`。
每步日志与汇总在 `temp/evidence/functional-check-<stamp>/`；全部通过退出码 0。

> 坑：`restore-task.conf` 的 `target_offset` 是**字节**（`target_part_offset` 同理）。
> 早期 mk-drill 注入的是扇区号，导致 `mkntfs --partition-start` 写成 404，
> 引导代码按错误绝对偏移读盘 → 演练根本验证不了引导。已修。

> QEMU 盘必须带固定序列号 `QEMU-DRILL-0001`（`run-drill.ps1` 用
> `-drive if=none` + `-device ide-hd,serial=...` 传入）。契约里的
> `target_disk_serial` 与真实盘不一致时，救援层会按设计拒绝写入。

## 截屏 / 读屏（GUI、BIOS、引导代码阶段）

内核无输出的老问题已随 Alpine 底座消失，但 BIOS/GRUB/PBR 这些阶段仍然只能靠屏幕。
两种手段（都走 `-monitor tcp:127.0.0.1:<port>,server,nowait`）：

```python
# 1) 抓图（PPM → 自己转 PNG；本机没有 PIL）
f.write(b'screendump base/shot.ppm\n')
# 2) 读文本：把 VGA 文本缓冲（0xB8000, 80x25x2B）直接落盘再解析
f.write(b'memsave 0xb8000 4000 base/vga-text.bin\n')
```

> **不要用 `xp /4000cb 0xb8000`**：monitor 会逐字符回显命令行，输出里混杂大量
> 转义序列，解析不可靠（踩过）。`memsave` 干净可靠。
> 也不要指望 PIL：本机 Python 没有，转 PNG 用手写 zlib+struct。

## 目录

```
base/drill.raw        2GB 还原演练盘（mk-drill.py 生成；测试产物，不入库）
base/alpine-stage/    Alpine 根（含 ntfs-3g/mkfs.ntfs 符号链接）
base/bootfix/         演练用的假 bootfix（bootmgr/BCD/fonts）
drill-images/         演练镜像（test.wim 正常流程）
drill-src/            演练源树（EA 样例等）
logs/                 每次 QEMU 启动的 -nographic 全量输出
mk-drill.py           重建演练盘（block/swap/undo/autorecover/reparse/EFS）
mk-dual.py            重建 A/B swap 双分区盘（21GiB）
run-drill.ps1         普通还原演练
run-swap-drill.ps1    A 引擎 swap + ESP/EA 子镜像
run-undo-drill.ps1    返回旧系统 / 中断续做
run-autorecover-drill.ps1  镜像缺失自动回退
run-backup-drill.ps1  冷备份覆盖/拒绝/目标身份（两跳）
run-ui-check.ps1     主界面运行时像素断言（25 项）
run-functional-check.ps1 一键功能门禁（make check + 双 UI + QEMU 演练）
run-dual-qemu.ps1     A/B E2E 单次 QEMU 启动器（start/wait/kill）
identity-fault-smoke.py    目标热拔 / 克隆 GPT 身份烟测
e2e/                  A/B GUI 端到端（auto-a/auto-b + 注入/检查）
build-alpine-initramfs.py  从 Alpine apk 组装 vmlinuz+initramfs（纯 Windows）
media/                GUI 自动化用 ISO（mk-iso.ps1 生成）
dl/                   下载的 Alpine 包（缓存，不入库）
```

## 已归档

`docs/archive/graveyard/tools/vmtest/` 保存旧脚本（`mk-drill.sh`、`pbr-probe.py`、
`mk-testdisk.sh`、`uefi-*.ps1` 等）。UEFI/OVMF 自动回归当前**不在**活动测试树，
不要按旧说明假设这些脚本存在。历史 PBR 探针结论仍可在 docs/25 PIT-052/053 查阅。

## 历史坑位

见 `AGENTS.md` PIT-013~014（BG-Rescue 旧底座，已作废）、PIT-020/021（分区表顺序、
cpio newc 头字段）、PIT-044~048（Alpine 底座）、PIT-049~053（NTFS 引导区）、
PIT-055（NVMe 卡顿）、PIT-056/057（注册表事务日志、半截镜像）、PIT-058/059（部署布局）、
PIT-060/061（UEFI 固件启动项、UEFI 黑屏）。
