#pragma once
// PIT-268: fixed app path, transactional directory publication. No disk/boot IO.
#include <windows.h>
#include <cstdint>
#include <string>

namespace seedrecover { namespace portable {

struct CacheSession {
    HANDLE lock = INVALID_HANDLE_VALUE;
    HANDLE lease = INVALID_HANDLE_VALUE;
    std::wstring app;
    // Diagnostic only (tests/log correlation): "extract", "reuse-quick"
    // (package identity + file size/mtime seal) or "reuse-verify" (full SHA-256).
    std::string mode;
    std::string note;  // non-fatal cache note, e.g. seal refresh failed
    // Per-stage milliseconds and extracted sizes for the startup log.
    std::string timing;
    CacheSession() = default;
    CacheSession(const CacheSession&) = delete;
    CacheSession& operator=(const CacheSession&) = delete;
    ~CacheSession();
    // Release only AFTER child creation. Lease stays open until the child exits.
    void ReleaseLock();
};

// Injection is explicit and used only by isolated tests, never by environment.
struct CacheFault {
    std::uint64_t writeLimit = UINT64_MAX;
    bool afterOldRename = false;
    bool beforePublish = false;
    DWORD lockWaitMs = 10000;
};

bool SafeEntryName(const std::wstring& name);

// Deferred portable payload groups. The first launch extracts the shared core
// plus the native architecture only; rescue assets are materialized when a
// boot/menu/restore operation actually needs them, and the foreign
// architecture is materialized only for pack-self / extract-self.
enum AuxGroup : unsigned {
    kAuxBoot = 1,  // bootfiles\* (Linux rescue kernel, grldr, BCD templates...)
    kAuxX86 = 2,   // root *_x86.exe + x86 UCRT (only needed on 32-bit Windows)
    kAuxX64 = 4,   // x64\* (only needed on 64-bit Windows)
    kAuxAll = kAuxBoot | kAuxX86 | kAuxX64,
};

// Extract deferred entries from `source` (the original single file) into an
// existing, verified app directory. The source payload SHA-256 must equal the
// cache generation recorded in .zj-ready, so a replaced/updated single file is
// rejected instead of mixing two versions. Already materialized files are kept.
// `source` empty (installed layout) succeeds only when the files already exist.
bool Materialize(const std::wstring& app, const std::wstring& source,
                 unsigned groups, std::string& error);

// package is an already-open, read-only file. root must be an absolute directory.
// False never launches an older version in place of the requested package.
bool PrepareCache(HANDLE package, std::uint64_t payload, std::uint64_t total,
                  const std::wstring& root, CacheSession& session,
                  std::string& error, const CacheFault& fault = {});

} }  // namespace seedrecover::portable
