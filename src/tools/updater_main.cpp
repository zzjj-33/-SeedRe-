// SeedRecoverUpdater.exe - apply a prepared single-file update after logon.
//
// This helper is intentionally small and network-free. It reads pending.txt
// written by the main program, verifies the new file again, renames the old
// single-file to *.old-<version>, and moves the verified new file into place.
// On failure the old file is restored and the pending file is kept for retry.
#include <windows.h>
#include <bcrypt.h>
#include <shellapi.h>

#include <cstdio>
#include <cwchar>
#include <map>
#include <string>
#include <vector>

namespace {

std::wstring DirOf(const std::wstring& p) {
    const size_t k = p.find_last_of(L"\\/");
    return k == std::wstring::npos ? std::wstring(L".") : p.substr(0, k);
}

std::wstring Join(const std::wstring& dir, const wchar_t* name) {
    std::wstring out = dir;
    if (!out.empty() && out.back() != L'\\' && out.back() != L'/') out += L'\\';
    out += name;
    return out;
}

std::string U8(const std::wstring& w) {
    if (w.empty()) return std::string();
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(),
                                      nullptr, 0, nullptr, nullptr);
    if (n <= 0) return std::string();
    std::string out((size_t)n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), &out[0], n,
                        nullptr, nullptr);
    return out;
}

void Log(const std::wstring& dir, const std::wstring& text) {
    const std::wstring path = Join(dir, L"updater.log");
    HANDLE h = CreateFileW(path.c_str(), FILE_APPEND_DATA,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    SYSTEMTIME st = {};
    GetLocalTime(&st);
    wchar_t prefix[64] = {};
    swprintf(prefix, 64, L"%04u-%02u-%02u %02u:%02u:%02u ",
             st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    const std::string line = U8(prefix + text + L"\r\n");
    DWORD wr = 0;
    WriteFile(h, line.data(), (DWORD)line.size(), &wr, nullptr);
    CloseHandle(h);
}

bool Sha256(const std::wstring& path, std::string& hex) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                           OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    bool ok = BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr,
                                          0) == 0;
    if (ok) ok = BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0) == 0;
    std::vector<unsigned char> buf(65536);
    DWORD got = 0;
    while (ok) {
        if (!ReadFile(h, buf.data(), (DWORD)buf.size(), &got, nullptr)) {
            ok = false;
            break;
        }
        if (!got) break;
        ok = BCryptHashData(hash, buf.data(), got, 0) == 0;
    }
    unsigned char digest[32] = {};
    if (ok) ok = BCryptFinishHash(hash, digest, sizeof(digest), 0) == 0;
    if (hash) BCryptDestroyHash(hash);
    if (alg) BCryptCloseAlgorithmProvider(alg, 0);
    CloseHandle(h);
    hex.clear();
    if (!ok) return false;
    static const char* k = "0123456789abcdef";
    for (unsigned char b : digest) {
        hex.push_back(k[b >> 4]);
        hex.push_back(k[b & 15]);
    }
    return true;
}

bool ReadState(const std::wstring& path, std::map<std::wstring, std::wstring>& out) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                           OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz = {};
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart < 0 || sz.QuadPart > 1024 * 1024) {
        CloseHandle(h);
        return false;
    }
    std::vector<wchar_t> buf((size_t)(sz.QuadPart / sizeof(wchar_t)) + 2);
    DWORD got = 0;
    const bool ok = ReadFile(h, buf.data(), (DWORD)(buf.size() * sizeof(wchar_t)),
                             &got, nullptr) != FALSE;
    CloseHandle(h);
    if (!ok) return false;
    size_t n = got / sizeof(wchar_t);
    size_t begin = 0;
    if (n && buf[0] == 0xFEFF) begin = 1;
    std::wstring text(buf.data() + begin, n - begin);
    out.clear();
    size_t pos = 0;
    while (pos < text.size()) {
        size_t end = text.find(L'\n', pos);
        if (end == std::wstring::npos) end = text.size();
        std::wstring line = text.substr(pos, end - pos);
        while (!line.empty() && (line.back() == L'\r' || line.back() == L' '))
            line.pop_back();
        const size_t tab = line.find(L'\t');
        if (tab != std::wstring::npos)
            out[line.substr(0, tab)] = line.substr(tab + 1);
        pos = end + 1;
    }
    return true;
}

bool WaitUnlocked(const std::wstring& path) {
    for (int i = 0; i < 120; ++i) {
        HANDLE h = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0,
                               nullptr, OPEN_EXISTING, 0, nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            CloseHandle(h);
            return true;
        }
        if (GetLastError() != ERROR_SHARING_VIOLATION &&
            GetLastError() != ERROR_ACCESS_DENIED)
            return false;
        Sleep(500);
    }
    return false;
}

