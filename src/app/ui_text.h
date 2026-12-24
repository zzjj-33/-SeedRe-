#pragma once
// 确认框里的“相对重要警告”文案（2026-11-14 用户第 7 条）。
// 只挑子串交给界面画成**红色**；不加粗（用户明确“暂不加粗”）。
#include <string>

namespace seedrecover {

// 从固定候选里挑**第一个真正出现在 msg 里的**警告短语；没有则返回空串。
// 优先级从强到弱：明确的“丢失！” > 格式化/清空 > 无法恢复/删除 > 不保留。
// 纯逻辑（单测）：不依赖窗口/语言环境，输入输出都是已经过 Tr() 的可见文本。
std::wstring PickDangerHighlight(const std::wstring& msg);

}  // namespace seedrecover
