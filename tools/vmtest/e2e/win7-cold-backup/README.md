# Win7 x86 冷备测试（StageColdBackup，可继承驱动）

> 2026-12-09 夜间测试资产，验证产品在真实 Win7 x86 guest 中调用生产
> `StageColdBackup`，重启进救援层完成冷备，再回 Windows；`cold.wim`
> 由产品 `verify` 校验。

## 构建 x86 探针

`cold_stage_probe.cpp` 在 `tools/vmtest/e2e/cold-backup/`。x86 探针必须
链接 **build-x86/libapp.a** 和 **third_party/wimlib/x86/libwim-15.dll**：

```powershell
$env:Path = 'D:\Prog\ProgIDE\mingw32\bin;' + $env:Path
Set-Location <repo>
& 'D:\Prog\ProgIDE\mingw32\bin\i686-w64-mingw32-g++.exe' `
  -O2 -std=c++17 -D_WIN32_WINNT=0x0601 -DUNICODE -D_UNICODE `
  -I third_party\wimlib -I src `
  tools\vmtest\e2e\cold-backup\cold_stage_probe.cpp build-x86\libapp.a `
  -o build\cold_stage_probe_x86.exe -static -mconsole -s -municode `
  -L third_party\wimlib\x86 -l:libwim-15.dll `
  -ladvapi32 -lole32 -loleaut32 -lwbemuuid -lshell32 -luuid -lgdi32 `
  -lntdll -lversion -lbcrypt
```

`build-x86/libapp.a` 由 `mingw32-make ARCH=x86 ...` 生成；本次复用
2026-12-08 的 x86 构建产物。

## 前置

- `temp/bench/win7-e2e/fixtures/win7-x86.qcow2`（带 `C:\zj` 产品载荷）。
- `temp/bench/win7-e2e/fixtures/backup-template.vhd`（20 GB ZJBACKUP）。
- `temp/bench/esd-e2e/fixtures/data.vhd`（ZJDATA，放场景 + x86 探针）。
- 数据盘的 `zj` 必须是 **x86** `libwim-15.dll`（531,470 B），否则 x86
  探针会以 `0xC000035A` 之类的加载错误退出。

## 运行

```powershell
$env:ZJ_ACCEL='whpx'
python tools\vmtest\e2e\win7-cold-backup\win7_cold_backup.py
```

## 2026-12-09 实测

- 探针：`StageColdBackup rc=0 needReboot=1`；任务契约、BCD 导出、
  BIOS 启动项成功。
- QMP 三次 RESET：+90 s（guest 启动）、+169 s（进救援层）、+327 s
  （回 Windows）。
- 救援层截图 `shots/f008_0241s.png`：`action=backup: cold image capture`、
  `Writing the image, please wait...`。
- `cold.wim` **1,076,942,677 B**；`SeedRecover.exe verify` 通过
  （rc=0，23 s）。
- 现场：`temp/bench/win7-e2e/runs/win7-cold-backup-x86/`；
  结果：`temp/bench/win7-e2e/win7-cold-backup-results.json`；
  说明：`temp/bench/win7-e2e/results.md` 2.25。

## 边界

- 测试 guest 是精简 Win7 基线（约 1 GB 数据），体积小不代表截断。
- 冷备是“重启后备份”，不是运行中热备；热备见同目录
  `win7-full-backup/`。
- 真实机器/杀软/慢盘下的冷备未验。
