#include "tiny_test.h"
#include "common/update.h"

#include <string>

using namespace seedrecover;

namespace {

std::string Sha64(char c = 'a') { return std::string(64, c); }

std::string Manifest(const std::string& version = "1.0.1.74",
                     const std::string& gui_name = "SeedRecover-Portable.exe",
                     const std::string& gui_sha = Sha64(),
                     const std::string& schema = "1") {
    return std::string("{\n") +
           "  \"schema\": " + schema + ",\n" +
           "  \"version\": \"" + version + "\",\n" +
           "  \"notes_url\": \"https://github.com/WooMonlee/SeedRecover/releases/tag/v" + version + "\",\n" +
           "  \"assets\": {\n" +
           "    \"portable_gui\": {\"name\": \"" + gui_name + "\", \"size\": 46755690, \"sha256\": \"" + gui_sha + "\", \"url\": \"https://github.com/WooMonlee/SeedRecover/releases/download/v" + version + "/" + gui_name + "\"},\n" +
           "    \"portable_cli\": {\"name\": \"SeedRecover-Portable-CLI.exe\", \"size\": 46514026, \"sha256\": \"" + Sha64('b') + "\", \"url\": \"https://github.com/WooMonlee/SeedRecover/releases/download/v" + version + "/SeedRecover-Portable-CLI.exe\"}\n" +
           "  }\n" +
           "}\n";
}

}  // namespace

TEST(update_version_parse_and_compare) {
    int v[4] = {};
    CHECK(ParseVersion(L"1.0.1.73", v));
    CHECK_EQ(v[0], 1);
    CHECK_EQ(v[1], 0);
    CHECK_EQ(v[2], 1);
    CHECK_EQ(v[3], 73);
    CHECK(ParseVersion(L"v1.0.1.74", v));
    CHECK_EQ(v[3], 74);
    CHECK(ParseVersion(L"1.0.1", v));  // 3-part is accepted and padded
    CHECK_EQ(CompareVersion(L"1.0.1.73", L"1.0.1.74"), -1);
    CHECK_EQ(CompareVersion(L"1.0.1.74", L"1.0.1.73"), 1);
    CHECK_EQ(CompareVersion(L"v1.0.1.74", L"1.0.1.74"), 0);
    CHECK_EQ(CompareVersion(L"1.0.1.74", L"1.0.1.0"), 1);
    CHECK_EQ(CompareVersion(L"bad", L"1.0.1.74"), 0);
}

TEST(update_manifest_parse) {
    UpdateInfo info;
    std::wstring error;
    CHECK(ParseLatestJson(Manifest(), info, error));
    CHECK_EQ(info.version, std::wstring(L"1.0.1.74"));
    CHECK_EQ(info.gui.name, std::wstring(L"SeedRecover-Portable.exe"));
    CHECK_EQ(info.gui.size, 46755690ull);
    CHECK_EQ(info.gui.sha256, Sha64());
    CHECK_EQ(info.cli.name, std::wstring(L"SeedRecover-Portable-CLI.exe"));
    CHECK_EQ(info.gui.url,
             std::wstring(L"https://github.com/WooMonlee/SeedRecover/releases/download/v1.0.1.74/SeedRecover-Portable.exe"));
    CHECK(!info.available);
}

TEST(update_manifest_rejects_bad_fields) {
    UpdateInfo info;
    std::wstring error;
    CHECK(!ParseLatestJson("{", info, error));
    CHECK(!error.empty());
    CHECK(!ParseLatestJson(Manifest("1.0.1.74", "SeedRecover-Portable.exe",
                                    Sha64(), "2"),
                           info, error));
    CHECK(!ParseLatestJson(Manifest("1.0.1.74", "../evil.exe"),
                           info, error));
    CHECK(!ParseLatestJson(Manifest("1.0.1.74", "SeedRecover-Portable.exe",
                                    "short"),
                           info, error));
}
