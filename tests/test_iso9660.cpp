// ISO9660 解析 + 「从 ISO 提取」的回归测试（1.0.0.96）。
// 用内存里拼出来的最小 ISO 夹具，不依赖外部 mkisofs/光驱：
//   · 正常 sources\install.esd
//   · 无 sources（不应误报成功）
//   · 目录项损坏（应明确失败，不产出 .part）
//   · multi-extent 多段拼接（> 单段大小）
//   · 取消不留 .part
//   · SWM 分卷分组
#include <windows.h>

#include <cstring>
#include <string>
#include <vector>

#include "app/ops_iso.h"
#include "disk/iso9660.h"
#include "tiny_test.h"

using namespace seedrecover;

namespace {

constexpr uint32_t kSector = 2048;
int g_fileSeq = 0;

void PutLe16(std::vector<uint8_t>& b, size_t off, uint16_t v) {
    b[off] = static_cast<uint8_t>(v);
    b[off + 1] = static_cast<uint8_t>(v >> 8);
}
void PutBe16(std::vector<uint8_t>& b, size_t off, uint16_t v) {
    b[off] = static_cast<uint8_t>(v >> 8);
    b[off + 1] = static_cast<uint8_t>(v);
}
void PutLe32(std::vector<uint8_t>& b, size_t off, uint32_t v) {
    b[off] = static_cast<uint8_t>(v);
    b[off + 1] = static_cast<uint8_t>(v >> 8);
    b[off + 2] = static_cast<uint8_t>(v >> 16);
    b[off + 3] = static_cast<uint8_t>(v >> 24);
}
void PutBoth16(std::vector<uint8_t>& b, size_t off, uint16_t v) {
    PutLe16(b, off, v);
    PutBe16(b, off + 2, v);
}
void PutBoth32(std::vector<uint8_t>& b, size_t off, uint32_t v) {
    PutLe32(b, off, v);
    PutBe16(b, off + 4, static_cast<uint16_t>(v >> 16));
    PutBe16(b, off + 6, static_cast<uint16_t>(v & 0xFFFF));
}

void AddRecord(std::vector<uint8_t>& dir, const std::string& name,
               uint32_t lba, uint32_t bytes, uint8_t flags) {
    size_t len = 33 + name.size();
    if (len & 1) ++len;
    const size_t pos = dir.size();
    dir.resize(pos + len, 0);
    dir[pos] = static_cast<uint8_t>(len);
    dir[pos + 1] = 0;
    PutBoth32(dir, pos + 2, lba);
    PutBoth32(dir, pos + 10, bytes);
    dir[pos + 25] = flags;
    PutBoth16(dir, pos + 28, 1);
    dir[pos + 32] = static_cast<uint8_t>(name.size());
    std::memcpy(dir.data() + pos + 33, name.data(), name.size());
}

struct IsoBuilder {
    std::vector<uint8_t> data;
    std::string error;

    void Ensure(size_t sectors) {
        if (data.size() < sectors * kSector) data.resize(sectors * kSector, 0);
    }
    void Write(size_t sector, const void* p, size_t n) {
        Ensure(sector + (n + kSector - 1) / kSector);
        std::memcpy(data.data() + sector * kSector, p, n);
    }
    void WriteString(size_t sector, const std::string& s) {
        Write(sector, s.data(), s.size());
    }

    static std::vector<uint8_t> RootRecord(uint32_t lba, uint32_t bytes) {
        std::vector<uint8_t> rec;
        AddRecord(rec, std::string(1, '\0'), lba, bytes, 0x02);
        return rec;
    }

    void MakePvd(bool udf) {
        Ensure(20);
        const size_t p = 16 * kSector;
        data[p] = 1;
        std::memcpy(data.data() + p + 1, "CD001", 5);
        data[p + 6] = 1;
        PutBoth32(data, p + 80, 64);       // volume space size
        PutBoth16(data, p + 120, 1);       // volume set size
        PutBoth16(data, p + 124, 1);       // volume sequence number
        PutBoth16(data, p + 128, 2048);    // logical block size
        const auto root = RootRecord(20, 2048);
        std::memcpy(data.data() + p + 156, root.data(), root.size());
        // terminator
        const size_t t = 17 * kSector;
        data[t] = 255;
        std::memcpy(data.data() + t + 1, "CD001", 5);
        data[t + 6] = 1;
        if (udf) {
            const size_t u = 18 * kSector;
            data[u] = 0;
            std::memcpy(data.data() + u + 1, "NSR02", 5);
            data[u + 6] = 1;
        }
    }

