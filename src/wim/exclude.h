#pragma once
// 捕获排除配置（WimScript.ini 风格 [ExclusionList]），对齐旧原型 ExclusionService。
#include <string>
#include <vector>

namespace seedrecover {

// 默认排除清单（静态文本，含 [ExclusionList] 段头）。抽出来是为了可单元测试。
const char* DefaultExclusionConfig();

// 内置的云同步目录名（供调用方探测"源里是否存在"）。
const std::vector<std::wstring>& CloudFolderNames();

// **纯函数**：默认清单 + 已存在的云同步目录（调用方探测好传进来，便于测试）。
// 重复项只追加一次；返回内容以换行结尾。
std::string BuildExclusionContent(
    const std::vector<std::wstring>& presentCloudFolders);

// 探测源根下实际存在的云同步目录，返回相对路径（不带前导反斜杠）：
//   - 根目录：OneDrive、Dropbox ...
//   - 用户目录：Users\<name>\OneDrive、Users\<name>\Google Drive ...
// 用户目录必须按实际用户名枚举，不能只查源根；否则 C:\Users\<user>\OneDrive
// 会漏排，VSS 快照里的云占位文件读取失败会令整单备份 rc=50（2026-12-07 现场）。
std::vector<std::wstring> FindPresentCloudFolders(const std::wstring& sourceRoot);

// 是否为云占位文件的重解析标签（OneDrive/Google Drive 等“仅在线”文件）。
// VSS 快照只读，云筛选器无法把占位文件水合，读取会返回 c000cf0c/
// c000026e，wimlib 整单 rc=50；捕获时应跳过文件内容，只保留已有本地数据。
bool IsCloudPlaceholderReparseTag(unsigned long tag);

// 解析 wimlib 写流失败后 wimlib-errors.log 的已解码文本，提取可排除的相对
// 路径（以反斜杠开头）。纯函数，便于单测；生产侧由 RunBackup 在 rc=50 后调用。
std::vector<std::wstring> ParseWimlibErrorText(const std::wstring& source,
                                               const std::string& text);

// 生成"默认排除 + 源内已存在的云同步目录"配置文件，返回临时 ini 路径。
// 失败返回空串（此时捕获将不带排除项）。
// extraRel（可空）：追加排除的相对路径（已含前导反斜杠），如非微软重解析点
// 文件（PIT-135）——不排除则 Linux 侧 apply 必 rc=58 中止。
std::wstring EnsureExclusionConfig(const std::wstring& sourceRoot,
                                   const std::vector<std::wstring>* extraRel =
                                       nullptr);

}  // namespace seedrecover
