# 冷备（重启后备份）生产路径回归

> 继承自 2026-12-08 的临时测试台，已纳入 `tools/vmtest/e2e/cold-backup`。
> 不是 `make check` 的单元测试；它验证真实 Windows 客户机的
> `StageColdBackup` → 救援层冷备 → 返回 Windows 整链。

## 前置

- 仓库根已构建 `build/libapp.a`（`make all` 或 `make check`）。
- `temp/bench/esd-e2e/fixtures/data.vhd`、`guest-base.qcow2` 存在。
- `temp/bench/win7-e2e/runs/win10-backup/backup.vhd` 已有一份 `hot.zjb`
  （复用为 ZJBACKUP 目标盘）。
- QEMU/WHPX 可用；宿主无其它 QEMU 占用这些 VHD。

## 构建客户机探针

```bat
build-cold-stage-probe.cmd
```

产物 `build/cold_stage_probe.exe`。把探针复制到数据盘根（`data.vhd` 的
`ZJDATA` 分区）：

```powershell
# 在仓库根；先确保 data.vhd 未被 QEMU 占用
$di = Mount-DiskImage -ImagePath temp\bench\esd-e2e\fixtures\data.vhd -PassThru
Start-Sleep 1
$v = ($di | Get-Disk | Get-Partition | Get-Volume | ? FileSystemLabel -eq 'ZJDATA')
Copy-Item build\cold_stage_probe.exe "$($v.DriveLetter):\cold_stage_probe.exe" -Force
Dismount-DiskImage -ImagePath temp\bench\esd-e2e\fixtures\data.vhd
```

## 运行

```powershell
$env:ZJ_ACCEL='whpx'
python tools\vmtest\e2e\cold-backup\cold_probe.py
```

脚本会：

1. 启动 Win10 客户机，运行 `C:\zj65\cold_stage_probe.exe E:\cold.wim`
   （先复制数据盘 `zj` 到 `C:\zj65`，保证 `bootfiles`/skin 齐全）；
2. 探针调用生产 `StageColdBackup`，成功后 `shutdown /r /t 8`；
3. QMP 观察两次 RESET（进救援层、返回 Windows）；
4. 在 `ZJBACKUP:\cold.wim` 检查镜像，并用 `images`/`verify` 复核。

## 2026-12-08 实测

- `cold backup staged: source=C: dest=E:\cold.wim`，`rc=0 needReboot=1`；
- +121 s RESET #1、+331 s RESET #2；
- `cold.wim` 2,287,284,873 B；`images` 为 `1 | Backup | 5.03 GB`；
- `SeedRecover.exe verify --image Y:\cold.wim` → `校验通过`，rc=0。

证据：`temp/bench/win7-e2e/runs/win10-cold-probe/` 与
`temp/bench/win7-e2e/cold-probe-results.json`（如本轮运行生成）。

## 边界

- 探针是测试物，不随产品包发布；`StageColdBackup` 仍是产品生产接口。
- 不证明 GUI 原生菜单点击路径；GUI 菜单自动化另见 `cold_gui.ps1`（待完善）。
- 真实机器/慢盘/杀软下的冷备未验。
