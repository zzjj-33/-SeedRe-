#include "tiny_test.h"
#include "boot/esp_identity.h"
using namespace seedrecover;
TEST(esp_acquisition_rejects_unknown_mount_and_uses_verified_fallback) {
    PartitionInfo planned; planned.diskIndex=0; planned.partNumber=1;
    planned.guid=L"00000000-0000-0000-0000-000000000abc"; planned.offsetBytes=1048576; planned.sizeBytes=268435456; planned.isEsp=true;
    const EspIdentity valid{0,1,planned.offsetBytes,planned.sizeBytes,planned.guid,true};
    for (int scenario=0; scenario<4; ++scenario) {
        std::vector<std::wstring> released;
        std::vector<std::function<EspCandidate()>> candidates = {
            [&]{return EspCandidate{L"S:\\",planned,true,true};},
            [&]{return EspCandidate{L"E:\\",planned,true,false};}
        };
        std::string log; std::wstring root; EspIdentity selected;
        const bool ok=AcquireConfirmedEsp(candidates,0,root,selected,log,
            [&](const std::wstring& path){released.push_back(path);},
            [&](const std::wstring& path,EspIdentity& value,std::string&){
                value=valid;
                if (path == L"S:\\") {
                    if (scenario==0) return false;
                    if (scenario==1) value.disk=1;
                    if (scenario==2) value.guid=L"other";
                    if (scenario==3) value.size++;
                }
                return true;
            });
        CHECK(ok); CHECK_EQ(root,L"E:\\"); CHECK(SameEspIdentity(selected,valid));
        CHECK(released == std::vector<std::wstring>{L"S:\\"});
    }
}
TEST(esp_acquisition_unknown_does_not_release_existing_letters_or_guess) {
    std::vector<std::function<EspCandidate()>> candidates = {[]{return EspCandidate{L"E:\\",{},false,false};}};
    std::string log; std::wstring root=L"old"; EspIdentity selected; int released=0;
    CHECK(!AcquireConfirmedEsp(candidates,0,root,selected,log,
        [&](const std::wstring&){released++;},
        [](const std::wstring&,EspIdentity&,std::string&){return false;}));
    CHECK(root.empty()); CHECK_EQ(released,0);
}
