#include "staged_identity.h"
#include "swapleft.h"
#include "../common/i18n.h"
#include "../common/logger.h"
#include "../disk/disk.h"

#include <windows.h>

#include <climits>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <limits>
#include <vector>

namespace seedrecover {
namespace {

constexpr DWORD kMaxTextBytes = 256u << 10;

class FileHandle {
public:
    explicit FileHandle(HANDLE h) : h_(h) {}
    ~FileHandle() { if (h_ != INVALID_HANDLE_VALUE) CloseHandle(h_); }
    HANDLE get() const { return h_; }
    bool ok() const { return h_ != INVALID_HANDLE_VALUE; }
    FileHandle(const FileHandle&) = delete;
    FileHandle& operator=(const FileHandle&) = delete;
private:
    HANDLE h_;
};

std::string WinError(const char* what) {
    return std::string(what) + " err=" + std::to_string(GetLastError());
}

std::uint64_t FileTimeValue(const FILETIME& ft) {
    return (static_cast<std::uint64_t>(ft.dwHighDateTime) << 32) |
           ft.dwLowDateTime;
}

std::wstring FinalPath(HANDLE h, DWORD flags) {
    const DWORD n = GetFinalPathNameByHandleW(h, nullptr, 0, flags);
    if (n == 0 || n > 32768) return {};
    std::vector<wchar_t> buf(static_cast<size_t>(n) + 1, L'\0');
    const DWORD got = GetFinalPathNameByHandleW(
        h, buf.data(), static_cast<DWORD>(buf.size()), flags);
    if (got == 0 || got >= buf.size()) return {};
    return std::wstring(buf.data(), got);
}

std::string ToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, w.data(),
                                    static_cast<int>(w.size()), nullptr, 0,
                                    nullptr, nullptr);
    if (n <= 0) return {};
    std::string s(static_cast<size_t>(n), '\0');
    if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, w.data(),
                            static_cast<int>(w.size()), s.data(), n,
                            nullptr, nullptr) != n)
        return {};
    return s;
}

bool FromUtf8(const std::string& s, std::wstring& w) {
    w.clear();
    if (s.empty()) return true;
    const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(),
                                    static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return false;
    w.resize(static_cast<size_t>(n));
    return MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(),
                              static_cast<int>(s.size()), w.data(), n) == n;
}

std::string Hex(const std::string& s) {
    static const char digits[] = "0123456789abcdef";
    std::string out;
    out.reserve(s.size() * 2);
    for (unsigned char c : s) {
        out.push_back(digits[c >> 4]);
        out.push_back(digits[c & 15]);
    }
    return out;
}

bool Unhex(const std::string& s, std::string& out) {
    out.clear();
    if (s.size() % 2) return false;
    auto nibble = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    for (size_t i = 0; i < s.size(); i += 2) {
        const int a = nibble(s[i]), b = nibble(s[i + 1]);
        if (a < 0 || b < 0) return false;
        out.push_back(static_cast<char>((a << 4) | b));
    }
    return true;
}

bool Number(const std::string& s, std::uint64_t& n) {
    n = 0;
    if (s.empty()) return false;
    for (char c : s) {
        if (c < '0' || c > '9') return false;
        const unsigned digit = static_cast<unsigned>(c - '0');
        if (n > (std::numeric_limits<std::uint64_t>::max() - digit) / 10)
            return false;
        n = n * 10 + digit;
    }
    return true;
}

bool NumberField(const std::string& text, const char* key, std::uint64_t& n) {
    std::string v;
    return ReadUniqueStagedValue(text, key, v) && Number(v, n);
}

std::wstring AtRoot(const std::wstring& root, const wchar_t* rel) {
    return root + (root.empty() || root.back() == L'\\' || root.back() == L'/'
                       ? L"" : L"\\") + rel;
}

bool SamePath(const std::wstring& a, const std::wstring& b) {
    return !a.empty() && !b.empty() &&
           _wcsicmp(NormalizeResolvedPath(a).c_str(),
                    NormalizeResolvedPath(b).c_str()) == 0;
}

bool SourceAvailable(const std::wstring& path, std::uint64_t wantBytes,
                     std::string& detail) {
    ExistingPathIdentity source;
    if (!ReadExistingPathIdentity(path, source, detail) || source.directory)
        return false;
    if (wantBytes == 0 || source.fileBytes != wantBytes) {
        detail = "source image file length differs from staged container length";
        return false;
    }
    return true;
}

}  // namespace

