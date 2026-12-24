#pragma once
// 「为新硬盘创建分区」向导（2026-10-20，用户规格）。
// 纯 Win32 模态对话框（与删除进度窗同风格；不依赖 Duilib 皮肤），返回用户
// 校验通过的完整计划；实际分区由 disk/partinit.cpp 执行。
#include <windows.h>
#include <string>

#include "disk/partinit.h"

namespace seedrecover {

struct InitDiskRequest {
    EmptyDiskInfo disk;
    bool uefiSession = false;   // 当前 PE 是否以 UEFI 方式启动
    bool win7Family = false;    // 镜像家族（影响默认容量与 GPT 可用性）
    bool mbrAllowed = true;
    bool gptAllowed = true;
    DiskScheme preferred = DiskScheme::Gpt;
    unsigned long long defaultSystemGb = 100;
    unsigned long long minSystemGb = 80;
};

struct InitDiskResult {
    bool ok = false;
    PartInitPlan plan;

    // 校验、返回、执行共用同一快照，不能在调用方按默认值重建（会丢 createData）。
    static InitDiskResult FromValidatedPlan(const PartInitPlan& validatedPlan) {
        InitDiskResult result;
        result.ok = true;
        result.plan = validatedPlan;
        return result;
    }
};

InitDiskResult ShowInitDiskDialog(HWND owner, const InitDiskRequest& req);

// 检测到多块空盘时让用户自己选一块（2026-12-01 用户反馈：以前只提示
// “只保留要装系统的那一块”，用户没法继续）。返回 disks 的下标；取消 -1。
int ShowEmptyDiskPicker(HWND owner, const std::vector<EmptyDiskInfo>& disks);

}  // namespace seedrecover