    // 正常 ISO：sources 下放给定的目录项和数据。
    void Make(const std::vector<std::pair<std::string, std::vector<uint8_t>>>& files,
              bool withSources = true, bool udf = false) {
        MakePvd(udf);
        // root directory
        std::vector<uint8_t> root;
        AddRecord(root, std::string(1, '\0'), 20, 2048, 0x02);
        AddRecord(root, std::string(1, '\1'), 20, 2048, 0x02);
        if (withSources) AddRecord(root, "SOURCES", 21, 2048, 0x02);
        Write(20, root.data(), root.size());

        std::vector<uint8_t> sources;
        AddRecord(sources, std::string(1, '\0'), 21, 2048, 0x02);
        AddRecord(sources, std::string(1, '\1'), 20, 2048, 0x02);
        uint32_t next = 30;
        for (const auto& f : files) {
            sources.clear();
            AddRecord(sources, std::string(1, '\0'), 21, 2048, 0x02);
            AddRecord(sources, std::string(1, '\1'), 20, 2048, 0x02);
            // 这一版每个 ISO 只放一个文件；多文件用 AddMulti 单独拼。
            AddRecord(sources, f.first, next, static_cast<uint32_t>(f.second.size()), 0);
            Write(21, sources.data(), sources.size());
            if (!f.second.empty()) Write(next, f.second.data(), f.second.size());
            Ensure(next + (f.second.size() + kSector - 1) / kSector);
            ++next;
        }
        Ensure(40);
    }

    // 多段：同一个名字两条目录项，第一条带 0x80。
    void MakeMultiExtent(const std::string& name, const std::vector<uint8_t>& part1,
                         const std::vector<uint8_t>& part2) {
        MakePvd(false);
        std::vector<uint8_t> root;
        AddRecord(root, std::string(1, '\0'), 20, 2048, 0x02);
        AddRecord(root, std::string(1, '\1'), 20, 2048, 0x02);
        AddRecord(root, "SOURCES", 21, 2048, 0x02);
        Write(20, root.data(), root.size());
        std::vector<uint8_t> sources;
        AddRecord(sources, std::string(1, '\0'), 21, 2048, 0x02);
        AddRecord(sources, std::string(1, '\1'), 20, 2048, 0x02);
        AddRecord(sources, name, 30, static_cast<uint32_t>(part1.size()), 0x80);
        AddRecord(sources, name, 31, static_cast<uint32_t>(part2.size()), 0x00);
        Write(21, sources.data(), sources.size());
        if (!part1.empty()) Write(30, part1.data(), part1.size());
        if (!part2.empty()) Write(31, part2.data(), part2.size());
        Ensure(40);
    }
};

std::wstring ScratchPath(const wchar_t* tag) {
    CreateDirectoryW(L"temp", nullptr);
    CreateDirectoryW(L"temp\\scratch", nullptr);
    wchar_t buf[260];
    swprintf(buf, 260, L"temp\\scratch\\iso-test-%ls-%lu-%d.bin", tag,
             static_cast<unsigned long>(GetCurrentProcessId()), ++g_fileSeq);
    return buf;
}

bool WriteBytes(const std::wstring& path, const std::vector<uint8_t>& data) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD wrote = 0;
    const bool ok = data.empty() ||
                    (WriteFile(h, data.data(), static_cast<DWORD>(data.size()),
                               &wrote, nullptr) &&
                     wrote == data.size());
    CloseHandle(h);
    return ok;
}

std::vector<uint8_t> Bytes(const char* s) {
    return std::vector<uint8_t>(s, s + std::strlen(s));
}

std::vector<uint8_t> ReadAllBytes(const std::wstring& path) {
    std::vector<uint8_t> data;
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return data;
    LARGE_INTEGER size{};
    if (GetFileSizeEx(h, &size) && size.QuadPart > 0 &&
        size.QuadPart <= 16 * 1024 * 1024) {
        data.resize(static_cast<size_t>(size.QuadPart));
        DWORD got = 0;
        if (!ReadFile(h, data.data(), static_cast<DWORD>(data.size()), &got,
                      nullptr) ||
            got != data.size())
            data.clear();
    }
    CloseHandle(h);
    return data;
}

