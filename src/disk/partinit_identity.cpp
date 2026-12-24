// 空盘计划身份复核（纯逻辑，不读盘）。见 partinit.h 与 PIT-306。
#include "partinit.h"

#include <windows.h>

#include "common/i18n.h"

namespace seedrecover {

bool VerifyPlanIdentity(const PartInitPlan& p, const EmptyDiskInfo& cur,
                        const EmptyDiskInfo* emptyProbe, std::wstring& why) {
    if (p.diskSizeBytes == 0) {
        why = Tr(L"分区计划缺少磁盘身份信息，已停止；请重新打开分区向导。");
        return false;
    }
    if (p.diskSerial.empty()) {
        // 2026-12-05：VMware/部分 IDE 空盘没有可读硬件序列号。只在用户
        // 明确确认、且控制器位置/容量/型号仍一致、当前序列号仍为空时放行；
        // 正常还原仍要求 GPT GUID / MBR 签名 / 硬件序列号，不走本分支。
        if (!p.allowMissingSerial) {
            why = Tr(L"无法读取目标磁盘序列号，无法可靠确认磁盘身份；"
                     L"已停止清盘，请检查磁盘连接/驱动后重新打开分区向导。");
            return false;
        }
        if (!cur.serial.empty()) {
            why = Tr(L"目标磁盘的序列号在确认后变为可读，身份状态与确认时不一致；"
                     L"已停止，请重新打开分区向导。");
            return false;
        }
        if (!p.diskLocator.empty() &&
            _wcsicmp(cur.locator.c_str(), p.diskLocator.c_str()) != 0) {
            why = Tr(L"目标磁盘的控制器位置与确认时不一致，已停止，未执行清盘；"
                     L"请重新打开分区向导。");
            return false;
        }
    } else if (_wcsicmp(cur.serial.c_str(), p.diskSerial.c_str()) != 0) {
        why = Tr(L"目标磁盘序列号与确认时不一致，已停止，未执行清盘；"
                 L"请重新打开分区向导。");
        return false;
    }
    if (cur.sizeBytes != p.diskSizeBytes) {
        why = Tr(L"目标磁盘容量与确认时不一致，已停止，未执行清盘；"
                 L"请重新打开分区向导。");
        return false;
    }
    if (!p.diskModel.empty() &&
        _wcsicmp(cur.model.c_str(), p.diskModel.c_str()) != 0) {
        why = Tr(L"目标磁盘型号与确认时不一致，已停止，未执行清盘；"
                 L"请重新打开分区向导。");
        return false;
    }
    if (emptyProbe) {
        if (emptyProbe->sizeBytes != p.diskSizeBytes) {
            why = Tr(L"目标磁盘容量与确认时不一致，已停止，未执行清盘；"
                     L"请重新打开分区向导。");
            return false;
        }
        if (!p.diskModel.empty() &&
            _wcsicmp(emptyProbe->model.c_str(), p.diskModel.c_str()) != 0) {
            why = Tr(L"目标磁盘型号与确认时不一致，已停止，未执行清盘；"
                     L"请重新打开分区向导。");
            return false;
        }
        if (p.diskSerial.empty()) {
            if (!emptyProbe->serial.empty()) {
                why = Tr(L"目标磁盘的序列号在确认后变为可读，身份状态与确认时不一致；"
                         L"已停止，请重新打开分区向导。");
                return false;
            }
            if (!p.diskLocator.empty() &&
                _wcsicmp(emptyProbe->locator.c_str(),
                         p.diskLocator.c_str()) != 0) {
                why = Tr(L"目标磁盘的控制器位置与确认时不一致，已停止，未执行清盘；"
                         L"请重新打开分区向导。");
                return false;
            }
        } else if (_wcsicmp(emptyProbe->serial.c_str(),
                            p.diskSerial.c_str()) != 0) {
            why = Tr(L"目标磁盘序列号与确认时不一致，已停止，未执行清盘；"
                     L"请重新打开分区向导。");
            return false;
        }
    }
    return true;
}

}  // namespace seedrecover
