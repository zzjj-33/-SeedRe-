// 备份/还原请求的**参数前置校验**（B9 下沉切片）。
//
// 现状盘点（为什么不搬更多）：
//   · 目标分区/空间/文件系统判据已经在 app 层 —— `CanRestoreInPlace`、
//     `CheckRestoreSpace`、`QuerySwapSpace`（ops_space.cpp）与备份侧的
//     FAT32/4GB/空间预检（ops_backup.cpp）。GUI 不再重复实现，无需搬家。
//   · GUI 的备份源解析、格式选择与口令缓存策略放在这里独立测试；
//     磁盘操作、镜像读取和对话框仍由各自的业务层/界面层负责。
#pragma once

#include <cstddef>
#include <string>
#include <vector>

namespace seedrecover {

struct PartitionInfo;
// Compact shared confirmation header. Uses the actual selected image/index/part.
std::wstring RestoreOperationSummary(const PartitionInfo& target,
                                     const std::wstring& image, int index);

// WIM 元数据 <WINDOWS><ARCH>：0=x86、5=ARM、6=IA64、9=x64、12=ARM64。
// 返回 false 也覆盖“未知”（arch < 0）；调用方须先确认字段存在。
bool WimArchIs64(int arch);
// 32 位 Windows 7（major.minor = 6.1）不能从 GPT 磁盘启动（Legacy/BIOS 也一样），
// 还原后可能蓝屏或无法开机。只用于界面警告，不阻断；未知/非 Win7 一律 false。
bool IsWin7X86Image(int osMajor, int osMinor, bool is64);

// 只使用明确选中且具有单字母盘符的分区，返回 X:/；无选择/无盘符一律为空。
// 备份按钮、增量菜单与真正起任务的入口共用，禁止失败时回退 C:/。
std::wstring BackupSourceRoot(const std::vector<PartitionInfo>& parts,
                              int selectedIndex);

// 路径后缀决定容器格式；.wim 的中/快两档必须保留用户已有选择。
// 返回值与 GUI 格式下拉一致：0=ESD，1=WIM 中，2=WIM 快。
int BackupFormatForPath(const std::wstring& path, int currentFormat);

// 元数据读取成功且确有子镜像才保留口令；失败返回空以清理进程缓存。
// 只决定缓存结果，不自动重试或弹框，重试必须来自用户重新选择镜像。
std::wstring ImagePasswordToCache(const std::wstring& password,
                                  int metadataResult, std::size_t imageCount);

// 路径是否"像镜像文件"（以 .wim/.esd/.swm/.zje 结尾，忽略大小写）。
// 纯字符串判定：手写比较，不引 locale（避免 <cwctype> 依赖）。
bool LooksLikeImagePath(const std::wstring& path);

// 镜像路径是否"值得尝试打开"。
// ⚠️ 不要只用 GetFileAttributesW 预筛：GUI 带 requireAdministrator 清单（提权进程），
// 受 UAC 会话隔离影响，提权后的登录会话对 UNC 路径（\\server\share\...）常拿不到属性
// → 返回 INVALID → 以前直接跳过 LoadWimImages → 主按钮一直灰且无任何报错。
// 规则：能拿到属性时，目录一律不算；拿不到属性时，只要"像镜像"就交给 wimlib 去开。
bool ImagePathReady(const std::wstring& path);

}  // namespace seedrecover
