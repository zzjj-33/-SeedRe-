#pragma once
// 「从 ISO 中提取 ESD/WIM」（1.0.0.96，用户定稿）的 app 层编排：
//   · 在 sources 里找 install.esd / install.wim / install.swm（支持 SWM 分卷）
//   · 优先 ISO9660；识别到 UDF 时用内置只读 UDF 解析器（B 方案，不挂载）
//   · 按源介质给出默认保存目录（光驱/U盘/网络不默认写回）
//   · 空间预检、`.part` 原子拷贝、取消清理
//   · 提取后用 wimlib 打开列索引（由 ops_iso_probe.cpp 实现，保持本文件可单测）
// 不改变还原主流程、跨层契约和引导（见交接 HANDOFF-0.96）。
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "disk/disk.h"
#include "disk/iso9660.h"

namespace seedrecover {

enum class IsoMediaKind {
    Fixed = 0,
    Cdrom,
    Removable,
    Remote,
    RamDisk,
    Unknown,
};

IsoMediaKind ClassifyIsoMedia(const std::wstring& isoPath);
// 用户可读的介质名（内部走 Tr，键在 tools/i18n-en.py）。
const wchar_t* IsoMediaLabel(IsoMediaKind kind);

enum class IsoFindStatus {
    Ok = 0,
    OpenFailed,
    NotIso,
    UdfOnly,
    UdfUnsupported,
    NoInstallImage,
    Corrupt,
};

enum class IsoFsFormat {
    Iso9660 = 0,
    Udf,
};

struct IsoImagePart {
    std::wstring entryPath;  // ISO 内路径，如 sources/install.esd
    unsigned long long size = 0;
    int partNumber = 1;  // swm 分卷号；普通 esd/wim 固定 1
};

struct IsoImageCandidate {
    std::wstring displayName;  // install.esd / install.wim / install.swm
    std::wstring firstEntryPath;
    std::vector<IsoImagePart> parts;
    unsigned long long totalBytes = 0;
    int partCount = 1;
    IsoFsFormat format = IsoFsFormat::Iso9660;
};

struct IsoScanResult {
    IsoFindStatus status = IsoFindStatus::Ok;
    std::vector<IsoImageCandidate> candidates;
    IsoFsFormat format = IsoFsFormat::Iso9660;
    bool hasUdf = false;
    bool sawBootWim = false;
    std::string detail;  // ASCII 技术细节（日志/排障）
};

// 只读扫描，不写任何文件。找不到 sources\install.* 时 status=NoInstallImage。
IsoScanResult ScanIsoForInstallImages(const std::wstring& isoPath);

struct IsoDestination {
    bool ok = false;
    std::wstring dir;  // 建议目录（不带尾斜杠）
    IsoMediaKind media = IsoMediaKind::Unknown;
    bool sameAsSource = false;
    bool excludedRestoreTarget = false;
    unsigned long long requiredBytes = 0;
    unsigned long long freeBytes = 0;  // 0 = 读不到
    std::string detail;                // ASCII
};

// 按源介质给默认保存位置：
//   固定硬盘 → ISO 同目录（该卷只读/空间不够才换盘）
//   光驱 / U盘 / 网络 / 内存盘 → 空间最大的可写固定盘（优先非还原目标盘）
// 没有可用固定盘时 ok=false（调用方明确拒绝，不猜目录）。
IsoDestination SuggestIsoDestination(const std::wstring& isoPath,
                                     unsigned long long requiredBytes,
                                     const PartitionInfo* restoreTarget);

// 用户改选目录后的复核：目录存在、非只读卷、空间足够。
bool CheckIsoDestination(const std::wstring& dir,
                         unsigned long long requiredBytes,
                         unsigned long long* freeBytes, std::string* detail);

// 镜像大小 + 余量（2% + 256MB）。
unsigned long long IsoExtractRequiredBytes(unsigned long long imageBytes);

// 默认输出主名/首分卷全路径（纯命名，不碰文件系统）：
//   Win10_22H2_x64.iso + install.esd → Win10_22H2_x64.esd
std::wstring IsoDefaultOutputName(const std::wstring& isoPath,
                                  const std::wstring& entryName);

// 目标已存在时找一个不冲突的首分卷名（stem_1.ext / stem_2.ext），
// 同时检查全部分卷名；3 万次仍冲突返回空串。
std::wstring IsoUniqueOutputFirst(const std::wstring& dir,
                                  const std::wstring& stem,
                                  const std::wstring& entryName,
                                  int partCount);

struct IsoExtractPlan {
    std::wstring isoPath;
    std::vector<IsoImagePart> parts;  // 至少 1 个，partNumber 递增
    std::wstring outputFirst;         // 第一分卷全路径
    bool overwrite = false;
    unsigned long long totalBytes = 0;
    IsoFsFormat format = IsoFsFormat::Iso9660;
};

struct IsoExtractResult {
    std::wstring firstPath;
    std::vector<std::wstring> outputs;
    unsigned long long bytes = 0;
};

// 按字节进度；返回 true = 请求取消。取消/失败会删除本次产生的 .part。
using IsoByteProgress =
    std::function<bool(unsigned long long done, unsigned long long total)>;

// 返回：0 成功；1 失败；2 取消；3 目标已存在（未覆盖，未动原文件）。
// err 为 UTF-8 用户可读原因；取消时为空。
int ExtractIsoImage(const IsoExtractPlan& plan, IsoByteProgress progress,
                    IsoExtractResult* result, std::string& err);

struct IsoImageIndexInfo {
    int index = 0;
    std::wstring name;
};

// 提取后的 wimlib 校验 + 列索引。返回 0 成功；非 0 = wimlib 错误码/1 初始化失败。
int ProbeExtractedIsoImage(const std::wstring& path,
                           std::vector<IsoImageIndexInfo>& indexes,
                           std::string& err);

}  // namespace seedrecover
