#pragma once
#include <string>
#include "app/restore_plan.h"
#include "common/i18n.h"

namespace seedrecover {
inline bool ConfirmationNeedsPreparationCheck(int result, int cancelResult) {
    return result != cancelResult;
}
inline const wchar_t* RestoreFailureTitle(int rc) {
    if (rc == RESTORE_BOOT_UNFIXED) return Tr(L"引导修复未完成");
    if (rc == RESTORE_PREPARATION_UNFINISHED) return Tr(L"还原后准备未完成");
    return Tr(L"还原失败");
}
// Pure measured wrapping. No truncation; explicit newlines and surrogate pairs
// are retained. The caller supplies the same measurement as the actual renderer.
template<class Measure>
std::wstring WrapDialogText(const std::wstring& text, int width, Measure measure) {
    if (width <= 0) return text;
    std::wstring out;
    for (size_t start = 0; start < text.size();) {
        size_t end = text.find(L'\n', start);
        if (end == std::wstring::npos) end = text.size();
        if (end == start) { out += L'\n'; ++start; continue; }
        size_t lo = 1, hi = end-start;
        while (lo < hi) {
            size_t mid = (lo+hi+1)/2;
            if (measure(text.substr(start, mid)) <= width) lo = mid;
            else hi = mid-1;
        }
        size_t take = lo;
        if (start+take < end) {
            // Prefer an English word boundary, unless it would waste most space.
            auto space = text.find_last_of(L' ', start+take-1);
            if (space != std::wstring::npos && space > start + take/2) take = space-start+1;
            if (take > 1 && text[start+take-1] >= 0xd800 && text[start+take-1] <= 0xdbff) --take;
            else if (take == 1 && text[start] >= 0xd800 && text[start] <= 0xdbff &&
                     start+1 < end && text[start+1] >= 0xdc00 && text[start+1] <= 0xdfff) take = 2;
        }
        out.append(text, start, take); start += take;
        if (start < end) out += L'\n';
        else if (start < text.size()) { out += L'\n'; ++start; }
    }
    return out;
}
}  // namespace seedrecover
