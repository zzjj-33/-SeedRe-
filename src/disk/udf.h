#pragma once
// 只读 UDF 解析（1.0.0.97「从 ISO 中提取 ESD/WIM」B 方案）。
//
// 目标：不挂载、不调外部工具，读取 Windows 安装 ISO 常见的只读 UDF
// （UDF 1.02/2.01，type 1 partition map、short_ad/long_ad、FE/EFE、
//  8/16 位 OSTA 名称）。UDF 2.50 metadata partition、VAT、sparing、
//  extended_ad 等本版不支持的布局返回 Unsupported，由上层提示挂载/解出。
//
// 边界（AGENTS.md §0/§6/§8）：只读、只认 Win32 API；不写 ISO、不挂载、
// 不依赖 Win8+ 的虚拟磁盘 API；Win7/PE 同样可用。
#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "iso9660.h"

namespace seedrecover {

enum class UdfOpenStatus {
    Ok = 0,
    OpenFailed,
    NotUdf,       // 没有 BEA01/NSR02/NSR03 卷识别序列
    Unsupported,  // 识别到 UDF，但 metadata/VAT/sparing 等布局本版不支持
    Corrupt,      // 关键描述符缺失、越界或目录项损坏
};

class UdfReader {
public:
    UdfReader();
    ~UdfReader();
    UdfReader(const UdfReader&) = delete;
    UdfReader& operator=(const UdfReader&) = delete;

    UdfOpenStatus Open(const std::wstring& path, IsoErrorInfo* err = nullptr);
    void Close();
    bool IsOpen() const { return file_ != nullptr; }
    bool HasUdf() const { return hasUdf_; }
    uint32_t BlockSize() const { return 2048; }

    bool ListDirectory(const std::wstring& path, std::vector<IsoEntry>& out,
                       IsoErrorInfo* err = nullptr);
    bool FindEntry(const std::wstring& path, IsoEntry& out,
                   IsoErrorInfo* err = nullptr);
    bool ReadEntry(const IsoEntry& entry, unsigned long long offset,
                   void* buffer, size_t bytes, size_t& read,
                   IsoErrorInfo* err = nullptr);

private:
    struct Partition {
        uint32_t number = 0;
        uint32_t start = 0;   // 卷内逻辑块号（2048）
        uint32_t length = 0;  // 分区块数
    };
    struct Icb {
        uint32_t lb = 0;
        uint16_t partRef = 0;
        uint32_t length = 0;
    };

    bool ReadAt(unsigned long long offset, void* buffer, size_t bytes,
                IsoErrorInfo* err) const;
    bool ReadBlock(uint32_t block, std::vector<unsigned char>& out,
                   IsoErrorInfo* err) const;
    bool ReadIcbFile(const Icb& icb, IsoEntry& out, IsoErrorInfo* err);
    bool ParseFileEntry(const std::vector<unsigned char>& fe,
                        const Icb& icb, IsoEntry& out, IsoErrorInfo* err);
    bool ParseExtents(const std::vector<unsigned char>& fe, size_t adOff,
                      size_t adLen, unsigned adType, uint16_t partRef,
                      unsigned long long infoLen,
                      std::vector<IsoExtent>& out, unsigned depth,
                      IsoErrorInfo* err);
    bool Resolve(const std::wstring& path, IsoEntry& out, IsoErrorInfo* err);
    bool ReadDirectory(const IsoEntry& dir, std::vector<IsoEntry>& out,
                       IsoErrorInfo* err);
    bool ReadFidName(const std::vector<unsigned char>& data, size_t off,
                     size_t len, std::wstring& name) const;
    bool PartitionStart(uint16_t partRef, uint32_t& start) const;

    void* file_ = nullptr;  // HANDLE，避免头文件泄漏 <windows.h>
    unsigned long long fileSize_ = 0;
    bool hasUdf_ = false;
    std::map<uint16_t, Partition> partitions_;  // PD 分区号 → 起始/长度
    std::vector<uint16_t> partitionMapRefs_;    // map ref → PD 分区号
    IsoEntry root_;
};

}  // namespace seedrecover
