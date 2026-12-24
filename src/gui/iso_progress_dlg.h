#pragma once
// 「从 ISO 中提取」的进度窗（用户定稿：按字节百分比、约 200ms 刷新、
// 按钮 + ESC 可取消）。**modeless**：主窗体仍走自己的 m_busy/m_cancel 机制，
// 这样关闭主窗时的「终止并退出」不会和嵌套模态循环互相卡死。
#include <windows.h>

#include <atomic>
#include <string>
#include <vector>

#include "app/ops_iso.h"

namespace seedrecover {

// 进度窗只接收这个自定义消息：wParam=0，lParam=new IsoProgressInfo。
constexpr UINT WM_ISO_PROGRESS = WM_APP + 40;

struct IsoProgressInfo {
    int percent = 0;
    unsigned long long done = 0;
    unsigned long long total = 0;
};

// 工作线程完成后写、UI 线程（WM_ISO_EXTRACT_DONE）读。
struct IsoProgressOutcome {
    int rc = 1;  // 0 成功 / 1 失败 / 2 取消
    std::string error;
    IsoExtractResult extraction;
    int probeRc = 1;  // 0 = wimlib 可读；非 0 = 不可读/初始化失败
    std::string probeError;
    std::vector<IsoImageIndexInfo> indexes;
};

// 创建/销毁 modeless 进度窗。cancel 指向主窗的 m_cancel：按钮/ESC/关闭
// 进度窗都设置它，实际收手由 ops 层的进度回调完成。
HWND CreateIsoExtractProgress(HWND owner, std::atomic<bool>* cancel);
void CloseIsoExtractProgress(HWND hwnd);

}  // namespace seedrecover
