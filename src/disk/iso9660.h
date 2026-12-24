#pragma once
// 只读 ISO9660 解析（1.0.0.96「从 ISO 中提取 ESD/WIM」）。
//
// 约束（AGENTS.md §0/§6）：不挂载、不调外部工具，Win7/PE 可用；本文件
// 只实现 ISO9660（含 multi-extent 多段拼接）。UDF 由同层 `udf.*` 只读
// 解析器处理；ISO9660 侧识别到 UDF 时由上层回退到 UdfReader。
//
// 错误分两层：本层给稳定的错误码 + ASCII 技术细节（供日志/上层拼人话），
// 用户文案由 app/gui 层按错误码翻译（见 ops_iso.h）。
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace seedrecover {

enum class IsoError {
    None = 0,
    OpenFailed,       // CreateFile/GetFileSize 失败（detail = Win32 错误码）
    ReadFailed,       // ReadFile 失败或短读
    NotIso,           // 没有 ISO9660/UDF 卷描述符
    UdfOnly,          // 只找到 UDF 卷描述符，但当前读取器无法使用
    Corrupt,          // 卷描述符/目录项/根目录损坏
    NotFound,         // 路径不存在
    NotDirectory,     // 路径存在但不是目录
    NotFile,          // 路径存在但不是文件
    ExtentOutOfRange, // 数据区越过 ISO 文件末尾（截断/损坏）
    EntryChanged,     // 提取前重新解析时目录项大小/位置变了
    Unsupported,      // 识别到文件系统，但该布局/特性本版不支持
};

struct IsoErrorInfo {
    IsoError code = IsoError::None;
    std::string detail;  // ASCII：具体偏移/错误码，给日志和排障用

    bool ok() const { return code == IsoError::None; }
    void clear() {
        code = IsoError::None;
        detail.clear();
    }
};

struct IsoExtent {
    uint32_t lba = 0;    // 逻辑块号（块大小见 reader；UDF 统一为绝对 2048 块）
    uint32_t bytes = 0;  // 本段字节数（multi-extent 时每段单独记录）
    // UDF 的"已分配但未记录/未分配"段读出为 0；ISO9660 段恒为 false。
    bool zero = false;
};

struct IsoEntry {
    std::wstring name;      // 目录项显示名（已去掉 ;1/尾随空格）
    std::wstring path;      // "sources/install.esd"（保留原始大小写，/ 分隔）
    bool isDirectory = false;
    unsigned long long size = 0;  // 逻辑大小 = 所有 extent 字节数之和
    std::vector<IsoExtent> extents;
    // UDF 小文件/目录可能把内容直接嵌在 File Entry 里（AD type 3）。
    std::vector<unsigned char> embedded;
};

enum class IsoOpenStatus {
    Ok = 0,
    OpenFailed,
    NotIso,
    UdfOnly,
    Corrupt,
};

class Iso9660Reader {
public:
    Iso9660Reader();
    ~Iso9660Reader();
    Iso9660Reader(const Iso9660Reader&) = delete;
    Iso9660Reader& operator=(const Iso9660Reader&) = delete;

    // 打开并解析卷描述符。失败时 Close() 已生效，err 有效。
    IsoOpenStatus Open(const std::wstring& path, IsoErrorInfo* err = nullptr);
    void Close();
    bool IsOpen() const;
    bool HasUdf() const { return hasUdf_; }
    uint32_t BlockSize() const { return blockSize_; }

    // 列目录（path 为空 = 根目录；不接受 .. 组件）。
    bool ListDirectory(const std::wstring& path, std::vector<IsoEntry>& out,
                       IsoErrorInfo* err = nullptr);
    // 按路径查文件/目录（大小写不敏感，/ 或 \ 均可）。
    bool FindEntry(const std::wstring& path, IsoEntry& out,
                   IsoErrorInfo* err = nullptr);
    // 读文件内容；offset/bytes 按逻辑字节。短读（到文件尾）会返回实际 read。
    bool ReadEntry(const IsoEntry& entry, unsigned long long offset,
                   void* buffer, size_t bytes, size_t& read,
                   IsoErrorInfo* err = nullptr);

private:
    bool Resolve(const std::wstring& path, IsoEntry& out, IsoErrorInfo* err);
    bool ReadDirectory(const IsoEntry& dir, std::vector<IsoEntry>& out,
                       IsoErrorInfo* err);

    void* file_ = nullptr;  // HANDLE，避免头文件泄漏 <windows.h>
    unsigned long long fileSize_ = 0;
    uint32_t blockSize_ = 2048;
    bool hasUdf_ = false;
    bool joliet_ = false;
    IsoEntry root_;
};

// ── 纯命名辅助（单测覆盖，不碰文件系统）──────────────────────────────
enum class IsoInstallKind {
    None = 0,
    Esd,
    Wim,
    Swm,
};
// 识别 sources 目录里的安装镜像文件名：
//   install.esd / install.wim / install.swm / install2.swm ...
// swmPart 输出 1-based 分卷号（非 swm 时 1；不合法时 0）。
IsoInstallKind ClassifyIsoInstallName(const std::wstring& fileName,
                                      int* swmPart = nullptr);

// ISO 文件名（去掉目录和 .iso 后缀）作为输出主名：
//   D:\x\Win10_22H2_x64.iso → Win10_22H2_x64
std::wstring IsoOutputStem(const std::wstring& isoPath);

// 输出文件名 = ISO 主名 + 原扩展名；partNumber>1 时按 WIM 分卷约定插在
// 扩展名前（Win10.swm → Win102.swm），好让 wimlib 能自动找后续分卷。
std::wstring IsoOutputFileName(const std::wstring& isoPath,
                               const std::wstring& entryName,
                               int partNumber = 1);

// 由第一分卷全路径推出第 N 分卷全路径（N=1 原样返回）。
std::wstring IsoPartFileName(const std::wstring& firstPath, int partNumber);

}  // namespace seedrecover
