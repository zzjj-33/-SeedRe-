SeedRe Wizard 1.0.1.82 | Unofficial local customization of v1.0.1.81

See WIZARD.md for build instructions and verification boundaries.
See resources/README.txt for the Chinese user guide.
No private keys, logs, compiler downloads, live disk images or output directories are needed.

PowerShell from this source directory, after installing prerequisites
  .\build-wizard.ps1 -ToolchainParent C:\Toolchains -Target check
  .\build-wizard.ps1 -ToolchainParent C:\Toolchains -Target demo
  .\build-wizard.ps1 -ToolchainParent C:\Toolchains -Target portable

The demo uses sample data. The production app can modify partitions and boot settings.
The source distribution includes the upstream license and third-party notices.