std::wstring NormalizeResolvedPath(const std::wstring& input) {
    std::wstring p = input;
    for (wchar_t& c : p) if (c == L'/') c = L'\\';
    if (_wcsnicmp(p.c_str(), L"\\\\?\\UNC\\", 8) == 0)
        return L"\\\\" + p.substr(8);
    if (p.size() >= 7 && p.compare(0, 4, L"\\\\?\\") == 0 && p[5] == L':')
        return p.substr(4);
    return p;
}

std::wstring StagedFileAccessPath(const std::wstring& input) {
    std::wstring p = input;
    for (wchar_t& c : p) if (c == L'/') c = L'\\';
    if (p.compare(0, 4, L"\\\\?\\") == 0 || p.size() < MAX_PATH)
        return p;
    if (p.size() >= 3 && p[1] == L':' && p[2] == L'\\' &&
        ((p[0] >= L'A' && p[0] <= L'Z') ||
         (p[0] >= L'a' && p[0] <= L'z')))
        return L"\\\\?\\" + p;
    if (p.compare(0, 2, L"\\\\") == 0 && p.compare(0, 4, L"\\\\.\\") != 0)
        return L"\\\\?\\UNC\\" + p.substr(2);
    return p;
}

bool ReadExistingPathIdentity(const std::wstring& path,
                              ExistingPathIdentity& out,
                              std::string& detail) {
    out = {};
    detail.clear();
    if (path.empty()) {
        detail = "empty path";
        return false;
    }
    const std::wstring access = StagedFileAccessPath(path);
    FileHandle h(CreateFileW(access.c_str(), FILE_READ_ATTRIBUTES,
                             FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                             nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS,
                             nullptr));
    if (!h.ok()) {
        detail = WinError("open path identity");
        return false;
    }
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(h.get(), &info)) {
        detail = WinError("query path identity");
        return false;
    }
    const std::wstring guidPath = FinalPath(h.get(), FILE_NAME_NORMALIZED |
                                                     VOLUME_NAME_GUID);
    if (_wcsnicmp(guidPath.c_str(), L"\\\\?\\Volume{", 11) == 0) {
        const size_t end = guidPath.find(L'}');
        if (end != std::wstring::npos)
            out.volumeGuidPath = guidPath.substr(0, end + 1);
    }
    std::wstring final = FinalPath(h.get(), FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    // Some network servers cannot normalize a path.  Handle identity is still
    // authoritative for volume comparison; local junctions must use normalized.
    if (final.empty() && out.volumeGuidPath.empty())
        final = FinalPath(h.get(), FILE_NAME_OPENED | VOLUME_NAME_DOS);
    if (final.empty()) final = guidPath;
    if (final.empty()) {
        detail = WinError("resolve final path");
        return false;
    }
    out.canonicalPath = NormalizeResolvedPath(final);
    out.accessPath = final;
    out.volumeSerial = info.dwVolumeSerialNumber;
    out.fileId = (static_cast<std::uint64_t>(info.nFileIndexHigh) << 32) |
                 info.nFileIndexLow;
    out.fileBytes = (static_cast<std::uint64_t>(info.nFileSizeHigh) << 32) |
                    info.nFileSizeLow;
    out.lastWriteTime = FileTimeValue(info.ftLastWriteTime);
    out.directory = (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    return true;
}

PathVolumeRelation ComparePathVolumes(const ExistingPathIdentity& a,
                                      const ExistingPathIdentity& b) {
    if (!a.volumeGuidPath.empty() && !b.volumeGuidPath.empty())
        return _wcsicmp(a.volumeGuidPath.c_str(), b.volumeGuidPath.c_str()) == 0
                   ? PathVolumeRelation::Same : PathVolumeRelation::Different;
    // SMB may expose no volume GUID.  A matching serial is conservatively treated
    // as the same volume (including localhost administrative shares); unknown
    // serials must not silently authorize a destructive restore.
    if (a.volumeSerial && b.volumeSerial)
        return a.volumeSerial == b.volumeSerial ? PathVolumeRelation::Same
                                                : PathVolumeRelation::Different;
    return PathVolumeRelation::Unknown;
}

bool HasUsableImageIdentity(const ExistingPathIdentity& image) {
    return !image.directory && !image.canonicalPath.empty() && image.fileId != 0 &&
           image.fileBytes != 0 && image.lastWriteTime != 0 &&
           (!image.volumeGuidPath.empty() || image.volumeSerial != 0);
}

bool SameImageIdentity(const ExistingPathIdentity& a,
                       const ExistingPathIdentity& b) {
    return HasUsableImageIdentity(a) && HasUsableImageIdentity(b) &&
           SamePath(a.canonicalPath, b.canonicalPath) &&
           ComparePathVolumes(a, b) == PathVolumeRelation::Same &&
           a.volumeSerial == b.volumeSerial && a.fileId == b.fileId &&
           a.fileBytes == b.fileBytes && a.lastWriteTime == b.lastWriteTime;
}

bool ReadStagedTextFile(const std::wstring& path, std::string& text,
                        std::string& detail) {
    text.clear();
    detail.clear();
    FileHandle h(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                             OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!h.ok()) { detail = WinError("open staged evidence"); return false; }
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(h.get(), &size) || size.QuadPart <= 0 ||
        size.QuadPart > kMaxTextBytes) {
        detail = "staged evidence empty, oversized, or size unavailable";
        return false;
    }
    std::string data(static_cast<size_t>(size.QuadPart), '\0');
    DWORD read = 0;
    if (!ReadFile(h.get(), data.data(), static_cast<DWORD>(data.size()), &read,
                  nullptr) || read != data.size()) {
        detail = WinError("read complete staged evidence");
        return false;
    }
    if (data.find('\0') != std::string::npos) {
        detail = "staged evidence contains an unexpected NUL";
        return false;
    }
    text.swap(data);
    return true;
}

