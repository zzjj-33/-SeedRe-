#include "portable_cache.h"
#include "xpress.h"
#include "lzma_codec.h"
#include "i18n.h"
#include "wait.h"
#include <bcrypt.h>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwctype>
#include <map>
#include <set>
#include <sstream>
#include <vector>

namespace seedrecover { namespace portable {
namespace {
struct Handle {
    HANDLE h = INVALID_HANDLE_VALUE;
    explicit Handle(HANDLE v = INVALID_HANDLE_VALUE) : h(v) {}
    ~Handle() { if (h != INVALID_HANDLE_VALUE && h) CloseHandle(h); }
};
// Startup diagnostics: phase milliseconds are appended to CacheSession::timing
// and written to the GUI log verbatim. GetTickCount64 exists on Win7.
struct PhaseClock {
    ULONGLONG last = GetTickCount64();
    std::string text;
    void Mark(const char* name) {
        const ULONGLONG now = GetTickCount64();
        if (!text.empty()) text += ";";
        text += name;
        text += "=";
        text += std::to_string((unsigned long long)(now - last));
        last = now;
    }
};
bool Exists(const std::wstring& p) {
    return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES;
}
bool Plain(const std::wstring& p, bool dir) {
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_REPARSE_POINT) &&
           !!(a & FILE_ATTRIBUTE_DIRECTORY) == dir;
}
// Reject reparse points in EVERY ancestor, including a user-supplied test root.
bool Dirs(const std::wstring& p) {
    if (p.size() < 3 || p[1] != L':' || p[2] != L'\\') return false;
    size_t begin = 3;
    for (size_t i = 3; i <= p.size(); ++i) {
        if (i < p.size() && p[i] != L'\\') continue;
        const auto component = p.substr(begin, i-begin);
        if (component.empty() || component == L"." || component == L"..") return false;
        auto sub = p.substr(0, i);
        if (!Exists(sub) && !CreateDirectoryW(sub.c_str(), nullptr)) return false;
        if (!Plain(sub, true)) return false;
        begin = i + 1;
    }
    return true;
}
bool Read(HANDLE h, void* p, DWORD n) {
    DWORD got = 0;
    return ReadFile(h, p, n, &got, nullptr) && got == n;
}
bool Seek(HANDLE h, std::uint64_t p) {
    LARGE_INTEGER li{}; li.QuadPart = static_cast<LONGLONG>(p);
    return SetFilePointerEx(h, li, nullptr, FILE_BEGIN) != FALSE;
}
std::wstring Lower(std::wstring s) {
    for (auto& c : s) c = static_cast<wchar_t>(towlower(c));
    return s;
}
bool HashRange(HANDLE h, std::uint64_t start, std::uint64_t len, std::string& hex) {
    BCRYPT_ALG_HANDLE alg = nullptr; BCRYPT_HASH_HANDLE hash = nullptr;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0) return false;
    bool ok = BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0) == 0 && Seek(h, start);
    unsigned char buf[65536], digest[32];
    while (ok && len) {
        DWORD n = (DWORD)std::min<std::uint64_t>(len, sizeof(buf));
        ok = Read(h, buf, n) && BCryptHashData(hash, buf, n, 0) == 0;
        len -= n;
    }
    if (ok) ok = BCryptFinishHash(hash, digest, sizeof(digest), 0) == 0;
    if (hash) BCryptDestroyHash(hash);
    BCryptCloseAlgorithmProvider(alg, 0);
    hex.clear();
    if (ok) for (auto b : digest) {
        hex += "0123456789abcdef"[b >> 4]; hex += "0123456789abcdef"[b & 15];
    }
    return ok;
}
bool HashFile(const std::wstring& p, std::uint64_t len, std::string& hex,
              std::uint64_t* mtime = nullptr) {
    if (!Plain(p, false)) return false;
    // Check parents, without creating them.
    for (size_t i = 3; i < p.size(); ++i)
        if (p[i] == L'\\' && !Plain(p.substr(0, i), true)) return false;
    Handle h(CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr));
    LARGE_INTEGER sz{};
    BY_HANDLE_FILE_INFORMATION bi{};
    if (h.h == INVALID_HANDLE_VALUE || !GetFileSizeEx(h.h, &sz) ||
        (std::uint64_t)sz.QuadPart != len) return false;
    if (mtime && !GetFileInformationByHandle(h.h, &bi)) return false;
    const bool ok = HashRange(h.h, 0, len, hex);
    if (ok && mtime)
        *mtime = ((std::uint64_t)bi.ftLastWriteTime.dwHighDateTime << 32) |
                 bi.ftLastWriteTime.dwLowDateTime;
    return ok;
}
// Fast warm-start validation (2026-12-07): package identity + file size/mtime.
// Any mismatch falls back to the full SHA-256 validation below; this only avoids
// re-reading ~46 MB + all cache files when nothing changed since the last run.
struct FileIdentity {
    bool ok = false;
    std::uint64_t size = 0, mtime = 0, index = 0;
    DWORD volume = 0;
};
FileIdentity IdentityOf(HANDLE h) {
    FileIdentity id;
    BY_HANDLE_FILE_INFORMATION bi{};
    if (!GetFileInformationByHandle(h, &bi)) return id;
    id.size = ((std::uint64_t)bi.nFileSizeHigh << 32) | bi.nFileSizeLow;
    id.mtime = ((std::uint64_t)bi.ftLastWriteTime.dwHighDateTime << 32) |
               bi.ftLastWriteTime.dwLowDateTime;
    id.index = ((std::uint64_t)bi.nFileIndexHigh << 32) | bi.nFileIndexLow;
    id.volume = bi.dwVolumeSerialNumber;
    id.ok = true;
    return id;
}
bool SameIdentity(const FileIdentity& a, const FileIdentity& b) {
    return a.ok && b.ok && a.size == b.size && a.mtime == b.mtime &&
           a.index == b.index && a.volume == b.volume;
}
std::uint64_t AttributeSize(const WIN32_FILE_ATTRIBUTE_DATA& fad) {
    return ((std::uint64_t)fad.nFileSizeHigh << 32) | fad.nFileSizeLow;
}
std::uint64_t AttributeMTime(const WIN32_FILE_ATTRIBUTE_DATA& fad) {
    return ((std::uint64_t)fad.ftLastWriteTime.dwHighDateTime << 32) |
           fad.ftLastWriteTime.dwLowDateTime;
}
bool Attributes(const std::wstring& p, WIN32_FILE_ATTRIBUTE_DATA& fad) {
    return GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &fad) != FALSE;
}
bool QuickFile(const std::wstring& p, std::uint64_t len, std::uint64_t mtime) {
    if (!Plain(p, false)) return false;
    for (size_t i = 3; i < p.size(); ++i)
        if (p[i] == L'\\' && !Plain(p.substr(0, i), true)) return false;
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    return Attributes(p, fad) && AttributeSize(fad) == len &&
           AttributeMTime(fad) == mtime;
}
struct SealEntry {
    std::wstring name;
    std::uint64_t raw = 0, mtime = 0;
};
struct Seal {
    FileIdentity pkg;
    std::string id;
    std::uint64_t readySize = 0, readyMtime = 0;
    std::vector<SealEntry> entries;
};
// Seal format is UTF-8 text, one entry per line. '|' is impossible in entry
// names (SafeEntryName rejects it), so no escaping is needed.
bool ReadText(const std::wstring& p, std::string& text);
bool ReadSeal(const std::wstring& p, Seal& seal) {
    std::string text;
    if (!ReadText(p, text)) return false;
    std::istringstream in(text);
    std::string line;
    if (!std::getline(in, line) || line != "ZJSEAL1") return false;
    unsigned long long psize = 0, pmtime = 0, pindex = 0;
    unsigned long volume = 0;
    if (!std::getline(in, line) ||
        std::sscanf(line.c_str(), "%llu|%llu|%lu|%llu", &psize, &pmtime,
                    &volume, &pindex) != 4 ||
        !std::getline(in, seal.id) || seal.id.empty() ||
        !std::getline(in, line))
        return false;
    seal.pkg.size = psize;
    seal.pkg.mtime = pmtime;
    seal.pkg.volume = volume;
    seal.pkg.index = pindex;
    seal.pkg.ok = true;
    if (std::sscanf(line.c_str(), "%llu|%llu", &seal.readySize,
                    &seal.readyMtime) != 2)
        return false;
    if (!std::getline(in, line)) return false;
    char* end = nullptr;
    const unsigned long count = std::strtoul(line.c_str(), &end, 10);
    if (!end || *end || count > 8192) return false;
    seal.entries.clear();
    seal.entries.reserve(count);
    for (unsigned long i = 0; i < count; ++i) {
        if (!std::getline(in, line)) return false;
        const size_t b1 = line.find('|');
        const size_t b2 = b1 == std::string::npos ? std::string::npos
                                                  : line.find('|', b1 + 1);
        if (b1 == std::string::npos || b2 == std::string::npos) return false;
        SealEntry e;
        e.raw = std::strtoull(line.c_str() + b1 + 1, &end, 10);
        if (!end || *end != '|') return false;
        e.mtime = std::strtoull(line.c_str() + b2 + 1, &end, 10);
        if (!end || *end) return false;
        const std::string name = line.substr(0, b1);
        const int wn = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
                                           name.data(), (int)name.size(), nullptr, 0);
        if (wn <= 0) return false;
        e.name.resize(wn);
        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, name.data(),
                            (int)name.size(), &e.name[0], wn);
        for (auto& c : e.name)
            if (c == L'/') c = L'\\';
        if (!SafeEntryName(e.name)) return false;
        seal.entries.push_back(std::move(e));
    }
    return !std::getline(in, line);
}
bool Write(HANDLE h, const void* p, DWORD n, std::uint64_t& budget) {
    if (n > budget) { SetLastError(ERROR_DISK_FULL); return false; }
    DWORD wr = 0;
    bool ok = WriteFile(h, p, n, &wr, nullptr) && wr == n;
    if (ok) budget -= n;
    return ok;
}
bool WriteText(const std::wstring& p, const std::string& text, std::uint64_t& budget) {
    Handle h(CreateFileW(p.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
    return h.h != INVALID_HANDLE_VALUE && Write(h.h, text.data(), (DWORD)text.size(), budget) && FlushFileBuffers(h.h);
}
bool ReadText(const std::wstring& p, std::string& text) {
    if (!Plain(p, false)) return false;
    Handle h(CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr));
    LARGE_INTEGER sz{};
    if (h.h == INVALID_HANDLE_VALUE || !GetFileSizeEx(h.h, &sz) || sz.QuadPart < 0 || sz.QuadPart > 2097152) return false;
    text.resize((size_t)sz.QuadPart);
    return Read(h.h, text.data(), (DWORD)text.size());
}
// Only the three fixed cache children are passed here. Never follows junctions.
bool Remove(const std::wstring& p) {
    if (!Exists(p)) return true;
    DWORD a = GetFileAttributesW(p.c_str());
    if (a & FILE_ATTRIBUTE_REPARSE_POINT) return false;
    if (!(a & FILE_ATTRIBUTE_DIRECTORY)) {
        SetFileAttributesW(p.c_str(), FILE_ATTRIBUTE_NORMAL);
        return DeleteFileW(p.c_str()) != FALSE;
    }
    WIN32_FIND_DATAW fd{};
    Handle f(FindFirstFileW((p + L"\\*").c_str(), &fd));
    // Find handles need FindClose, not CloseHandle.
    HANDLE find = f.h; f.h = INVALID_HANDLE_VALUE;
    if (find != INVALID_HANDLE_VALUE) {
        bool ok = true;
        do {
            if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
            if (!Remove(p + L"\\" + fd.cFileName)) { ok = false; break; }
        } while (FindNextFileW(find, &fd));
        FindClose(find);
        if (!ok) return false;
    } else if (GetLastError() != ERROR_FILE_NOT_FOUND) return false;
    SetFileAttributesW(p.c_str(), FILE_ATTRIBUTE_NORMAL);
    return RemoveDirectoryW(p.c_str()) != FALSE;
}
struct Entry {
    std::wstring name;
    std::uint64_t pos = 0, stored = 0, raw = 0, mtime = 0;
    bool compressed = false;
    bool isLzma = false;
    USHORT format = xpress::kLegacyFormat;
    // 0 = shared core; otherwise one kAux* bit. The container format is not
    // changed: grouping is derived from the stable packaged layout, so old
    // packages keep reading and future packages do not need a new ZJF magic.
    unsigned group = 0;
};
unsigned GroupOf(const std::wstring& name) {
    const std::wstring low = Lower(name);
    if (low.rfind(L"bootfiles\\", 0) == 0) return kAuxBoot;
    if (low.rfind(L"x64\\", 0) == 0) return kAuxX64;
    if (low == L"seedrecover_x86.exe" || low == L"seedrecoverui_x86.exe" ||
        low == L"seedrecovercheck_x86.exe" || low == L"ucrtbase.dll" ||
        low.rfind(L"api-ms-win-crt-", 0) == 0)
        return kAuxX86;
    return 0;
}
unsigned NativeArchGroup() {
    SYSTEM_INFO si{};
    GetNativeSystemInfo(&si);
    return si.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_INTEL ? kAuxX86
                                                                     : kAuxX64;
}
bool Manifest(HANDLE h, std::uint64_t payload, std::uint64_t total, std::vector<Entry>& entries) {
    LARGE_INTEGER size{}; unsigned char foot[12]{}; std::uint64_t storedPayload = 0;
    if (total < 17 || payload >= total - 17 || !GetFileSizeEx(h, &size) ||
        (std::uint64_t)size.QuadPart != total || !Seek(h, total-12) || !Read(h, foot, 12)) return false;
    memcpy(&storedPayload, foot+4, 8);
    if (memcmp(foot, "ZJFT", 4) || storedPayload != payload || !Seek(h, payload)) return false;
    std::uint64_t cur = payload, rawTotal = 0;
    std::set<std::wstring> names;
    bool cli = false, gui = false;
    while (cur + 4 <= total - 12) {
        char magic[4]; if (!Read(h, magic, 4)) return false;
        cur += 4;
        if (!memcmp(magic, "ZJEN", 4)) {
            // Historical PackSelf wrote four bytes; accept that exact legacy
            // terminator as well as the documented five-byte ZJEND marker.
            if (cur == total - 12) return cli && gui;
            char end; if (!Read(h, &end, 1) || end != 'D') return false;
            return cur + 1 == total - 12 && cli && gui;
        }
        Entry e;
        e.isLzma = !memcmp(magic, "ZJF4", 4);
        e.compressed = e.isLzma || !memcmp(magic, "ZJF2", 4) || !memcmp(magic, "ZJF3", 4);
        if (!memcmp(magic, "ZJF3", 4)) e.format = xpress::kFormat;
        if (!e.compressed && memcmp(magic, "ZJF1", 4)) return false;
        std::uint32_t n = 0;
        if (cur + 28 > total - 12 || !Read(h, &n, 4) || !Read(h, &e.stored, 8) ||
            !Read(h, &e.raw, 8) || !Read(h, &e.mtime, 8)) return false;
        cur += 28;
        if (!n || n > 4096 || cur + n > total - 12 || e.stored > 268435456 ||
            e.raw > 268435456 || (!e.compressed && e.stored != e.raw) ||
            (e.compressed && (!e.stored || !e.raw))) return false;
        std::string name(n, '\0'); if (!Read(h, &name[0], n)) return false;
        int wn = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, name.data(), (int)n, nullptr, 0);
        if (wn <= 0) return false;
        e.name.resize(wn);
        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, name.data(), (int)n, &e.name[0], wn);
        for (auto& c : e.name) if (c == L'/') c = L'\\';
        if (!SafeEntryName(e.name)) return false;
        auto key = Lower(e.name);
        if (!names.insert(key).second) return false;
        // A file cannot also be another entry's directory (case insensitive).
        for (const auto& k : names) {
            if (k == key) continue;
            if (key.rfind(k + L"\\", 0) == 0 || k.rfind(key + L"\\", 0) == 0) return false;
        }
        cur += n; e.pos = cur;
        if (e.stored > total - 12 - cur) return false;
        e.group = GroupOf(e.name);
        cur += e.stored; rawTotal += e.raw;
        if (rawTotal > 2147483648ull || entries.size() >= 8192) return false;
        cli |= key == L"seedrecover.exe" || key == L"seedrecover.exe";
        gui |= key == L"seedrecoverui.exe" || key == L"seedrecoverui.exe";
        entries.push_back(e);
        if (!Seek(h, cur)) return false;
    }
    return false;
}
// Copy one entry's decompressed bytes to an already-open output file. Shared by
// the initial cache extraction and on-demand aux materialization.
bool CopyEntryData(HANDLE package, const Entry& e, HANDLE out,
                   std::uint64_t& budget) {
    if (!Seek(package, e.pos)) return false;
    if (e.compressed) {
        std::vector<unsigned char> packed((size_t)e.stored), raw;
        if (!Read(package, packed.data(), (DWORD)packed.size()) ||
            !(e.isLzma ? lzma::Decompress(packed.data(), packed.size(), (size_t)e.raw, raw) :
                         xpress::Decompress(packed.data(), packed.size(), (size_t)e.raw, raw, nullptr, e.format)) ||
            raw.size() != e.raw)
            return false;
        return Write(out, raw.data(), (DWORD)raw.size(), budget);
    }
    char buf[65536];
    std::uint64_t left = e.raw;
    while (left) {
        const DWORD n = (DWORD)std::min<std::uint64_t>(left, sizeof(buf));
        if (!Read(package, buf, n) || !Write(out, buf, n, budget)) return false;
        left -= n;
    }
    return true;
}
bool Validate(const std::wstring& dir, const std::string& id, const std::vector<Entry>& entries,
              std::vector<std::uint64_t>* mtimes = nullptr) {
    std::string text;
    if (!Plain(dir, true) || !ReadText(dir + L"\\.zj-ready", text)) return false;
    std::istringstream in(text); std::string line;
    if (!std::getline(in, line) || line != id) return false;
    std::vector<std::uint64_t> got;
    got.reserve(entries.size());
    for (const auto& e : entries) {
        std::string digest;
        // LGPL relinking/replacement: a user-supplied libwim must remain usable.
        // Only this dynamic library is exempt from automatic content repair.
        const auto leaf = Lower(e.name.substr(e.name.find_last_of(L'\\') + 1));
        if (leaf == L"libwim-15.dll") {
            if (!std::getline(in, line) || !Plain(dir + L"\\" + e.name, false) ||
                line.rfind(W2U(e.name) + "|" + std::to_string(e.raw) + "|", 0) != 0) return false;
            got.push_back(0);  // never sealed by mtime: user may replace this DLL
            continue;
        }
        std::uint64_t mtime = 0;
        if (!std::getline(in, line) || !HashFile(dir + L"\\" + e.name, e.raw, digest, &mtime) ||
            line != W2U(e.name) + "|" + std::to_string(e.raw) + "|" + digest) return false;
        got.push_back(mtime);
    }
    if (std::getline(in, line)) return false;
    if (mtimes) *mtimes = std::move(got);
    return true;
}
// Warm-start seal. Written only after a complete SHA-256 validation or a
// successful publish; never used to accept a partially extracted cache.
bool WriteAllText(const std::wstring& p, const std::string& text) {
    Handle h(CreateFileW(p.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                         FILE_ATTRIBUTE_NORMAL, nullptr));
    DWORD wr = 0;
    return h.h != INVALID_HANDLE_VALUE &&
           WriteFile(h.h, text.data(), (DWORD)text.size(), &wr, nullptr) &&
           wr == text.size() && FlushFileBuffers(h.h);
}
bool WriteSeal(const std::wstring& root, const std::wstring& app,
               const FileIdentity& pkg, const std::string& id,
               const std::vector<Entry>& entries,
               const std::vector<std::uint64_t>& mtimes) {
    if (!pkg.ok || mtimes.size() != entries.size()) return false;
    WIN32_FILE_ATTRIBUTE_DATA ready{};
    if (!Attributes(app + L"\\.zj-ready", ready)) return false;
    std::ostringstream out;
    out << "ZJSEAL1\n"
        << pkg.size << "|" << pkg.mtime << "|" << pkg.volume << "|" << pkg.index
        << "\n" << id << "\n"
        << AttributeSize(ready) << "|" << AttributeMTime(ready) << "\n"
        << entries.size() << "\n";
    for (size_t i = 0; i < entries.size(); ++i)
        out << W2U(entries[i].name) << "|" << entries[i].raw << "|" << mtimes[i]
            << "\n";
    const auto tmp = root + L"\\.zj-seal.tmp";
    const auto seal = root + L"\\.zj-seal";
    if (!WriteAllText(tmp, out.str())) {
        DeleteFileW(tmp.c_str());
        return false;
    }
    if (!MoveFileExW(tmp.c_str(), seal.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(tmp.c_str());
        return false;
    }
    return true;
}
// On-demand materialization bookkeeping (app\.zj-aux). It records the payload
// generation plus every file already present, including core/native files from
// the first extraction whose mtime is the extraction time (not the pack time).
// Without this, asking for "all groups" would rewrite the running x64 files.
using AuxMap = std::map<std::wstring, std::pair<std::uint64_t, std::uint64_t>>;
bool ReadAux(const std::wstring& appDir, const std::string& id, AuxMap& out) {
    out.clear();
    std::string text;
    if (!ReadText(appDir + L"\\.zj-aux", text)) return false;
    std::istringstream in(text);
    std::string line;
    if (!std::getline(in, line) || line != "ZJAUX1") return false;
    std::string gotId;
    if (!std::getline(in, gotId) || gotId != id) return false;
    while (std::getline(in, line)) {
        const size_t b1 = line.find('|');
        const size_t b2 = b1 == std::string::npos ? std::string::npos
                                                  : line.find('|', b1 + 1);
        if (b1 == std::string::npos || b2 == std::string::npos) return false;
        const std::string name = line.substr(0, b1);
        const int wn = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
                                           name.data(), (int)name.size(), nullptr, 0);
        if (wn <= 0) return false;
        std::wstring wname(wn, L'\0');
        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, name.data(),
                            (int)name.size(), &wname[0], wn);
        char* end = nullptr;
        const std::uint64_t raw = std::strtoull(line.c_str() + b1 + 1, &end, 10);
        if (!end || *end != '|') return false;
        const std::uint64_t mtime = std::strtoull(line.c_str() + b2 + 1, &end, 10);
        if (!end || *end) return false;
        out[wname] = {raw, mtime};
    }
    return true;
}
bool WriteAux(const std::wstring& appDir, const std::string& id,
              const AuxMap& aux) {
    std::ostringstream out;
    out << "ZJAUX1\n" << id << "\n";
    for (const auto& kv : aux)
        out << W2U(kv.first) << "|" << kv.second.first << "|"
            << kv.second.second << "\n";
    const auto tmp = appDir + L"\\.zj-aux.tmp";
    if (!WriteAllText(tmp, out.str())) {
        DeleteFileW(tmp.c_str());
        return false;
    }
    if (!MoveFileExW(tmp.c_str(), (appDir + L"\\.zj-aux").c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(tmp.c_str());
        return false;
    }
    return true;
}
// Only trust the seal when it still describes this exact ready file and every
// expected file kept its size and last-write time. libwim is exempt because
// users are allowed to replace it; its existence is checked instead.
bool QuickValidate(const std::wstring& dir, const Seal& seal,
                   const std::vector<Entry>& entries) {
    WIN32_FILE_ATTRIBUTE_DATA ready{};
    if (!Attributes(dir + L"\\.zj-ready", ready) ||
        AttributeSize(ready) != seal.readySize ||
        AttributeMTime(ready) != seal.readyMtime) return false;
    std::string text;
    if (!ReadText(dir + L"\\.zj-ready", text)) return false;
    { std::istringstream in(text); std::string first;
      if (!std::getline(in, first) || first != seal.id) return false; }
    if (seal.entries.size() != entries.size()) return false;
    for (size_t i = 0; i < entries.size(); ++i) {
        const auto& e = entries[i];
        const auto& s = seal.entries[i];
        if (Lower(e.name) != Lower(s.name) || e.raw != s.raw) return false;
        const auto leaf = Lower(e.name.substr(e.name.find_last_of(L'\\') + 1));
        if (leaf == L"libwim-15.dll") {
            if (!Plain(dir + L"\\" + e.name, false)) return false;
            continue;
        }
        if (!QuickFile(dir + L"\\" + e.name, e.raw, s.mtime)) return false;
    }
    return true;
}
bool CopyRuntime(const std::wstring& src, const std::wstring& dst, std::uint64_t& budget) {
    if (!Exists(src)) return true;
    if (!Plain(src, true) || !Dirs(dst)) return false;
    WIN32_FIND_DATAW fd{};
    HANDLE find = FindFirstFileW((src + L"\\*").c_str(), &fd);
    if (find == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_FILE_NOT_FOUND;
    bool ok = true;
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        std::wstring from = src + L"\\" + fd.cFileName, to = dst + L"\\" + fd.cFileName;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) { ok = false; break; }
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (!CopyRuntime(from, to, budget)) { ok = false; break; }
        } else {
            std::uint64_t sz = ((std::uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
            if (sz > budget || !CopyFileW(from.c_str(), to.c_str(), TRUE)) { ok = false; break; }
            budget -= sz;
            Handle f(CreateFileW(to.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr));
            if (f.h == INVALID_HANDLE_VALUE || !FlushFileBuffers(f.h)) { ok = false; break; }
        }
    } while (FindNextFileW(find, &fd));
    FindClose(find); return ok;
}
bool RuntimeName(const std::wstring& name) {
    auto n = Lower(name);
    return n == L"logs" || n == L"restore-task.conf" || n == L"restore-task.json" ||
        n == L"pending-restore.txt" || n == L"zjrestore-status.txt" ||
        n == L"zjrestore-last.log" || n == L"zjrestore-probe.txt" ||
        n == L".pending-restore-notice" || n == L".last-rescue-status" ||
        (n.rfind(L"_seedre", 0) == 0 && n.size() > 4 && n.substr(n.size()-4) == L".log");
}
bool Migrate(const std::wstring& src, const std::wstring& dst, std::uint64_t& budget) {
    WIN32_FIND_DATAW fd{}; HANDLE find = FindFirstFileW((src + L"\\*").c_str(), &fd);
    if (find == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_FILE_NOT_FOUND;
    bool ok = true;
    do {
        if (!RuntimeName(fd.cFileName)) continue;
        auto from = src + L"\\" + fd.cFileName, to = dst + L"\\" + fd.cFileName;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) { ok = false; break; }
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ok = CopyRuntime(from, to, budget);
        else {
            std::uint64_t sz = ((std::uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
            ok = sz <= budget && CopyFileW(from.c_str(), to.c_str(), TRUE);
            if (ok) {
                budget -= sz;
                Handle f(CreateFileW(to.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr));
                ok = f.h != INVALID_HANDLE_VALUE && FlushFileBuffers(f.h);
            }
        }
        if (!ok) break;
    } while (FindNextFileW(find, &fd));
    FindClose(find); return ok;
}
bool Lease(CacheSession& s) {
    s.lease = CreateFileW((s.app + L"\\.zj-use").c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS, 0, nullptr);
    return s.lease != INVALID_HANDLE_VALUE;
}
}  // namespace

CacheSession::~CacheSession() {
    ReleaseLock();
    if (lease != INVALID_HANDLE_VALUE) CloseHandle(lease);
}
void CacheSession::ReleaseLock() {
    if (lock != INVALID_HANDLE_VALUE) { CloseHandle(lock); lock = INVALID_HANDLE_VALUE; }
}
bool SafeEntryName(const std::wstring& name) {
    if (name.empty() || name.size() > 220 || name.front() == L'\\' || name.back() == L'\\') return false;
    size_t start = 0;
    while (start < name.size()) {
        size_t end = name.find(L'\\', start); if (end == std::wstring::npos) end = name.size();
        auto part = name.substr(start, end-start);
        if (part.empty() || part == L"." || part == L".." || part.back() == L'.' || part.back() == L' ') return false;
        for (wchar_t c : part) if (c < 32 || wcschr(L":/<>\"|?*", c)) return false;
        auto low = Lower(part), base = low.substr(0, low.find(L'.'));
        if (low.rfind(L".zj-", 0) == 0 || base == L"con" || base == L"prn" || base == L"aux" || base == L"nul" ||
            (base.size() == 4 && (base.rfind(L"com", 0) == 0 || base.rfind(L"lpt", 0) == 0) && base[3] >= L'1' && base[3] <= L'9')) return false;
        if (start == 0 && RuntimeName(part)) return false;
        start = end + 1;
    }
    return true;
}

bool PrepareCache(HANDLE package, std::uint64_t payload, std::uint64_t total,
                  const std::wstring& root, CacheSession& s, std::string& error,
                  const CacheFault& fault) {
    error.clear();
    PhaseClock clock;
    std::uint64_t extractedBytes = 0, extractedFiles = 0;
    auto finish = [&]() {
        s.timing = clock.text;
        if (!s.timing.empty()) s.timing += ";";
        s.timing += "files=" + std::to_string(extractedFiles) +
                    ";bytes=" + std::to_string(extractedBytes);
    };
    auto fail = [&](const char* step) {
        error = std::string(step) + " (win32=" + std::to_string(GetLastError()) + ")";
        finish();
        return false;
    };
    if (s.lock != INVALID_HANDLE_VALUE || s.lease != INVALID_HANDLE_VALUE || !Dirs(root)) return fail("cache-root");
    const ULONGLONG start = GetTickCount64();
    DWORD backoff = 20;
    do {
        s.lock = CreateFileW((root + L"\\.zj-cache-lock").c_str(), GENERIC_READ | GENERIC_WRITE,
                            0, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_HIDDEN, nullptr);
        if (s.lock != INVALID_HANDLE_VALUE) break;
        if (GetLastError() != ERROR_SHARING_VIOLATION ||
            GetTickCount64() - start >= fault.lockWaitMs) return fail("cache-busy");
        BackoffSleep(backoff, 20, 200);
    } while (true);
    s.app = root + L"\\app";
    const auto old = root + L"\\app.previous", stage = root + L"\\app.staging";
    // Recover the only destructive rename window before touching any package data.
    if (!Exists(s.app) && Exists(old)) {
        if (!Plain(old, true) ||
            (!Plain(old + L"\\.zj-ready", false) && !Plain(old + L"\\.zj-stamp", false)) ||
            !MoveFileExW(old.c_str(), s.app.c_str(), MOVEFILE_WRITE_THROUGH)) return fail("cache-rollback");
    }
    if (Exists(s.app) && !Plain(s.app, true)) return fail("cache-reparse");
    std::vector<Entry> entries;
    if (!Manifest(package, payload, total, entries)) return fail("package-invalid");
    clock.Mark("manifest");
    // Startup needs only the shared core plus the native architecture. Rescue
    // assets are materialized by BootAssetDir() when a boot/menu/restore
    // operation actually needs them; the foreign architecture by
    // pack-self/extract-self. The container format is unchanged.
    const unsigned nativeGroup = NativeArchGroup();
    std::vector<Entry> required;
    required.reserve(entries.size());
    for (const auto& e : entries)
        if (e.group == 0 || (e.group & nativeGroup)) required.push_back(e);
    const FileIdentity pkg = IdentityOf(package);
    // 2026-12-07：暖启动快速路径。包文件身份 + 上次完整校验后记录的缓存文件
    // 大小/时间都一致时，跳过 46 MB 包哈希和全树 SHA-256；任何一项不一致
    // （升级、移动副本、文件被改、旧缓存没有封签）都回落到下面的完整校验。
    Seal seal;
    const bool haveSeal = pkg.ok && ReadSeal(root + L"\\.zj-seal", seal);
    if (haveSeal && SameIdentity(pkg, seal.pkg) &&
        QuickValidate(s.app, seal, required)) {
        s.mode = "reuse-quick";
        clock.Mark("seal");
        finish();
        return Lease(s) || fail("cache-lease");
    }
    clock.Mark("seal");
    std::string id;
    if (!HashRange(package, payload, total-payload, id)) return fail("package-invalid");
    clock.Mark("hash");
    // Cache key = payload SHA-256, not the wrapper file identity: a copied or
    // re-downloaded identical single file reuses the cache without re-reading
    // and re-hashing the whole tree. Per-file size/mtime must still match.
    if (haveSeal && seal.id == id && QuickValidate(s.app, seal, required)) {
        s.mode = "reuse-verify";
        if (!SameIdentity(pkg, seal.pkg)) {
            std::vector<std::uint64_t> mtimes;
            mtimes.reserve(seal.entries.size());
            for (const auto& e : seal.entries) mtimes.push_back(e.mtime);
            if (!WriteSeal(root, s.app, pkg, id, required, mtimes))
                s.note = "cache-seal-write-failed";
        }
        finish();
        return Lease(s) || fail("cache-lease");
    }
    clock.Mark("reuse");
    std::vector<std::uint64_t> mtimes;
    if (Validate(s.app, id, required, &mtimes)) {
        s.mode = "reuse-verify";
        if (pkg.ok && !WriteSeal(root, s.app, pkg, id, required, mtimes))
            s.note = "cache-seal-write-failed";
        finish();
        return Lease(s) || fail("cache-lease");
    }
    clock.Mark("validate");
    // Upgrades are refused while ANY managed child is still using the old cache.
    Handle use;
    if (Exists(s.app)) {
        use.h = CreateFileW((s.app + L"\\.zj-use").c_str(), GENERIC_READ | GENERIC_WRITE, 0,
                           nullptr, OPEN_ALWAYS, 0, nullptr);
        if (use.h == INVALID_HANDLE_VALUE) return fail("cache-in-use");
    }
    if (!Remove(stage) || !Dirs(stage)) return fail("cache-staging");
    std::uint64_t budget = fault.writeLimit;
    std::string ready = id + "\n";
    for (const auto& e : required) {
        auto full = stage + L"\\" + e.name;
        auto parent = full.substr(0, full.find_last_of(L'\\'));
        if (!Dirs(parent)) return fail("extract-path");
        {
            Handle out(CreateFileW(full.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
            if (out.h == INVALID_HANDLE_VALUE) return fail("extract-open");
            if (!CopyEntryData(package, e, out.h, budget)) return fail("extract-decompress-write");
            if (!FlushFileBuffers(out.h)) return fail("extract-flush");
        }
        std::string digest;
        if (!HashFile(full, e.raw, digest)) return fail("extract-verify");
        ready += W2U(e.name) + "|" + std::to_string(e.raw) + "|" + digest + "\n";
        ++extractedFiles;
        extractedBytes += e.raw;
    }
    clock.Mark("extract");
    if (Exists(s.app) && !Migrate(s.app, stage, budget)) return fail("cache-runtime-copy");
    std::vector<std::uint64_t> verifiedMtimes;
    if (!WriteText(stage + L"\\.zj-ready", ready, budget) ||
        !Validate(stage, id, required, &verifiedMtimes)) return fail("cache-ready");
    {
        AuxMap aux;
        for (size_t i = 0; i < required.size(); ++i)
            aux[Lower(required[i].name)] = {required[i].raw, verifiedMtimes[i]};
        if (!WriteAux(stage, id, aux)) return fail("cache-aux");
    }
    clock.Mark("ready");
    // Keep one previous good generation. It is only reclaimed after the next
    // package has been fully extracted and verified; a failed extraction keeps it.
    if (Exists(old) && (!Plain(old, true) ||
        (!Plain(old + L"\\.zj-ready", false) && !Plain(old + L"\\.zj-stamp", false)))) return fail("cache-previous-unowned");
    if (!Remove(old)) return fail("cache-previous-busy");
    if (use.h != INVALID_HANDLE_VALUE) { CloseHandle(use.h); use.h = INVALID_HANDLE_VALUE; }
    bool moved = Exists(s.app);
    if (moved && !MoveFileExW(s.app.c_str(), old.c_str(), MOVEFILE_WRITE_THROUGH)) return fail("cache-old-rename");
    if (fault.afterOldRename) return fail("injected-interruption");
    if (fault.beforePublish || !MoveFileExW(stage.c_str(), s.app.c_str(), MOVEFILE_WRITE_THROUGH)) {
        if (moved && !MoveFileExW(old.c_str(), s.app.c_str(), MOVEFILE_WRITE_THROUGH)) return fail("cache-publish-rollback");
        return fail("cache-publish");
    }
    s.mode = "extract";
    if (pkg.ok && !WriteSeal(root, s.app, pkg, id, required, verifiedMtimes))
        s.note = "cache-seal-write-failed";
    clock.Mark("publish");
    finish();
    return Lease(s) || fail("cache-lease");
}

bool Materialize(const std::wstring& appDir, const std::wstring& source,
                 unsigned groups, std::string& error) {
    error.clear();
    if (!groups) return true;
    // Installed/full layout: no single-file container exists and the package
    // already contains every file. A partial install fails later with the
    // normal missing-asset message rather than pretending to repair itself.
    if (source.empty()) return true;
    const auto fail = [&](const char* step) {
        error = std::string(step) + " (win32=" + std::to_string(GetLastError()) + ")";
        return false;
    };
    const size_t slash = appDir.find_last_of(L'\\');
    if (slash == std::wstring::npos) return fail("cache-path");
    const std::wstring root = appDir.substr(0, slash);
    // Serialize against PrepareCache publishing a new generation. The running
    // child holds only the lease (.zj-use), never this lock. A CLI child may
    // start before its parent releases the lock, so retry briefly.
    Handle lock;
    for (int i = 0; i < 100; ++i) {
        lock.h = CreateFileW((root + L"\\.zj-cache-lock").c_str(),
                             GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                             OPEN_ALWAYS, FILE_ATTRIBUTE_HIDDEN, nullptr);
        if (lock.h != INVALID_HANDLE_VALUE) break;
        if (GetLastError() != ERROR_SHARING_VIOLATION) return fail("cache-busy");
        Sleep(20);
    }
    if (lock.h == INVALID_HANDLE_VALUE) return fail("cache-busy");
    std::string ready;
    if (!ReadText(appDir + L"\\.zj-ready", ready)) return fail("cache-ready-missing");
    std::string expected = ready.substr(0, ready.find('\n'));
    if (!expected.empty() && expected.back() == '\r') expected.pop_back();
    if (expected.empty()) return fail("cache-ready-invalid");
    Handle pkg(CreateFileW(source.c_str(), GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                           0, nullptr));
    LARGE_INTEGER size{};
    unsigned char foot[12]{};
    if (pkg.h == INVALID_HANDLE_VALUE || !GetFileSizeEx(pkg.h, &size) ||
        size.QuadPart < 17) return fail("source-open");
    const std::uint64_t total = (std::uint64_t)size.QuadPart;
    std::uint64_t payload = 0;
    if (!Seek(pkg.h, total - 12) || !Read(pkg.h, foot, 12) ||
        memcmp(foot, "ZJFT", 4) != 0) return fail("source-invalid");
    memcpy(&payload, foot + 4, 8);
    if (payload >= total - 17) return fail("source-invalid");
    std::vector<Entry> entries;
    if (!Manifest(pkg.h, payload, total, entries)) return fail("source-invalid");
    // The single file may have been replaced by an update while this generation
    // runs. Never mix two versions: the payload hash must match .zj-ready.
    std::string id;
    if (!HashRange(pkg.h, payload, total - payload, id)) return fail("source-invalid");
    if (id != expected) return fail("source-changed");
    // Seed the bookkeeping with the core/native files that are already there.
    AuxMap aux;
    ReadAux(appDir, id, aux);
    const unsigned native = NativeArchGroup();
    std::uint64_t budget = UINT64_MAX;
    for (const auto& e : entries) {
        const auto key = Lower(e.name);
        const auto found = aux.find(key);
        const bool recorded = found != aux.end() &&
                              found->second.first == e.raw &&
                              found->second.second == e.mtime;
        if (!(e.group & groups)) {
            // Keep core/native bookkeeping complete for later calls.
            if (e.group == 0 || (e.group & native)) {
                WIN32_FILE_ATTRIBUTE_DATA fad{};
                if (Attributes(appDir + L"\\" + e.name, fad) &&
                    AttributeSize(fad) == e.raw)
                    aux[key] = {e.raw, AttributeMTime(fad)};
            }
            continue;
        }
        const auto full = appDir + L"\\" + e.name;
        if (Exists(full) && !Plain(full, false)) return fail("aux-reparse");
        WIN32_FILE_ATTRIBUTE_DATA fad{};
        const bool exists = Attributes(full, fad) && AttributeSize(fad) == e.raw;
        // Core/native files were extracted with a live mtime; accept them by
        // size so a running executable/DLL is never replaced underneath itself.
        const bool trusted = exists && (e.group == 0 || (e.group & native));
        if (exists && (recorded || trusted || AttributeMTime(fad) == e.mtime)) {
            aux[key] = {e.raw, AttributeMTime(fad)};
            continue;
        }
        const auto parent = full.substr(0, full.find_last_of(L'\\'));
        if (!Dirs(parent)) return fail("aux-path");
        wchar_t suffix[64] = {};
        swprintf(suffix, 64, L".zj-%lu-%lu.tmp", GetCurrentProcessId(),
                 GetTickCount());
        const auto tmp = full + suffix;
        DeleteFileW(tmp.c_str());
        {
            Handle out(CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                   FILE_ATTRIBUTE_NORMAL, nullptr));
            if (out.h == INVALID_HANDLE_VALUE) return fail("aux-open");
            if (!CopyEntryData(pkg.h, e, out.h, budget)) return fail("aux-write");
            if (!FlushFileBuffers(out.h)) return fail("aux-flush");
            FILETIME ft{};
            ft.dwLowDateTime = (DWORD)e.mtime;
            ft.dwHighDateTime = (DWORD)(e.mtime >> 32);
            SetFileTime(out.h, nullptr, nullptr, &ft);
        }
        if (Exists(full)) SetFileAttributesW(full.c_str(), FILE_ATTRIBUTE_NORMAL);
        if (!MoveFileExW(tmp.c_str(), full.c_str(),
                         MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            DeleteFileW(tmp.c_str());
            return fail("aux-publish");
        }
        if (!Attributes(full, fad) || AttributeSize(fad) != e.raw)
            return fail("aux-verify");
        aux[key] = {e.raw, AttributeMTime(fad)};
    }
    WriteAux(appDir, id, aux);  // best effort: a missing record only costs a recheck
    return true;
}
} }  // namespace seedrecover::portable
