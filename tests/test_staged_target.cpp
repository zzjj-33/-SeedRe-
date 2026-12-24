#include "tiny_test.h"
#include "app/staged_identity.h"
using namespace seedrecover;
namespace {
std::string Conf(const std::string& guid = "{11-22}", const std::string& serial = "Target Serial") {
    return "target_offset=1048576\ntarget_size=2097152\ntarget_guid=" + guid +
        "\ntarget_disk_serial=" + serial + "\n";
}
std::vector<DiskInfo> Disks() {
    std::vector<DiskInfo> disks(2);
    for (unsigned n = 0; n < disks.size(); ++n) {
        auto& d = disks[n]; d.index = n; d.serial = n ? L"TARGETserial" : L"ImageSerial";
        PartitionInfo p; p.diskIndex=n; p.partNumber=1; p.letter = n ? L"C" : L"D";
        p.offsetBytes=1048576; p.sizeBytes=2097152; p.guid=n ? L"11-22" : L"33-44";
        d.parts.push_back(p);
    }
    return disks;
}
}
TEST(staged_target_uses_unique_identity_not_same_layout_first_disk) {
    auto disks = Disks(); PartitionInfo p; std::string detail;
    CHECK(FindUniqueStagedTarget(Conf(), disks, p, detail)); CHECK_EQ(p.diskIndex, 1u);
    std::swap(disks[0], disks[1]);
    CHECK(FindUniqueStagedTarget(Conf(), disks, p, detail)); CHECK_EQ(p.diskIndex, 1u);
    disks.erase(disks.begin());
    CHECK(!FindUniqueStagedTarget(Conf(), disks, p, detail));
}
TEST(staged_target_clones_missing_and_invalid_identity_fail_closed) {
    auto disks = Disks(); PartitionInfo p; std::string detail;
    disks[0].parts[0].guid = L"11-22";
    CHECK(!FindUniqueStagedTarget(Conf(), disks, p, detail)); CHECK_CONTAINS(detail, "multiple");
    disks = Disks(); disks[1].serial.clear(); disks[1].parts[0].guid.clear();
    CHECK(!FindUniqueStagedTarget(Conf(), disks, p, detail));
    for (auto bad : {Conf("", ""), Conf()+"target_size=2097152\n",
                     Conf()+"target_guid=other\n", std::string("target_offset=1048576\ntarget_size=2junk\n")})
        CHECK(!FindUniqueStagedTarget(bad, Disks(), p, detail));
}
TEST(staged_target_guid_precedence_and_serial_fallback_match_rescue_policy) {
    auto disks = Disks(); PartitionInfo p; std::string detail;
    CHECK(FindUniqueStagedTarget(Conf("1122", "different"), disks, p, detail));
    disks[1].parts[0].guid.clear();
    CHECK(FindUniqueStagedTarget(Conf(), disks, p, detail)); CHECK_EQ(p.diskIndex, 1u);
    CHECK(!FindUniqueStagedTarget(Conf("", "other"), disks, p, detail));
    disks[1].parts[0].sizeBytes = 0;
    CHECK(!FindUniqueStagedTarget(Conf(), disks, p, detail));
}
TEST(staged_target_mbr_signature_without_hardware_serial_matches_real_win7_layout) {
    DiskInfo disk; disk.index = 0; disk.style = PartitionStyle::MBR;
    PartitionInfo c; c.diskIndex = 0; c.partNumber = 1; c.letter = L"C";
    c.offsetBytes = 1048576; c.sizeBytes = 429497778176; c.mbrSignature = 0x78563412;
    PartitionInfo data; data.diskIndex = 0; data.partNumber = 2; data.letter = L"D";
    data.offsetBytes = 429498826752; data.sizeBytes = 536868814848;
    data.mbrSignature = c.mbrSignature; disk.parts = {c, data};
    std::vector<DiskInfo> disks{disk}; PartitionInfo result; std::string detail;
    const std::string conf = "target_offset=1048576\ntarget_size=429497778176\ntarget_guid=mbr:78563412\ntarget_disk_serial=\n";
    CHECK(FindUniqueStagedTarget(conf, disks, result, detail));
    CHECK_EQ(result.diskIndex, 0u); CHECK_EQ(result.partNumber, 1u);
    disks[0].parts[0].mbrSignature = 0x11223344;
    CHECK(!FindUniqueStagedTarget(conf, disks, result, detail));
    disks[0].parts[0] = c;
    auto clone = disk; clone.index = 1; disks.push_back(clone);
    CHECK(!FindUniqueStagedTarget(conf, disks, result, detail)); CHECK_CONTAINS(detail, "multiple");
    disks[1].parts[0].mbrSignature = 0x11223344;
    std::swap(disks[0], disks[1]);
    CHECK(FindUniqueStagedTarget(conf, disks, result, detail)); CHECK_EQ(result.diskIndex, 0u);
    disks[1].parts[0].mbrSignature = 0;
    CHECK(!FindUniqueStagedTarget(conf, disks, result, detail));
}
TEST(staged_target_snapshot_mbr_contract_is_typed_and_never_downgrades) {
    DiskInfo disk; disk.index = 7; disk.style = PartitionStyle::MBR; disk.serial = L"serial";
    PartitionInfo p; p.diskIndex = 7; p.partNumber = 1; p.offsetBytes = 1048576;
    p.sizeBytes = 429497778176; p.mbrSignature = 0x78563412;
    disk.parts.push_back(p); std::vector<DiskInfo> disks{disk};
    const auto conf = BuildStagedTargetIdentity(p, disk.serial);
    CHECK_CONTAINS(conf, "target_guid=mbr:78563412\n");
    CHECK(p.guid.empty()); // GPT GUID semantics are unchanged.
    PartitionInfo out; std::string detail;
    CHECK(FindUniqueStagedTarget(conf, disks, out, detail));
    disks[0].parts[0].mbrSignature = 0;
    CHECK(!FindUniqueStagedTarget(conf, disks, out, detail)); // even with matching serial
    disks[0].parts[0].mbrSignature = 0x11223344;
    CHECK(!FindUniqueStagedTarget(conf, disks, out, detail)); // freeze the original retry contract
    const auto replacement = BuildStagedTargetIdentity(disks[0].parts[0], disk.serial);
    CHECK(FindUniqueStagedTarget(replacement, disks, out, detail)); // recapturing would accept the wrong disk
    disks[0].parts[0] = p; disks[0].style = PartitionStyle::GPT;
    CHECK(!FindUniqueStagedTarget(conf, disks, out, detail));
    disks[0].style = PartitionStyle::MBR;
    disks[0].parts[0].sizeBytes++;
    CHECK(!FindUniqueStagedTarget(conf, disks, out, detail));
    disks[0].parts[0] = p;
    for (auto id : {"mbr:00000000", "mbr:123", "mbr:gggggggg", "mbr:785634123"}) {
        auto malformed = conf; auto at = malformed.find("mbr:78563412");
        malformed.replace(at, 12, id);
        CHECK(!FindUniqueStagedTarget(malformed, disks, out, detail));
    }
    p.mbrSignature = 0;
    CHECK(BuildStagedTargetIdentity(p, L"").empty());
    CHECK(!BuildStagedTargetIdentity(p, disk.serial).empty()); // legacy MBR serial identity
    p.guid = L"11-22";
    CHECK_CONTAINS(BuildStagedTargetIdentity(p, L""), "target_guid=11-22\n");
}
