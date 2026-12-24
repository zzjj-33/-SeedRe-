// 只读 UDF 解析 + UDF 提取回归（1.0.0.97 B 方案）。
// 内存拼一个最小 UDF 1.02 桥接盘：VRS、AVDP、LVD/PD、FSD、root FE、
// FID、sources 目录、install.esd 数据。不依赖 mkisofs/光驱。
#include <windows.h>

#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

#include "app/ops_iso.h"
#include "disk/udf.h"
#include "tiny_test.h"

using namespace seedrecover;

namespace {

constexpr uint32_t kSector = 2048;
int g_udfSeq = 0;

void Put16(std::vector<unsigned char>& b, size_t off, uint16_t v) {
    b[off] = static_cast<unsigned char>(v);
    b[off + 1] = static_cast<unsigned char>(v >> 8);
}
void Put32(std::vector<unsigned char>& b, size_t off, uint32_t v) {
    b[off] = static_cast<unsigned char>(v);
    b[off + 1] = static_cast<unsigned char>(v >> 8);
    b[off + 2] = static_cast<unsigned char>(v >> 16);
    b[off + 3] = static_cast<unsigned char>(v >> 24);
}
void Put64(std::vector<unsigned char>& b, size_t off, uint64_t v) {
    Put32(b, off, static_cast<uint32_t>(v));
    Put32(b, off + 4, static_cast<uint32_t>(v >> 32));
}
void PutTag(std::vector<unsigned char>& b, uint16_t id) {
    Put16(b, 0, id);
    Put16(b, 2, 1);
}

struct UdfBuilder {
    std::vector<unsigned char> data;

    UdfBuilder() : data(400 * kSector, 0) {}
    void WriteBlock(uint32_t block, const std::vector<unsigned char>& b) {
        if (data.size() < static_cast<size_t>(block + 1) * kSector)
            data.resize(static_cast<size_t>(block + 1) * kSector, 0);
        std::memcpy(data.data() + static_cast<size_t>(block) * kSector,
                    b.data(), std::min(b.size(), size_t(kSector)));
    }

    static std::vector<unsigned char> Fid(const std::wstring& name,
                                          uint32_t lb, bool directory,
                                          bool parent = false) {
        std::vector<unsigned char> nameBytes;
        if (!parent && !name.empty()) {
            nameBytes.push_back(0x10);  // OSTA compressed Unicode, 16-bit
            for (wchar_t c : name) {
                nameBytes.push_back(static_cast<unsigned char>(c >> 8));
                nameBytes.push_back(static_cast<unsigned char>(c & 0xFF));
            }
        }
        const size_t total = 38 + nameBytes.size();
        const size_t padded = (total + 3) & ~size_t(3);
        std::vector<unsigned char> b(padded, 0);
        PutTag(b, 257);
        Put16(b, 16, 1);
        b[18] = static_cast<unsigned char>(directory ? 0x02 : 0x00);
        if (parent) b[18] = 0x0A;
        b[19] = static_cast<unsigned char>(nameBytes.size());
        Put32(b, 20, kSector);
        Put32(b, 24, lb);
        Put16(b, 28, 0);
        Put16(b, 36, 0);
        if (!nameBytes.empty())
            std::memcpy(b.data() + 38, nameBytes.data(), nameBytes.size());
        return b;
    }

    static std::vector<unsigned char> Fe(uint16_t tag, uint8_t fileType,
                                         uint64_t infoLen, uint32_t dataLb,
                                         uint32_t dataLen) {
        std::vector<unsigned char> b(kSector, 0);
        PutTag(b, tag);
        b[27] = fileType;
        Put64(b, 56, infoLen);
        const size_t lEaOff = tag == 261 ? 168 : 208;
        const size_t lAdOff = tag == 261 ? 172 : 212;
        const size_t header = tag == 261 ? 176 : 216;
        Put32(b, lEaOff, 0);
        Put32(b, lAdOff, dataLen ? 8 : 0);
        if (dataLen) {
            Put32(b, header, dataLen);
            Put32(b, header + 4, dataLb);
        }
        return b;
    }

