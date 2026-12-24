#pragma once
#include <string>
#include "app/restore_plan.h"
namespace seedrecover {
enum class StoppedCompletion { Stopped, Finished, RestoreFinished, StagedTaskRetained, AppliedUnfinished };
// Cancelling UI follow-up cannot undo a successful backend commit. Never infer
// staging from a stale reboot flag belonging to an earlier restore/backup.
inline StoppedCompletion CompletionAfterStop(int rc, bool backup, bool needReboot) {
    if (!backup && RestoreFilesApplied(rc)) return StoppedCompletion::AppliedUnfinished;
    if (rc != 0) return StoppedCompletion::Stopped;
    return backup ? StoppedCompletion::Finished : needReboot
        ? StoppedCompletion::StagedTaskRetained : StoppedCompletion::RestoreFinished;
}
// Cold backup is the one backup flow whose needReboot flag means "task armed".
// If the user stops the UI after arming, the task still runs on next boot.
inline StoppedCompletion ColdBackupCompletionAfterStop(int rc, bool armed) {
    if (rc != 0) return StoppedCompletion::Stopped;
    return armed ? StoppedCompletion::StagedTaskRetained
                 : StoppedCompletion::Finished;
}
// Completed result and temporary-file ownership have different lifetimes.
inline std::wstring TakeCompletedBackupOutput(std::wstring& workerOutput) {
    auto completed = workerOutput;
    workerOutput.clear();
    return completed;
}
// Only a new, atomic temporary-file backup has a proven hard-kill cleanup path.
inline bool CanHardCancelBackup(bool append, bool esp, bool encrypted) {
    return !append && !esp && !encrypted;
}
inline bool BusyCancelTimeout(bool atomicBackup, bool pendingArming, long long seconds) {
    return atomicBackup && !pendingArming && seconds >= 10;
}
inline bool CompletionMayAct(bool cancelled) { return !cancelled; }
} // namespace seedrecover