void ClearAttrs(const std::wstring& path) {
    DWORD a = GetFileAttributesW(path.c_str());
    if (a != INVALID_FILE_ATTRIBUTES)
        SetFileAttributesW(path.c_str(), a & ~(FILE_ATTRIBUTE_READONLY |
                                                FILE_ATTRIBUTE_HIDDEN |
                                                FILE_ATTRIBUTE_SYSTEM));
}

void RemoveRunOnce() {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER,
                      L"Software\\Microsoft\\Windows\\CurrentVersion\\RunOnce",
                      0, KEY_SET_VALUE, &key) == ERROR_SUCCESS) {
        RegDeleteValueW(key, L"SeedRecoverUpdate");
        RegCloseKey(key);
    }
}

bool WriteResult(const std::wstring& dir, const std::wstring& text) {
    const std::wstring path = Join(dir, L"result.txt");
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    const std::string s = U8(text);
    DWORD wr = 0;
    const bool ok = WriteFile(h, s.data(), (DWORD)s.size(), &wr, nullptr) &&
                    wr == s.size();
    CloseHandle(h);
    return ok;
}

std::wstring ArgValue(const std::wstring& key) {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    std::wstring value;
    if (!argv) return value;
    for (int i = 1; i + 1 < argc; ++i) {
        if (_wcsicmp(argv[i], key.c_str()) == 0) {
            value = argv[i + 1];
            break;
        }
    }
    LocalFree(argv);
    return value;
}

int Apply(const std::wstring& pending, const std::wstring& dir) {
    std::map<std::wstring, std::wstring> st;
    if (!ReadState(pending, st)) {
        Log(dir, L"FAIL: cannot read pending state");
        return 2;
    }
    const std::wstring target = st[L"target"];
    const std::wstring new_file = st[L"new_file"];
    const std::wstring sha = st[L"sha256"];
    const std::wstring version = st[L"version"];
    const std::wstring old_version = st[L"old_version"];
    if (target.empty() || new_file.empty() || sha.empty()) {
        Log(dir, L"FAIL: pending state missing fields");
        return 2;
    }
    std::string actual;
    if (!Sha256(new_file, actual)) {
        Log(dir, L"FAIL: cannot hash new file");
        return 3;
    }
    if (_stricmp(actual.c_str(), U8(sha).c_str()) != 0) {
        Log(dir, L"FAIL: new file hash mismatch");
        return 3;
    }
    if (!WaitUnlocked(target)) {
        Log(dir, L"FAIL: target still in use");
        return 4;
    }
    std::wstring old_path = target + L".old-" + old_version;
    if (GetFileAttributesW(old_path.c_str()) != INVALID_FILE_ATTRIBUTES) {
        SYSTEMTIME stt = {};
        GetLocalTime(&stt);
        wchar_t suffix[32] = {};
        swprintf(suffix, 32, L"-%04u%02u%02u%02u%02u%02u",
                 stt.wYear, stt.wMonth, stt.wDay, stt.wHour, stt.wMinute,
                 stt.wSecond);
        old_path += suffix;
    }
    ClearAttrs(target);
    ClearAttrs(new_file);
    if (!MoveFileExW(target.c_str(), old_path.c_str(), MOVEFILE_WRITE_THROUGH)) {
        Log(dir, L"FAIL: cannot rename old file");
        return 5;
    }
    if (!MoveFileExW(new_file.c_str(), target.c_str(), MOVEFILE_WRITE_THROUGH)) {
        Log(dir, L"FAIL: cannot move new file; restoring old");
        MoveFileExW(old_path.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING);
        return 6;
    }
    std::string moved;
    if (!Sha256(target, moved) || _stricmp(moved.c_str(), U8(sha).c_str()) != 0) {
        Log(dir, L"FAIL: post-move hash mismatch; restoring old");
        DeleteFileW(target.c_str());
        MoveFileExW(old_path.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING);
        return 7;
    }
    DeleteFileW(pending.c_str());
    RemoveRunOnce();
    WriteResult(dir, L"OK " + version + L"\r\n");
    Log(dir, L"OK: applied " + version);
    return 0;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, LPWSTR, int) {
    wchar_t self[MAX_PATH] = {};
    if (!GetModuleFileNameW(nullptr, self, MAX_PATH)) return 1;
    const std::wstring dir = DirOf(self);
    std::wstring pending = ArgValue(L"--apply");
    if (pending.empty()) pending = Join(dir, L"pending.txt");
    return Apply(pending, dir);
}