bool WriteStagedTextFile(const std::wstring& path, const std::string& text,
                         std::string& detail) {
    detail.clear();
    if (text.empty() || text.size() > kMaxTextBytes) {
        detail = "invalid staged evidence length";
        return false;
    }
    const std::wstring tmp = path + L".tmp";
    bool ok = false;
    {
        FileHandle h(CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr,
                                 CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
        if (!h.ok()) { detail = WinError("create staged evidence"); return false; }
        DWORD wrote = 0;
        ok = WriteFile(h.get(), text.data(), static_cast<DWORD>(text.size()),
                       &wrote, nullptr) != FALSE && wrote == text.size() &&
             FlushFileBuffers(h.get()) != FALSE;
        if (!ok) detail = WinError("flush staged evidence");
    }
    if (ok && !MoveFileExW(tmp.c_str(), path.c_str(),
                           MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        detail = WinError("publish staged evidence");
        ok = false;
    }
    if (!ok) DeleteFileW(tmp.c_str());
    return ok;
}

bool ReadUniqueStagedValue(const std::string& text, const char* key,
                           std::string& value) {
    value.clear();
    const std::string prefix = std::string(key) + '=';
    bool found = false;
    for (size_t pos = 0; pos < text.size();) {
        size_t end = text.find('\n', pos);
        if (end == std::string::npos) end = text.size();
        std::string line = text.substr(pos, end - pos);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.compare(0, prefix.size(), prefix) == 0) {
            if (found) { value.clear(); return false; }
            found = true;
            value = line.substr(prefix.size());
        }
        pos = end + 1;
    }
    return found;
}

bool WritePendingRestoreMarker(const std::wstring& path, const std::wstring& target,
                               const std::wstring& image, std::string& detail) {
    SYSTEMTIME st{}; GetLocalTime(&st);
    char time[40]{};
    std::snprintf(time, sizeof(time), "%04u-%02u-%02u %02u:%02u:%02u",
        st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    return WriteStagedTextFile(path, "time=" + std::string(time) +
        "\ntarget=" + ToUtf8(target) + "\nimage=" + ToUtf8(image) + "\n", detail);
}

bool ReadRetryPreparationOptions(const std::string& conf, const std::string& prepared,
                                RetryPreparationOptions& out, std::string& detail) {
    out = {}; detail.clear(); std::string mode, name, universal, drivers;
    auto field = [&](const char* key, std::string& v) {
        if (conf.find(std::string(key) + '=') == std::string::npos) return true;
        return ReadUniqueStagedValue(conf, key, v);
    };
    if (!field("target_mode", mode) || !field("new_computer_name", name) ||
        !field("windows_universal", universal) || !field("windows_driver_dir", drivers)) {
        detail = "duplicate retry options; reselect through normal restore"; return false;
    }
    if (!mode.empty() && mode != "format" && mode != "keep") {
        detail = "invalid retry target_mode"; return false;
    }
    // Old A-engine tasks can recover Windows-only preparation from the existing
    // source-bound completion marker instead of silently losing driver setup.
    if (universal.empty() && !prepared.empty()) {
        if (!ReadUniqueStagedValue(prepared, "universal", universal) ||
            !ReadUniqueStagedValue(prepared, "drivers", drivers)) {
            detail = "old preparation options unreadable; reselect through normal restore"; return false;
        }
    }
    if (!universal.empty() && universal != "0" && universal != "1") {
        detail = "invalid retry universal option"; return false;
    }
    if (conf.find("new_computer_name=") == std::string::npos && !prepared.empty())
        ReadUniqueStagedValue(prepared, "computer_name", name);
    out.targetMode = mode.empty() ? "format" : mode;
    out.universal = universal == "1";
    if (!FromUtf8(name, out.computerName) || !FromUtf8(drivers, out.driverDir)) {
        detail = "invalid retry UTF-8 options"; return false;
    }
    return true;
}

std::string BuildStagedImageMarker(const StagedImageMarker& m,
                                   const std::string& localTime) {
    std::string text = "content=" + std::to_string(m.contentBytes) +
                       " time=" + localTime + "\nidentity_version=1\n";
    text += "image_path_hex=" + Hex(ToUtf8(m.source.canonicalPath)) + '\n';
    text += "image_volume_hex=" + Hex(ToUtf8(m.source.volumeGuidPath)) + '\n';
    text += "image_volume_serial=" + std::to_string(m.source.volumeSerial) + '\n';
    text += "image_file_id=" + std::to_string(m.source.fileId) + '\n';
    text += "image_file_bytes=" + std::to_string(m.source.fileBytes) + '\n';
    text += "image_write_time=" + std::to_string(m.source.lastWriteTime) + '\n';
    text += "image_index=" + std::to_string(m.imageIndex) + '\n';
    text += "preparation_hex=" + Hex(m.preparationKey) + '\n';
    return text;
}

bool ParseStagedImageMarker(const std::string& text, StagedImageMarker& m,
                            std::string& detail) {
    m = {};
    std::string v, bytes;
    std::uint64_t index = 0, serial = 0;
    auto hexField = [&](const char* key, std::wstring& out) {
        return ReadUniqueStagedValue(text, key, v) && Unhex(v, bytes) &&
               FromUtf8(bytes, out) && out.find(L'\0') == std::wstring::npos;
    };
    bool ok = ReadUniqueStagedValue(text, "identity_version", v) && v == "1";
    ok = ok && ReadUniqueStagedValue(text, "content", v);
    if (ok) {
        const size_t time = v.find(" time=");
        ok = time != std::string::npos && Number(v.substr(0, time), m.contentBytes);
    }
    ok = ok && m.contentBytes > 0 &&
         hexField("image_path_hex", m.source.canonicalPath) &&
         hexField("image_volume_hex", m.source.volumeGuidPath) &&
         NumberField(text, "image_volume_serial", serial) && serial <= UINT32_MAX &&
         NumberField(text, "image_file_id", m.source.fileId) &&
         NumberField(text, "image_file_bytes", m.source.fileBytes) &&
         NumberField(text, "image_write_time", m.source.lastWriteTime) &&
         NumberField(text, "image_index", index) && index > 0 && index <= INT_MAX &&
         ReadUniqueStagedValue(text, "preparation_hex", v) &&
         Unhex(v, m.preparationKey);
    m.imageIndex = static_cast<int>(index);
    m.source.volumeSerial = static_cast<std::uint32_t>(serial);
    if (!ok || !HasUsableImageIdentity(m.source)) {
        m = {};
        detail = "staged marker has no complete source identity (re-stage required)";
        return false;
    }
    detail.clear();
    return true;
}

bool StagedMarkerMatches(const StagedImageMarker& marker,
                         const ExistingPathIdentity& image, int imageIndex,
                         std::uint64_t contentBytes,
                         const std::string& preparationKey) {
    return imageIndex > 0 && contentBytes > 0 &&
           marker.imageIndex == imageIndex && marker.contentBytes == contentBytes &&
           marker.preparationKey == preparationKey &&
           SameImageIdentity(marker.source, image);
}

PreparationState InspectStagedPreparation(const std::wstring& newRoot,
    const ExistingPathIdentity& image, int index, std::uint64_t contentBytes,
    const std::string& preparationKey, std::string& detail) {
    const DWORD attr = GetFileAttributesW(StagedFileAccessPath(newRoot).c_str());
    if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY) ||
        (attr & FILE_ATTRIBUTE_REPARSE_POINT)) {
        detail = "prepared directory missing/unreadable or is a reparse point";
        return PreparationState::Invalid;
    }
    std::string text;
    StagedImageMarker marker;
    if (!ReadStagedTextFile(AtRoot(newRoot, L".zj-done"), text, detail) ||
        !ParseStagedImageMarker(text, marker, detail) ||
        !StagedMarkerMatches(marker, image, index, contentBytes, preparationKey)) {
        detail = "prepared source/index/options do not match or completion evidence missing";
        return PreparationState::Invalid;
    }
    if (!OldSystemFilesAvailable(StagedFileAccessPath(newRoot))) {
        detail = "prepared system loader/kernel/registry missing, empty or unreadable";
        return PreparationState::Invalid;
    }
    const DWORD fail = GetFileAttributesW(AtRoot(newRoot, L".zj-universal-failed").c_str());
    const DWORD error = GetLastError();
    if (fail == INVALID_FILE_ATTRIBUTES && error != ERROR_FILE_NOT_FOUND &&
        error != ERROR_PATH_NOT_FOUND) {
        detail = "cannot inspect preparation failure evidence";
        return PreparationState::Invalid;
    }
    detail = fail == INVALID_FILE_ATTRIBUTES
        ? "source-bound extraction and key files checked; actual boot not yet verified"
        : "extraction complete; driver preparation must be retried before execution";
    return fail == INVALID_FILE_ATTRIBUTES ? PreparationState::Reusable
                                           : PreparationState::NeedsPreparation;
}