    void Make(bool unsupportedMap = false, bool efe = false) {
        const uint16_t feTag = efe ? 266 : 261;
        // Volume Recognition Sequence
        for (uint32_t i = 0; i < 3; ++i) {
            std::vector<unsigned char> b(kSector, 0);
            b[0] = 0;
            const char* ids[3] = {"BEA01", "NSR02", "TEA01"};
            std::memcpy(b.data() + 1, ids[i], 5);
            WriteBlock(16 + i, b);
        }
        // AVDP
        std::vector<unsigned char> av(kSector, 0);
        PutTag(av, 2);
        Put32(av, 16, 32768);
        Put32(av, 20, 257);
        WriteBlock(256, av);
        // PVD is optional; LVD at 258, PD at 259, terminator at 260.
        std::vector<unsigned char> lvd(kSector, 0);
        PutTag(lvd, 6);
        Put32(lvd, 212, kSector);
        Put32(lvd, 248, 4096);
        Put32(lvd, 252, 0);
        Put16(lvd, 256, 0);
        Put32(lvd, 264, 6);
        Put32(lvd, 268, 1);
        lvd[440] = unsupportedMap ? 2 : 1;
        lvd[441] = 6;
        Put16(lvd, 442, 1);
        Put16(lvd, 444, 1);
        WriteBlock(258, lvd);
        std::vector<unsigned char> pd(kSector, 0);
        PutTag(pd, 5);
        Put16(pd, 22, 1);
        Put32(pd, 188, 300);
        Put32(pd, 192, 100);
        WriteBlock(259, pd);
        std::vector<unsigned char> term(kSector, 0);
        PutTag(term, 8);
        WriteBlock(260, term);
        if (unsupportedMap) return;

        // FSD at partition block 0 -> media 300
        std::vector<unsigned char> fsd(kSector, 0);
        PutTag(fsd, 256);
        Put32(fsd, 400, kSector);
        Put32(fsd, 404, 1);
        Put16(fsd, 408, 0);
        WriteBlock(300, fsd);

        const auto rootFids = [] {
            std::vector<unsigned char> d;
            auto parent = Fid(L"", 0, true, true);
            d.insert(d.end(), parent.begin(), parent.end());
            auto sources = Fid(L"sources", 3, true);
            d.insert(d.end(), sources.begin(), sources.end());
            return d;
        }();
        const auto sourceFids = [] {
            std::vector<unsigned char> d;
            auto parent = Fid(L"", 0, true, true);
            d.insert(d.end(), parent.begin(), parent.end());
            auto install = Fid(L"install.esd", 5, false);
            d.insert(d.end(), install.begin(), install.end());
            return d;
        }();
        const std::vector<unsigned char> esd = {'E', 'S', 'D', '!'};

        WriteBlock(301, Fe(feTag, 4, rootFids.size(), 2,
                           static_cast<uint32_t>(rootFids.size())));
        WriteBlock(302, rootFids);
        WriteBlock(303, Fe(feTag, 4, sourceFids.size(), 4,
                           static_cast<uint32_t>(sourceFids.size())));
        WriteBlock(304, sourceFids);
        WriteBlock(305, Fe(feTag, 5, esd.size(), 6,
                           static_cast<uint32_t>(esd.size())));
        WriteBlock(306, esd);
    }
};

std::wstring ScratchPath(const wchar_t* tag) {
    CreateDirectoryW(L"temp", nullptr);
    CreateDirectoryW(L"temp\\scratch", nullptr);
    wchar_t buf[260];
    swprintf(buf, 260, L"temp\\scratch\\udf-test-%ls-%lu-%d.bin", tag,
             static_cast<unsigned long>(GetCurrentProcessId()), ++g_udfSeq);
    return buf;
}

bool WriteBytes(const std::wstring& path, const std::vector<unsigned char>& d) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD wrote = 0;
    const bool ok = d.empty() ||
                    (WriteFile(h, d.data(), static_cast<DWORD>(d.size()), &wrote,
                               nullptr) &&
                     wrote == d.size());
    CloseHandle(h);
    return ok;
}

std::vector<unsigned char> ReadBytes(const std::wstring& path) {
    std::vector<unsigned char> d;
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return d;
    LARGE_INTEGER size{};
    if (GetFileSizeEx(h, &size) && size.QuadPart >= 0 &&
        size.QuadPart <= 16 * 1024 * 1024) {
        d.resize(static_cast<size_t>(size.QuadPart));
        DWORD got = 0;
        if (!ReadFile(h, d.data(), static_cast<DWORD>(d.size()), &got, nullptr) ||
            got != d.size())
            d.clear();
    }
    CloseHandle(h);
    return d;
}

std::wstring MakeIso(const UdfBuilder& b, const wchar_t* tag) {
    const std::wstring p = ScratchPath(tag);
    return WriteBytes(p, b.data) ? p : std::wstring();
}

