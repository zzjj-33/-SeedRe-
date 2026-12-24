# 引导设计（BIOS / UEFI / Secure Boot）

> 文档类别：当前专题资料。承接AGENTS原§7成熟SOP；用户规则仍在AGENTS §7/11/17.10。
> 分层备注：过去“Ubuntu签名链、三个文件技术上均只能根、单次启动必回Windows”等说法不再执行。
> Debian资产版本/复核来源见docs/45；真实启动验收仅查docs/42，不在本文复制通过状态。

## 1. 文件职责与中文目录

| 用途 | 位置/处理 |
|---|---|
| 软件家与资源原件 | 优先可保留的非目标本地位置；允许中文，不改用户文件夹名 |
| BIOS开机副本 | 本次部署分区根grldr/grldr.mbr/menu.lst + ZJRESTORE/boot，保持已支持路径 |
| UEFI/Secure Boot副本 | 本次强身份确认ESP的EFI/ZJRESTORE |
| 任务/旧树标记 | 本次目标根发现文件及~new/~old内状态，标记不代替分区身份 |

数据分区不是第二块物理盘。现有BIOS部署仍在本次目标，未实施整条链迁移；
中文软件目录可用于Windows/UTF-8交接，不宣称GRUB能直接读取任意中文/空格深目录。
仅有目标分区保留现有兜底，不能为了整洁新增必须数据盘的限制。
如果将来迁BIOS部署，需同步所有消费者、清理和旧任务；不能覆盖第三方根文件。
软件原EXE、缓存AppDir、SettleHome后的家、日志家和启动副本不是一个目录。

## 2. 成熟启动链与命令


**原理**：Windows `bootmgr` 只能加载 osloader 或 bootsector，**无法直接引导 Linux 内核**，必须经 GRUB4DOS 中转。

**链路**：`BIOS → MBR → bootmgr → [BCD「实模式启动扇区」→ <部署分区>:\grldr.mbr] → \grldr → \menu.lst → kernel vmlinuz + initrd initramfs → restore.sh`

**B 引擎目标分区准备与引导补全（PIT-051 / PIT-053；A 引擎不走此格式化/apply 流程）**：`zjrestore-lite.sh` 默认 **mkntfs 快速格式化**目标分区（默认模式 `ZJ_TARGET_MODE=format`），然后 apply 主镜像，再保证目标分区**能启动 Windows**：
① 写**完整**的微软 NTFS 引导区——**两个 blob 缺一不可**：`bootfiles/ntfs-boot-code.bin`（426B，扇区 0 的 0x54..0x1FD）+ `bootfiles/ntfs-boot-cont.bin`（4096B，扇区 1..8）；并保证 `mkntfs --partition-start` = 分区真实起始 LBA（= 契约 `target_part_offset`/512，写入 BPB 0x1C 隐藏扇区数），否则引导代码会按错误绝对偏移读盘；
② 把 `bootfix/`（当前用随包 BIOS BCD 模板与目标/兜底 bootmgr 组装，**不是活动 store 的导出备份**）`cp` 进目标分区，补上常缺的 `C:\Boot\BCD`（不能用 wimlib 卷模式覆盖已有文件，见 PIT-008）。
磁盘 MBR 不动（我们只格式化分区）。`ZJ_TARGET_MODE=keep` 保留旧行为（保留原 NTFS 只清空），仅作对比/兜底。

**BCD 五命令（原样复制）**：

```cmd
bcdedit /create {GUID} /d "一键还原恢复环境" /application bootsector
bcdedit /set {GUID} device partition=D:
bcdedit /set {GUID} path \grldr.mbr
bcdedit /displayorder {GUID} /addlast
bcdedit /bootsequence {GUID}
```

> 当前 BIOS 成熟布局（PIT-058/059）：`grldr` / `grldr.mbr` / `menu.lst` 位于**部署分区根目录**并标隐藏+系统；内核/initramfs 位于 `<部署分区>:\ZJRESTORE\boot`。
> 当前安装选择本次目标分区，不把早期“必须数据盘”记录当现行策略。`grldr` 的根目录搜索是技术限制，三件套根目录是本项目已验证约定，不宣称三者技术上均只能根目录。
> 软件资源原件与日志位置不等于重启部署位置；日志按 §10。数据盘软件家优先提案尚未改动此链路。