bool StagedContractsAgree(const std::string& conf, const std::string& log,
                          std::string& detail) {
    std::string confId, logId;
    const bool aId = ReadUniqueStagedValue(conf, "task_id", confId);
    const bool bId = ReadUniqueStagedValue(log, "task_id", logId);
    const auto hasId = [](const std::string& text) {
        return text.compare(0, 8, "task_id=") == 0 || text.find("\ntask_id=") != std::string::npos;
    };
    if (hasId(conf) || hasId(log)) {
        if (!aId || !bId || confId.empty() || confId != logId) {
            detail = "target-root contract/log task generation differs or is ambiguous";
            return false;
        }
    } // both missing: preserve legacy same-pair compatibility
    const char* fields[][2] = {
        {"action", "action"}, {"engine", "engine"},
        {"image_path", "image_path"}, {"image_index", "image_index"},
        {"image_size", "image_size"}, {"keep_old", "keep_old"},
        {"target_offset", "target_part_offset"},
        {"target_size", "target_part_size"}
    };
    for (const auto& field : fields) {
        std::string a, b;
        if (!ReadUniqueStagedValue(conf, field[0], a) ||
            !ReadUniqueStagedValue(log, field[1], b) || a != b) {
            detail = std::string("target-root contract/log disagree: ") + field[0];
            return false;
        }
    }
    detail.clear();
    return true;
}