void RemoveIso(const std::wstring& p) {
    if (!p.empty()) DeleteFileW(p.c_str());
}

}  // namespace

TEST(udf_reads_sources_install_esd) {
    UdfBuilder b;
    b.Make();
    const std::wstring iso = MakeIso(b, L"udf");
    CHECK(!iso.empty());
    UdfReader r;
    IsoErrorInfo e;
    CHECK(r.Open(iso, &e) == UdfOpenStatus::Ok);
    CHECK(r.HasUdf());
    std::vector<IsoEntry> root;
    CHECK(r.ListDirectory(L"", root, &e));
    bool sawSources = false;
    for (const auto& x : root)
        if (x.name == L"sources" && x.isDirectory) sawSources = true;
    CHECK(sawSources);
    IsoEntry esd;
    CHECK(r.FindEntry(L"sources/install.esd", esd, &e));
    CHECK_EQ(esd.size, 4ull);
    char buf[8] = {};
    size_t got = 0;
    CHECK(r.ReadEntry(esd, 0, buf, 4, got, &e));
    CHECK_EQ(got, size_t(4));
    CHECK_EQ(std::string(buf, 4), std::string("ESD!"));
    RemoveIso(iso);
}

TEST(udf_scan_and_extract) {
    UdfBuilder b;
    b.Make();
    const std::wstring iso = MakeIso(b, L"scan");
    CHECK(!iso.empty());
    const IsoScanResult scan = ScanIsoForInstallImages(iso);
    CHECK(scan.status == IsoFindStatus::Ok);
    CHECK(scan.format == IsoFsFormat::Udf);
    CHECK_EQ(scan.candidates.size(), size_t(1));
    const std::wstring out = ScratchPath(L"out");
    DeleteFileW(out.c_str());
    DeleteFileW((out + L".part").c_str());
    if (scan.candidates.size() == 1) {
        IsoExtractPlan plan;
        plan.isoPath = iso;
        plan.parts = scan.candidates[0].parts;
        plan.outputFirst = out;
        plan.totalBytes = scan.candidates[0].totalBytes;
        plan.format = scan.candidates[0].format;
        IsoExtractResult result;
        std::string err;
        CHECK_EQ(ExtractIsoImage(plan, {}, &result, err), 0);
        const std::vector<unsigned char> bytes = ReadBytes(out);
        CHECK_EQ(bytes.size(), size_t(4));
        CHECK_EQ(std::string(bytes.begin(), bytes.end()), std::string("ESD!"));
    }
    DeleteFileW((out + L".part").c_str());
    DeleteFileW(out.c_str());
    RemoveIso(iso);
}

TEST(udf_extended_file_entry_reads) {
    UdfBuilder b;
    b.Make(false, /*efe=*/true);
    const std::wstring iso = MakeIso(b, L"efe");
    CHECK(!iso.empty());
    UdfReader r;
    IsoErrorInfo e;
    CHECK(r.Open(iso, &e) == UdfOpenStatus::Ok);
    IsoEntry esd;
    CHECK(r.FindEntry(L"sources/install.esd", esd, &e));
    CHECK_EQ(esd.size, 4ull);
    char buf[8] = {};
    size_t got = 0;
    CHECK(r.ReadEntry(esd, 0, buf, 4, got, &e));
    CHECK_EQ(std::string(buf, 4), std::string("ESD!"));
    RemoveIso(iso);
}

TEST(udf_unsupported_partition_map_is_explicit) {
    UdfBuilder b;
    b.Make(/*unsupportedMap=*/true);
    const std::wstring iso = MakeIso(b, L"unsupported");
    CHECK(!iso.empty());
    UdfReader r;
    IsoErrorInfo e;
    CHECK(r.Open(iso, &e) == UdfOpenStatus::Unsupported);
    const IsoScanResult scan = ScanIsoForInstallImages(iso);
    CHECK(scan.status == IsoFindStatus::UdfUnsupported);
    RemoveIso(iso);
}

TEST(udf_corrupt_anchor_is_rejected) {
    UdfBuilder b;
    b.Make();
    std::memset(b.data.data() + 256 * kSector, 0, kSector);
    const std::wstring iso = MakeIso(b, L"bad");
    CHECK(!iso.empty());
    UdfReader r;
    IsoErrorInfo e;
    CHECK(r.Open(iso, &e) == UdfOpenStatus::Corrupt);
    RemoveIso(iso);
}