`InstallAsync` 六步（PIT-059：部署到**目标分区**，不再动数据盘）：定位目标分区 → 建 `<目标>\ZJRESTORE\` → 复制 vmlinuz/initramfs/restore.sh 到 `ZJRESTORE\boot|scripts`（bootfix 也生成到 `ZJRESTORE\bootfix`）→ 部署 `<目标>\grldr.mbr` + `<目标>\grldr`（根目录）→ 生成 `<目标>\menu.lst`（根目录）→ 建 BCD 条目（`device partition=<目标盘>:`）→ `/bootsequence`。

`NeedsInstall` 四项缺一不可：`ZJRESTORE 目录` + `<系统盘>\grldr.mbr` + `<系统盘>\menu.lst` + `BCD 条目存在`。

**诊断日志与清理**：当前日志归宿唯一按 AGENTS §10 的 `LogBaseDir()`，成功也保留。PIT-104 的早期 `exeDir` 说明已被 PIT-150 收敛；软件在目标/只读位置时按已实现的安全搬迁/回退规则处理，不以原 EXE 位置推断当前资源源、日志家或部署位置。
**还原成功后**：B 引擎格式化会使目标盘原救援文件与引导期日志消失；A 引擎改名交换不格式化，按交换/清理规则处理，不能套用“自然消失”。Linux 侧仍可能清理非目标盘的历史部署文件（不碰软件目录日志/镜像），未来布局迁移必须同步此处。**失败时**：保留日志用于排错；目标根的引导期日志不能单独证明当前任务状态。

**条目存在性判定（唯一正确做法）**：`bcdedit /enum {GUID}`，看输出是否**回显该 GUID**（存在约 200 字节，不存在约 15 字节"没有匹配的对象"；**两者退出码都是 0**）。GUID 是 ASCII，不受编码影响。

**PowerShell 提醒**：标识符必须加引号（`bcdedit /enum '{GUID}'`），因 PS 把 `{}` 当脚本块；C++ 的 `CreateProcessW` 直接传参，无此问题。

**安全**：`/bootsequence` 是单次启动；实际退场仍须验证。修改前备份本次实际 store（AGENTS §11），活动库 `/export` 不代替离线库备份。

### UEFI/GPT 分支（方案：内核 EFI stub + 固件启动项 Boot#### 直启，见 PIT-060）

- 普通直启链路：`UEFI → Boot####（NVRAM 固件启动项，FilePathList 直指内核）→ \EFI\ZJRESTORE\vmlinuz-zjrestore.efi (OptionalData=initrd=...) → 救援 init → zjrestore-lite.sh → 重启回 Windows`。不经 bootmgr（bootmgr 的 bootapp 只收 subsystem=16，加载我们的 subsystem=10 内核会 `0xc000007b`），此直启分支不用 GRUB2；Secure Boot 例外使用下文 shim/GRUB 签名链。
- Windows 侧：`IsUefiFirmware()` 判固件；`FindEspPartition()` + `mountvol X: /s` 挂 ESP；`InstallUefiBootEntry()`（`src/boot/uefi.cpp`）把内核+initramfs 放 `<ESP>\EFI\ZJRESTORE\` 并写 `Boot####`（短格式 HardDrive 节点 + FilePath 节点；OptionalData = UTF-16LE 命令行）+ 挂 `BootOrder` 末尾；`bcdboot <目标>:\Windows /s <ESP>: /f UEFI` 修 ESP 引导；`SetUefiBootNext()` 单次启动。
- Linux 侧：`pt_type=gpt` → **跳过 PBR/引导区修复**（ESP 不动）；**成功保留** ESP 上的 `\EFI\ZJRESTORE\`（常驻恢复模块，仅 Windows 侧「删除启动还原」才清）。
- 方式边界：PE/离线目标就地还原不因本次 BIOS/UEFI 会话硬拒绝；暂存交接方式不匹配时 GUI 先说明风险、用户明确确认才继续，CLI 无此确认默认拒绝（`allowBootPathMismatch`）。不把旧 BIOS+GPT 禁令恢复成所有入口的硬限制。
- **Secure Boot 分支**（2026-09-23 起换 **Debian** 链，见 PLAN §11.1）：`IsSecureBootEnabled()` 为真时改走 `固件 → shimx64.efi（**微软双签：CA2011+CA2023**）→ grubx64.efi（**Debian 签名**的 GRUB）→ 我们的内核（Debian 签名）+ initramfs`。选 Debian 的原因：① shim 双签才能在**只信 CA2023 的 2026 新固件**上启动（Ubuntu 目前只有 CA2011 单签）；② 关键存储/HBA 驱动 31/31（Alma 缺 5 项）；③ 内核更小。**不再需要 MOK 注册**（整条链都是发行版签名），也**不用** mmx64/fbx64（那是旧 MOK 备选线的资产）。资产在 `bootfiles/sb/{shimx64.efi,grubx64.efi,grub.cfg}`；回归测试 `tools/vmtest/uefi-ubuntu-smoke.ps1`。
- 相关历史冒烟脚本和结果见 docs/42；实际固件/重启未验项不由早期PASS关闭。ESP/BitLocker规则见AGENTS §11。

---

## 3. 必须结合当前安全规则解释SOP

上述命令的D:是示例，运行中必须取本次确认部署分区，不把字面D:当目标。
实际代码AcquireEspRoot等按本次ESP强身份选库，不凭mountvol /s或首个ESP猜目标；
修改前备份本次实际库，PE允许文件级备份；已有库失败不当“无旧库”。
Windows loader补建→清理→最终双设备/path/systemroot回读；保护第三方菜单与可用默认。
卸载先解除引用→清暂存→清绑定，失败停止；固件/BCD删除后核全部受影响引用，
不能仅凭命令退出码就删载荷或说已可重启。完整规则AGENTS §17.10、覆盖docs/44。

## 4. 救援实现与范围

Debian签名内核/存储模块 + Alpine用户态，自写init/交换/apply，非纯Alpine或Ubuntu旧链。
A引擎不格式化，仅改名交换；B引擎format/keep按契约，“keep文件系统”不等于“keep旧系统”。
NTFS PBR两个blob缺一不可，具体代码按bootfiles资产和生产实现，不照旧博客重造。
救援交互中文按字模/列宽门禁；机器进度、契约/日志不走Tr。说明不意味着所有终端已验。
旧MOK/UKI资产保留作历史，默认不编译分发，不建议只改宏就启用未经验证的新链。
