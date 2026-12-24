#include "tiny_test.h"

#include <string>
#include <vector>

#include "boot/bcd.h"
#include "boot/bcd_parse.h"
#include <cstdlib>
#include <map>
#include <windows.h>
#include <sstream>
#include <algorithm>

namespace {

struct LoaderBcdFake {
    bool created = false;
    int corruptField = 0;
    bool keepDefault = false;
    bool liveDefault = false;
    // UEFI 的 ESP BCD 里还有一块 {fwbootmgr}（固件启动管理器），它也带
    // displayorder。真实 /enum all /v 输出里它排在 {bootmgr} 前面。
    bool withFirmwareManager = false;
    std::vector<std::wstring> commands;
};

LoaderBcdFake g_loaderBcd;

std::string LoaderStoreText(bool verbose = true) {
    const std::string third = "{aaaaaaaa-aaaa-aaaa-aaaa-aaaaaaaaaaaa}";
    const std::string standard(
        seedrecover::WindowsLoaderGuid(),
        seedrecover::WindowsLoaderGuid() +
            std::wcslen(seedrecover::WindowsLoaderGuid()));
    const std::string shown = verbose ? standard : "{default}";
    std::string out;
    if (g_loaderBcd.withFirmwareManager)
        out =
            "Firmware Boot Manager\r\n"
            "---------------------\r\n"
            "identifier              {a5a30fa2-3d06-4e9f-b5f4-a01df9d1fcba}\r\n"
            "displayorder            {9dea862c-5cdd-4e70-acc1-f32b344d4795}\r\n"
            "                        {6905f1e8-7cdc-11ed-8c1e-806e6f6e6963}\r\n"
            "timeout                 2\r\n"
            "\r\n";
    out +=
        "Windows Boot Manager\r\n"
        "--------------------\r\n"
        "identifier              {bootmgr}\r\n"
        "default                 " +
        (g_loaderBcd.created && !g_loaderBcd.keepDefault ? shown : third) +
        "\r\ndisplayorder            " +
        (g_loaderBcd.created && !g_loaderBcd.keepDefault ? shown : third) + "\r\n";
    if (g_loaderBcd.created) out += "                        " +
        (g_loaderBcd.keepDefault ? shown : third) + "\r\n";
    out +=
        "\r\nWindows Boot Loader\r\n"
        "-------------------\r\n"
        "identifier              " +
        third +
        "\r\ndevice                  partition=C:\r\n"
        + (g_loaderBcd.liveDefault ? std::string("osdevice                partition=C:\r\nsystemroot              \\Windows\r\n") : std::string()) +
        "path                    \\Windows\\system32\\winload.efi\r\n"
        "description             Ice local mode\r\n";
    if (g_loaderBcd.created) {
        out +=
            "\r\nWindows Boot Loader\r\n"
            "-------------------\r\n"
            "identifier              " +
            shown +
            "\r\ndevice                  partition=C:\r\n"
            "osdevice                " +
            (g_loaderBcd.corruptField == 1 ? std::string("partition=D:") : std::string("partition=C:")) +
            "\r\npath                    " +
            (g_loaderBcd.corruptField == 2 ? std::string("\\Missing\\winload.efi") : std::string("\\Windows\\system32\\winload.efi")) +
            "\r\nsystemroot              " +
            (g_loaderBcd.corruptField == 3 ? std::string("\\Missing") : std::string("\\Windows")) +
            "\r\ndescription             Windows 10\r\n";
    }
    return out;
}

int LoaderBcdRunner(const std::wstring&, const std::wstring& args,
                    std::string& out) {
    g_loaderBcd.commands.push_back(args);
    if (args.find(L"/enum all") != std::wstring::npos) {
        out = LoaderStoreText(args.find(L"/v") != std::wstring::npos);
        return 0;
    }
    if (args.find(L"/create ") != std::wstring::npos) {
        g_loaderBcd.created = true;
        return 0;
    }
    return 0;
}

bool SawCommand(const wchar_t* text) {
    for (const auto& cmd : g_loaderBcd.commands)
        if (cmd.find(text) != std::wstring::npos) return true;
    return false;
}

std::string HostOsName() {
    HKEY key = nullptr;
    wchar_t buf[32] = {};
    DWORD cb = sizeof(buf) - sizeof(wchar_t);
    DWORD type = 0;
    int build = 0;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                      L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", 0,
                      KEY_QUERY_VALUE, &key) == ERROR_SUCCESS) {
        if (RegQueryValueExW(key, L"CurrentBuildNumber", nullptr, &type,
                             reinterpret_cast<LPBYTE>(buf), &cb) == ERROR_SUCCESS &&
            (type == REG_SZ || type == REG_EXPAND_SZ))
            build = _wtoi(buf);
        RegCloseKey(key);
    }
    if (build >= 22000) return "Windows 11";
    if (build >= 10240) return "Windows 10";
    if (build >= 9600) return "Windows 8.1";
    return "Windows 7";
}

// Stateful BIOS store: the restored template's default (foreign) points to
// another partition and stays reachable while its source disk is attached.
struct InheritedBcdFake {
    bool targetCreated = false;
    bool targetListed = false;
    bool targetDefault = false;
    std::vector<std::wstring> commands;
};
InheritedBcdFake g_inheritedBcd;

std::string InheritedStoreText() {
    const std::string foreign = "{aaaaaaaa-aaaa-aaaa-aaaa-aaaaaaaaaaaa}";
    const std::string target(seedrecover::WindowsLoaderGuid(),
        seedrecover::WindowsLoaderGuid() + std::wcslen(seedrecover::WindowsLoaderGuid()));
    std::string out =
        "Windows Boot Manager\r\n--------------------\r\nidentifier {bootmgr}\r\n"
        "default                 " + (g_inheritedBcd.targetDefault ? target : foreign) +
        "\r\ndisplayorder            " + foreign;
    if (g_inheritedBcd.targetListed) out += " " + target;
    out += "\r\n\r\nWindows Boot Loader\r\n-------------------\r\nidentifier " +
        foreign + "\r\ndevice                  partition=D:\r\n"
        "osdevice                partition=D:\r\n"
        "path                    \\Windows\\system32\\winload.exe\r\n"
        "systemroot              \\Windows\r\ndescription             " + HostOsName() + "\r\n";
    if (g_inheritedBcd.targetCreated) {
        out += "\r\nWindows Boot Loader\r\n-------------------\r\nidentifier " +
            target + "\r\ndevice                  partition=C:\r\n"
            "osdevice                partition=C:\r\n"
            "path                    \\Windows\\system32\\winload.exe\r\n"
            "systemroot              \\Windows\r\ndescription             " + HostOsName() + "\r\n";
    }
    return out;
}

int InheritedBcdRunner(const std::wstring&, const std::wstring& args,
                       std::string& out) {
    g_inheritedBcd.commands.push_back(args);
    if (args.find(L"/enum all") != std::wstring::npos) {
        out = InheritedStoreText();
        return 0;
    }
    if (args.find(L"/create ") != std::wstring::npos) {
        g_inheritedBcd.targetCreated = true;
        return 0;
    }
    if (args.find(L"/displayorder ") != std::wstring::npos &&
        args.find(L" /addlast") != std::wstring::npos) {
        g_inheritedBcd.targetListed = true;
        return 0;
    }
    if (args.find(L"/default ") != std::wstring::npos) {
        g_inheritedBcd.targetDefault = true;
        return 0;
    }
    return 0;
}

bool InheritedSaw(const wchar_t* text) {
    for (const auto& cmd : g_inheritedBcd.commands)
        if (cmd.find(text) != std::wstring::npos) return true;
    return false;
}

}  // namespace

namespace {
int ObjectBcdRunner(const std::wstring&, const std::wstring& args, std::string& out) {
    CHECK(args.find(L"/enum ") == 0);
    CHECK(args.find(L" /v") != std::wstring::npos);
    if (g_loaderBcd.corruptField == 3) { out = "read failed"; return 1; }
    if (g_loaderBcd.corruptField == 2) { out = "no matching object"; return 0; }
    const std::string id(seedrecover::TemporaryGuid(),
        seedrecover::TemporaryGuid() + std::wcslen(seedrecover::TemporaryGuid()));
    out = g_loaderBcd.corruptField == 1
        ? "identifier {bootmgr}\nbootsequence " + id + "\n"
        : "Real-mode Boot Sector\n---------------------\nidentifier " + id +
          "\ndevice partition=C:\npath \\grldr.mbr\n";
    return 0;
}
}

TEST(bcd_object_query_distinguishes_hidden_reference_missing_and_failure) {
    seedrecover::BcdSetToolRunnerForTest(&ObjectBcdRunner);
    for (int kind = 0; kind < 4; ++kind) {
        g_loaderBcd.corruptField = kind;
        bool present = true;
        std::string out;
        const bool read = seedrecover::BcdQueryEntry(seedrecover::TemporaryGuid(), present, out);
        CHECK(read == (kind != 3));
        CHECK(present == (kind == 0));
    }
    seedrecover::BcdSetToolRunnerForTest(nullptr);
}

