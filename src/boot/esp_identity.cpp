#include "esp_identity.h"
#include <windows.h>
#include <winioctl.h>
#include <cwctype>
#include <cstdio>
#include <cstring>

namespace seedrecover {
namespace {
std::wstring NormalizeGuid(std::wstring value) {
    if (!value.empty() && value.front() == L'{') value.erase(value.begin());
    if (!value.empty() && value.back() == L'}') value.pop_back();
    for (auto& c : value) c = static_cast<wchar_t>(towlower(c));
    return value;
}
bool Known(const EspIdentity& identity) {
    const auto guid = NormalizeGuid(identity.guid);
    if (!identity.partition || !identity.offset || !identity.size || guid.size() != 36) return false;
    bool nonzero = false;
    for (size_t i=0; i<guid.size(); ++i) {
        if (i==8 || i==13 || i==18 || i==23) { if (guid[i]!=L'-') return false; }
        else {
            if (!((guid[i]>=L'0' && guid[i]<=L'9') || (guid[i]>=L'a' && guid[i]<=L'f'))) return false;
            if (guid[i]!=L'0') nonzero=true;
        }
    }
    return nonzero;
}
}
bool SameEspIdentity(const EspIdentity& a, const EspIdentity& b) {
    return Known(a) && Known(b) && a.disk == b.disk && a.partition == b.partition &&
        a.offset == b.offset && a.size == b.size && NormalizeGuid(a.guid) == NormalizeGuid(b.guid);
}
bool ReadEspIdentity(const std::wstring& root, EspIdentity& out, std::string& log) {
    out = {};
    if (root.size() != 3 || root[1] != L':' || root[2] != L'\\' || !iswalpha(root[0])) return false;
    const auto device = L"\\\\.\\" + root.substr(0,2);
    HANDLE volume = CreateFileW(device.c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (volume == INVALID_HANDLE_VALUE) { log += "ESP identity: volume unavailable\n"; return false; }
    PARTITION_INFORMATION_EX partition{};
    VOLUME_DISK_EXTENTS extents{};
    DWORD partitionBytes = 0, extentBytes = 0;
    const bool ok = DeviceIoControl(volume, IOCTL_DISK_GET_PARTITION_INFO_EX, nullptr,0,
        &partition,sizeof(partition),&partitionBytes,nullptr) &&
        DeviceIoControl(volume, IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS, nullptr,0,
        &extents,sizeof(extents),&extentBytes,nullptr);
    CloseHandle(volume);
    const GUID zero{};
    if (!ok || partitionBytes < sizeof(partition) || extentBytes < sizeof(extents) ||
        partition.PartitionStyle != PARTITION_STYLE_GPT || extents.NumberOfDiskExtents != 1 ||
        !partition.PartitionNumber || partition.StartingOffset.QuadPart <= 0 || partition.PartitionLength.QuadPart <= 0 ||
        partition.StartingOffset.QuadPart != extents.Extents[0].StartingOffset.QuadPart ||
        partition.PartitionLength.QuadPart != extents.Extents[0].ExtentLength.QuadPart ||
        std::memcmp(&partition.Gpt.PartitionId,&zero,sizeof(zero)) == 0) {
        log += "ESP identity: incomplete/non-unique partition mapping\n"; return false;
    }
    wchar_t guid[40]{};
    const auto& g = partition.Gpt.PartitionId;
    swprintf(guid,40,L"%08lx-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x",
        static_cast<unsigned long>(g.Data1),g.Data2,g.Data3,g.Data4[0],g.Data4[1],
        g.Data4[2],g.Data4[3],g.Data4[4],g.Data4[5],g.Data4[6],g.Data4[7]);
    const GUID espType = {0xc12a7328,0xf81f,0x11d2,{0xba,0x4b,0x00,0xa0,0xc9,0x3e,0xc9,0x3b}};
    out.disk = extents.Extents[0].DiskNumber; out.partition = partition.PartitionNumber;
    out.offset = partition.StartingOffset.QuadPart; out.size = partition.PartitionLength.QuadPart;
    out.guid = guid; out.espType = std::memcmp(&partition.Gpt.PartitionType,&espType,sizeof(espType)) == 0;
    return true;
}
bool AcquireConfirmedEsp(const std::vector<std::function<EspCandidate()>>& providers,
    int targetDisk, std::wstring& root, EspIdentity& identity, std::string& log,
    const std::function<void(const std::wstring&)>& release, const EspReader& reader) {
    root.clear(); identity = {};
    for (const auto& provider : providers) {
        const auto candidate = provider();
        if (candidate.root.empty()) continue;
        EspIdentity actual;
        bool match = reader && reader(candidate.root, actual, log) && Known(actual) &&
            (targetDisk < 0 || actual.disk == static_cast<uint32_t>(targetDisk));
        if (match && candidate.hasExpected) {
            const auto& p = candidate.expected;
            const EspIdentity expected{p.diskIndex,p.partNumber,p.offsetBytes,p.sizeBytes,p.guid,p.isEsp};
            match = SameEspIdentity(actual, expected);
        } else if (match) match = actual.espType; // fallback needs a strongly identified planned candidate
        if (match) { root = candidate.root; identity = actual; log += "ESP identity: verified\n"; return true; }
        log += "ESP identity unavailable/mismatched; candidate not used\n";
        if (candidate.temporaryMount && release) release(candidate.root);
    }
    return false;
}
} // namespace seedrecover