bool StagedPreparationMatchesContract(const StagedImageMarker& marker,
    const std::string& conf, std::string& detail) {
    std::string path; std::wstring image;
    std::uint64_t index = 0, bytes = 0;
    if (!ReadUniqueStagedValue(conf, "image_path", path) || !FromUtf8(path, image) ||
        !NumberField(conf, "image_index", index) || !NumberField(conf, "image_size", bytes) ||
        !index || index > INT_MAX || !bytes || marker.imageIndex != static_cast<int>(index) ||
        marker.source.fileBytes != bytes || !SamePath(marker.source.canonicalPath, image)) {
        detail = "prepared source/index differs from bound contract"; return false;
    }
    const char* fields[][2] = {{"keep_old","keep_old"}, {"new_computer_name","computer_name"},
        {"windows_universal","universal"}, {"windows_driver_dir","drivers"}};
    for (const auto& field : fields) {
        std::string expected, actual;
        const bool exists = ReadUniqueStagedValue(conf, field[0], expected);
        const auto key = std::string(field[0]) + '=';
        if (!exists && (conf.compare(0,key.size(),key) == 0 || conf.find("\n"+key) != std::string::npos)) {
            detail = "duplicate bound preparation options"; return false;
        }
        if (exists && (!ReadUniqueStagedValue(marker.preparationKey, field[1], actual) || actual != expected)) {
            detail = std::string("prepared options differ: ") + field[0]; return false;
        }
    }
    detail.clear(); return true;
}