TEST(bcd_loader_is_added_without_replacing_third_party_entry) {
    g_loaderBcd = LoaderBcdFake{};
    seedrecover::BcdSetToolRunnerForTest(&LoaderBcdRunner);
    std::string log;
    CHECK(seedrecover::BcdEnsureWindowsLoaderEntry(
        L"S:\\EFI\\Microsoft\\Boot\\BCD", L"C:\\Windows", true, log));
    CHECK(g_loaderBcd.created);
    CHECK(SawCommand(L"/application osloader"));
    CHECK(SawCommand(L"device partition=C:"));
    CHECK(SawCommand(L"osdevice partition=C:"));
    CHECK(SawCommand(L"path \\Windows\\system32\\winload.efi"));
    CHECK(SawCommand(L"/displayorder "));
    CHECK(SawCommand(L" /addfirst"));
    CHECK(SawCommand(L"/default "));
    CHECK(SawCommand(L"/enum all /v"));
    CHECK_CONTAINS(LoaderStoreText(), "Ice local mode");

    // 后续幽灵项/重复项清理不能只按相同 device+winload 删除第三方自定义项。
    g_loaderBcd.commands.clear();
    std::string pruneLog;
    const auto pr = seedrecover::BcdPruneDeadEntries(
        L"S:\\EFI\\Microsoft\\Boot\\BCD", L"C:\\Windows", pruneLog);
    CHECK(pr.ok);
    CHECK(!SawCommand(L"/delete {aaaaaaaa-aaaa-aaaa-aaaa-aaaaaaaaaaaa}"));
    CHECK_CONTAINS(pruneLog, "keep custom loader");

    // 同一个 store 再收口只刷新固定条目，不制造第二个 loader。
    g_loaderBcd.commands.clear();
    CHECK(seedrecover::BcdEnsureWindowsLoaderEntry(
        L"S:\\EFI\\Microsoft\\Boot\\BCD", L"C:\\Windows", true, log));
    CHECK(!SawCommand(L"/create "));
    seedrecover::BcdSetToolRunnerForTest(nullptr);
}

TEST(bcd_bootmgr_fields_ignore_firmware_boot_manager_block) {
    // 2026-11-14 初心Win10x64(.80 实测) 的 ESP BCD 真实结构：{fwbootmgr} 和
    // {bootmgr} 都带 displayorder。字段必须只从 {bootmgr} 取，不能把两处
    // 同名行当成"字段重复"。
    const std::string text =
        "Firmware Boot Manager\r\n"
        "---------------------\r\n"
        "identifier              {a5a30fa2-3d06-4e9f-b5f4-a01df9d1fcba}\r\n"
        "displayorder            {9dea862c-5cdd-4e70-acc1-f32b344d4795}\r\n"
        "                        {6905f1e8-7cdc-11ed-8c1e-806e6f6e6963}\r\n"
        "timeout                 2\r\n"
        "\r\nWindows Boot Manager\r\n"
        "--------------------\r\n"
        "identifier              {9dea862c-5cdd-4e70-acc1-f32b344d4795}\r\n"
        "default                 {63d91073-7cdc-11ed-a8ac-000c2920c062}\r\n"
        "displayorder            {63d91073-7cdc-11ed-a8ac-000c2920c062}\r\n"
        "timeout                 30\r\n"
        "\r\nWindows Boot Loader\r\n"
        "-------------------\r\n"
        "identifier              {63d91073-7cdc-11ed-a8ac-000c2920c062}\r\n"
        "device                  partition=C:\r\n"
        "osdevice                partition=C:\r\n"
        "path                    \\Windows\\system32\\winload.efi\r\n"
        "systemroot              \\Windows\r\n"
        "description             Windows 10.22H2 Pro x64\r\n";
    bool has = false;
    std::string value;
    CHECK(seedrecover::BcdBootmgrField(text, "displayorder", has, value));
    CHECK(has);
    CHECK_EQ(value, "{63d91073-7cdc-11ed-a8ac-000c2920c062}");
    CHECK(seedrecover::BcdBootmgrField(text, "default", has, value));
    CHECK(has);
    CHECK_EQ(value, "{63d91073-7cdc-11ed-a8ac-000c2920c062}");
}

TEST(bcd_bootmgr_duplicate_field_inside_one_block_is_still_rejected) {
    const std::string text =
        "Windows Boot Manager\r\n"
        "--------------------\r\n"
        "identifier              {bootmgr}\r\n"
        "displayorder            {aaaaaaaa-aaaa-aaaa-aaaa-aaaaaaaaaaaa}\r\n"
        "displayorder            {bbbbbbbb-bbbb-bbbb-bbbb-bbbbbbbbbbbb}\r\n";
    bool has = true;
    std::string value;
    CHECK(!seedrecover::BcdBootmgrField(text, "displayorder", has, value));
}

TEST(bcd_loader_added_on_uefi_store_that_also_has_firmware_manager) {
    // 复现 2026-11-14 初心Win10x64 的失败：解压完成后报
    // "无法在保留第三方菜单的同时补建标准 Windows 启动项…："，冒号后为空。
    // 根因是 BcdBootmgrField 在 {fwbootmgr} 的 displayorder 上误判重复。
    g_loaderBcd = LoaderBcdFake{};
    g_loaderBcd.withFirmwareManager = true;
    seedrecover::BcdSetToolRunnerForTest(&LoaderBcdRunner);
    struct Reset { ~Reset() { seedrecover::BcdSetToolRunnerForTest(nullptr); } } reset;
    std::string log;
    CHECK(seedrecover::BcdEnsureWindowsLoaderEntry(
        L"S:\\EFI\\Microsoft\\Boot\\BCD", L"C:\\Windows", true, log));
    CHECK(g_loaderBcd.created);
    CHECK(SawCommand(L"/enum all /v"));
    CHECK(!log.empty());
}

TEST(bcd_loader_existing_default_uses_actual_identity_not_default_alias) {
    g_loaderBcd = LoaderBcdFake{};
    g_loaderBcd.created = true;
    seedrecover::BcdSetToolRunnerForTest(&LoaderBcdRunner);
    std::string log;
    CHECK(seedrecover::BcdEnsureWindowsLoaderEntry(
        L"S:\\EFI\\Microsoft\\Boot\\BCD", L"C:\\Windows", true, log));
    CHECK(!SawCommand(L"/create "));
    CHECK(SawCommand(L"/enum all /v"));
    seedrecover::BcdSetToolRunnerForTest(nullptr);
}

TEST(bcd_loader_rejects_partially_applied_device_path_and_systemroot) {
    seedrecover::BcdSetToolRunnerForTest(&LoaderBcdRunner);
    for (int bad = 1; bad <= 3; ++bad) {
        g_loaderBcd = LoaderBcdFake{};
        g_loaderBcd.created = true;
        g_loaderBcd.corruptField = bad;
        std::string log;
        CHECK(!seedrecover::BcdEnsureWindowsLoaderEntry(
            L"S:\\EFI\\Microsoft\\Boot\\BCD", L"C:\\Windows", true, log));
        CHECK_CONTAINS(log, "readback FAILED");
    }
    seedrecover::BcdSetToolRunnerForTest(nullptr);
}

namespace {
seedrecover::BcdEntryState DefaultProbe(const seedrecover::BcdEntryInfo& e, bool) {
    return e.id == "{aaaaaaaa-aaaa-aaaa-aaaa-aaaaaaaaaaaa}"
        ? seedrecover::BcdEntryState::Usable : seedrecover::BcdEntryState::Invalid;
}
seedrecover::BcdEntryState UnknownDefaultProbe(const seedrecover::BcdEntryInfo&, bool) {
    return seedrecover::BcdEntryState::Unknown;
}
}
TEST(bcd_loader_keeps_usable_default_and_appends_without_reordering) {
    g_loaderBcd = LoaderBcdFake{}; g_loaderBcd.keepDefault = true;
    seedrecover::BcdSetToolRunnerForTest(LoaderBcdRunner);
    seedrecover::BcdSetEntryProbeForTest(DefaultProbe);
    struct Reset { ~Reset() { seedrecover::BcdSetToolRunnerForTest(nullptr); } } reset;
    std::string log;
    CHECK(seedrecover::BcdEnsureWindowsLoaderEntry(
        L"S:\\EFI\\Microsoft\\Boot\\BCD", L"C:\\Windows", true, log));
    CHECK(!SawCommand(L"/default "));
    CHECK(!SawCommand(L" /addfirst"));
    CHECK(!SawCommand(L" /remove"));
    CHECK(SawCommand(L" /addlast"));
    CHECK_CONTAINS(log, "existing default and order kept");
    g_loaderBcd.commands.clear();
    CHECK(seedrecover::BcdEnsureWindowsLoaderEntry(
        L"S:\\EFI\\Microsoft\\Boot\\BCD", L"C:\\Windows", true, log));
    CHECK(!SawCommand(L"/displayorder "));
    g_loaderBcd.commands.clear(); std::string pruneLog;
    CHECK(seedrecover::BcdPruneDeadEntries(
        L"S:\\EFI\\Microsoft\\Boot\\BCD", L"C:\\Windows", pruneLog).ok);
    CHECK(!SawCommand((L"/delete " + std::wstring(seedrecover::WindowsLoaderGuid())).c_str()));
}
TEST(bcd_loader_unknown_default_is_kept_while_target_is_verified) {
    g_loaderBcd = LoaderBcdFake{};
    g_loaderBcd.keepDefault = true;
    seedrecover::BcdSetToolRunnerForTest(LoaderBcdRunner);
    seedrecover::BcdSetEntryProbeForTest(UnknownDefaultProbe);
    struct Reset { ~Reset() { seedrecover::BcdSetToolRunnerForTest(nullptr); } } reset;
    std::string log;
    CHECK(seedrecover::BcdEnsureWindowsLoaderEntry(
        L"S:\\EFI\\Microsoft\\Boot\\BCD", L"C:\\Windows", true, log));
    CHECK(!SawCommand(L"/default "));
    CHECK(SawCommand(L"/set "));
    CHECK(SawCommand(L" /addlast"));
    CHECK_CONTAINS(log, "existing default and order kept");
}

