// CRT-free x86 outer entry. The transaction engine stays in portable_main.cpp.
// Only fixed embedded files are extracted; never overwrites the app cache.
#include <windows.h>
#include <shlobj.h>
#include <stddef.h>

// GCC may lower struct initializers to these; no CRT import is permitted.
void *memset(void *p, int c, size_t n) {
    volatile unsigned char *q = (volatile unsigned char *)p;
    while (n--) *q++ = (unsigned char)c;
    return p;
}
void *memcpy(void *p, const void *s, size_t n) {
    volatile unsigned char *q = (volatile unsigned char *)p;
    const unsigned char *r = (const unsigned char *)s;
    while (n--) *q++ = *r++;
    return p;
}

struct BootFile { WORD id; LPCWSTR name; };
static const struct BootFile files[] = {
    {100, L"portable-worker.exe"},
#define BOOT_FILE(id, name) {id, name},
#include "portable_runtime_files.inc"
#undef BOOT_FILE
};
static const wchar_t title[] = L"NineTurn SeedRecover";

static BOOL join(wchar_t *out, DWORD cap, LPCWSTR a, LPCWSTR b) {
    DWORD na = (DWORD)lstrlenW(a), nb = (DWORD)lstrlenW(b);
    if (na + nb + 2 > cap) { SetLastError(ERROR_FILENAME_EXCED_RANGE); return FALSE; }
    lstrcpyW(out, a); out[na] = L'\\'; lstrcpyW(out + na + 1, b); return TRUE;
}
static BOOL plain_dir(LPCWSTR p) {
    DWORD a = GetFileAttributesW(p);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) && !(a & FILE_ATTRIBUTE_REPARSE_POINT);
}
static BOOL dirs(wchar_t *p) {
    DWORD n = (DWORD)lstrlenW(p), i, start = 3;
    if (n < 3 || p[1] != L':' || p[2] != L'\\') { SetLastError(ERROR_BAD_PATHNAME); return FALSE; }
    // Do not follow a reparse point in the volume root or any ancestor.
    { wchar_t c = p[3]; p[3] = 0; BOOL ok = plain_dir(p); p[3] = c;
      if (!ok) { SetLastError(ERROR_REPARSE_TAG_INVALID); return FALSE; } }
    for (i = 3; i <= n; ++i) {
        if (i != n && p[i] != L'\\') continue;
        if (i == 3 || p[i-1] == L'\\') { SetLastError(ERROR_BAD_PATHNAME); return FALSE; }
        if (p[i-1] == L'.' || p[i-1] == L' ' ||
            (i-start == 1 && p[start] == L'.') ||
            (i-start == 2 && p[start] == L'.' && p[start+1] == L'.')) {
            SetLastError(ERROR_BAD_PATHNAME); return FALSE;
        }
        wchar_t c = p[i]; p[i] = 0;
        if (!CreateDirectoryW(p, NULL) && GetLastError() != ERROR_ALREADY_EXISTS) { p[i] = c; return FALSE; }
        BOOL ok = plain_dir(p); p[i] = c;
        if (!ok) { SetLastError(ERROR_REPARSE_TAG_INVALID); return FALSE; }
        start = i + 1;
    }
    return TRUE;
}
static BOOL extract(HMODULE module, LPCWSTR dir, const struct BootFile *f) {
    wchar_t p[512]; DWORD wr = 0;
    HRSRC r = FindResourceW(module, MAKEINTRESOURCEW(f->id), (LPCWSTR)RT_RCDATA);
    if (!r || !join(p, 512, dir, f->name)) return FALSE;
    DWORD n = SizeofResource(module, r);
    HGLOBAL blob = LoadResource(module, r);
    const void *data = blob ? LockResource(blob) : NULL;
    if (!data || !n) { SetLastError(ERROR_INVALID_DATA); return FALSE; }
    HANDLE h = CreateFileW(p, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return FALSE;
    BOOL ok = WriteFile(h, data, n, &wr, NULL) && wr == n && FlushFileBuffers(h);
    DWORD e = GetLastError(); if (!ok && !e) e = ERROR_WRITE_FAULT;
    CloseHandle(h); SetLastError(e);
    return ok;
}
static LPCWSTR arguments(LPCWSTR p) {
    while (*p == L' ' || *p == L'\t') ++p;
    if (*p == L'"') { ++p; while (*p && *p != L'"') ++p; if (*p) ++p; }
    else { while (*p && *p != L' ' && *p != L'\t') ++p; }
    while (*p == L' ' || *p == L'\t') ++p;
    return p;
}
// GUI stubs started from a batch have no console; GetStdHandle can be
// NULL/INVALID.  STARTF_USESTDHANDLES with such a value fails on Win7
// (ERROR_INVALID_HANDLE, "句柄无效") before the worker starts.  Duplicate a
// valid handle, or fall back to a NUL handle of the right direction.
static HANDLE inherit_std(DWORD kind, DWORD access) {
    HANDLE h = GetStdHandle(kind), d = NULL;
    if (h && h != INVALID_HANDLE_VALUE &&
        DuplicateHandle(GetCurrentProcess(), h, GetCurrentProcess(), &d,
                        0, TRUE, DUPLICATE_SAME_ACCESS))
        return d;
    h = CreateFileW(L"NUL", access, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                    OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return NULL;
    if (!DuplicateHandle(GetCurrentProcess(), h, GetCurrentProcess(), &d,
                         0, TRUE, DUPLICATE_SAME_ACCESS))
        d = NULL;
    CloseHandle(h);
    return d;
}
static void report(DWORD e, BOOL cli) {
    wchar_t *message = NULL;
    FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                   NULL, e, 0, (LPWSTR)&message, 0, NULL);
    if (message) {
        if (cli) {
            HANDLE out = GetStdHandle(STD_ERROR_HANDLE); DWORD wr = 0;
            if (!out || out == INVALID_HANDLE_VALUE) { AttachConsole(ATTACH_PARENT_PROCESS); out = GetStdHandle(STD_ERROR_HANDLE); }
            DWORD mode;
            if (out && out != INVALID_HANDLE_VALUE && GetConsoleMode(out, &mode))
                WriteConsoleW(out, message, (DWORD)lstrlenW(message), &wr, NULL);
            else if (out && out != INVALID_HANDLE_VALUE) {
                int n = WideCharToMultiByte(CP_UTF8, 0, message, -1, NULL, 0, NULL, NULL);
                char *text = n > 0 ? (char *)HeapAlloc(GetProcessHeap(), 0, (SIZE_T)n) : NULL;
                if (text) {
                    if (WideCharToMultiByte(CP_UTF8, 0, message, -1, text, n, NULL, NULL) == n)
                        WriteFile(out, text, (DWORD)(n-1), &wr, NULL);
                    HeapFree(GetProcessHeap(), 0, text);
                }
            }
        } else MessageBoxW(NULL, message, title, MB_OK | MB_ICONERROR);
        LocalFree(message);
    }
}

void WINAPI PortableEntry(void) {
    wchar_t self[512], base[512], root[512], run[512], worker[512], leaf[96];
    BOOL owned = FALSE, cli; DWORD rc = 1, error = ERROR_SUCCESS, i, n;
    HMODULE module = GetModuleHandleW(NULL);
    LPCWSTR args = arguments(GetCommandLineW()); cli = *args != 0;
    n = GetModuleFileNameW(NULL, self, 512);
    if (!n || n >= 512) { error = ERROR_FILENAME_EXCED_RANGE; goto done; }
    n = GetEnvironmentVariableW(L"LOCALAPPDATA", base, 512);
    if (!n && SHGetFolderPathW(NULL, CSIDL_LOCAL_APPDATA, NULL, SHGFP_TYPE_CURRENT, base) != S_OK) { error = ERROR_PATH_NOT_FOUND; goto done; }
    if (n >= 512 || lstrlenW(base) > 180) { error = ERROR_FILENAME_EXCED_RANGE; goto done; }
    if (!join(root, 512, base, L"SeedRecover\\bootstrap") || !dirs(root)) { error = GetLastError(); goto done; }
    for (i = 0; i < 16; ++i) {
        wsprintfW(leaf, L"run-%lu-%lu-%lu", GetCurrentProcessId(), GetTickCount(), i);
        if (!join(run, 512, root, leaf)) { error = GetLastError(); goto done; }
        if (CreateDirectoryW(run, NULL)) { owned = TRUE; break; }
        if (GetLastError() != ERROR_ALREADY_EXISTS) { error = GetLastError(); goto done; }
    }
    if (!owned) { error = ERROR_ALREADY_EXISTS; goto done; }
    if (!plain_dir(run)) { error = ERROR_REPARSE_TAG_INVALID; goto done; }
    for (i = 0; i < sizeof(files)/sizeof(files[0]); ++i)
        if (!extract(module, run, &files[i])) { error = GetLastError(); goto done; }
    if (!join(worker, 512, run, files[0].name) || !SetEnvironmentVariableW(L"ZJ_PORTABLE_SOURCE", self)) { error = GetLastError(); goto done; }
    {
        SIZE_T chars = (SIZE_T)lstrlenW(worker) + (SIZE_T)lstrlenW(args) + 5;
        wchar_t *cmd = (wchar_t *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, chars * sizeof(wchar_t));
        if (!cmd) { error = ERROR_NOT_ENOUGH_MEMORY; goto done; }
        lstrcpyW(cmd, L"\""); lstrcatW(cmd, worker); lstrcatW(cmd, L"\" "); lstrcatW(cmd, args);
        STARTUPINFOW si = {0}; PROCESS_INFORMATION pi = {0}; si.cb = sizeof(si);
        HANDLE inherited[3] = {NULL, NULL, NULL};
        // Preserve redirected stdout/stderr exactly; GUI mode stays console-free.
        if (cli) {
            DWORD kinds[3] = {STD_INPUT_HANDLE, STD_OUTPUT_HANDLE, STD_ERROR_HANDLE};
            DWORD access[3] = {GENERIC_READ, GENERIC_WRITE, GENERIC_WRITE};
            for (i = 0; i < 3; ++i) {
                inherited[i] = inherit_std(kinds[i], access[i]);
                if (!inherited[i]) {
                    error = GetLastError();
                    for (DWORD k = 0; k < i; ++k) if (inherited[k]) CloseHandle(inherited[k]);
                    HeapFree(GetProcessHeap(), 0, cmd); goto done;
                }
            }
            si.dwFlags = STARTF_USESTDHANDLES; si.hStdInput = inherited[0];
            si.hStdOutput = inherited[1]; si.hStdError = inherited[2];
        }
        if (!CreateProcessW(worker, cmd, NULL, NULL, cli, 0, NULL, run, &si, &pi)) {
            error = GetLastError();
            for (i = 0; i < 3; ++i) if (inherited[i]) CloseHandle(inherited[i]);
            HeapFree(GetProcessHeap(), 0, cmd); goto done;
        }
        for (i = 0; i < 3; ++i) if (inherited[i]) CloseHandle(inherited[i]);
        HeapFree(GetProcessHeap(), 0, cmd);
        CloseHandle(pi.hThread); WaitForSingleObject(pi.hProcess, INFINITE);
        if (!GetExitCodeProcess(pi.hProcess, &rc)) { rc = 1; error = GetLastError(); }
        CloseHandle(pi.hProcess);
    }
done:
    // Bounded cleanup of this launch only; never follows or recursively deletes a tree.
    if (owned && plain_dir(run)) {
        for (i = 0; i < sizeof(files)/sizeof(files[0]); ++i) {
            if (join(worker, 512, run, files[i].name)) DeleteFileW(worker);
        }
        RemoveDirectoryW(run);
    }
    if (error) report(error, cli);
    ExitProcess(rc);
}