StagedDataState CheckStagedDataAtRoot(const std::wstring& root,
                                     const std::string& conf,
                                     std::string& detail) {
    detail.clear();
    std::string action, engine;
    if (!ReadUniqueStagedValue(conf, "action", action) ||
        !ReadUniqueStagedValue(conf, "engine", engine) ||
        (engine != "swap" && engine != "block")) {
        detail = "contract action/engine missing, duplicated, or unknown";
        return StagedDataState::InvalidContract;
    }
    if (action == "returnold") {
        if (engine != "swap" || !OldSystemFilesAvailable(StagedFileAccessPath(AtRoot(root, L"~old")))) {
            detail = "return-old loader/kernel/registry missing, empty, linked or unreadable";
            return StagedDataState::InvalidContract;
        }
        detail = "return-old data ready (no ~new extraction required)";
        return StagedDataState::Ready;
    }
    std::string imageText;
    std::uint64_t index = 0, fileBytes = 0;
    std::wstring image;
    if (action != "restore" ||
        !ReadUniqueStagedValue(conf, "image_path", imageText) || imageText.empty() ||
        !FromUtf8(imageText, image) || image.find(L'\0') != std::wstring::npos ||
        !NumberField(conf, "image_index", index) || index == 0 || index > INT_MAX ||
        !NumberField(conf, "image_size", fileBytes) || fileBytes == 0) {
        detail = "restore contract image identity/index missing or invalid";
        return StagedDataState::InvalidContract;
    }
    if (engine == "block") {
        if (!SourceAvailable(image, fileBytes, detail))
            return StagedDataState::InvalidContract;
        detail = "block restore data ready (no ~new extraction required)";
        return StagedDataState::Ready;
    }
    std::string keepOld;
    if (!ReadUniqueStagedValue(conf, "keep_old", keepOld) ||
        (keepOld != "0" && keepOld != "1")) {
        detail = "restore contract keep_old missing, duplicated, or invalid";
        return StagedDataState::InvalidContract;
    }
    const std::wstring newDir = AtRoot(root, L"~new");
    const DWORD failAttr = GetFileAttributesW(
        AtRoot(newDir, L".zj-universal-failed").c_str());
    const DWORD failError = GetLastError();
    if (failAttr != INVALID_FILE_ATTRIBUTES ||
        (failError != ERROR_FILE_NOT_FOUND && failError != ERROR_PATH_NOT_FOUND)) {
        detail = "universal preparation failed or failure marker cannot be inspected";
        return StagedDataState::MissingNew;
    }
    std::string markerText;
    StagedImageMarker marker;
    if (!ReadStagedTextFile(AtRoot(newDir, L".zj-done"), markerText, detail) ||
        !ParseStagedImageMarker(markerText, marker, detail))
        return StagedDataState::MissingNew;
    if (marker.imageIndex != static_cast<int>(index) ||
        marker.source.fileBytes != fileBytes ||
        !SamePath(marker.source.canonicalPath, image)) {
        detail = "~new source identity/index differs from restore contract";
        return StagedDataState::MissingNew;
    }
    // The marker is published before the contract.  An interrupted restage with
    // different preservation intent must not validate against the older contract.
    std::string preparedKeepOld;
    if (!ReadUniqueStagedValue(marker.preparationKey, "keep_old", preparedKeepOld) ||
        preparedKeepOld != keepOld) {
        detail = "~new preparation keep_old differs from restore contract";
        return StagedDataState::MissingNew;
    }
    if (!OldSystemFilesAvailable(StagedFileAccessPath(newDir))) {
        detail = "~new loader/kernel/registry missing, empty, linked or unreadable";
        return StagedDataState::MissingNew;
    }
    // A-engine needs the original container only for auxiliary subimages not
    // already staged by Windows.  Moving/removing an otherwise unnecessary source
    // must not invalidate a complete ~new tree.
    bool sourceNeeded = false;
    for (const char* key : {"esp_index", "ea_index"}) {
        std::string n;
        std::uint64_t value = 0;
        const bool unique = ReadUniqueStagedValue(conf, key, n);
        const std::string prefix = std::string(key) + '=';
        const bool present = conf.compare(0, prefix.size(), prefix) == 0 ||
                             conf.find("\n" + prefix) != std::string::npos;
        if (present && !unique) {
            detail = std::string("duplicate auxiliary image index: ") + key;
            return StagedDataState::InvalidContract;
        }
        if (unique) {
            if (!Number(n, value)) {
                detail = std::string("invalid auxiliary image index: ") + key;
                return StagedDataState::InvalidContract;
            }
            sourceNeeded = sourceNeeded || value > 0;
        }
    }
    if (sourceNeeded) {
        ExistingPathIdentity currentSource;
        if (!ReadExistingPathIdentity(image, currentSource, detail))
            return StagedDataState::InvalidContract;
        if (!SameImageIdentity(marker.source, currentSource)) {
            detail = "auxiliary source image identity differs from the staged main image";
            return StagedDataState::InvalidContract;
        }
    }
    detail = "swap data ready (source-bound marker; expanded and container sizes kept distinct)";
    return StagedDataState::Ready;
}