TEST(bcd_loader_restore_takes_over_inherited_source_default_keeping_order) {
    // 现场：热备还原到新盘后，目标 BCD 的 default 仍是源系统的 partition=C:。
    // 源盘在线时它看起来“可用”，独立启动目标盘却 0xc000000e；目标项只被
    // 追加到末尾。还原本轮应让目标接管默认，但保留菜单顺序。
    g_inheritedBcd = InheritedBcdFake{};
    seedrecover::BcdSetToolRunnerForTest(&InheritedBcdRunner);
    seedrecover::BcdSetEntryProbeForTest(&DefaultProbe);
    struct Reset { ~Reset() {
        seedrecover::BcdSetToolRunnerForTest(nullptr);
        seedrecover::BcdSetEntryProbeForTest(nullptr);
    } } reset;
    std::string log;
    CHECK(seedrecover::BcdEnsureWindowsLoaderEntry(
        L"C:\\Boot\\BCD", L"C:\\Windows", false, log,
        /*preferTargetDefault=*/true));
    CHECK(g_inheritedBcd.targetCreated);
    CHECK(g_inheritedBcd.targetListed);
    CHECK(g_inheritedBcd.targetDefault);
    CHECK(!InheritedSaw(L" /addfirst"));
    CHECK_CONTAINS(log, "inherited source default replaced; order kept");

    // 修复引导没有“刚还原到新盘”的上下文，仍按 PIT-285 保留可用默认/顺序。
    g_inheritedBcd = InheritedBcdFake{};
    std::string repairLog;
    CHECK(seedrecover::BcdEnsureWindowsLoaderEntry(
        L"C:\\Boot\\BCD", L"C:\\Windows", false, repairLog,
        /*preferTargetDefault=*/false));
    CHECK(g_inheritedBcd.targetListed);
    CHECK(!g_inheritedBcd.targetDefault);
    CHECK(!InheritedSaw(L"/default "));
    CHECK_CONTAINS(repairLog, "existing default and order kept");
}

TEST(bcd_bootsector_path_is_preserved_for_bios_resume_and_default_probe) {
    const std::string id = "{aaaaaaaa-aaaa-aaaa-aaaa-aaaaaaaaaaaa}";
    const std::string text = "Real-mode Boot Sector\n---------------------\nidentifier " + id +
        "\ndevice partition=C:\npath \\grldr.mbr\ndescription SeedRecover\n";
    const auto entries = seedrecover::BcdListEntries(text);
    CHECK_EQ(entries.size(), 1u);
    if (!entries.empty()) {
        CHECK_EQ(entries[0].path, "\\grldr.mbr");
        CHECK(!entries[0].isLoader);
        CHECK(seedrecover::BcdDeviceMatchesVolume(entries[0].device, {"C:"}));
    }
    CHECK(seedrecover::BcdListOsEntries(text).empty());
}

TEST(bcd_current_default_live_system_hive_lock_is_not_a_dead_os) {
    g_loaderBcd = LoaderBcdFake{};
    g_loaderBcd.keepDefault = g_loaderBcd.liveDefault = true;
    seedrecover::BcdSetToolRunnerForTest(LoaderBcdRunner);
    struct Reset { ~Reset() { seedrecover::BcdSetToolRunnerForTest(nullptr); } } reset;
    std::string log;
    CHECK(seedrecover::BcdEnsureWindowsLoaderEntry(
        L"S:\\EFI\\Microsoft\\Boot\\BCD", L"C:\\Windows", true, log));
    CHECK(!SawCommand(L"/default "));
    CHECK(SawCommand(L" /addlast"));
}

TEST(bcd_partial_fixture_cannot_fall_through_to_host_processes) {
    seedrecover::BcdSetToolRunnerForTest(nullptr);
    seedrecover::BcdSetEntryProbeForTest(DefaultProbe);
    struct Reset { ~Reset() { seedrecover::BcdSetEntryProbeForTest(nullptr); } } reset;
    std::string out; bool present = true;
    CHECK(!seedrecover::BcdQueryEntry(L"{bootmgr}", present, out));
    CHECK(!present);
    CHECK_CONTAINS(out, "process runner missing");
}

namespace {
std::map<std::string, seedrecover::BcdEntryInfo> menuEntries;
std::vector<std::string> menuOrder;
std::string menuDefault;
int menuTimeout = 30;
bool menuIgnoreOrder = false;
std::string menuLoseTargetOnDelete;
std::string menuNext;   // 非空 = {bootmgr} 的 bootsequence 引用（一次性启动）
std::vector<std::wstring> menuCommands;
std::wstring menuStore = L"S:\\BCD";
std::string Narrow(const std::wstring& value) { return {value.begin(), value.end()}; }
int MenuRunner(const std::wstring&, const std::wstring& args, std::string& out) {
    menuCommands.push_back(args);
    const std::wstring prefix = L"/store \"" + menuStore + L"\" ";
    CHECK(args.rfind(prefix, 0) == 0);
    if (args.rfind(prefix, 0) != 0) return 1;
    std::istringstream command(Narrow(args.substr(prefix.size())));
    std::string verb, id, field; command >> verb >> id;
    if (verb == "/enum") {
        out = "Windows Boot Manager\n--------------------\nidentifier {bootmgr}\ndefault " +
            menuDefault + "\ndisplayorder";
        for (const auto& guid : menuOrder) out += " " + guid;
        if (menuTimeout >= 0)
            out += "\ntimeout " + std::to_string(menuTimeout);
        if (!menuNext.empty()) out += "\nbootsequence " + menuNext;
        out += "\n\n";
        for (const auto& kv : menuEntries) {
            const auto& e = kv.second;
            out += "Windows Boot Loader\n-------------------\nidentifier " + kv.first +
                "\ndevice " + e.device + "\nosdevice " + e.osdevice + "\npath " +
                e.path + "\nsystemroot " + e.systemroot + "\ndescription " + e.description + "\n\n";
            for (const auto& option : e.extraOptions) {
                const auto separator = option.find('=');
                out += option.substr(0,separator) + " " + option.substr(separator + 1) + "\n";
            }
        }
        return 0;
    }
    if (verb == "/create") { menuEntries[id].id = id; return 0; }
    if (verb == "/delete") {
        menuEntries.erase(id);
        menuOrder.erase(std::remove(menuOrder.begin(), menuOrder.end(), id), menuOrder.end());
        if (!menuLoseTargetOnDelete.empty()) menuEntries.erase(menuLoseTargetOnDelete);
        return 0;
    }
    if (verb == "/default") { menuDefault = id; return 0; }
    if (verb == "/set") {
        command >> field; std::string value; std::getline(command, value);
        if (!value.empty() && value[0] == ' ') value.erase(0, 1);
        if (value.size() > 1 && value.front() == '"' && value.back() == '"')
            value = value.substr(1, value.size()-2);
        if (id == "{bootmgr}") {
            if (field == "default") menuDefault = value;
            else if (field == "timeout") menuTimeout = std::atoi(value.c_str());
            else if (field == "displaybootmenu") { /* 记录即可 */ }
            else if (field == "displayorder") {
                menuOrder.clear();
                std::istringstream ids(value);
                std::string guid;
                while (ids >> guid) menuOrder.push_back(guid);
            }
            return 0;
        }
        auto& e = menuEntries[id]; e.id = id;
        if (field == "device") e.device = value;
        else if (field == "osdevice") e.osdevice = value;
        else if (field == "path") e.path = value;
        else if (field == "systemroot") e.systemroot = value;
        else if (field == "description") e.description = value;
        return 0;
    }
    if (verb == "/displayorder") {
        command >> field;
        if (!menuIgnoreOrder) {
            auto at = std::find(menuOrder.begin(), menuOrder.end(), id);
            if (at != menuOrder.end()) menuOrder.erase(at);
            if (field == "/addfirst") menuOrder.insert(menuOrder.begin(), id);
            else menuOrder.push_back(id);
        }
        return 0;
    }
    return 1;
}
seedrecover::BcdEntryState MenuProbe(const seedrecover::BcdEntryInfo&, bool) {
    return seedrecover::BcdEntryState::Usable;
}
void SetOtherOsMenu() {
    menuStore = L"S:\\BCD";
    menuEntries.clear(); menuCommands.clear(); menuIgnoreOrder = false; menuLoseTargetOnDelete.clear();
    menuNext.clear(); menuTimeout = 30;
    menuDefault = Narrow(seedrecover::WindowsLoaderGuid());
    auto& e = menuEntries[menuDefault]; e.id = menuDefault;
    e.device = e.osdevice = "partition=D:";
    e.path = "\\Windows\\system32\\winload.efi"; e.systemroot = "\\Windows";
    e.description = "Windows 11"; menuOrder = {menuDefault};
}
}
TEST(bcd_shared_store_does_not_redirect_another_os_product_guid) {
    SetOtherOsMenu(); const auto other = menuEntries.begin()->second;
    const auto oldDefault = menuDefault;
    seedrecover::BcdSetToolRunnerForTest(MenuRunner);
    seedrecover::BcdSetEntryProbeForTest(MenuProbe);
    struct Reset { ~Reset() { seedrecover::BcdSetToolRunnerForTest(nullptr); } } reset;
    std::string log;
    CHECK(seedrecover::BcdEnsureWindowsLoaderEntry(L"S:\\BCD", L"C:\\Windows", true, log));
    CHECK_EQ(menuDefault, oldDefault); CHECK_EQ(menuOrder.front(), oldDefault);
    CHECK_EQ(menuEntries[oldDefault].device, other.device);
    CHECK_EQ(menuEntries[oldDefault].osdevice, other.osdevice);
    CHECK_EQ(menuEntries[oldDefault].description, other.description);
    CHECK_EQ(menuEntries.size(), 2u); CHECK_EQ(menuOrder.size(), 2u);
    CHECK_EQ(menuEntries[menuOrder.back()].device, "partition=C:");
    CHECK(seedrecover::BcdEnsureWindowsLoaderEntry(L"S:\\BCD", L"C:\\Windows", true, log));
    CHECK_EQ(menuEntries.size(), 2u);
}
TEST(bcd_default_preservation_rejects_success_without_menu_readback) {
    SetOtherOsMenu(); menuIgnoreOrder = true;
    seedrecover::BcdSetToolRunnerForTest(MenuRunner);
    seedrecover::BcdSetEntryProbeForTest(MenuProbe);
    struct Reset { ~Reset() { seedrecover::BcdSetToolRunnerForTest(nullptr); } } reset;
    std::string log;
    CHECK(!seedrecover::BcdEnsureWindowsLoaderEntry(L"S:\\BCD", L"C:\\Windows", true, log));
    CHECK_CONTAINS(log, "readback FAILED");
    CHECK_EQ(menuOrder.size(), 1u);
}
TEST(bcd_unknown_other_os_still_allows_an_independent_target_entry) {
    SetOtherOsMenu();
    const auto oldDefault = menuDefault;
    seedrecover::BcdSetToolRunnerForTest(MenuRunner);
    seedrecover::BcdSetEntryProbeForTest(UnknownDefaultProbe);
    struct Reset { ~Reset() { seedrecover::BcdSetToolRunnerForTest(nullptr); } } reset;
    std::string log;
    CHECK(seedrecover::BcdEnsureWindowsLoaderEntry(L"S:\\BCD", L"C:\\Windows", true, log));
    CHECK_EQ(menuDefault, oldDefault); CHECK_EQ(menuOrder.front(),oldDefault);
    CHECK_EQ(menuEntries[oldDefault].device,"partition=D:");
    CHECK_EQ(menuEntries[menuOrder.back()].device,"partition=C:");
    CHECK_EQ(menuEntries[menuOrder.back()].osdevice,"partition=C:");
}

