# 芥子还原 · 向导版 1.0.1.82

本地非官方定制，基于上游 [v1.0.1.81](https://github.com/zzjj-33/-SeedRe-/releases/tag/v1.0.1.81) 的发布附件 `SeedRe-1.0.1.81-source.zip`。附件 SHA-256 为 `3d625f4ec970d5885af8d883e2423a2be07a76bd287957bdb1d1f6edb6dc4aa7`。内部构建号从 81 递增到 82，未提交或发布至上游。保留原作者版权和组件许可。

想试界面可直接用独立演示版。实际环境请先阅读[使用说明](resources/README.txt)。实用版启动时会请求管理员权限，原有启动流程可能清理运行残留、收集诊断、修复快捷方式、同步启动项名称或维护已有恢复菜单。请勿用它代替纯演示。

## 页面和代码

| 位置 | 作用 |
| --- | --- |
| [skin/main.xml](skin/main.xml) | 首页、侧栏、步骤、工具、设置、进度和结果的控件树 |
| [wizard.h](src/gui/wizard.h) | 任务顺序、状态转换、能否继续、路径规则 |
| [wizard_view.cpp](src/gui/wizard_view.cpp) | 标题、说明、工具分组、按钮状态和核对摘要 |
| [wizard_paint.cpp](src/gui/wizard_paint.cpp)、[ui_skin.cpp](src/gui/ui_skin.cpp) | 矢量图标、分区容量、控件、键盘焦点和字体 |
| [main_form_ui.cpp](src/gui/main_form_ui.cpp)、[main_form_notice.cpp](src/gui/main_form_notice.cpp) | 从控件同步状态、校验、响应点击和执行分派 |
| [main_form_image.cpp](src/gui/main_form_image.cpp)、[main_form_restore.cpp](src/gui/main_form_restore.cpp)、[main_form_backup.cpp](src/gui/main_form_backup.cpp) | 沿用镜像解析、恢复与备份的实际业务入口 |
| [wizard_preview.cpp](tests/wizard_preview.cpp) | 仅样本数据的独立演示，免提权，主界面和词典内嵌 |
| [wizard_live.cpp](tests/wizard_live.cpp)、[wizard_native.cpp](tests/wizard_native.cpp) | 生产控件与临时 WIM 回归。替换真实启动、禁止实际执行 |
| [ui-design.md](docs/ui-design.md)、[验收记录](docs/42-整改验收与观察清单.md) | 定制设计、测试结果和未覆盖场景 |

程序使用原 C++17、Win32、经典 Duilib 和 GDI+，继续动态加载 wimlib。工具从旧的长菜单迁到五个分组和当前任务的高级选项。Windows 文件选择框、系统消息框和少量动态子菜单仍为原生控件。这个改版覆盖 Windows 和 PE 里的图形前端，内置 Linux 救援环境的启动画面和命令行交互保持原样。

## 在 Windows 上构建

1. 将源码完整解压到本地工作目录，建议使用短路径，保留目录结构。使用 64 位 Windows、PowerShell、Git for Windows、Python 3.11 或以上版本。已用 Python 3.14 验证。脚本会自动查找 Python 启动器和 Git，也可指定 `-Python` 和 `-GitBin`。
2. 在 [niXman 的 14.2.0-rt_v12-rev0 发布页](https://github.com/niXman/mingw-builds-binaries/releases/tag/14.2.0-rt_v12-rev0) 取得以下两份 MinGW-w64 工具链。它们与项目 CI 的选择一致。解压后应有 `C:\Toolchains\mingw64\bin` 和 `C:\Toolchains\mingw32\bin`。工具链目录不要含空格或命令行特殊符号。
   - `x86_64-14.2.0-release-posix-seh-ucrt-rt_v12-rev0.7z`
   - `i686-14.2.0-release-posix-dwarf-ucrt-rt_v12-rev0.7z`
3. 在源码根目录打开 PowerShell，按需选择命令。也可将 `MINGW64` 和 `MINGW32` 分别指向两套工具链目录，省略 `-ToolchainParent`。

```powershell
.\build-wizard.ps1 -ToolchainParent C:\Toolchains -Target demo
.\build-wizard.ps1 -ToolchainParent C:\Toolchains -Target ui-test
.\build-wizard.ps1 -ToolchainParent C:\Toolchains -Target check
.\build-wizard.ps1 -ToolchainParent C:\Toolchains -Target check -Arch x86
.\build-wizard.ps1 -ToolchainParent C:\Toolchains -Target package
.\build-wizard.ps1 -ToolchainParent C:\Toolchains -Target portable
```

- `demo` 生成 `build\SeedRe-Demo.exe`。加 `-Arch x86` 时在 `build-x86`。启动演示时可传 `--en` 预览英文。演示使用系统 UCRT，推荐在 Windows 10 或 11 上试。
- `ui-test` 使用生产窗口和临时两版本 WIM，结果写入 `temp\evidence`。完整 `check` 还会跑命令行、保护逻辑、资源、脚本和语言检查。请在独立的构建目录运行，保留 `dist` 作为生成目录，切勿放入自己的镜像和日志。
- `package` 组装 `dist` 下的双架构文件夹。完整解压版保留原有目录及依赖。默认启动器为 x86。无 WOW64 的 x64 PE 直接运行 `x64\SeedRecoverUI.exe`。
- `portable` 生成 `dist\SeedRecover-Portable.exe` 和命令行版。脚本只在本地打包与测试，不上传。其内部的上游发布辅助文件供开发参考，不要作为本定制版的在线更新清单。
- `REUSE_RESCUE=1` 从发布包里复用救援内核和 initramfs，通过 [repack-rescue.py](tools/repack-rescue.py) 对照关键成员，按需更新构建标记、清理助手并验证归档。若改动救援脚本或底层系统，请改用上游完整重建流程并复测。见 [构建与许可](docs/06-构建发布与许可合规.md)。
- 中英文界面新增词条后运行 `python tools/i18n-wrap.py --skeleton`，补齐 `tools/i18n-en.py` 后执行 `python tools/i18n-wrap.py --gen-lang`、`python tools/check-i18n.py` 和 `python tools/check-widths.py`。

## 复核注意事项

1. 在没有真实分区的测试中，核对按钮必须在文件、分区和确认三项有效时才允许继续。改设置、换任务、重载 DPI 或重新枚举分区后重新核对。
2. 使用临时文件确认追加、取消和提取。检查启动入口和清空磁盘时只验证控件、确认逻辑及取消路径。演示不会读写实际分区，不能据此判断引导是否可用。
3. PE 真机、实际备份与恢复、旧系统切换、分区、VSS、BitLocker、固件和重启链仍需在可丢弃的测试环境单独验证。文件哈希用于检查完整性，未提供代码签名。

[上游代码许可](LICENSE) · [第三方声明](THIRD_PARTY_LICENSES.txt) · [变更记录](CHANGELOG.md)
