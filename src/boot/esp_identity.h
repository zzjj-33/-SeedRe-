#pragma once
#include <functional>
#include <string>
#include <vector>
#include "../disk/disk.h"

namespace seedrecover {
struct EspIdentity {
    uint32_t disk = 0, partition = 0;
    uint64_t offset = 0, size = 0;
    std::wstring guid;
    bool espType = false;
};
bool ReadEspIdentity(const std::wstring& root, EspIdentity& out, std::string& log);
bool SameEspIdentity(const EspIdentity& a, const EspIdentity& b);
struct EspCandidate {
    std::wstring root;
    PartitionInfo expected;
    bool hasExpected = false;
    bool temporaryMount = false;
};
using EspReader = std::function<bool(const std::wstring&, EspIdentity&, std::string&)>;
// The actual acquisition pipeline. Providers may mount; only mounts created by
// this attempt are released on rejection. Unknown identity never becomes success.
bool AcquireConfirmedEsp(const std::vector<std::function<EspCandidate()>>& providers,
    int targetDisk, std::wstring& root, EspIdentity& identity, std::string& log,
    const std::function<void(const std::wstring&)>& release,
    const EspReader& reader = ReadEspIdentity);
} // namespace seedrecover