TEST(bcd_prune_preserves_unknown_volumes_and_distinct_osdevice_targets) {
    SetOtherOsMenu();
    const auto originalDefault = menuDefault;
    auto loader = menuEntries[menuDefault];
    const std::string other = "{bbbbbbbb-bbbb-bbbb-bbbb-bbbbbbbbbbbb}";
    const std::string target = "{cccccccc-cccc-cccc-cccc-cccccccccccc}";
    const std::string locked = "{dddddddd-dddd-dddd-dddd-dddddddddddd}";
    loader.id = other; loader.device = "partition=C:"; loader.osdevice = "partition=Q:";
    menuEntries[other] = loader;
    loader.id = target; loader.osdevice = "partition=C:"; menuEntries[target] = loader;
    loader.id = locked; loader.device = loader.osdevice = "partition=Z:"; menuEntries[locked] = loader;
    menuOrder.insert(menuOrder.end(), {other, target, locked});
    seedrecover::BcdSetToolRunnerForTest(MenuRunner);
    seedrecover::BcdSetEntryProbeForTest(UnknownDefaultProbe);
    struct Reset { ~Reset() { seedrecover::BcdSetToolRunnerForTest(nullptr); } } reset;
    std::string log;
    const auto result = seedrecover::BcdPruneDeadEntries(L"S:\\BCD", L"C:\\Windows", log);
    CHECK(result.ok);
    CHECK(menuEntries.count(target) == 1);
    CHECK(menuEntries.count(other) == 1);
    CHECK(menuEntries.count(locked) == 1);
    CHECK_EQ(menuDefault, originalDefault);
    CHECK(std::find(menuOrder.begin(), menuOrder.end(), target) != menuOrder.end());
}

TEST(bcd_finishing_checks_final_target_and_preserves_distinct_boot_options) {
    using namespace seedrecover;
    for (int scenario = 0; scenario < 3; ++scenario) {
        SetOtherOsMenu();
        const auto oldDefault = menuDefault;
        auto loader = menuEntries[oldDefault];
        loader.device = loader.osdevice = "partition=C:";
        const std::string target = "{bbbbbbbb-bbbb-bbbb-bbbb-bbbbbbbbbbbb}";
        const std::string duplicate = "{cccccccc-cccc-cccc-cccc-cccccccccccc}";
        loader.id = target; menuEntries[target] = loader;
        loader.id = duplicate;
        if (scenario == 2) loader.extraOptions = {"safeboot=minimal"};
        menuEntries[duplicate] = loader; menuOrder.insert(menuOrder.end(), {target,duplicate});
        if (scenario == 1) menuLoseTargetOnDelete = target;
        BcdSetToolRunnerForTest(MenuRunner); BcdSetEntryProbeForTest(MenuProbe);
        struct Reset { ~Reset() { BcdSetToolRunnerForTest(nullptr); } } reset;
        std::string log;
        const bool ok = BcdFinalizeWindowsLoaderEntry(L"S:\\BCD", L"C:\\Windows", true, log, false);
        CHECK(ok == (scenario != 1));
        CHECK_EQ(menuDefault, oldDefault);
        CHECK(menuEntries.count(oldDefault) == 1);
        if (scenario != 1) CHECK(menuEntries.count(target) == 1);
        if (scenario == 2) CHECK(menuEntries.count(duplicate) == 1);
        else CHECK(menuEntries.count(duplicate) == 0);
    }
}

TEST(bcd_menu_timeout_default_30_is_not_a_user_choice) {
    using namespace seedrecover;
    CHECK_EQ(MenuTimeoutForUse(-1), 0);
    CHECK_EQ(MenuTimeoutForUse(0), 0);
    CHECK_EQ(MenuTimeoutForUse(5), 5);
    CHECK_EQ(MenuTimeoutForUse(30), 0);
    CHECK_EQ(MenuTimeoutForUse(60), 60);
}

TEST(bcd_store_timeout_reads_target_store_not_live_host) {
    using namespace seedrecover;
    SetOtherOsMenu();
    menuTimeout = 5;
    BcdSetToolRunnerForTest(MenuRunner);
    struct Reset { ~Reset() { BcdSetToolRunnerForTest(nullptr); } } reset;
    std::string log;
    CHECK_EQ(BcdGetStoreBootmgrTimeout(L"S:\\BCD", log), 5);
    menuTimeout = -1;
    CHECK_EQ(BcdGetStoreBootmgrTimeout(L"S:\\BCD", log), -1);
}

TEST(bcd_single_os_menu_preserves_existing_timeout_and_defaults_missing_to_zero) {
    using namespace seedrecover;
    SetOtherOsMenu();
    menuTimeout = 5;
    BcdSetToolRunnerForTest(MenuRunner);
    struct Reset { ~Reset() { BcdSetToolRunnerForTest(nullptr); } } reset;
    std::string log;
    CHECK(BcdQuietSingleOsMenu(L"S:\\BCD", log));
    CHECK_EQ(menuTimeout, 5);
    menuTimeout = 30;
    CHECK(BcdQuietSingleOsMenu(L"S:\\BCD", log));
    CHECK_EQ(menuTimeout, 0);
    menuTimeout = -1;
    CHECK(BcdQuietSingleOsMenu(L"S:\\BCD", log));
    CHECK_EQ(menuTimeout, 0);
}

