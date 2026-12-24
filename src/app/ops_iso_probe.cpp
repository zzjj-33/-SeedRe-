// 提取后用 wimlib 打开并列出索引（与 ops_iso.cpp 分开，保持其可单测）。
#include "ops_iso.h"

#include <string>
#include <vector>

#include "common/i18n.h"
#include "wim/wim.h"

namespace seedrecover {

int ProbeExtractedIsoImage(const std::wstring& path,
                           std::vector<IsoImageIndexInfo>& indexes,
                           std::string& err) {
    indexes.clear();
    err.clear();
    WimEngine wim;
    if (!wim.ok()) {
        err = Tr("wimlib 初始化失败");
        return 1;
    }
    std::vector<ImageDesc> images;
    const int rc = wim.ListImages(path, images);
    if (rc != 0 || images.empty()) {
        err = W2U(WimEngine::ErrorString(rc));
        if (err.empty()) err = Tr("镜像里没有可用的子镜像");
        return rc != 0 ? rc : 1;
    }
    for (const auto& img : images)
        indexes.push_back(IsoImageIndexInfo{img.index, img.name});
    return 0;
}

}  // namespace seedrecover