std::wstring MakeIsoFile(const IsoBuilder& b, const wchar_t* tag) {
    const std::wstring path = ScratchPath(tag);
    if (!WriteBytes(path, b.data)) return std::wstring();
    return path;
}

void RemoveFile(const std::wstring& path) {
    if (!path.empty()) {
        DeleteFileW(path.c_str());
        DeleteFileW((path + L".part").c_str());
    }
}

}  // namespace

TEST(iso_reads_sources_install_esd) {
    IsoBuilder b;
    b.Make({{"INSTALL.ESD;1", Bytes("ESD!")}});
    const std::wstring iso = MakeIsoFile(b, L"esd");
    CHECK(!iso.empty());

    Iso9660Reader reader;
    IsoErrorInfo err;
    CHECK(reader.Open(iso, &err) == IsoOpenStatus::Ok);
    CHECK(!reader.HasUdf());
    std::vector<IsoEntry> entries;
    CHECK(reader.ListDirectory(L"SOURCES", entries, &err));
    CHECK_EQ(entries.size(), size_t(1));
    if (entries.size() == 1) {
        CHECK_EQ(entries[0].name, std::wstring(L"INSTALL.ESD"));
        CHECK_EQ(entries[0].size, 4ull);
    }
    IsoEntry e;
    CHECK(reader.FindEntry(L"sources\\install.esd", e, &err));
    std::vector<char> buf(8, 0);
    size_t got = 0;
    CHECK(reader.ReadEntry(e, 0, buf.data(), 4, got, &err));
    CHECK_EQ(got, size_t(4));
    CHECK_EQ(std::string(buf.data(), 4), std::string("ESD!"));
    RemoveFile(iso);
}

TEST(iso_multi_extent_concatenates) {
    IsoBuilder b;
    b.MakeMultiExtent("INSTALL.WIM;1", Bytes("abc"), Bytes("de"));
    const std::wstring iso = MakeIsoFile(b, L"multi");
    CHECK(!iso.empty());

    Iso9660Reader reader;
    IsoErrorInfo err;
    CHECK(reader.Open(iso, &err) == IsoOpenStatus::Ok);
    std::vector<IsoEntry> entries;
    CHECK(reader.ListDirectory(L"sources", entries, &err));
    CHECK_EQ(entries.size(), size_t(1));
    if (entries.size() == 1) {
        CHECK_EQ(entries[0].size, 5ull);
        CHECK_EQ(entries[0].extents.size(), size_t(2));
        char buf[8] = {};
        size_t got = 0;
        CHECK(reader.ReadEntry(entries[0], 0, buf, 5, got, &err));
        CHECK_EQ(got, size_t(5));
        CHECK_EQ(std::string(buf, 5), std::string("abcde"));
    }
    RemoveFile(iso);
}

TEST(iso_scan_no_sources) {
    IsoBuilder b;
    b.Make({{"BOOT.WIM;1", Bytes("boot")}}, /*withSources=*/false);
    const std::wstring iso = MakeIsoFile(b, L"nosrc");
    CHECK(!iso.empty());
    const IsoScanResult r = ScanIsoForInstallImages(iso);
    CHECK(r.status == IsoFindStatus::NoInstallImage);
    CHECK(r.candidates.empty());
    RemoveFile(iso);
}