TEST(bcd_finalize_removes_unknown_duplicate_windows_loader) {
    using namespace seedrecover;
    SetOtherOsMenu();
    const auto otherDefault = menuDefault;
    auto loader = menuEntries[otherDefault];
    const std::string target = "{bbbbbbbb-bbbb-bbbb-bbbb-bbbbbbbbbbbb}";
    loader.id = target;
    loader.device = loader.osdevice = "partition=C:";
    loader.description = "Windows 10";
    menuEntries[target] = loader;
    menuOrder.push_back(target);
    const std::string bad = "{cccccccc-cccc-cccc-cccc-cccccccccccc}";
    loader.id = bad;
    loader.device = loader.osdevice = "unknown";
    loader.description = "Windows";
    loader.systemroot = "\\Windows";
    loader.path = "\\Windows\\system32\\winload.efi";
    menuEntries[bad] = loader;
    menuOrder.push_back(bad);
    BcdSetToolRunnerForTest(MenuRunner);
    BcdSetEntryProbeForTest(MenuProbe);
    struct Reset {
        ~Reset() {
            BcdSetToolRunnerForTest(nullptr);
            BcdSetEntryProbeForTest(nullptr);
        }
    } reset;
    std::string log;
    CHECK(BcdFinalizeWindowsLoaderEntry(L"S:\\BCD", L"C:\\Windows", true, log, false));
    CHECK(menuEntries.count(bad) == 0);
    CHECK(std::find(menuOrder.begin(), menuOrder.end(), bad) == menuOrder.end());
    CHECK(menuEntries.count(target) == 1);
    CHECK_EQ(menuDefault, otherDefault);
    CHECK_CONTAINS(log, "remove corrupt Windows loader");
}

TEST(bcd_finalize_replaces_unknown_default_and_deletes_it) {
    using namespace seedrecover;
    menuStore = L"S:\\BCD";
    menuEntries.clear(); menuCommands.clear(); menuOrder.clear();
    menuIgnoreOrder = false; menuLoseTargetOnDelete.clear(); menuNext.clear();
    menuTimeout = 0;
    const std::string bad = "{cccccccc-cccc-cccc-cccc-cccccccccccc}";
    const std::string target = "{bbbbbbbb-bbbb-bbbb-bbbb-bbbbbbbbbbbb}";
    BcdEntryInfo e;
    e.id = bad;
    e.device = e.osdevice = "unknown";
    e.path = "\\Windows\\system32\\winload.efi";
    e.systemroot = "\\Windows";
    e.description = "Windows";
    menuEntries[bad] = e;
    e.id = target;
    e.device = e.osdevice = "partition=C:";
    e.description = "Windows 10";
    menuEntries[target] = e;
    menuDefault = bad;
    menuOrder = {bad, target};
    BcdSetToolRunnerForTest(MenuRunner);
    BcdSetEntryProbeForTest(MenuProbe);
    struct Reset {
        ~Reset() {
            BcdSetToolRunnerForTest(nullptr);
            BcdSetEntryProbeForTest(nullptr);
        }
    } reset;
    std::string log;
    CHECK(BcdFinalizeWindowsLoaderEntry(L"S:\\BCD", L"C:\\Windows", true, log, false));
    CHECK_EQ(menuDefault, target);
    CHECK(menuEntries.count(bad) == 0);
    CHECK(std::find(menuOrder.begin(), menuOrder.end(), bad) == menuOrder.end());
    CHECK(menuEntries.count(target) == 1);
}

TEST(bcd_prune_unknown_keeps_bootsequence_reference) {
    using namespace seedrecover;
    SetOtherOsMenu();
    const std::string bad = "{cccccccc-cccc-cccc-cccc-cccccccccccc}";
    auto e = menuEntries[menuDefault];
    e.id = bad;
    e.device = e.osdevice = "unknown";
    e.description = "Windows";
    menuEntries[bad] = e;
    menuOrder.push_back(bad);
    menuNext = bad;
    BcdSetToolRunnerForTest(MenuRunner);
    BcdSetEntryProbeForTest(MenuProbe);
    struct Reset {
        ~Reset() {
            BcdSetToolRunnerForTest(nullptr);
            BcdSetEntryProbeForTest(nullptr);
        }
    } reset;
    std::string log;
    CHECK(BcdPruneUnknownWindowsLoaders(L"S:\\BCD", L"C:\\Windows", log).ok);
    CHECK(menuEntries.count(bad) == 1);
    CHECK(std::find(menuOrder.begin(), menuOrder.end(), bad) != menuOrder.end());
}

TEST(bcd_ensure_does_not_repurpose_other_windows_roots_or_special_loaders) {
    using namespace seedrecover;
    for (int scenario = 0; scenario < 4; ++scenario) {
        SetOtherOsMenu();
        const auto originalDefault = menuDefault;
        auto other = menuEntries[originalDefault];
        const std::string id = "{eeeeeeee-eeee-eeee-eeee-eeeeeeeeeeee}";
        other.id = id; other.device = other.osdevice = "partition=C:";
        if (scenario == 0) {
            other.systemroot = "\\WinOther";
            other.path = "\\WinOther\\system32\\winload.efi";
        } else if (scenario == 1) other.extraOptions = {"safeboot=minimal"};
        else if (scenario == 2) other.extraOptions = {"debug=yes"};
        else other.device = other.osdevice = "boot";
        menuEntries[id] = other; menuOrder.push_back(id);
        BcdSetToolRunnerForTest(MenuRunner); BcdSetEntryProbeForTest(MenuProbe);
        struct Reset { ~Reset() { BcdSetToolRunnerForTest(nullptr); } } reset;
        std::string log;
        CHECK(BcdFinalizeWindowsLoaderEntry(L"S:\\BCD", L"C:\\Windows", true, log, false));
        CHECK_EQ(menuEntries[id].device, other.device);
        CHECK_EQ(menuEntries[id].osdevice, other.osdevice);
        CHECK_EQ(menuEntries[id].path, other.path);
        CHECK_EQ(menuEntries[id].systemroot, other.systemroot);
        CHECK(menuEntries[id].extraOptions == other.extraOptions);
        CHECK_EQ(menuEntries.size(), 3u);
        CHECK_EQ(menuDefault, originalDefault);
        CHECK(BcdFinalizeWindowsLoaderEntry(L"S:\\BCD", L"C:\\Windows", true, log, false));
        CHECK_EQ(menuEntries.size(), 3u);  // No new entry on the second repair.
    }
}

TEST(bcd_normal_target_options_do_not_force_a_new_entry_on_every_repair) {
    using namespace seedrecover;
    SetOtherOsMenu();
    const std::string id = "{eeeeeeee-eeee-eeee-eeee-eeeeeeeeeeee}";
    auto normal = menuEntries[menuDefault];
    normal.id = id; normal.device = normal.osdevice = "partition=C:";
    normal.extraOptions = {"inherit={bootloadersettings}", "nx=optin", "bootmenupolicy=standard"};
    menuEntries[id] = normal; menuOrder.push_back(id);
    BcdSetToolRunnerForTest(MenuRunner); BcdSetEntryProbeForTest(MenuProbe);
    struct Reset { ~Reset() { BcdSetToolRunnerForTest(nullptr); } } reset;
    std::string log;
    for (int i=0; i<2; ++i) {
        CHECK(BcdFinalizeWindowsLoaderEntry(L"S:\\BCD", L"C:\\Windows", true, log, false));
        CHECK_EQ(menuEntries.size(), 2u);
        CHECK(menuEntries[id].extraOptions == normal.extraOptions);
    }
}

TEST(bcd_boot_relative_template_is_only_reused_in_its_own_target_bios_store) {
    using namespace seedrecover;
    for (bool local : {true,false}) {
        SetOtherOsMenu(); const auto id = menuDefault;
        auto& loader = menuEntries[id]; loader.device = loader.osdevice = "boot";
        loader.path = "\\Windows\\system32\\winload.exe";
        menuStore = local ? L"C:\\Boot\\BCD" : L"S:\\BCD";
        BcdSetToolRunnerForTest(MenuRunner); BcdSetEntryProbeForTest(MenuProbe);
        struct Reset { ~Reset() { BcdSetToolRunnerForTest(nullptr); } } reset;
        std::string log;
        CHECK(BcdFinalizeWindowsLoaderEntry(menuStore, L"C:\\Windows", false, log, false));
        CHECK_EQ(menuEntries.size(), local ? 1u : 2u);
        CHECK_EQ(menuEntries[id].device, local ? "partition=C:" : "boot");
        CHECK(BcdFinalizeWindowsLoaderEntry(menuStore, L"C:\\Windows", false, log, false));
        CHECK_EQ(menuEntries.size(), local ? 1u : 2u);
    }
}