InPlacePreservePolicy ResolveInPlacePreservePolicy(bool keepOld,
                                                  bool preserveOld,
                                                  bool formatTarget) {
    InPlacePreservePolicy out;
    out.preserveOld = keepOld || preserveOld;
    out.formatTarget = formatTarget && !out.preserveOld;
    return out;
}

PendingBootAge ClassifyPendingBootAge(std::uint64_t pendingWriteTime,
                                      std::uint64_t nowFileTime,
                                      std::uint64_t uptimeMs) {
    if (pendingWriteTime == 0 || nowFileTime == 0 || uptimeMs == 0 ||
        uptimeMs > nowFileTime / 10000 || pendingWriteTime > nowFileTime)
        return PendingBootAge::Unknown;
    const std::uint64_t boot = nowFileTime - uptimeMs * 10000;
    constexpr std::uint64_t margin = 5ull * 10000000;  // clock/query granularity
    if (pendingWriteTime > boot && pendingWriteTime - boot > margin)
        return PendingBootAge::ThisBoot;
    if (boot > pendingWriteTime && boot - pendingWriteTime > margin)
        return PendingBootAge::EarlierBoot;
    return PendingBootAge::Unknown;
}

std::wstring StagedPartitionIdentity(const PartitionInfo& target) {
    if (!target.guid.empty()) return target.guid;
    if (!target.mbrSignature) return {};
    std::wstring id = L"mbr:";
    for (int shift = 28; shift >= 0; shift -= 4)
        id += L"0123456789abcdef"[(target.mbrSignature >> shift) & 15];
    return id;
}

std::string BuildStagedTargetIdentity(const PartitionInfo& target,
                                      const std::wstring& diskSerial) {
    const auto id = StagedPartitionIdentity(target);
    if (id.empty() && diskSerial.find_first_not_of(L" \t\r\n") == std::wstring::npos)
        return {};
    return "target_offset=" + std::to_string(target.offsetBytes) +
        "\ntarget_size=" + std::to_string(target.sizeBytes) +
        "\ntarget_guid=" + ToUtf8(id) + "\ntarget_disk_serial=" + ToUtf8(diskSerial) + "\n";
}

bool FindUniqueStagedTarget(const std::string& conf,
                           const std::vector<DiskInfo>& disks,
                           PartitionInfo& target, std::string& detail) {
    target = {}; detail.clear();
    std::uint64_t off = 0, size = 0;
    std::string serial, guid;
    if (!NumberField(conf, "target_offset", off) || !off ||
        !NumberField(conf, "target_size", size) || !size ||
        !ReadUniqueStagedValue(conf, "target_disk_serial", serial) ||
        !ReadUniqueStagedValue(conf, "target_guid", guid)) {
        detail = "target contract has missing/duplicate/invalid identity fields";
        return false;
    }
    auto norm = [](const std::string& v, bool isGuid) {
        std::string out;
        for (unsigned char c : v) {
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n' ||
                (isGuid && (c == '{' || c == '}' || c == '-'))) continue;
            out += c >= 'A' && c <= 'Z' ? (char)(c-'A'+'a') : (char)c;
        }
        return out;
    };
    serial = norm(serial, false); guid = norm(guid, true);
    const bool mbr = guid.rfind("mbr:", 0) == 0;
    if (mbr && (guid.size() != 12 || guid.substr(4) == "00000000" ||
        guid.find_first_not_of("0123456789abcdef", 4) != std::string::npos)) {
        detail = "target contract has invalid MBR signature"; return false;
    }
    unsigned matches = 0;
    PartitionInfo match;
    for (const auto& d : disks) {
        const auto ds = norm(ToUtf8(d.serial), false);
        for (const auto& p : d.parts) {
            if (p.offsetBytes != off || p.sizeBytes != size) continue;
            const auto pg = norm(ToUtf8(StagedPartitionIdentity(p)), true);
            // An explicit MBR signature must not silently downgrade to serial
            // when the signature is missing/changed or the disk became GPT.
            bool ok = mbr ? (d.style == PartitionStyle::MBR && guid == pg) :
                !guid.empty() && !pg.empty()
                ? guid == pg : (!serial.empty() && !ds.empty() && serial == ds);
            if (!ok) continue;
            match = p; match.diskIndex = d.index; ++matches;
        }
    }
    if (matches != 1) {
        detail = matches ? "multiple partitions match target identity; kept without selecting"
                         : "target identity unavailable/mismatched; kept without selecting";
        return false;
    }
    target = match;
    return true;
}