TEST(iso_scan_finds_swm_parts) {
    IsoBuilder b;
    b.Make({{"INSTALL.SWM;1", Bytes("one")}});
    // 手工把 install2.swm 追加到 sources 目录（同一 ISO 夹具）。
    std::vector<uint8_t> sources;
    AddRecord(sources, std::string(1, '\0'), 21, 2048, 0x02);
    AddRecord(sources, std::string(1, '\1'), 20, 2048, 0x02);
    AddRecord(sources, "INSTALL.SWM;1", 30, 3, 0);
    AddRecord(sources, "INSTALL2.SWM;1", 31, 3, 0);
    b.Write(21, sources.data(), sources.size());
    b.WriteString(31, "two");
    b.Ensure(40);
    const std::wstring iso = MakeIsoFile(b, L"swm");
    CHECK(!iso.empty());

    const IsoScanResult r = ScanIsoForInstallImages(iso);
    CHECK(r.status == IsoFindStatus::Ok);
    CHECK_EQ(r.candidates.size(), size_t(1));
    const std::wstring out = ScratchPath(L"swmout");
    RemoveFile(out);
    RemoveFile(IsoPartFileName(out, 2));
    if (r.candidates.size() == 1) {
        CHECK_EQ(r.candidates[0].partCount, 2);
        CHECK_EQ(r.candidates[0].totalBytes, 6ull);
        CHECK_EQ(r.candidates[0].parts.size(), size_t(2));

        IsoExtractPlan plan;
        plan.isoPath = iso;
        plan.parts = r.candidates[0].parts;
        plan.outputFirst = out;
        plan.totalBytes = r.candidates[0].totalBytes;
        IsoExtractResult result;
        std::string err;
        CHECK_EQ(ExtractIsoImage(plan, {}, &result, err), 0);
        CHECK_EQ(result.outputs.size(), size_t(2));
        CHECK(ReadAllBytes(out) == Bytes("one"));
        CHECK(ReadAllBytes(IsoPartFileName(out, 2)) == Bytes("two"));
    }
    RemoveFile(IsoPartFileName(out, 2));
    RemoveFile(out);
    RemoveFile(iso);
}

TEST(iso_corrupt_directory_record_fails_without_output) {
    IsoBuilder b;
    b.Make({{"INSTALL.ESD;1", Bytes("data")}});
    b.data[21 * kSector] = 10;  // 第一条目录项长度 < 34
    const std::wstring iso = MakeIsoFile(b, L"bad");
    CHECK(!iso.empty());

    const IsoScanResult r = ScanIsoForInstallImages(iso);
    CHECK(r.status == IsoFindStatus::Corrupt);
    CHECK(r.candidates.empty());
    RemoveFile(iso);
}

TEST(iso_scan_udf_bridge_reports_udf) {
    // 实测 Server 2008 R2 / WinPE 维护盘：ISO9660 侧只有 README，sources
    // 在 UDF 区。必须提示 UDF，而不是“没有安装镜像”。
    IsoBuilder b;
    b.Make({{"BOOT.WIM;1", Bytes("boot")}}, /*withSources=*/false);
    b.Ensure(30);
    b.data[18 * kSector] = 0;
    std::memcpy(b.data.data() + 18 * kSector + 1, "NSR02", 5);
    b.data[18 * kSector + 6] = 1;
    const std::wstring iso = MakeIsoFile(b, L"udfbridge");
    CHECK(!iso.empty());
    const IsoScanResult r = ScanIsoForInstallImages(iso);
    CHECK(r.status == IsoFindStatus::UdfOnly);
    CHECK(r.hasUdf);
    RemoveFile(iso);
}

TEST(iso_udf_only_detected) {
    IsoBuilder b;
    b.Ensure(30);
    b.data[16 * kSector] = 0;
    std::memcpy(b.data.data() + 16 * kSector + 1, "NSR02", 5);
    b.data[16 * kSector + 6] = 1;
    b.data[17 * kSector] = 255;
    std::memcpy(b.data.data() + 17 * kSector + 1, "CD001", 5);
    const std::wstring iso = MakeIsoFile(b, L"udf");
    CHECK(!iso.empty());

    Iso9660Reader reader;
    IsoErrorInfo err;
    CHECK(reader.Open(iso, &err) == IsoOpenStatus::UdfOnly);
    const IsoScanResult r = ScanIsoForInstallImages(iso);
    CHECK(r.status == IsoFindStatus::UdfOnly);
    CHECK(r.hasUdf);
    RemoveFile(iso);
}

