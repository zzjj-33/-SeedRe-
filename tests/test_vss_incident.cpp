#include "tiny_test.h"
#include "common/vss_diag.h"
#include <windows.h>
#include <filesystem>
#include <fstream>

TEST(vss_event_window_validation) {
    vss::IncidentWindow w;
    CHECK(vss::DecodeIncidentWindow("vss-window-v1 134100000000000000 134100001200000000", w));
    CHECK_EQ(w.from, 134100000000000000ULL);
    CHECK_EQ(vss::EncodeIncidentWindow(w), "vss-window-v1 134100000000000000 134100001200000000");
    CHECK(!vss::DecodeIncidentWindow("vss-window-v1 134100000000000000 134100001200000001", w));
    CHECK(!vss::DecodeIncidentWindow("vss-window-v1 134100000000000000 1", w));
    CHECK(!vss::DecodeIncidentWindow("vss-window-v1 99999999999999999999 1", w));
    CHECK(!vss::DecodeIncidentWindow("vss-window-v1 1 2\n*[System]", w));
}

TEST(vss_raw_event_survives_missing_message_and_hides_private_fields) {
    // Classic Application VSS 12293 structure: operation/error are insertion
    // fields, not necessarily present in the locally formatted description.
    const std::string xml = R"(<Events><Event xmlns='http://schemas.microsoft.com/win/2004/08/events/event'>
<System><Provider Name='VSS'/><EventID Qualifiers='0'>12293</EventID><Level>2</Level>
<TimeCreated SystemTime='2026-12-09T09:49:37.5559002Z'/><EventRecordID>614</EventRecordID>
<Correlation ActivityID='{12345678-1234-1234-1234-123456789abc}'/>
<Execution ProcessID='412' ThreadID='32'/><Channel>Application</Channel>
<Computer>PRIVATE-PC</Computer><Security UserID='S-1-5-21-1234'/></System>
<EventData><Data>DeviceIoControl &amp; OpenVolume</Data><Data>0x80070005</Data>
<Data Name='UserName'>SecretName</Data><Data>File: "C:\Users\Private Person\test"</Data>
<Data>\Device\HarddiskVolumeShadowCopy3</Data><Data>\\?\Volume{12345678-1234-1234-1234-123456789abc}\</Data>
<Binary>CAFECAFE</Binary></EventData></Event></Events>)";
    std::string result;
    unsigned count = 0;
    CHECK(vss::FormatVssEventXml(xml, result, count));
    CHECK_EQ(count, 1u);
    for (const char* s : {"12293", "614", "412", "EventData.1", "0x80070005",
            "DeviceIoControl & OpenVolume", "2026-12-09T09:49:37.5559002Z",
            "{12345678-1234-1234-1234-123456789abc}", "Binary=<omitted>",
            "HarddiskVolumeShadowCopy3", "UserName: <redacted>",
            "message=unavailable", "payload=present"})
        CHECK_CONTAINS(result, s);
    for (const char* s : {"CAFECAFE", "S-1-5-21", "PRIVATE-PC", "SecretName", "Private Person"})
        CHECK_NOT_CONTAINS(result, s);
    CHECK(vss::FormatVssEventXml("<Events/>", result, count));
    CHECK_EQ(count, 0u);
    CHECK(!vss::FormatVssEventXml(
        "<!DOCTYPE Events [<!ENTITY x SYSTEM 'file:///C:/Users/secret'>]><Events>&x;</Events>",
        result, count));
    CHECK_NOT_CONTAINS(result, "Users");
    const auto cut = xml.find("</Events>");
    CHECK(!vss::FormatVssEventXml(xml.substr(0, cut), result, count));
    CHECK_EQ(count, 1u);  // a timed-out query can still return a complete first record
    CHECK_NOT_CONTAINS(vss::SanitizeVssEventText(L"source=\\\\LAN\\shared test\\data"), "shared");
    CHECK_NOT_CONTAINS(vss::SanitizeVssEventText(L"op --password \"one two\""), "one two");
}

TEST(vss_first_and_first_add_are_persisted_without_replacing_each_other) {
    namespace fs = std::filesystem;
    const auto dir = fs::path(L"temp\\scratch") /
        (L"vss-incident-test-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
         std::to_wstring(GetTickCount64()));
    std::error_code ec;
    CHECK(fs::create_directories(dir, ec));
    if (ec) return;
    vss::HotBackupIncident i(dir.wstring());
    CHECK(!i.Commit());
    i.Observe("GatherWriterMetadata", 0x80070005, "[request] first_profile");
    CHECK(i.Commit());  // durable before retry
    fs::path record;
    for (const auto& entry : fs::directory_iterator(dir))
        if (entry.path().extension() == L".txt") record = entry.path();
    CHECK(!record.empty());
    auto read = [&] {
        std::ifstream f(record, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(f), {});
    };
    CHECK_CONTAINS(read(), "role=first step=GatherWriterMetadata hresult=0x80070005");
    i.Observe("AddToSnapshotSet", 0x8004230F, "[request] second_profile");
    i.Observe("AddToSnapshotSet", 0x80042306, "[request] third_profile");
    i.Observe("StartSnapshotSet", 0x80042316, "fourth_profile");
    CHECK(i.Commit());
    const auto data = read();
    CHECK_CONTAINS(data, "role=first step=GatherWriterMetadata");
    CHECK_CONTAINS(data, "role=first-add step=AddToSnapshotSet hresult=0x8004230F");
    CHECK_NOT_CONTAINS(data, "third_profile");
    CHECK_NOT_CONTAINS(data, "fourth_profile");
    vss::IncidentWindow window;
    CHECK(vss::DecodeIncidentWindow(data.substr(0, data.find('\n')), window));
    if (!record.empty()) fs::remove(record, ec);
    fs::remove(dir, ec);  // non-recursive, only the unique fixture created above
}
