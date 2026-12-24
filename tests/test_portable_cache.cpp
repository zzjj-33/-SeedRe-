#include "tiny_test.h"
#include "common/portable_cache.h"
#include "common/xpress.h"
#include "common/lzma_codec.h"
#include <windows.h>
#include <winioctl.h>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

using namespace seedrecover::portable;
namespace {
void RemoveFixture(const std::wstring& p) {
    DWORD a = GetFileAttributesW(p.c_str());
    if (a == INVALID_FILE_ATTRIBUTES) return;
    if (!(a & FILE_ATTRIBUTE_DIRECTORY)) {
        SetFileAttributesW(p.c_str(), FILE_ATTRIBUTE_NORMAL); DeleteFileW(p.c_str()); return;
    }
    if (!(a & FILE_ATTRIBUTE_REPARSE_POINT)) {
        WIN32_FIND_DATAW fd{}; HANDLE h = FindFirstFileW((p + L"\\*").c_str(), &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                if (wcscmp(fd.cFileName, L".") && wcscmp(fd.cFileName, L"..")) RemoveFixture(p + L"\\" + fd.cFileName);
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
    }
    RemoveDirectoryW(p.c_str());
}
bool Put(const std::wstring& p, const std::string& bytes) {
    HANDLE h = CreateFileW(p.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD n = 0; bool ok = WriteFile(h, bytes.data(), (DWORD)bytes.size(), &n, nullptr) && n == bytes.size();
    CloseHandle(h); return ok;
}
std::string Get(const std::wstring& p) {
    HANDLE h = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return {};
    std::string bytes(GetFileSize(h, nullptr), '\0'); DWORD n = 0;
    if (!ReadFile(h, bytes.data(), (DWORD)bytes.size(), &n, nullptr) || n != bytes.size()) bytes.clear();
    CloseHandle(h); return bytes;
}
template<class T> void Append(std::string& bytes, T v) { bytes.append(reinterpret_cast<const char*>(&v), sizeof(v)); }
void Entry(std::string& bytes, const std::string& name, const std::string& data, bool compress = false,
           USHORT format = seedrecover::xpress::kFormat) {
    std::vector<unsigned char> input(data.begin(), data.end()), packed;
    bool compressed = compress && seedrecover::xpress::Compress(input, packed, format);
    bytes += compressed ? (format == seedrecover::xpress::kLegacyFormat ? "ZJF2" : "ZJF3") : "ZJF1";
    Append<std::uint32_t>(bytes, (std::uint32_t)name.size());
    Append<std::uint64_t>(bytes, compressed ? packed.size() : data.size());
    Append<std::uint64_t>(bytes, data.size()); Append<std::uint64_t>(bytes, 0);
    bytes += name;
    if (compressed) bytes.append((const char*)packed.data(), packed.size()); else bytes += data;
}
std::string Package(char version, bool drivers = false) {
    std::string bytes = "S";
    Entry(bytes, "SeedRecover.exe", std::string(128, version), true);
    Entry(bytes, "SeedRecoverUI.exe", std::string(128, version));
    Entry(bytes, "SeedRecover_x86.exe", std::string(128, version));
    Entry(bytes, "x64/SeedRecover.exe", std::string(128, version));
    Entry(bytes, "bootfiles/test.bin", "boot");
    Entry(bytes, "libwim-15.dll", "dynamic-library");
    if (drivers) Entry(bytes, "Drivers/test.inf", "driver");
    bytes += "ZJENDZJFT"; Append<std::uint64_t>(bytes, 1); return bytes;
}
bool Junction(const std::wstring& link, const std::wstring& target) {
    if (!CreateDirectoryW(link.c_str(), nullptr)) return false;
    std::wstring sub = L"\\??\\" + target;
    std::vector<unsigned char> buf(16 + (sub.size()+1+target.size()+1)*sizeof(wchar_t));
    auto tag = (DWORD)IO_REPARSE_TAG_MOUNT_POINT;
    auto len = (WORD)(buf.size()-8), subLen = (WORD)(sub.size()*2);
    auto printOff = (WORD)((sub.size()+1)*2), printLen = (WORD)(target.size()*2);
    memcpy(buf.data(), &tag, 4); memcpy(buf.data()+4, &len, 2);
    memcpy(buf.data()+10, &subLen, 2); memcpy(buf.data()+12, &printOff, 2); memcpy(buf.data()+14, &printLen, 2);
    memcpy(buf.data()+16, sub.c_str(), (sub.size()+1)*2);
    memcpy(buf.data()+16+printOff, target.c_str(), (target.size()+1)*2);
    HANDLE h = CreateFileW(link.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                          FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD got = 0; bool ok = DeviceIoControl(h, FSCTL_SET_REPARSE_POINT, buf.data(), (DWORD)buf.size(), nullptr, 0, &got, nullptr);
    CloseHandle(h); return ok;
}
struct Fixture {
    std::wstring root, prefix;
    HANDLE package = INVALID_HANDLE_VALUE;
    std::uint64_t total = 0;
    Fixture() {
        wchar_t cwd[32768]{}; GetCurrentDirectoryW(32768, cwd);
        auto temp = std::wstring(cwd) + L"\\temp", scratch = temp + L"\\scratch";
        CreateDirectoryW(temp.c_str(), nullptr); CreateDirectoryW(scratch.c_str(), nullptr);
        static unsigned seq = 0; prefix = scratch + L"\\test-cache-";
        root = prefix + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(++seq);
        CHECK(CreateDirectoryW(root.c_str(), nullptr));
    }
    ~Fixture() {
        if (package != INVALID_HANDLE_VALUE) CloseHandle(package);
        if (root.rfind(prefix, 0) == 0) RemoveFixture(root);
    }
    void Load(const std::string& bytes) {
        if (package != INVALID_HANDLE_VALUE) CloseHandle(package);
        CHECK(Put(root + L"\\package.bin", bytes)); total = bytes.size();
        package = CreateFileW((root + L"\\package.bin").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        CHECK(package != INVALID_HANDLE_VALUE);
    }
    bool Prepare(CacheSession& s, const CacheFault& fault = {}) {
        std::string error;
        return PrepareCache(package, 1, total, root + L"\\cache", s, error, fault);
    }
    void Install(char v, bool drivers = false) {
        Load(Package(v, drivers)); CacheSession s; CHECK(Prepare(s));
    }
};
}

TEST(portable_cache_full_compressed_extract_and_same_version_reuse) {
    Fixture f; f.Install('a');
    CHECK_EQ(Get(f.root + L"\\cache\\app\\SeedRecover.exe"), std::string(128, 'a'));
    CacheSession s; CHECK(f.Prepare(s));
    CHECK(GetFileAttributesW((f.root + L"\\cache\\app.previous").c_str()) == INVALID_FILE_ATTRIBUTES);
    CHECK(GetFileAttributesW((s.app + L"\\.zj-ready").c_str()) != INVALID_FILE_ATTRIBUTES);
}
TEST(portable_cache_legacy_four_byte_terminator_and_exact_end_boundary) {
    Fixture f;
    auto legacy = Package('a');
    legacy.erase(legacy.size() - 13, 1); // remove D, as historical production pack-self did
    f.Load(legacy);
    { CacheSession s; CHECK(f.Prepare(s)); }
    CHECK_EQ(Get(f.root + L"\\cache\\app\\SeedRecover.exe"), std::string(128, 'a'));
    auto bad = Package('b');
    bad.insert(bad.size() - 12, "garbage");
    f.Load(bad);
    { CacheSession s; CHECK(!f.Prepare(s)); }
    CHECK_EQ(Get(f.root + L"\\cache\\app\\SeedRecover.exe"), std::string(128, 'a'));
}
TEST(portable_cache_accepts_legacy_huffman_and_new_win7_lznt1_payloads) {
    for (USHORT format : {seedrecover::xpress::kFormat, seedrecover::xpress::kLegacyFormat}) {
        Fixture f; std::string bytes = "S";
        Entry(bytes, "SeedRecover.exe", std::string(2048, 'a'), true, format);
        Entry(bytes, "SeedRecoverUI.exe", std::string(2048, 'b'), true, format);
        bytes += "ZJENDZJFT"; Append<std::uint64_t>(bytes, 1);
        f.Load(bytes); CacheSession s; CHECK(f.Prepare(s));
        CHECK_EQ(Get(s.app + L"\\SeedRecover.exe"), std::string(2048, 'a'));
        CHECK_EQ(Get(s.app + L"\\SeedRecoverUI.exe"), std::string(2048, 'b'));
    }
}
// Independent fixture: Python 3.13 stdlib lzma FORMAT_ALONE, 8MiB dictionary,
// lc=3/lp=0/pb=2, with its redundant 8-byte size removed for ZJF4.
static std::string LzmaPackage(int damage = 0) {
    const char* hex = "5d000080000027194ae202b1e3510b59749614eda530f53c7e58f05ef611f821e724496d808b518de36ffe4b3f0e9e1075944c78f36ba388927d07e0a0bb22fb180539beb6c13528730d31a1fe637380";
    std::string packed;
    auto digit = [](char c) { return c <= '9' ? c-'0' : c-'a'+10; };
    for (size_t i = 0; hex[i]; i += 2) packed += char(digit(hex[i])*16 + digit(hex[i+1]));
    if (damage == 1) packed.pop_back(); // truncated EOS
    if (damage == 2) packed += 'x';     // trailing garbage
    if (damage == 3) packed[0] = char(255); // unsupported properties
    if (damage == 4) packed[4] = char(127); // unbounded dictionary
    std::string bytes = "S";
    const std::string name = "SeedRecover.exe";
    bytes += "ZJF4"; Append<std::uint32_t>(bytes, name.size());
    Append<std::uint64_t>(bytes, packed.size()); Append<std::uint64_t>(bytes, 3136);
    Append<std::uint64_t>(bytes, 0); bytes += name; bytes += packed;
    Entry(bytes, "SeedRecoverUI.exe", "gui");
    bytes += "ZJENDZJFT"; Append<std::uint64_t>(bytes, 1);
    return bytes;
}
TEST(portable_cache_lzma_independent_fixture_upgrade_and_corruption_preserve_old) {
    Fixture f; f.Install('a');
    const auto app = f.root + L"\\cache\\app";
    CHECK(CreateDirectoryW((app + L"\\logs").c_str(), nullptr));
    CHECK(Put(app + L"\\logs\\history.jsonl", "history"));
    CHECK(Put(app + L"\\restore-task.conf", "action=returnold\n"));
    for (int damage : {1, 2, 3, 4}) {
        f.Load(LzmaPackage(damage)); { CacheSession s; CHECK(!f.Prepare(s)); }
        CHECK_EQ(Get(app + L"\\SeedRecover.exe"), std::string(128, 'a'));
        CHECK_EQ(Get(app + L"\\restore-task.conf"), std::string("action=returnold\n"));
        CHECK_EQ(Get(app + L"\\logs\\history.jsonl"), std::string("history"));
    }
    f.Load(LzmaPackage()); { CacheSession s; CHECK(f.Prepare(s)); }
    std::string expected;
    for (int i = 0; i < 64; ++i) expected += "New compression keeps all drivers and Windows 7.\n";
    CHECK_EQ(Get(app + L"\\SeedRecover.exe"), expected);
    CHECK_EQ(Get(app + L"\\restore-task.conf"), std::string("action=returnold\n"));
    CHECK_EQ(Get(app + L"\\logs\\history.jsonl"), std::string("history"));
    { CacheSession s; CHECK(f.Prepare(s)); }
}
TEST(lzma_encoder_roundtrip_smaller_or_raw_and_bounded_decode) {
    std::vector<unsigned char> raw(65536, 'a'), packed, decoded;
    CHECK(seedrecover::lzma::Compress(raw, packed));
    CHECK(packed.size() < raw.size());
    CHECK(seedrecover::lzma::Decompress(packed.data(), packed.size(), raw.size(), decoded));
    CHECK(decoded == raw);
    CHECK(!seedrecover::lzma::Decompress(packed.data(), packed.size(), raw.size()+1, decoded));
    CHECK(decoded.empty());
    CHECK(!seedrecover::lzma::Decompress(packed.data(), packed.size(), seedrecover::lzma::kMaxRaw+1, decoded));
    packed[0] = 44; // legal LZMA props, but lc=8/lp=4 exceeds memory budget
    CHECK(!seedrecover::lzma::Decompress(packed.data(), packed.size(), raw.size(), decoded));
    raw.assign(5, 'a');
    CHECK(!seedrecover::lzma::Compress(raw, packed));
    CHECK(packed.empty());
}
TEST(portable_cache_upgrade_preserves_pending_and_logs_not_old_payload_or_drivers) {
    Fixture f; f.Install('a', true);
    const auto app = f.root + L"\\cache\\app";
    CHECK(CreateDirectoryW((app + L"\\logs").c_str(), nullptr));
    CHECK(Put(app + L"\\logs\\history.jsonl", "history"));
    CHECK(Put(app + L"\\pending-restore.txt", "time=20261111\ntarget=C:\n"));
    CHECK(Put(app + L"\\restore-task.conf", "action=returnold\n"));
    CHECK(Put(app + L"\\obsolete.dll", "old"));
    f.Load(Package('b')); { CacheSession s; CHECK(f.Prepare(s)); }
    CHECK_EQ(Get(app + L"\\SeedRecover.exe"), std::string(128, 'b'));
    CHECK_EQ(Get(app + L"\\logs\\history.jsonl"), std::string("history"));
    CHECK_EQ(Get(app + L"\\restore-task.conf"), std::string("action=returnold\n"));
    CHECK_CONTAINS(Get(app + L"\\pending-restore.txt"), "target=C:");
    CHECK(GetFileAttributesW((app + L"\\Drivers").c_str()) == INVALID_FILE_ATTRIBUTES);
    CHECK(GetFileAttributesW((app + L"\\obsolete.dll").c_str()) == INVALID_FILE_ATTRIBUTES);
    CHECK_EQ(Get(f.root + L"\\cache\\app.previous\\SeedRecover.exe"), std::string(128, 'a'));
}
TEST(portable_cache_disk_full_never_publishes_partial_or_deletes_old) {
    Fixture f; f.Install('a'); f.Load(Package('b'));
    CacheFault fault; fault.writeLimit = 128;
    { CacheSession s; CHECK(!f.Prepare(s, fault)); }
    CHECK_EQ(Get(f.root + L"\\cache\\app\\SeedRecover.exe"), std::string(128, 'a'));
    CHECK(GetFileAttributesW((f.root + L"\\cache\\app.staging\\.zj-ready").c_str()) == INVALID_FILE_ATTRIBUTES);
    { CacheSession s; CHECK(f.Prepare(s)); }
    CHECK_EQ(Get(f.root + L"\\cache\\app\\SeedRecover.exe"), std::string(128, 'b'));
}
TEST(portable_cache_publish_failure_rolls_back_and_interrupt_recovers_before_parse) {
    Fixture f; f.Install('a'); f.Load(Package('b'));
    CacheFault fault; fault.beforePublish = true;
    { CacheSession s; CHECK(!f.Prepare(s, fault)); }
    CHECK_EQ(Get(f.root + L"\\cache\\app\\SeedRecover.exe"), std::string(128, 'a'));
    fault.beforePublish = false; fault.afterOldRename = true;
    { CacheSession s; CHECK(!f.Prepare(s, fault)); }
    CHECK(GetFileAttributesW((f.root + L"\\cache\\app").c_str()) == INVALID_FILE_ATTRIBUTES);
    f.Load("invalid");
    { CacheSession s; CHECK(!f.Prepare(s)); }
    CHECK_EQ(Get(f.root + L"\\cache\\app\\SeedRecover.exe"), std::string(128, 'a'));
    f.Load(Package('b')); { CacheSession s; CHECK(f.Prepare(s)); }
}
TEST(portable_cache_active_child_and_concurrent_preparers_are_serialized) {
    Fixture f; f.Install('a');
    {
        CacheSession live; CHECK(f.Prepare(live)); live.ReleaseLock();
        f.Load(Package('b')); CacheSession upgrade; CHECK(!f.Prepare(upgrade));
    }
    { CacheSession next; CHECK(f.Prepare(next)); }
    // Two actual threads, independent handles to the same package/cache.
    HANDLE other = CreateFileW((f.root + L"\\package.bin").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    CHECK(other != INVALID_HANDLE_VALUE);
    bool first = false, second = false;
    std::thread a([&] { CacheSession s; std::string err; first = PrepareCache(f.package, 1, f.total, f.root + L"\\cache", s, err); });
    std::thread b([&] { CacheSession s; std::string err; second = PrepareCache(other, 1, f.total, f.root + L"\\cache", s, err); });
    a.join(); b.join(); CloseHandle(other);
    CHECK(first); CHECK(second);
}
TEST(portable_cache_corruption_or_missing_payload_is_rebuilt) {
    Fixture f; f.Install('a'); const auto app = f.root + L"\\cache\\app";
    CHECK(Put(app + L"\\SeedRecover.exe", std::string(128, 'x')));
    { CacheSession s; CHECK(f.Prepare(s)); }
    CHECK_EQ(Get(app + L"\\SeedRecover.exe"), std::string(128, 'a'));
    CHECK(DeleteFileW((app + L"\\SeedRecoverUI.exe").c_str()));
    { CacheSession s; CHECK(f.Prepare(s)); }
    CHECK_EQ(Get(app + L"\\SeedRecoverUI.exe"), std::string(128, 'a'));
}
// 首启只解核心 + 本机架构；救援资产和另一架构按需物化。物化必须绑定同一
// 载荷哈希：包被换过就拒绝混合两个版本。
TEST(portable_cache_defers_rescue_and_foreign_arch_until_needed) {
    Fixture f; f.Install('a'); const auto app = f.root + L"\\cache\\app";
    const auto boot = app + L"\\bootfiles\\test.bin";
    const auto x86 = app + L"\\SeedRecover_x86.exe";
    CHECK(GetFileAttributesW((app + L"\\SeedRecover.exe").c_str()) != INVALID_FILE_ATTRIBUTES);
    CHECK(GetFileAttributesW((app + L"\\x64\\SeedRecover.exe").c_str()) != INVALID_FILE_ATTRIBUTES);
    CHECK(GetFileAttributesW(boot.c_str()) == INVALID_FILE_ATTRIBUTES);
    CHECK(GetFileAttributesW(x86.c_str()) == INVALID_FILE_ATTRIBUTES);
    std::string err;
    CHECK(Materialize(app, f.root + L"\\package.bin", kAuxBoot, err));
    CHECK_EQ(Get(boot), std::string("boot"));
    CHECK(GetFileAttributesW(x86.c_str()) == INVALID_FILE_ATTRIBUTES);
    CHECK(Materialize(app, f.root + L"\\package.bin", kAuxAll, err));
    CHECK_EQ(Get(x86), std::string(128, 'a'));
    // A replaced container must not be mixed into the running generation.
    f.Load(Package('b'));
    CHECK(!Materialize(app, f.root + L"\\package.bin", kAuxBoot, err));
    CHECK_EQ(Get(boot), std::string("boot"));
    { CacheSession s; CHECK(f.Prepare(s)); }
    CHECK_EQ(Get(app + L"\\SeedRecover.exe"), std::string(128, 'b'));
}
// 2026-12-07 暖启动：包身份 + 文件大小/时间封签命中时不再全量哈希；
// 封签缺失/损坏/文件时间变化一律回落到完整 SHA-256，绝不跳过校验直接信任。
TEST(portable_cache_warm_start_seal_and_full_fallback) {
    Fixture f; f.Install('a'); const auto app = f.root + L"\\cache\\app";
    const auto seal = f.root + L"\\cache\\.zj-seal";
    auto set_mtime = [](const std::wstring& p) {
        HANDLE h = CreateFileW(p.c_str(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ,
                               nullptr, OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE) return false;
        SYSTEMTIME st{};
        st.wYear = 2020; st.wMonth = 1; st.wDay = 2;
        FILETIME ft{};
        const bool ok = SystemTimeToFileTime(&st, &ft) && SetFileTime(h, nullptr, nullptr, &ft);
        CloseHandle(h);
        return ok;
    };
    { CacheSession s; CHECK(f.Prepare(s)); CHECK_EQ(s.mode, std::string("reuse-quick")); }
    CHECK(GetFileAttributesW(seal.c_str()) != INVALID_FILE_ATTRIBUTES);
    CHECK(DeleteFileW(seal.c_str()));
    { CacheSession s; CHECK(f.Prepare(s)); CHECK_EQ(s.mode, std::string("reuse-verify")); }
    CHECK(GetFileAttributesW(seal.c_str()) != INVALID_FILE_ATTRIBUTES);
    { CacheSession s; CHECK(f.Prepare(s)); CHECK_EQ(s.mode, std::string("reuse-quick")); }
    // 内容没变、只改时间：走完整校验后继续复用，不重解压。
    CHECK(set_mtime(app + L"\\SeedRecoverUI.exe"));
    { CacheSession s; CHECK(f.Prepare(s)); CHECK_EQ(s.mode, std::string("reuse-verify")); }
    { CacheSession s; CHECK(f.Prepare(s)); CHECK_EQ(s.mode, std::string("reuse-quick")); }
    // 封签内容损坏：忽略并回落到完整校验，不是拒绝启动。
    CHECK(Put(seal, "ZJSEAL1\n"));
    { CacheSession s; CHECK(f.Prepare(s)); CHECK_EQ(s.mode, std::string("reuse-verify")); }
}
TEST(portable_cache_package_timestamp_change_forces_full_verify) {
    Fixture f; f.Install('a');
    { CacheSession s; CHECK(f.Prepare(s)); CHECK_EQ(s.mode, std::string("reuse-quick")); }
    HANDLE h = CreateFileW((f.root + L"\\package.bin").c_str(), FILE_WRITE_ATTRIBUTES,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                           0, nullptr);
    CHECK(h != INVALID_HANDLE_VALUE);
    SYSTEMTIME st{};
    st.wYear = 2020; st.wMonth = 1; st.wDay = 2;
    FILETIME ft{};
    CHECK(SystemTimeToFileTime(&st, &ft));
    CHECK(SetFileTime(h, nullptr, nullptr, &ft) != FALSE);
    CloseHandle(h);
    { CacheSession s; CHECK(f.Prepare(s)); CHECK_EQ(s.mode, std::string("reuse-verify")); }
    { CacheSession s; CHECK(f.Prepare(s)); CHECK_EQ(s.mode, std::string("reuse-quick")); }
}
TEST(portable_cache_bad_paths_duplicates_truncation_and_decompression_fail_closed) {
    for (const wchar_t* p : {L"..\\escape", L"C:\\x", L"\\absolute", L"x:ads", L"x\\..\\y", L"x.\\y", L"CON.txt", L".zj-ready", L"logs\\a", L"restore-task.conf", L"x|y", L"x\\\\y"}) CHECK(!SafeEntryName(p));
    CHECK(SafeEntryName(L"x64\\SeedRecover.exe"));
    Fixture f; f.Install('a');
    std::string bad = "S"; Entry(bad, "../escape", "escape"); bad += "ZJENDZJFT"; Append<std::uint64_t>(bad, 1);
    f.Load(bad); { CacheSession s; CHECK(!f.Prepare(s)); }
    bad = "S"; Entry(bad, "SeedRecover.exe", "a"); Entry(bad, "SEEDRECOVER.EXE", "b"); bad += "ZJENDZJFT"; Append<std::uint64_t>(bad, 1);
    f.Load(bad); { CacheSession s; CHECK(!f.Prepare(s)); }
    bad = Package('b'); bad.erase(bad.size()-18, 1);
    f.Load(bad); { CacheSession s; CHECK(!f.Prepare(s)); }
    bad = Package('b'); bad[4] = '2'; // first entry compressed; destroy its stored bytes
    auto at = 1 + 32 + std::strlen("SeedRecover.exe");
    for (size_t i = at; i < at + 12; ++i) bad[i] = '\xff';
    f.Load(bad); { CacheSession s; CHECK(!f.Prepare(s)); }
    CHECK_EQ(Get(f.root + L"\\cache\\app\\SeedRecover.exe"), std::string(128, 'a'));
    CHECK(GetFileAttributesW((f.root + L"\\escape").c_str()) == INVALID_FILE_ATTRIBUTES);
}
TEST(portable_cache_runtime_copy_lock_and_update_lock_keep_old) {
    Fixture f; f.Install('a'); const auto app = f.root + L"\\cache\\app";
    CHECK(Put(app + L"\\pending-restore.txt", "pending"));
    HANDLE hold = CreateFileW((app + L"\\pending-restore.txt").c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    CHECK(hold != INVALID_HANDLE_VALUE); f.Load(Package('b'));
    { CacheSession s; CHECK(!f.Prepare(s)); }
    CloseHandle(hold);
    CHECK_EQ(Get(app + L"\\pending-restore.txt"), std::string("pending"));
    HANDLE lock = CreateFileW((f.root + L"\\cache\\.zj-cache-lock").c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    CacheFault fault; fault.lockWaitMs = 0;
    { CacheSession s; CHECK(!f.Prepare(s, fault)); }
    CloseHandle(lock);
    { CacheSession s; CHECK(f.Prepare(s)); }
}

TEST(portable_cache_legal_dynamic_library_replacement_is_not_overwritten) {
    Fixture f; f.Install('a'); const auto app = f.root + L"\\cache\\app";
    CHECK(Put(app + L"\\libwim-15.dll", "user-modified-LGPL-library"));
    { CacheSession s; CHECK(f.Prepare(s)); }
    CHECK_EQ(Get(app + L"\\libwim-15.dll"), std::string("user-modified-LGPL-library"));
    CHECK(GetFileAttributesW((f.root + L"\\cache\\app.previous").c_str()) == INVALID_FILE_ATTRIBUTES);
}

TEST(portable_cache_junction_staging_cannot_touch_external_tree) {
    Fixture f; f.Install('a');
    auto protectedDir = f.root + L"\\protected";
    CHECK(CreateDirectoryW(protectedDir.c_str(), nullptr));
    CHECK(Put(protectedDir + L"\\sentinel", "must stay"));
    CHECK(Junction(f.root + L"\\cache\\app.staging", protectedDir));
    f.Load(Package('b'));
    { CacheSession s; CHECK(!f.Prepare(s)); }
    CHECK_EQ(Get(protectedDir + L"\\sentinel"), std::string("must stay"));
    CHECK_EQ(Get(f.root + L"\\cache\\app\\SeedRecover.exe"), std::string(128, 'a'));
}