TEST(iso_extract_cancel_leaves_no_part) {
    IsoBuilder b;
    std::vector<uint8_t> big(2 * 1024 * 1024, 0x5A);
    b.Make({{"INSTALL.ESD;1", big}});
    const std::wstring iso = MakeIsoFile(b, L"cancel");
    CHECK(!iso.empty());
    const std::wstring out = ScratchPath(L"out-cancel");
    DeleteFileW(out.c_str());
    DeleteFileW((out + L".part").c_str());

    IsoExtractPlan plan;
    plan.isoPath = iso;
    plan.outputFirst = out;
    plan.parts.push_back(IsoImagePart{L"sources/install.esd", big.size(), 1});
    plan.totalBytes = big.size();
    IsoExtractResult result;
    std::string err;
    const int rc = ExtractIsoImage(
        plan, [](unsigned long long done, unsigned long long) {
            return done >= 1024 * 1024;  // 第一块后请求取消
        },
        &result, err);
    CHECK_EQ(rc, 2);
    CHECK_EQ(GetFileAttributesW(out.c_str()), INVALID_FILE_ATTRIBUTES);
    CHECK_EQ(GetFileAttributesW((out + L".part").c_str()),
             INVALID_FILE_ATTRIBUTES);
    RemoveFile(iso);
    RemoveFile(out);
}

TEST(iso_extract_success_and_existing) {
    IsoBuilder b;
    b.Make({{"INSTALL.ESD;1", Bytes("hello-esd")}});
    const std::wstring iso = MakeIsoFile(b, L"extract");
    CHECK(!iso.empty());
    const std::wstring out = ScratchPath(L"out");
    DeleteFileW(out.c_str());
    DeleteFileW((out + L".part").c_str());

    IsoExtractPlan plan;
    plan.isoPath = iso;
    plan.outputFirst = out;
    plan.parts.push_back(IsoImagePart{L"sources/install.esd", 9, 1});
    plan.totalBytes = 9;
    IsoExtractResult result;
    std::string err;
    CHECK_EQ(ExtractIsoImage(plan, {}, &result, err), 0);
    CHECK_EQ(result.bytes, 9ull);
    CHECK_EQ(GetFileAttributesW(out.c_str()) != INVALID_FILE_ATTRIBUTES, true);
    CHECK_EQ(GetFileAttributesW((out + L".part").c_str()),
             INVALID_FILE_ATTRIBUTES);

    // 不覆盖：保留原文件，返回 3。
    const int rc2 = ExtractIsoImage(plan, {}, nullptr, err);
    CHECK_EQ(rc2, 3);
    CHECK_EQ(GetFileAttributesW((out + L".part").c_str()),
             INVALID_FILE_ATTRIBUTES);

    // 覆盖：成功替换。
    plan.overwrite = true;
    CHECK_EQ(ExtractIsoImage(plan, {}, &result, err), 0);
    RemoveFile(iso);
    RemoveFile(out);
}

TEST(iso_output_names) {
    CHECK_EQ(IsoOutputStem(L"D:\\x\\Win10_22H2_x64.iso"),
             std::wstring(L"Win10_22H2_x64"));
    CHECK_EQ(IsoOutputFileName(L"D:\\x\\Win10_22H2_x64.iso", L"install.esd"),
             std::wstring(L"Win10_22H2_x64.esd"));
    // 真实 ISO9660 目录项是大写；输出扩展名按用户规格用小写。
    CHECK_EQ(IsoOutputFileName(L"D:\\x\\Win10.ISO", L"INSTALL.ESD"),
             std::wstring(L"Win10.esd"));
    CHECK_EQ(IsoPartFileName(L"D:\\x\\Win10.swm", 2),
             std::wstring(L"D:\\x\\Win102.swm"));
    CHECK_EQ(IsoExtractRequiredBytes(100),
             256ull * 1024 * 1024 + 100);
    CHECK_EQ(IsoExtractRequiredBytes(25ull * 1024 * 1024 * 1024),
             25ull * 1024 * 1024 * 1024 + 512ull * 1024 * 1024);
    int part = 0;
    CHECK(ClassifyIsoInstallName(L"INSTALL.SWM", &part) ==
          IsoInstallKind::Swm);
    CHECK_EQ(part, 1);
    CHECK(ClassifyIsoInstallName(L"install2.swm", &part) ==
          IsoInstallKind::Swm);
    CHECK_EQ(part, 2);
    CHECK(ClassifyIsoInstallName(L"install.wim") == IsoInstallKind::Wim);
    CHECK(ClassifyIsoInstallName(L"boot.wim") == IsoInstallKind::None);
}
