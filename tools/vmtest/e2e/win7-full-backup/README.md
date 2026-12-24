# Win7 x86 整机热备测试（可继承驱动）

> 2026-12-09 夜间测试资产，验证产品在真实 Win7 x86 guest 中的
> `backup`（整机、VSS）+ `verify` 路径。

## 前置

- `temp/bench/win7-e2e/fixtures/win7-x86.qcow2`：带 `C:\zj` 产品载荷的
  Win7 x86 测试 guest。
- `temp/bench/win7-e2e/fixtures/backup-template.vhd`：20 GB ZJBACKUP 盘。
- `temp/bench/esd-e2e/fixtures/data.vhd`：ZJDATA 盘（放场景脚本）。
- QEMU/WHPX；测试盘不要被其它 QEMU 占用。

## 运行

```powershell
$env:ZJ_ACCEL='whpx'
python tools\vmtest\e2e\win7-full-backup\win7_full_backup.py
```

脚本会创建 guest 覆盖层和 20 GB 备份盘，启动 Win7，运行：

```bat
C:\zj\SeedRecover.exe backup --dest %BK%\win7-full.zjb --compress fast --yes
C:\zj\SeedRecover.exe verify --image %BK%\win7-full.zjb
```

## 2026-12-09 实测

- `BACKUP_RC=0`，`VERIFY_RC=0`。
- `win7-full.zjb` **955,153,559 B**，备份耗时 **4:21**。
- 测试 guest 是精简 Win7 基线（约 1 GB 数据），体积小不代表备份截断。
- 现场：`temp/bench/win7-e2e/runs/win7-full-backup-x86/`；
  结果：`temp/bench/win7-e2e/win7-full-backup-results.json`；
  说明：`temp/bench/win7-e2e/results.md` 2.24。

## 边界

- 这是整机热备（运行中 C:），不是冷备；Win7 x86 冷备未跑。
- 测试 guest 是精简基线，不代表完整 Win7 安装的体积/耗时。
- 驱动依赖 `temp/bench` 的 QEMU/VHD 辅助；迁移时保持 `ZJ_BENCH`/
  `ZJ_BENCH_WIN7`/`ZJ_RUNS` 可覆盖。