// ── 写盘/写引导前的目标身份复核（2026-11-14 用户第 5 条）─────────────────────
// 只在**破坏性动作前**调用：格式化/清空、写 BCD、开始交换。重新枚举磁盘，核对
// 确认时冻结的 (磁盘号, 分区号, 偏移, 大小, GPT GUID / MBR 签名, 卷名, 硬件序列号)。
// 只比较 ASCII 身份串（GUID 忽略大小写/花括号/连字符，MBR 签名忽略大小写），
// **不比较中文卷标/描述**，也不因卷标变化拒绝。
bool RecheckTargetBeforeWrite(const PartitionInfo& expected,
                              const std::wstring& expectedSerial,
                              const std::wstring& step, std::string& err) {
    err.clear();
    auto norm = [](const std::string& v) {
        std::string o;
        for (unsigned char c : v) {
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n' ||
                c == '{' || c == '}' || c == '-')
                continue;
            o += (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : (char)c;
        }
        return o;
    };
    const auto disks = EnumerateDisks(true);
    const DiskInfo* disk = nullptr;
    for (const auto& d : disks)
        if (d.index == expected.diskIndex)
            disk = &d;
    if (!disk) {
        err = "target disk " + std::to_string(expected.diskIndex) +
              " disappeared before " + W2U(step);
        LogError("target recheck: " + err);
        return false;
    }
    unsigned matches = 0;
    PartitionInfo found;
    for (const auto& p : disk->parts) {
        if (p.partNumber != expected.partNumber ||
            p.offsetBytes != expected.offsetBytes ||
            p.sizeBytes != expected.sizeBytes)
            continue;
        found = p;
        ++matches;
    }
    if (matches != 1) {
        err = matches ? "multiple partitions now match the frozen target identity before "
                      : "frozen target partition no longer present before ";
        err += W2U(step);
        LogError("target recheck: " + err);
        return false;
    }
    const std::string expGuid = norm(ToUtf8(StagedPartitionIdentity(expected)));
    const std::string gotGuid = norm(ToUtf8(StagedPartitionIdentity(found)));
    if (!expGuid.empty() && expGuid != gotGuid) {
        err = "target GUID/MBR signature changed before " + W2U(step);
        LogError("target recheck: " + err);
        return false;
    }
    if (!expectedSerial.empty() && !disk->serial.empty() &&
        _wcsicmp(expectedSerial.c_str(), disk->serial.c_str()) != 0) {
        err = "target disk serial changed before " + W2U(step);
        LogError("target recheck: " + err);
        return false;
    }
    if (!expected.volumeName.empty() && !found.volumeName.empty() &&
        _wcsicmp(expected.volumeName.c_str(), found.volumeName.c_str()) != 0) {
        err = "target volume mapping changed before " + W2U(step);
        LogError("target recheck: " + err);
        return false;
    }
    if (!expected.letter.empty()) {
        // 盘符必须仍指向同一个卷（卷名是 ASCII GUID，不受代码页影响）。
        wchar_t vol[MAX_PATH] = {};
        if (GetVolumeNameForVolumeMountPointW(
                (expected.letter + L":\\").c_str(), vol, MAX_PATH) &&
            !expected.volumeName.empty() &&
            _wcsicmp(vol, expected.volumeName.c_str()) != 0) {
            err = "target drive letter now maps to a different volume before " +
                  W2U(step);
            LogError("target recheck: " + err);
            return false;
        }
    }
    LogInfo("target recheck ok before " + W2U(step) + ": " +
            W2U(StagedPartitionIdentity(found)));
    return true;
}

}  // namespace seedrecover
