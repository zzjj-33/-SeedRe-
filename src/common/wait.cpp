#include "wait.h"

#include <algorithm>

namespace seedrecover {

DWORD BackoffSleep(DWORD& currentMs, DWORD initialMs, DWORD maxMs) {
    if (initialMs < 1) initialMs = 1;
    if (maxMs < initialMs) maxMs = initialMs;
    if (currentMs < initialMs) currentMs = initialMs;
    if (currentMs > maxMs) currentMs = maxMs;
    const DWORD used = currentMs;
    Sleep(used);
    currentMs = (currentMs >= maxMs / 2) ? maxMs : currentMs * 2;
    return used;
}

bool WaitUntil(const std::function<bool()>& ready, DWORD timeoutMs,
               DWORD initialMs, DWORD maxMs) {
    if (!ready) return true;
    if (initialMs < 1) initialMs = 1;
    if (maxMs < initialMs) maxMs = initialMs;
    const ULONGLONG start = GetTickCount64();
    DWORD delay = initialMs;
    for (;;) {
        if (ready()) return true;
        if (timeoutMs != 0) {
            const ULONGLONG elapsed = GetTickCount64() - start;
            if (elapsed >= timeoutMs) return false;
            const DWORD remaining = static_cast<DWORD>(timeoutMs - elapsed);
            if (delay > remaining) delay = remaining;
        }
        Sleep(delay ? delay : 1);
        delay = (delay >= maxMs / 2) ? maxMs : delay * 2;
    }
}

bool WaitServiceState(SC_HANDLE service, DWORD want, DWORD timeoutMs) {
    if (!service) return false;
    return WaitUntil(
        [service, want] {
            SERVICE_STATUS_PROCESS ssp = {};
            DWORD needed = 0;
            if (!QueryServiceStatusEx(service, SC_STATUS_PROCESS_INFO,
                                      reinterpret_cast<LPBYTE>(&ssp),
                                      sizeof(ssp), &needed))
                return false;
            return ssp.dwCurrentState == want;
        },
        timeoutMs, 10, 250);
}

}  // namespace seedrecover
