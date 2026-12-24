#pragma once
// Windows-side staging evidence.  These fields extend .zj-done only; the
// Windows/Linux restore-task contract is unchanged.  No disk/boot writes here.
#include <cstdint>
#include <string>
#include <vector>
#include "disk/disk.h"

namespace seedrecover {

struct ExistingPathIdentity {
    std::wstring canonicalPath;  // resolved DOS/UNC spelling for identity/contracts
    std::wstring accessPath;     // resolved Win32 spelling; keeps the long-path prefix
    std::wstring volumeGuidPath;
    std::uint32_t volumeSerial = 0;
    std::uint64_t fileId = 0;
    std::uint64_t fileBytes = 0;
    std::uint64_t lastWriteTime = 0;  // UTC FILETIME ticks
    bool directory = false;
};

// Opens the existing object, follows reparse points, and queries the handle.
// Directories are supported so a target volume can be compared with an image.
bool ReadExistingPathIdentity(const std::wstring& path,
                              ExistingPathIdentity& out,
                              std::string& detail);

enum class PathVolumeRelation { Same, Different, Unknown };
PathVolumeRelation ComparePathVolumes(const ExistingPathIdentity& a,
                                      const ExistingPathIdentity& b);
bool SameImageIdentity(const ExistingPathIdentity& a,
                       const ExistingPathIdentity& b);
bool HasUsableImageIdentity(const ExistingPathIdentity& image);
// Classification/contract spelling only: do not pass a long result to Win32 I/O.
std::wstring NormalizeResolvedPath(const std::wstring& path);
// Preserve existing extended paths; extend long absolute DOS/UNC paths for I/O.
std::wstring StagedFileAccessPath(const std::wstring& path);

// Strict, bounded I/O: a partial/failed read is never reported as success.
bool ReadStagedTextFile(const std::wstring& path, std::string& text,
                        std::string& detail);
bool WriteStagedTextFile(const std::wstring& path, const std::string& text,
                         std::string& detail);
bool WritePendingRestoreMarker(const std::wstring& path, const std::wstring& target,
                               const std::wstring& image, std::string& detail);

struct RetryPreparationOptions {
    std::string targetMode = "format";
    std::wstring computerName, driverDir;
    bool universal = false;
};
bool ReadRetryPreparationOptions(const std::string& conf,
    const std::string& preparationKey, RetryPreparationOptions& out, std::string& detail);
bool ReadUniqueStagedValue(const std::string& text, const char* key,
                           std::string& value);

struct StagedImageMarker {
    ExistingPathIdentity source;
    std::uint64_t contentBytes = 0;  // expanded content, NOT container file length
    int imageIndex = 0;
    std::string preparationKey;
};

// First line remains "content=... time=..." for existing Linux/swapleft readers.
std::string BuildStagedImageMarker(const StagedImageMarker& marker,
                                   const std::string& localTime);
bool ParseStagedImageMarker(const std::string& text, StagedImageMarker& marker,
                            std::string& detail);
bool StagedMarkerMatches(const StagedImageMarker& marker,
                         const ExistingPathIdentity& image, int imageIndex,
                         std::uint64_t contentBytes,
                         const std::string& preparationKey);
enum class PreparationState { Invalid, Reusable, NeedsPreparation };
PreparationState InspectStagedPreparation(const std::wstring& newRoot,
    const ExistingPathIdentity& image, int index, std::uint64_t contentBytes,
    const std::string& preparationKey, std::string& detail);

// Filesystem-only half of check-staged.  root may be an isolated test fixture;
// this function never enumerates disks, mounts ESPs, or changes boot entries.
enum class StagedDataState { Ready, MissingNew, InvalidContract };
StagedDataState CheckStagedDataAtRoot(const std::wstring& root,
                                     const std::string& conf,
                                     std::string& detail);
bool StagedContractsAgree(const std::string& conf, const std::string& log,
                          std::string& detail);
// Cleanup ownership checks source/index/options without requiring a bootable
// tree; a failed but source-bound preparation may still be explicitly removed.
bool StagedPreparationMatchesContract(const StagedImageMarker& marker,
    const std::string& conf, std::string& detail);

// target_guid remains GPT GUID; MBR uses a typed mbr:XXXXXXXX disk signature
// together with exact offset/size. No new fields; no-serial old readers refuse it.
std::wstring StagedPartitionIdentity(const PartitionInfo& target);
std::string BuildStagedTargetIdentity(const PartitionInfo& target,
                                      const std::wstring& diskSerial);
// Pure selector: strict location + comparable GUID/MBR signature/serial + UNIQUE match.
// Never defaults to a drive letter or the first disk with the same layout.
bool FindUniqueStagedTarget(const std::string& conf,
                           const std::vector<DiskInfo>& disks,
                           PartitionInfo& target, std::string& detail);

// Preserve intent is independent of the execution path chosen by app.
struct InPlacePreservePolicy {
    bool preserveOld = false;
    bool formatTarget = true;
};
InPlacePreservePolicy ResolveInPlacePreservePolicy(bool keepOld,
                                                  bool preserveOld,
                                                  bool formatTarget);

enum class PendingBootAge { ThisBoot, EarlierBoot, Unknown };
PendingBootAge ClassifyPendingBootAge(std::uint64_t pendingWriteTime,
                                      std::uint64_t nowFileTime,
                                      std::uint64_t uptimeMs);

}  // namespace seedrecover
