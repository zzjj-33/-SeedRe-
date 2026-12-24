# SeedRe Wizard

Unofficial local build 1.0.1.82, based on the published source for [v1.0.1.81](https://github.com/zzjj-33/-SeedRe-/releases/tag/v1.0.1.81).

Choose **Reinstall Windows**, **Restore a backup**, or **Back up your system**. Pick the installation image and destination, or the backup source and save location. Review the summary before continuing. Advanced options stay closed by default. Maintenance and cleanup tools have separate groups.

![English preview with sample data](docs/img/wizard-home-en.png)

## Getting started

- The separate asInvoker demo uses sample data only. Pass `--en` to preview English. The current UI uses the upstream C++17, Win32 and classic Duilib stack.
- The real app requires administrative access. Startup may perform maintenance on existing tasks, boot settings, shortcuts and logs. Installing or restoring can erase the destination partition. Make an independent backup and keep your recovery keys before proceeding.
- Extract the entire folder. Use `SeedRecoverUI.exe` under Windows or `x64\SeedRecoverUI.exe` on 64-bit PE without WOW64. For 32-bit PE use `SeedRecoverUI_x86.exe`. Keep the shared folders and libraries together.
- This build is unsigned. Physical disks, PE, VSS, reboot recovery and firmware operations have not been tested on real hardware. The upstream updater may replace the wizard. No Windows installation image is included.

## Building on Windows

Install Python 3.11+, Git for Windows and both niXman GCC 14.2.0 UCRT toolchains listed in [WIZARD.md](WIZARD.md). From the source directory in PowerShell run `.\build-wizard.ps1 -ToolchainParent C:\Toolchains -Target check`. Use `-Target demo`, `-Target package` or `-Target portable` to build the corresponding app. No upload is performed.

[中文](README.md) · [MIT license](LICENSE) · [Third-party notices](THIRD_PARTY_LICENSES.txt)
