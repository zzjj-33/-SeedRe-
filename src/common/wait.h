#pragma once
// 自适应等待：把“固定睡 N 秒”改成“条件满足就立刻走，没满足再指数退避”。
// 只用于可轮询的条件（服务状态、文件锁、挂载点等）；进程/线程句柄等待仍用
// WaitForSingleObject，I/O 仍用完成端口/事件。
#include <windows.h>

#include <functional>

namespace seedrecover {

// 指数退避一次：current 从 initial 起，每次翻倍到 max；返回本次睡了多少毫秒。
DWORD BackoffSleep(DWORD& currentMs, DWORD initialMs = 20,
                   DWORD maxMs = 250);

// 轮询 ready() 直到为真或超时。timeoutMs=0 表示无限。
// 首次间隔 initialMs，之后翻倍到 maxMs；条件一满足立即返回，不睡满。
bool WaitUntil(const std::function<bool()>& ready, DWORD timeoutMs,
               DWORD initialMs = 10, DWORD maxMs = 250);

// 服务控制管理器状态等待（QueryServiceStatusEx + 自适应轮询）。
bool WaitServiceState(SC_HANDLE service, DWORD want, DWORD timeoutMs);

}  // namespace seedrecover
