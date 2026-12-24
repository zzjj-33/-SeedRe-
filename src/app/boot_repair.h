#pragma once
#include <functional>
#include <string>
#include <vector>
#include "disk/disk.h"

namespace seedrecover {
// Only enumerate/probe here. No default-to-last-system or disk/part guessing.
std::vector<PartitionInfo> BootRepairCandidates(const std::vector<DiskInfo>& disks,
    int disk, int part, const std::function<bool(const PartitionInfo&)>& hasWindows);
bool VerifyBootRepairTarget(const PartitionInfo& confirmed, const std::string& identity,
    const std::vector<DiskInfo>& disks, PartitionInfo& current, std::string& detail);

// Both BIOS and ESP repair use this ordering. A failed backup invokes no writer.
template<class Backup, class Write>
bool BackedUpBootRepair(Backup backup, Write write) {
    return backup() && write();
}
struct BootRepairResult {
    std::string incomplete;
    void Required(bool ok, const char* step, const std::string& detail) {
        if (!ok) incomplete += std::string(step) + ": " + detail + "\n";
    }
    int ExitCode() const { return incomplete.empty() ? 0 : 1; }
};
} // namespace seedrecover
