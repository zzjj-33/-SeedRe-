// 确认框“重要警告”短语选择（用户 2026-11-14 第 7 条）。
// 与 GUI 无关的纯函数：确认框把返回值交给行内高亮只画红色（不加粗）。
#include "ui_text.h"
#include "../common/i18n.h"

namespace seedrecover {

std::wstring PickDangerHighlight(const std::wstring& msg) {
    if (msg.empty())
        return {};
    // 顺序 = 优先级。强警告在前，避免一句里同时出现“格式化”和“丢失”时
    // 只标到较弱的词。候选走 Tr：界面文案已按当前语言显示，比较的也得是
    // 同一语言的短语（英文找不到对应词时只是不高亮，不会误标）。
    const wchar_t* kCandidates[] = {
        Tr(L"丢失！"),
        Tr(L"会被格式化"),
        Tr(L"将被格式化"),
        Tr(L"会被清空"),
        Tr(L"将被清空"),
        Tr(L"无法恢复"),
        Tr(L"不可恢复"),
        Tr(L"永久删除"),
        Tr(L"会被删除"),
        Tr(L"将被删除"),
        Tr(L"不会保留"),
        Tr(L"会删除"),
    };
    for (const wchar_t* c : kCandidates) {
        if (msg.find(c) != std::wstring::npos)
            return c;
    }
    return {};
}

}  // namespace seedrecover