namespace {
std::vector<std::string> removalSequence;
std::map<std::string, bool> removalObjects;
int removalWrites = 0;
bool removalAutoTrim = false, removalNoDelete = false, removalForeignChange = false, removalBadRead = false;
bool removalBadObject = false;
bool removalRecreateObject = false;
bool removalHideSpecific = false;
int removalEnumFailure = 0;
std::string removalMissingText = "no matching object";
const std::string foreignA = "{aaaaaaaa-aaaa-aaaa-aaaa-aaaaaaaaaaaa}";
const std::string foreignB = "{bbbbbbbb-bbbb-bbbb-bbbb-bbbbbbbbbbbb}";
int RemovalRunner(const std::wstring&, const std::wstring& args, std::string& out) {
    std::istringstream words(Narrow(args)); std::string verb, id; words >> verb >> id;
    if (verb == "/enum") {
        if (id == "all") {
            out = "Gestionnaire de démarrage\n--------------------\nidentificateur {9dea862c-5cdd-4e70-acc1-f32b344d4795}\n";
            for (const auto& item : removalObjects) if (item.second)
                out += "\nHidden boot object\n--------------------\nKennung " + item.first + "\npath \\grldr.mbr\n";
            if (removalEnumFailure == 1) return 1;
            if (removalEnumFailure == 2) out = "success but unreadable";
            if (removalEnumFailure == 3) out += "\nBad block\n--------\nnot-an-id value\n";
            if (removalEnumFailure == 4) out += "\nDuplicate\n--------\nidentifier {9dea862c-5cdd-4e70-acc1-f32b344d4795}\n";
            return 0;
        } else if (id == "{bootmgr}") {
            out = removalBadRead ? "unparseable" : "Windows Boot Manager\n--------------------\nidentifier {bootmgr}\n";
            if (!removalSequence.empty()) {
                out += "bootsequence";
                for (const auto& item : removalSequence) out += " " + item;
                out += "\n";
            }
        } else out = removalBadObject ? "" : (removalObjects[id] && !removalHideSpecific
            ? "identifier " + id + "\npath \\grldr.mbr\n" : removalMissingText);
        return 0;
    }
    ++removalWrites;
    if (verb == "/delete") {
        if (!removalNoDelete) removalObjects[id] = false;
        if (removalAutoTrim && !removalNoDelete)
            removalSequence.erase(std::remove(removalSequence.begin(), removalSequence.end(), id), removalSequence.end());
        if (removalForeignChange) { removalSequence = {foreignB}; removalForeignChange = false; }
        if (removalRecreateObject && id == Narrow(seedrecover::TemporaryGuid()))
            removalObjects[Narrow(seedrecover::RecoveryGuid())] = true;
        return 0;
    }
    if (verb == "/bootsequence") {
        removalSequence = {id}; while (words >> id) removalSequence.push_back(id);
        return 0;
    }
    if (verb == "/deletevalue") { removalSequence.clear(); return 0; }
    return 1;
}
void ResetRemoval() {
    removalSequence.clear(); removalObjects.clear(); removalWrites = 0;
    removalAutoTrim = removalNoDelete = removalForeignChange = removalBadRead = false;
    removalBadObject = false;
    removalRecreateObject = false;
    removalHideSpecific = false; removalEnumFailure = 0;
    removalMissingText = "no matching object";
}
}
TEST(bcd_uninstall_absence_is_language_independent_and_full_store_includes_hidden_objects) {
    using namespace seedrecover;
    BcdSetToolRunnerForTest(RemovalRunner);
    struct Reset { ~Reset() { BcdSetToolRunnerForTest(nullptr); } } reset;
    for (const auto& message : {"Aucun objet correspondant", "Keine passenden Einträge", "一致するオブジェクトはありません", "没有匹配的对象"}) {
        ResetRemoval(); removalMissingText = message;
        removalSequence = {foreignA,foreignB}; std::string log;
        CHECK(BcdRemoveRecoveryBootReferences(log)); CHECK_EQ(removalWrites,0);
        CHECK(removalSequence == std::vector<std::string>({foreignA,foreignB}));
    }
    ResetRemoval(); removalHideSpecific = true;
    const auto recovery = Narrow(RecoveryGuid()); removalObjects[recovery] = true;
    removalSequence = {foreignA}; std::string log;
    CHECK(BcdRemoveRecoveryBootReferences(log));
    CHECK(!removalObjects[recovery]); CHECK(removalSequence == std::vector<std::string>{foreignA});
    for (int error = 1; error <= 4; ++error) {
        ResetRemoval(); removalEnumFailure = error;
        CHECK(!BcdRemoveRecoveryBootReferences(log)); CHECK_EQ(removalWrites,0);
    }
}
TEST(bcd_full_enumeration_rejects_truncated_or_duplicate_identifier_blocks) {
    using namespace seedrecover;
    const std::string manager = "Manager\n---------\nIdentificateur {9dea862c-5cdd-4e70-acc1-f32b344d4795}\n";
    std::vector<std::string> ids;
    CHECK(BcdEnumeratedObjectIds(manager, ids)); CHECK_EQ(ids.size(), 1u);
    for (const auto& text : {std::string(), std::string("access denied"),
        manager + "\nIncomplete\n--------\n", manager + "\n--------\n--------\n",
        manager + "\nBad\n--------\nidentifier {not-a-guid}\n", manager + manager})
        CHECK(!BcdEnumeratedObjectIds(text, ids));
}
TEST(bcd_uninstall_preserves_unrelated_one_time_choices_and_order) {
    using namespace seedrecover;
    BcdSetToolRunnerForTest(RemovalRunner);
    struct Reset { ~Reset() { BcdSetToolRunnerForTest(nullptr); } } reset;
    for (bool automatic : {false,true}) {
        ResetRemoval(); removalAutoTrim = automatic;
        const auto recovery = Narrow(RecoveryGuid()), temporary = Narrow(TemporaryGuid());
        removalObjects[recovery] = removalObjects[temporary] = true;
        removalSequence = {foreignA,recovery,foreignB,temporary};
        std::string log;
        CHECK(BcdRemoveRecoveryBootReferences(log));
        CHECK(removalSequence == std::vector<std::string>({foreignA,foreignB}));
        CHECK(!removalObjects[recovery]); CHECK(!removalObjects[temporary]);
    }
    for (const auto& sequence : {std::vector<std::string>{}, std::vector<std::string>{foreignA,foreignB}}) {
        ResetRemoval(); removalSequence = sequence; std::string log;
        CHECK(BcdRemoveRecoveryBootReferences(log));
        CHECK(removalSequence == sequence); CHECK_EQ(removalWrites,0);
    }
}
TEST(bcd_uninstall_stops_on_unknown_or_other_writer_changes) {
    using namespace seedrecover;
    BcdSetToolRunnerForTest(RemovalRunner);
    struct Reset { ~Reset() { BcdSetToolRunnerForTest(nullptr); } } reset;
    for (int failure=0; failure<3; ++failure) {
        ResetRemoval(); const auto recovery = Narrow(RecoveryGuid());
        removalObjects[recovery] = true; removalSequence = {foreignA,recovery};
        removalBadRead = failure == 0; removalNoDelete = failure == 1; removalForeignChange = failure == 2;
        std::string log; CHECK(!BcdRemoveRecoveryBootReferences(log));
        if (failure == 0) CHECK_EQ(removalWrites,0);
        if (failure == 1) CHECK(removalObjects[recovery]);
        if (failure == 2) CHECK(removalSequence == std::vector<std::string>{foreignB});
    }
    ResetRemoval(); removalBadObject = true; std::string log;
    CHECK(!BcdRemoveRecoveryBootReferences(log));
    CHECK_EQ(removalWrites,0);
    ResetRemoval(); removalAutoTrim = removalRecreateObject = true;
    const auto recovery = Narrow(RecoveryGuid()), temporary = Narrow(TemporaryGuid());
    removalObjects[recovery] = removalObjects[temporary] = true;
    removalSequence = {foreignA,recovery,temporary};
    CHECK(!BcdRemoveRecoveryBootReferences(log));
    CHECK(removalObjects[recovery]);
}

namespace {
std::string renameDevice, renameOsDevice, renameDescription;
std::vector<std::wstring> renameCommands;
int RenameRunner(const std::wstring&, const std::wstring& args, std::string& out) {
    renameCommands.push_back(args);
    const auto change = args.find(L" description \"");
    if (args.find(L"/set ") != std::wstring::npos && change != std::wstring::npos) {
        const auto begin = change + std::wcslen(L" description \"");
        renameDescription = Narrow(args.substr(begin, args.find(L'"', begin)-begin));
    }
    out = "Windows Boot Manager\n--------------------\nidentifier {bootmgr}\n"
          "default {aaaaaaaa-aaaa-aaaa-aaaa-aaaaaaaaaaaa}\n"
          "displayorder {aaaaaaaa-aaaa-aaaa-aaaa-aaaaaaaaaaaa}\n\n"
          "Windows Boot Loader\n-------------------\n"
          "identifier {aaaaaaaa-aaaa-aaaa-aaaa-aaaaaaaaaaaa}\n"
          "device " + renameDevice + "\nosdevice " + renameOsDevice +
          "\npath \\Windows\\system32\\winload.efi\nsystemroot \\Windows\n"
          "description " + renameDescription + "\n";
    if (args.find(L"/enum {current}") != std::wstring::npos)
        out.erase(0, out.find("Windows Boot Loader"));
    return 0;
}
int RenameWrites() {
    int n = 0;
    for (const auto& cmd : renameCommands)
        if (cmd.find(L"/set ") != std::wstring::npos) ++n;
    return n;
}
}

TEST(bcd_rename_uses_explicit_store_and_rejects_mixed_volume_identity) {
    seedrecover::BcdSetToolRunnerForTest(RenameRunner);
    struct Reset { ~Reset() { seedrecover::BcdSetToolRunnerForTest(nullptr); } } reset;
    for (const char* desc : {"Windows 7", "Windows 11"}) {
        renameCommands.clear(); renameDevice = "partition=C:";
        renameOsDevice = "partition=D:"; renameDescription = desc;
        std::string log;
        seedrecover::BcdRenameOsEntryForVolume(L'C', L"C:\\Windows", log,
                                            L"S:\\EFI\\Microsoft\\Boot\\BCD");
        CHECK_EQ(RenameWrites(), 0);
        for (const auto& cmd : renameCommands) {
            CHECK_CONTAINS(cmd, L"/store \"S:\\EFI\\Microsoft\\Boot\\BCD\"");
            if (cmd.find(L"/enum ") != std::wstring::npos) CHECK_CONTAINS(cmd, L" /v");
        }
    }
}

