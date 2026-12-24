#pragma once
#include <functional>
#include <string>

namespace seedrecover {
// One production orchestration for GUI removal and delete-then-self-delete.
// Callbacks make the boundary testable without writing the host boot store.
inline bool RunRecoveryMenuRemoval(const std::function<bool()>& removeBoot,
    const std::function<bool()>& cleanupStaging, const std::function<bool()>& deleteBinding,
    const std::function<bool()>& cancelled = {}) {
    if (cancelled && cancelled()) return false;
    if (!removeBoot()) return false;
    if (cancelled && cancelled()) return false;
    if (!cleanupStaging()) return false;
    if (cancelled && cancelled()) return false;
    return deleteBinding();
}
bool DeleteMenuBindingFile(const std::wstring& path, std::string& log);
enum class MenuBindingRead { Readable, Missing, Failed };
// Software metadata only: an empty slot is readable, but cannot authorize
// target cleanup. Reject linked ancestors/files and incomplete reads.
MenuBindingRead ReadMenuBindingSnapshot(const std::wstring& path,
    std::string& text, std::string& detail);
bool DeleteMenuBindingFileIfMatches(const std::wstring& path,
    const std::string& expected, std::string& log);
enum class OwnedTaskCleanup { Removed, Preserved, Failed };
// root is the uniquely verified bound target (or an isolated fixture), never a
// scan of all drives. Pin ancestors/files; compare the current conf and log
// generation before deletion. Unknown/different task data is preserved.
OwnedTaskCleanup DeleteOwnedTaskContractsAtRoot(const std::wstring& root,
    const std::string& boundConf, std::string& log,
    const std::function<bool()>& validateTarget = {});
} // namespace seedrecover
