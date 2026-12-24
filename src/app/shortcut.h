#pragma once
// 快捷方式创建（IShellLink COM，无 PowerShell）。
#include <string>
#include <vector>

namespace seedrecover {

// 在 folder 目录创建 name.lnk → target targetArgs。
// 成功返回 true（message 含完整路径），失败返回 false。
bool CreateShortcut(const std::wstring& folder, const std::wstring& name,
                    const std::wstring& target, const std::wstring& targetArgs,
                    std::wstring& outPath);

// 删除**两个桌面**（公共桌面 / 当前用户桌面）里指向本程序 exe 的快捷方式。
// 用户 2026-11-14 第 4 条：普通“删除旧系统并自删”只删桌面快捷方式 + 桌面程序，
// 不动 Program Files 安装、日志与 U 盘/光盘副本。exeNames 传文件名（如
// "SeedRecoverUI.exe"），大小写不敏感；返回实际删除数。
int RemoveDesktopShortcutsForExeNames(const std::vector<std::wstring>& exeNames);

// 修复公共桌面/当前用户桌面上指向本程序 UI 的快捷方式：只处理目标文件名
// 为 SeedRecoverUI.exe 的 .lnk；目标或起始位置与当前安装路径不一致时，用当前
// 实际路径重建（2026-12-05 现场：x86 系统还原 x64 后目标误指 Program Files (x86)）。
// 返回修复/新建的快捷方式数。
int RepairDesktopShortcuts(const std::wstring& targetExe,
                           const std::wstring& workingDir, std::string& log);

}  // namespace seedrecover