TEST(bcd_rename_accepts_device_alias_and_does_not_overwrite_custom_name) {
    wchar_t device[1024] = {};
    CHECK(QueryDosDeviceW(L"C:", device, 1024) != 0);
    renameDevice = "partition=" + std::string(device, device + std::wcslen(device));
    renameOsDevice = "partition=C:";
    seedrecover::BcdSetToolRunnerForTest(RenameRunner);
    struct Reset { ~Reset() { seedrecover::BcdSetToolRunnerForTest(nullptr); } } reset;
    int writes = 0;
    for (const char* desc : {"Windows 7", "Windows 11"}) {
        renameCommands.clear(); renameDescription = desc; std::string log;
        CHECK(seedrecover::BcdRenameOsEntryForVolume(L'C', L"C:\\Windows", log, L"S:\\BCD"));
        writes += RenameWrites();
    }
    CHECK(writes >= 1);
    renameCommands.clear(); renameDescription = "My Windows 7 work system";
    std::string log;
    seedrecover::BcdRenameOsEntryForVolume(L'C', L"C:\\Windows", log, L"S:\\BCD");
    CHECK_EQ(RenameWrites(), 0);
}

TEST(bcd_rename_missing_store_never_runs_live_bcdedit) {
    renameCommands.clear();
    seedrecover::BcdSetToolRunnerForTest(RenameRunner);
    struct Reset { ~Reset() { seedrecover::BcdSetToolRunnerForTest(nullptr); } } reset;
    std::string log;
    CHECK(!seedrecover::BcdRenameOsEntryForVolume(L'C', L"C:\\Windows", log, L""));
    CHECK(renameCommands.empty());
}
TEST(bcd_current_name_sync_keeps_custom_version_words) {
    renameCommands.clear(); renameDescription = "My Windows 7 work system";
    renameDevice = renameOsDevice = "partition=C:";
    seedrecover::BcdSetToolRunnerForTest(RenameRunner);
    struct Reset { ~Reset() { seedrecover::BcdSetToolRunnerForTest(nullptr); } } reset;
    std::string log;
    CHECK(!seedrecover::BcdSyncOsDescription(log));
    CHECK_EQ(RenameWrites(), 0);
}

namespace {
std::map<std::wstring, std::wstring> mgrFields;
bool mgrWriteFails = false;
int MgrRunner(const std::wstring&, const std::wstring& args, std::string& out) {
    const auto command = args.substr(args.find(L" /", 8) + 1);
    if (command == L"/enum {bootmgr} /v") {
        out = "Windows Boot Manager\n--------------------\nidentifier {9dea862c-5cdd-4e70-acc1-f32b344d4795}\n";
        for (const auto& kv : mgrFields) out += std::string(kv.first.begin(), kv.first.end()) +
            " " + std::string(kv.second.begin(), kv.second.end()) + "\n";
        return 0;
    }
    const std::wstring prefix = L"/set {bootmgr} ";
    if (command.rfind(prefix, 0) == 0) {
        const auto rest = command.substr(prefix.size()); const auto at = rest.find(L' ');
        mgrFields[rest.substr(0, at)] = rest.substr(at + 1); return mgrWriteFails ? 1 : 0;
    }
    const std::wstring del = L"/deletevalue {bootmgr} ";
    if (command.rfind(del, 0) == 0) { mgrFields.erase(command.substr(del.size())); return 0; }
    return 1;
}
}

TEST(bcd_bootmgr_transaction_restores_partial_writes_and_preserves_foreign_default) {
    using namespace seedrecover;
    mgrFields = {{L"default", L"{aaaaaaaa-aaaa-aaaa-aaaa-aaaaaaaaaaaa}"},
        {L"displayorder", L"{aaaaaaaa-aaaa-aaaa-aaaa-aaaaaaaaaaaa}"}, {L"timeout", L"8"}};
    const auto original = mgrFields;
    BcdSetToolRunnerForTest(MgrRunner);
    struct Reset { ~Reset() { BcdSetToolRunnerForTest(nullptr); } } reset;
    std::string log;
    {
        BcdBootmgrTransaction txn(log); CHECK(txn.Ready());
        CHECK(BcdSetStoreBootmgr(L"S:\\BCD", L"default", WindowsLoaderGuid(), log));
        CHECK(BcdSetStoreBootmgr(L"S:\\BCD", L"displayorder", WindowsLoaderGuid(), log));
        mgrWriteFails = true;
        CHECK(!BcdSetStoreBootmgr(L"S:\\BCD", L"timeout", L"0", log));
        mgrWriteFails = false;
        CHECK(txn.Rollback()); CHECK(mgrFields == original);
    }
    {
        BcdBootmgrTransaction txn(log);
        CHECK(BcdSetStoreBootmgr(L"S:\\BCD", L"default", WindowsLoaderGuid(), log));
        mgrFields[L"default"] = L"{bbbbbbbb-bbbb-bbbb-bbbb-bbbbbbbbbbbb}";
        CHECK(!txn.Rollback());
        CHECK_EQ(mgrFields[L"default"], std::wstring(L"{bbbbbbbb-bbbb-bbbb-bbbb-bbbbbbbbbbbb}"));
    }
}
TEST(bcd_consolidate_keeps_one_windows_and_preserves_custom_loaders) {
    using namespace seedrecover;
    SetOtherOsMenu();
    menuNext.clear();
    const std::string ours = Narrow(WindowsLoaderGuid());
    const std::string dup = "{11111111-1111-1111-1111-111111111111}";
    const std::string custom = "{22222222-2222-2222-2222-222222222222}";
    const std::string third = "{33333333-3333-3333-3333-333333333333}";
    const std::string rescue = Narrow(RecoveryGuid());
    auto entry = menuEntries[menuDefault];
    entry.id = ours; entry.device = entry.osdevice = "partition=C:";
    entry.path = "\\Windows\\system32\\winload.efi"; entry.systemroot = "\\Windows";
    entry.description = "Windows 10"; menuEntries[ours] = entry;
    entry.id = dup; entry.description = "Windows 10"; menuEntries[dup] = entry;
    entry.id = custom; entry.description = "我的工作系统"; menuEntries[custom] = entry;
    entry.id = third; entry.device = entry.osdevice = "partition=D:";
    entry.description = "Windows 11"; menuEntries[third] = entry;
    // 本程序自己的 BIOS 救援菜单项（bootsector），应被整理掉
    BcdEntryInfo res; res.id = rescue; res.device = "partition=C:";
    res.path = "\\grldr.mbr"; res.description = "SeedRecover"; res.isLoader = false;
    res.reachable = true; menuEntries[rescue] = res;
    menuDefault = ours;
    menuOrder = {ours, dup, custom, third, rescue};
    menuLoseTargetOnDelete.clear();
    BcdSetToolRunnerForTest(MenuRunner);
    struct Reset { ~Reset() { BcdSetToolRunnerForTest(nullptr); } } reset;
    int removed = -1; std::string log;
    CHECK(BcdConsolidateWindowsMenu(L"S:\\BCD", L"C:\\Windows", removed, log));
    CHECK_EQ(removed, 2);  // 重复 Windows 项 + 本程序救援项
    CHECK_EQ(menuEntries.count(dup), 0u);
    CHECK_EQ(menuEntries.count(rescue), 0u);
    CHECK_EQ(menuEntries.count(ours), 1u);
    CHECK_EQ(menuEntries.count(custom), 1u);  // 第三方自定义名保留
    CHECK_EQ(menuEntries.count(third), 1u);   // 指向别的系统也保留
    CHECK_EQ(menuDefault, ours);
    CHECK_EQ(menuOrder.size(), 3u);
    CHECK_EQ(menuOrder[0], ours);
    CHECK_EQ(menuOrder[1], custom);
    CHECK_EQ(menuOrder[2], third);
}

TEST(bcd_consolidate_never_deletes_bootsequence_reference) {
    using namespace seedrecover;
    SetOtherOsMenu();
    const std::string ours = Narrow(WindowsLoaderGuid());
    const std::string dup = "{44444444-4444-4444-4444-444444444444}";
    auto entry = menuEntries[menuDefault];
    entry.id = ours; entry.device = entry.osdevice = "partition=C:";
    entry.path = "\\Windows\\system32\\winload.efi"; entry.systemroot = "\\Windows";
    entry.description = "Windows 10"; menuEntries[ours] = entry;
    entry.id = dup; entry.description = "Windows 10"; menuEntries[dup] = entry;
    menuDefault = ours;
    menuOrder = {ours, dup};
    menuNext = dup;  // 一次性启动正引用它：不许删
    BcdSetToolRunnerForTest(MenuRunner);
    struct Reset { ~Reset() { BcdSetToolRunnerForTest(nullptr); } } reset;
    int removed = -1; std::string log;
    CHECK(BcdConsolidateWindowsMenu(L"S:\\BCD", L"C:\\Windows", removed, log));
    CHECK_EQ(removed, 0);
    CHECK_EQ(menuEntries.count(dup), 1u);
    menuNext.clear();
}

