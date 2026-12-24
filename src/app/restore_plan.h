#pragma once
#include <cstdint>
#include <functional>
#include <string>

namespace seedrecover {
// A confirmed plan is not re-selected when volume occupancy changes.
enum class RestorePath { Automatic, InPlace, Staged };
enum class PreparationChoice { Automatic, Reuse, Reextract };
inline bool ResolveRestorePath(RestorePath requested, bool canInPlace,
                               bool& inPlace) {
    inPlace = requested == RestorePath::InPlace ||
              (requested == RestorePath::Automatic && canInPlace);
    return requested != RestorePath::InPlace || canInPlace;
}
struct PreparationAvailability {
    bool reusable = false;
    bool freshEnough = false;
    bool reuseEnough = false;
};
inline bool CanPrepareSwap(const PreparationAvailability& a, bool reuse) {
    return reuse ? a.reusable && a.reuseEnough : a.freshEnough;
}
// Confirmation uses the worker's immutable evidence; never reopen an image on
// the UI thread. Production rechecks the same options again before execution.
inline PreparationAvailability CachedPreparationChoices(PreparationAvailability base,
    bool checkedData, const std::string& preparedKey, const std::string& chosenKey,
    bool formatSwap) {
    base.reusable = checkedData && !formatSwap && preparedKey == chosenKey;
    return base;
}

// Internal nonzero outcomes; CLI still maps these to the documented exit 1.
constexpr int RESTORE_BOOT_UNFIXED = 7;
constexpr int RESTORE_PREPARATION_UNFINISHED = 8;
inline bool RestoreFilesApplied(int rc) {
    return rc == RESTORE_BOOT_UNFIXED || rc == RESTORE_PREPARATION_UNFINISHED;
}
inline const char* RestoreFailureStatus(int rc) {
    return rc == RESTORE_BOOT_UNFIXED ? "boot-unfixed" :
        rc == RESTORE_PREPARATION_UNFINISHED ? "preparation-unfinished" : "failed";
}
// Retry is an internal app/GUI boundary, not the public CLI exit mapping.
// Keep applied-but-unfinished/cancelled outcomes through history and the UI.
inline int CompleteRetryRestore(int rc, bool reboot, bool* needReboot,
    const std::function<void(int, const char*)>& record) {
    if (needReboot) *needReboot = rc == 0 && reboot;
    if (record) record(rc, rc == 0 ? "ok" : rc == 6 ? "cancelled" : RestoreFailureStatus(rc));
    return rc;
}
}  // namespace seedrecover
