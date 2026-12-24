#include "tiny_test.h"
#include "app/boot_repair.h"
#include "app/staged_identity.h"
using namespace seedrecover;
TEST(boot_repair_selects_explicit_disk_zero_and_preserves_ambiguous_candidates) {
    DiskInfo a, b; a.index=0; b.index=1; a.style=b.style=PartitionStyle::MBR;
    a.serial=L"disk-a"; b.serial=L"disk-b";
    PartitionInfo c; c.partNumber=1; c.letter=L"C"; c.volumeName=L"volume-a";
    c.offsetBytes=1048576; c.sizeBytes=1073741824;
    a.parts={c}; c.diskIndex=1; c.letter=L"D"; c.volumeName=L"volume-b"; b.parts={c};
    const auto probe=[](const PartitionInfo&){return true;};
    auto all=BootRepairCandidates({a,b},-1,-1,probe); CHECK_EQ(all.size(),2u);
    auto selected=BootRepairCandidates({a,b},0,1,probe); CHECK_EQ(selected.size(),1u);
    if(selected.empty()) return;
    CHECK_EQ(selected[0].letter,L"C");
    const auto identity=BuildStagedTargetIdentity(selected[0],a.serial);
    PartitionInfo current; std::string detail;
    CHECK(VerifyBootRepairTarget(selected[0],identity,{b,a},current,detail));
    a.parts[0].letter=L"E";
    CHECK(!VerifyBootRepairTarget(selected[0],identity,{a,b},current,detail));
    a.parts[0].letter=L"C"; a.parts[0].isEsp=true;
    CHECK(!VerifyBootRepairTarget(selected[0],identity,{a,b},current,detail));
    CHECK(BootRepairCandidates({a,b},0,1,probe).empty());
}
TEST(boot_repair_backup_precedes_every_writer_and_failure_is_not_success) {
    std::string order;
    CHECK(!BackedUpBootRepair([&]{order+='B';return false;},[&]{order+='W';return true;}));
    CHECK_EQ(order,"B");
    order.clear(); CHECK(BackedUpBootRepair([&]{order+='B';return true;},[&]{order+='W';return true;}));
    CHECK_EQ(order,"BW");
    BootRepairResult result; CHECK_EQ(result.ExitCode(),0);
    result.Required(false,"PBR","write denied"); CHECK_EQ(result.ExitCode(),1);
    result.Required(false,"MBR","unavailable"); result.Required(true,"BCD","");
    CHECK_CONTAINS(result.incomplete,"PBR"); CHECK_CONTAINS(result.incomplete,"MBR");
}