TEST(bcd_verify_accepts_oem_windows_description) {
    // 2026-12-06 现场：OEM 镜像的 loader 描述是 "Windows 10.22H2 Pro x64"，
    // 不是标准 "Windows 10"。整理删掉重复项后，唯一剩下的目标 loader 仍应
    // 通过校验；描述只用于显示，不能当身份判据。
    using namespace seedrecover;
    SetOtherOsMenu();
    const std::string ours = Narrow(WindowsLoaderGuid());
    auto entry = menuEntries[menuDefault];
    entry.id = ours; entry.device = entry.osdevice = "partition=C:";
    entry.path = "\\Windows\\system32\\winload.efi"; entry.systemroot = "\\Windows";
    entry.description = "Windows 10.22H2 Pro x64"; menuEntries[ours] = entry;
    menuDefault = ours;
    menuOrder = {ours};
    BcdSetToolRunnerForTest(MenuRunner);
    struct Reset { ~Reset() { BcdSetToolRunnerForTest(nullptr); } } reset;
    int removed = -1; std::string log;
    CHECK(BcdConsolidateWindowsMenu(L"S:\\BCD", L"C:\\Windows", removed, log));
    CHECK_EQ(removed, 0);
    std::string vlog;
    CHECK(BcdVerifyTargetWindowsLoader(L"S:\\BCD", L"C:\\Windows", true, vlog));
}

namespace {
struct FwFixture {
    std::string firmware;
    std::string order;
    bool failDeletes = false;
    int deleteCalls = 0;
    std::vector<std::string> deleted;
};
FwFixture g_fwFixture;

// 每次回读都按"已删掉的 id"过滤块，模拟 bcdedit 删除后的枚举结果。
std::string FwRemoveDeleted(const std::string& text,
                            const std::vector<std::string>& deleted) {
    std::string out;
    size_t pos = 0;
    while (pos <= text.size()) {
        const size_t sep = text.find("\n\n", pos);
        const size_t end = sep == std::string::npos ? text.size() : sep + 2;
        const std::string block = text.substr(pos, end - pos);
        bool drop = false;
        for (const auto& id : deleted)
            if (block.find(id) != std::string::npos) {
                drop = true;
                break;
            }
        if (!drop) out += block;
        if (sep == std::string::npos) break;
        pos = end;
    }
    return out;
}

int FwRunner(const std::wstring&, const std::wstring& args, std::string& out) {
    if (args == L"/enum FIRMWARE") {
        out = FwRemoveDeleted(g_fwFixture.firmware, g_fwFixture.deleted);
        return 0;
    }
    if (args == L"/enum {fwbootmgr}") {
        out = g_fwFixture.order;
        return 0;
    }
    if (args.rfind(L"/delete ", 0) == 0) {
        ++g_fwFixture.deleteCalls;
        if (g_fwFixture.failDeletes) return 2;
        g_fwFixture.deleted.push_back(std::string(args.begin() + 8, args.end()));
        return 0;
    }
    return 1;
}
struct FwReset {
    ~FwReset() { seedrecover::BcdSetToolRunnerForTest(nullptr); }
};
}  // namespace

// 用户 2026-11-18：整理启动菜单时清理固件启动对象。安全边界：
//   · 只删没被启动顺序引用/完全等价的重复项；
//   · 删除后必须回读确认（bcdedit 退出码 0 不算成功）；
//   · 一条都没删掉时不能报成功。
TEST(bcd_firmware_cleanup_deletes_only_orphans_and_reads_back) {
    using namespace seedrecover;
    g_fwFixture = FwFixture{};
    g_fwFixture.firmware =
        "Firmware Boot Manager\n"
        "---------------------\n"
        "identifier              {fwbootmgr}\n"
        "displayorder            {bootmgr}\n"
        "                        {aaaaaaaa-1111-2222-3333-444444444444}\n"
        "\n"
        "Windows Boot Manager\n"
        "--------------------\n"
        "identifier              {bootmgr}\n"
        "device                  partition=\\Device\\HarddiskVolume1\n"
        "path                    \\EFI\\Microsoft\\Boot\\bootmgfw.efi\n"
        "description             Windows Boot Manager\n"
        "\n"
        "Firmware Application (101fffff)\n"
        "-------------------------------\n"
        "identifier              {aaaaaaaa-1111-2222-3333-444444444444}\n"
        "description             UEFI: USB Disk\n"
        "device                  partition=\\Device\\HarddiskVolume5\n"
        "path                    \\EFI\\BOOT\\BOOTX64.EFI\n"
        "\n"
        "Firmware Application (101fffff)\n"
        "-------------------------------\n"
        "identifier              {cccccccc-1111-2222-3333-444444444444}\n"
        "description             UEFI: Old DVD\n"
        "device                  partition=\\Device\\HarddiskVolume7\n"
        "path                    \\EFI\\BOOT\\BOOTX64.EFI\n";
    g_fwFixture.order =
        "Firmware Boot Manager\n"
        "---------------------\n"
        "identifier              {fwbootmgr}\n"
        "displayorder            {bootmgr}\n"
        "                        {aaaaaaaa-1111-2222-3333-444444444444}\n"
        "timeout                 1\n";
    BcdSetToolRunnerForTest(&FwRunner);
    FwReset reset;

    int removed = -1;
    std::string log;
    CHECK(BcdCleanupFirmwareOrphans(removed, log));
    CHECK_EQ(removed, 1);
    CHECK_EQ(g_fwFixture.deleted.size(), 1u);
    if (g_fwFixture.deleted.size() == 1)
        CHECK_EQ(g_fwFixture.deleted[0],
                 std::string("{cccccccc-1111-2222-3333-444444444444}"));
    CHECK_EQ(g_fwFixture.deleteCalls, 1);
    CHECK(log.find("verified") != std::string::npos);

    // 删除失败（固件写保护/安全软件拦截）：不能把 0 条删除报成成功
    g_fwFixture.failDeletes = true;
    g_fwFixture.deleted.clear();
    removed = -1;
    log.clear();
    CHECK(!BcdCleanupFirmwareOrphans(removed, log));
    CHECK_EQ(removed, 0);

    // 读不到固件管理器：一条都不删
    g_fwFixture.failDeletes = false;
    g_fwFixture.deleted.clear();
    g_fwFixture.deleteCalls = 0;
    g_fwFixture.order = "identifier   {bootmgr}\n";
    removed = -1;
    log.clear();
    CHECK(!BcdCleanupFirmwareOrphans(removed, log));
    CHECK_EQ(removed, 0);
    CHECK_EQ(g_fwFixture.deleteCalls, 0);
}

TEST(bcd_firmware_cleanup_removes_legacy_zjrestore_entry) {
    // 2026-12-06 现场：旧版 \EFI\ZJRESTORE\vmlinuz-zjtemp.efi 的固件项仍在
    // BootOrder 里，但文件已删除；它不是“未被引用”的孤儿，旧逻辑不会清。
    // 该路径是 LEGACY 技术标识，当前版本不再生成，整理时直接删除。
    using namespace seedrecover;
    g_fwFixture = FwFixture{};
    g_fwFixture.firmware =
        "Firmware Boot Manager\n"
        "---------------------\n"
        "identifier              {fwbootmgr}\n"
        "displayorder            {bootmgr}\n"
        "                        {aaaaaaaa-1111-2222-3333-444444444444}\n"
        "\n"
        "Windows Boot Manager\n"
        "--------------------\n"
        "identifier              {bootmgr}\n"
        "device                  partition=\\Device\\HarddiskVolume1\n"
        "path                    \\EFI\\Microsoft\\Boot\\bootmgfw.efi\n"
        "description             Windows Boot Manager\n"
        "\n"
        "Firmware Application (101fffff)\n"
        "-------------------------------\n"
        "identifier              {aaaaaaaa-1111-2222-3333-444444444444}\n"
        "device                  partition=\\Device\\HarddiskVolume1\n"
        "path                    \\EFI\\ZJRESTORE\\vmlinuz-zjtemp.efi\n"
        "description             NineRestore Temporary Restore\n";
    g_fwFixture.order =
        "Firmware Boot Manager\n"
        "---------------------\n"
        "identifier              {fwbootmgr}\n"
        "displayorder            {bootmgr}\n"
        "                        {aaaaaaaa-1111-2222-3333-444444444444}\n"
        "timeout                 1\n";
    BcdSetToolRunnerForTest(&FwRunner);
    FwReset reset;
    int removed = -1;
    std::string log;
    CHECK(BcdCleanupFirmwareOrphans(removed, log));
    CHECK_EQ(removed, 1);
    CHECK_EQ(g_fwFixture.deleted.size(), 1u);
    if (g_fwFixture.deleted.size() == 1)
        CHECK_EQ(g_fwFixture.deleted[0],
                 std::string("{aaaaaaaa-1111-2222-3333-444444444444}"));
    CHECK(log.find("verified") != std::string::npos);
}
