// 还原任务暂存实现。
#include "task.h"

#include <windows.h>
#include <objbase.h>

#include <cstdio>
#include <cstring>
#include <string>

#include "../common/i18n.h"  // W2U（全项目唯一实现）
#include "../common/version.h"

namespace seedrecover {
namespace {

// JSON 字符串转义（反斜杠/引号），供 json 侧写 Windows 路径。
std::string JsonEsc(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s) {
        if (c == '\\' || c == '"')
            out += '\\';
        out += c;
    }
    return out;
}

bool WriteTextFile(const std::wstring& path, const std::string& utf8) {
    HANDLE h =
        CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                    FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return false;
    DWORD written = 0;
    BOOL ok = ::WriteFile(h, utf8.data(), (DWORD)utf8.size(), &written,
                          nullptr);
    // 用户 2026-11-09 真机：契约只有几百字节，但没强制落盘时数据仍在系统缓存里。
    // 装完菜单立刻强制关机（关机卡住被按电源键）→ 根上留下 0 字节的 _seedre
    // 与 restore-task.conf，救援层据此判 task-unreadable，整个还原报废。
    // 契约文件一律写完即 FlushFileBuffers，代价可忽略。
    if (ok) ok = ::FlushFileBuffers(h);
    CloseHandle(h);
    return ok && written == utf8.size();
}

// M14：读回校验用（conf 写完后回读，确认关键键真的落盘）。
bool ReadTextFile(const std::wstring& path, std::string& out) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return false;
    out.clear();
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(h, &size) || size.QuadPart <= 0 ||
        size.QuadPart > (256u << 10)) {
        CloseHandle(h);
        return false;
    }
    out.assign(static_cast<size_t>(size.QuadPart), '\0');
    DWORD got = 0;
    const bool ok = ReadFile(h, out.data(), static_cast<DWORD>(out.size()),
                             &got, nullptr) != FALSE && got == out.size();
    CloseHandle(h);
    out.resize(ok ? got : 0);
    return ok;
}

bool HasKeyLine(const std::string& text, const char* key) {
    if (text.compare(0, strlen(key), key) == 0)
        return true;
    const std::string pat = std::string("\n") + key;
    return text.find(pat) != std::string::npos;
}

}  // namespace

// 任务 sidecar（key=value，Linux restore.sh 读取）。软件目录与目标分区根
// 各写一份：日志写目标根、conf 写软件目录，二者可能不在同一分区，Linux 侧
// 需能就近取到（PIT-035）。
// M14（1.0）：契约/日志不再用 8192 固定缓冲 + snprintf —— 0.9.96 从不检查
// snprintf 返回值，超长路径会把后面的 contract_version/keep_old/target_guid
// 键截掉，Linux 侧就可能按默认策略选错目标。改用 std::string 逐步追加，
// 从根上消除截断（单字段长度上限由调用方/系统路径限制决定）。
namespace {
void Kv(std::string& s, const char* key, const std::string& v) {
    s += key;
    s += v;
    s += '\n';
}
std::string Num(long long n) {
    char b[32];
    snprintf(b, sizeof(b), "%lld", n);
    return b;
}
std::string NumU(unsigned long long n) {
    char b[32];
    snprintf(b, sizeof(b), "%llu", n);
    return b;
}
}  // namespace

std::string CreateRestoreTaskId() {
    GUID id{}; wchar_t text[40]{};
    if (FAILED(CoCreateGuid(&id)) || !StringFromGUID2(id, text, 40)) return {};
    return W2U(text);
}

std::string BuildTaskConf(const RestoreTask& t) {
    std::string s;
    if (!t.taskId.empty()) Kv(s, "task_id=", t.taskId);
    Kv(s, "action=", t.action.empty() ? "restore" : t.action);
    Kv(s, "pt_type=", t.ptType);
    Kv(s, "image_part_guid=", W2U(t.imagePartGuid));
    Kv(s, "image_rel_path=", W2U(t.imageRelPath));
    Kv(s, "image_path=", W2U(t.imagePath));
    Kv(s, "image_part_offset=", NumU(t.imagePartOffset));
    Kv(s, "image_part_size=", NumU(t.imagePartSize));
    Kv(s, "backup_compress=", t.backupCompress.empty() ? "fast" : t.backupCompress);
    Kv(s, "backup_name=", W2U(t.backupName.empty() ? L"Backup" : t.backupName));
    Kv(s, "backup_esp=", Num(t.backupEsp ? 1 : 0));
    Kv(s, "backup_overwrite=", Num(t.backupOverwrite ? 1 : 0));
    Kv(s, "image_index=", Num(t.imageIndex));
    Kv(s, "image_size=", NumU(t.imageSize));
    Kv(s, "reparse_scan=", Num(t.reparseScan));
    Kv(s, "efs_scan=", Num(t.efsScan));
    Kv(s, "esp_index=", Num(t.espIndex));
    Kv(s, "ea_index=", Num(t.eaIndex));
    Kv(s, "esp_fix_dir=", W2U(t.espFixDir));
    Kv(s, "ea_fix_dir=", W2U(t.eaFixDir));
    Kv(s, "target_guid=", W2U(t.targetGuid));
    Kv(s, "target_offset=", NumU(t.targetOffset));
    Kv(s, "target_size=", NumU(t.targetSize));
    Kv(s, "target_disk_serial=", W2U(t.targetDiskSerial));
    Kv(s, "repair_boot=", Num(t.repairBoot ? 1 : 0));
    Kv(s, "partition_count=", NumU(t.partCount));
    Kv(s, "software_dir=", W2U(t.softwareDir));
    Kv(s, "engine=", t.engine.empty() ? "block" : t.engine);
    Kv(s, "keep_old=", Num(t.keepOld ? 1 : 0));
    Kv(s, "old_disposition=", t.oldDisposition);
    Kv(s, "target_mode=", t.targetMode.empty() ? "format" : t.targetMode);
    Kv(s, "menu_entry=", Num(t.menuEntry ? 1 : 0));
    Kv(s, "new_computer_name=", W2U(t.computerName));
    Kv(s, "windows_universal=", Num(t.windowsUniversal ? 1 : 0));
    Kv(s, "windows_driver_dir=", W2U(t.windowsDriverDir));
    Kv(s, "contract_version=", Num(SEEDRECOVER_CONTRACT_VERSION));
    return s;
}

std::string BuildTaskJson(const RestoreTask& t) {
    std::string s;
    s += "{\"schema\":1,\"action\":\"";
    s += (t.action.empty() ? "restore" : t.action);
    if (!t.taskId.empty()) s += "\",\"task_id\":\"" + JsonEsc(t.taskId);
    s += "\",\"pt_type\":\"";
    s += t.ptType;
    s += "\",\"image_path\":\"";
    s += JsonEsc(W2U(t.imagePath));
    s += "\",\"image_rel_path\":\"";
    s += W2U(t.imageRelPath);
    s += "\",\"image_part_offset\":";
    s += NumU(t.imagePartOffset);
    s += ",\"image_part_size\":";
    s += NumU(t.imagePartSize);
    s += ",\"backup_compress\":\"";
    s += JsonEsc(t.backupCompress.empty() ? "fast" : t.backupCompress);
    s += "\",\"backup_name\":\"";
    s += JsonEsc(W2U(t.backupName.empty() ? L"Backup" : t.backupName));
    s += "\",\"backup_esp\":";
    s += t.backupEsp ? "true" : "false";
    s += ",\"backup_overwrite\":";
    s += t.backupOverwrite ? "true" : "false";
    s += ",\"image_index\":";
    s += Num(t.imageIndex);
    s += ",\"image_size\":";
    s += NumU(t.imageSize);
    s += ",\"reparse_scan\":";
    s += Num(t.reparseScan);
    s += ",\"efs_scan\":";
    s += Num(t.efsScan);
    s += ",\"esp_index\":";
    s += Num(t.espIndex);
    s += ",\"ea_index\":";
    s += Num(t.eaIndex);
    s += ",\"esp_fix_dir\":\"";
    s += JsonEsc(W2U(t.espFixDir));
    s += "\",\"ea_fix_dir\":\"";
    s += JsonEsc(W2U(t.eaFixDir));
    s += "\",\"target_disk\":";
    s += Num(t.targetDisk);
    s += ",\"target_part\":";
    s += Num(t.targetPart);
    s += ",\"target_offset\":";
    s += NumU(t.targetOffset);
    s += ",\"target_size\":";
    s += NumU(t.targetSize);
    s += ",\"repair_boot\":";
    s += (t.repairBoot ? "true" : "false");
    s += ",\"partition_count\":";
    s += NumU(t.partCount);
    s += ",\"target_mode\":\"";
    s += (t.targetMode.empty() ? "format" : t.targetMode);
    s += "\",\"old_disposition\":\"";
    s += JsonEsc(t.oldDisposition);
    s += "\",\"new_computer_name\":\"";
    s += JsonEsc(W2U(t.computerName));
    s += "\",\"windows_universal\":";
    s += t.windowsUniversal ? "true" : "false";
    s += ",\"windows_driver_dir\":\"";
    s += JsonEsc(W2U(t.windowsDriverDir));
    s += "\",\"menu_entry\":";
    s += Num(t.menuEntry ? 1 : 0);
    s += "}\n";
    return s;
}

std::string BuildRestoreLogText(const RestoreTask& t,
                                const std::string& isoTimestamp) {
    std::string s;
    if (!t.taskId.empty()) Kv(s, "task_id=", t.taskId);
    Kv(s, "action=", t.action.empty() ? "restore" : t.action);
    Kv(s, "log_time=", isoTimestamp);
    Kv(s, "software_version=", SEEDRECOVER_VERSION);
    Kv(s, "software_path=", W2U(t.softwarePath));
    Kv(s, "target_disk_name=", W2U(t.targetDiskName));
    Kv(s, "target_disk_serial=", W2U(t.targetDiskSerial));
    Kv(s, "target_disk_size=", NumU(t.targetDiskSize));
    Kv(s, "target_part_offset=", NumU(t.targetOffset));
    Kv(s, "target_part_size=", NumU(t.targetSize));
    Kv(s, "target_fs=", W2U(t.targetFs));
    Kv(s, "target_vol_label=", W2U(t.targetVolLabel));
    Kv(s, "image_path=", W2U(t.imagePath));
    Kv(s, "image_part_offset=", NumU(t.imagePartOffset));
    Kv(s, "image_part_size=", NumU(t.imagePartSize));
    Kv(s, "backup_compress=", t.backupCompress.empty() ? "fast" : t.backupCompress);
    Kv(s, "backup_name=", W2U(t.backupName.empty() ? L"Backup" : t.backupName));
    Kv(s, "backup_esp=", Num(t.backupEsp ? 1 : 0));
    Kv(s, "backup_overwrite=", Num(t.backupOverwrite ? 1 : 0));
    Kv(s, "image_index=", Num(t.imageIndex));
    Kv(s, "image_size=", NumU(t.imageSize));
    Kv(s, "reparse_scan=", Num(t.reparseScan));
    Kv(s, "efs_scan=", Num(t.efsScan));
    Kv(s, "esp_index=", Num(t.espIndex));
    Kv(s, "ea_index=", Num(t.eaIndex));
    Kv(s, "esp_fix_dir=", W2U(t.espFixDir));
    Kv(s, "ea_fix_dir=", W2U(t.eaFixDir));
    Kv(s, "repair_boot=", Num(t.repairBoot ? 1 : 0));
    Kv(s, "pt_type=", t.ptType);
    Kv(s, "engine=", t.engine.empty() ? "block" : t.engine);
    Kv(s, "keep_old=", Num(t.keepOld ? 1 : 0));
    Kv(s, "old_disposition=", t.oldDisposition);
    Kv(s, "contract_version=", Num(SEEDRECOVER_CONTRACT_VERSION));
    return s;
}

bool WriteRestoreTask(const std::wstring& dir, const RestoreTask& t,
                      std::string& log) {
    // sidecar（key=value，供 Linux restore.sh）
    // 注意：image_path 为 restore.sh 第 7 步定位镜像分区的必需键（Phase 5 补）。
    const std::string conf = BuildTaskConf(t);
    if (!WriteTextFile(dir + L"\\restore-task.conf", conf)) {
        log += "write restore-task.conf FAIL\n";
        return false;
    }
    // M14：回读校验关键键。0.9.96 的 8192 固定缓冲一旦截断，Linux 侧会拿不到
    // contract_version/keep_old/target_guid，从而按默认值选错目标盘。
    std::string back;
    if (!ReadTextFile(dir + L"\\restore-task.conf", back) ||
        !HasKeyLine(back, "contract_version=") ||
        !HasKeyLine(back, "keep_old=") || !HasKeyLine(back, "old_disposition=") ||
        !HasKeyLine(back, "target_guid=") ||
        !HasKeyLine(back, "target_disk_serial=")) {
        log += "restore-task.conf verify FAIL (keys missing/truncated)\n";
        return false;
    }
    // json（同内容，供 Windows 侧/GUI 读取）
    if (!WriteTextFile(dir + L"\\restore-task.json", BuildTaskJson(t))) {
        log += "write restore-task.json FAIL\n";
        return false;
    }
    log += "restore-task written\n";
    return true;
}

bool WriteRestoreLog(wchar_t letter, const RestoreTask& t, std::string& log) {
    wchar_t root[4] = {letter, L':', L'\\', 0};
    return WriteRestoreLogAtRoot(root, t, log);
}

bool WriteRestoreLogAtRoot(const std::wstring& directory, const RestoreTask& t,
                           std::string& log) {
    if (directory.empty()) {
        log += "target contract directory is empty\n";
        return false;
    }
    const std::wstring root = directory +
        (directory.back() == L'\\' || directory.back() == L'/' ? L"" : L"\\");
    // 1) 清除旧 _seedre*.log；同时清旧版 _zjresy*.log，避免升级后残留
    WIN32_FIND_DATAW fd;
    for (const wchar_t* pat : {L"_seedre*.log", L"_zjresy*.log"}) {
        std::wstring pattern = std::wstring(root) + pat;
        HANDLE hFind = FindFirstFileW(pattern.c_str(), &fd);
        if (hFind != INVALID_HANDLE_VALUE) {
            do {
                if (!DeleteFileW((root + fd.cFileName).c_str())) {
                    const DWORD error = GetLastError();
                    if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND) {
                        FindClose(hFind);
                        log += "remove old target contract FAIL err=" +
                               std::to_string(error) + "\n";
                        return false;
                    }
                }
            } while (FindNextFileW(hFind, &fd));
            const DWORD error = GetLastError();
            FindClose(hFind);
            if (error != ERROR_NO_MORE_FILES) {
                log += "enumerate old target contracts FAIL\n";
                return false;
            }
        } else if (GetLastError() != ERROR_FILE_NOT_FOUND) {
            log += "open target contract directory FAIL\n";
            return false;
        }
    }
    // 根 conf 是新版自检的必需证据。先写并完整回读，再发布发现日志，
    // 不能把无法写入/读取根 conf 误报为暂存成功（PIT-035）。
    const std::wstring confPath = root + L"restore-task.conf";
    const std::string conf = BuildTaskConf(t);
    std::string back;
    if (!WriteTextFile(confPath, conf) || !ReadTextFile(confPath, back) ||
        back != conf) {
        log += "write/verify target-root restore-task.conf FAIL\n";
        return false;
    }
    // 2) 写新日志（文件名含日时分，对齐旧 C# 命名）
    SYSTEMTIME st;
    GetLocalTime(&st);
    wchar_t name[64];
    swprintf(name, 64, L"_seedre%02u%02u%02u.log", st.wDay, st.wHour,
             st.wMinute);
    char timeBuf[40];
    snprintf(timeBuf, sizeof(timeBuf), "%04u-%02u-%02uT%02u:%02u:%02u",
             st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    const std::wstring logPath = root + name;
    const std::string logText = BuildRestoreLogText(t, timeBuf);
    if (!WriteTextFile(logPath, logText) || !ReadTextFile(logPath, back) ||
        back != logText) {
        // 只撤掉本次写入的证据，不扫描其他盘，不消费旧系统数据。
        DeleteFileW(logPath.c_str());
        DeleteFileW(confPath.c_str());
        log += "write _seedre log FAIL\n";
        return false;
    }
    log += "restore log written to ";
    log += W2U(std::wstring(root) + name);
    log += "\n";
    return true;
}

// 只读扫描：与 CleanupStrayContracts 同范围，但只报告第一份，不删除。
bool HasStrayContracts(std::wstring* firstPath) {
    DWORD mask = GetLogicalDrives();
    for (wchar_t c = L'A'; c <= L'Z'; ++c) {
        if (!(mask & (1u << (c - L'A'))))
            continue;
        wchar_t root[4] = {c, L':', L'\\', 0};
        DWORD t = GetDriveTypeW(root);
        if (t != DRIVE_FIXED && t != DRIVE_REMOVABLE)
            continue;
        WIN32_FIND_DATAW fd = {};
        for (const wchar_t* pat : {L"_seedre*.log", L"_zjresy*.log"}) {
            HANDLE h = FindFirstFileW(
                (std::wstring(root) + pat).c_str(), &fd);
            if (h != INVALID_HANDLE_VALUE) {
                if (firstPath) *firstPath = std::wstring(root) + fd.cFileName;
                FindClose(h);
                return true;
            }
        }
        for (const wchar_t* nm : {L"restore-task.conf", L"restore-task.json"}) {
            const std::wstring p = std::wstring(root) + nm;
            if (GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES) {
                if (firstPath) *firstPath = p;
                return true;
            }
        }
    }
    return false;
}

// 清掉所有固定盘/可移动盘**根目录**上的旧契约（用户 2026-10-04 规格：只留唯一
// 一份）。背景：救援层 init 会挑"第一个发现 _seedre 的分区"；别处残留（拷日志、
// 旧测试）可能把目标指错（参照机日志实证 /dev/sda1 与契约矛盾）。不碰
// <盘>\SeedRecover\（部署目录）与软件目录（写新契约会覆盖副契约）。
// 只删指定代次：conf/log 是 key=value，json 是 "task_id":"..."。读不出或
// 归属不明时返回 false（调用方保留文件），绝不按文件名猜。
bool TextHasTaskId(const std::string& text, const std::string& id) {
    if (id.empty()) return true;
    const std::string key = "task_id=" + id;
    if (text.compare(0, key.size(), key) == 0) {
        return text.size() == key.size() || text[key.size()] == '\r' ||
               text[key.size()] == '\n';
    }
    const std::string line = "\n" + key;
    size_t pos = text.find(line);
    if (pos != std::string::npos) {
        const size_t end = pos + line.size();
        return end == text.size() || text[end] == '\r' || text[end] == '\n';
    }
    return text.find("\"task_id\":\"" + id + "\"") != std::string::npos;
}

// 副契约也可能落在 <盘>\SeedRecover\（exe 目录不可写时的备用写点）。
// 只清根目录的旧实现会漏掉它：GUI 已提示“启动设置失败、不要重启”，但救援层
// 仍能从 D:\SeedRecover\restore-task.conf 复活一份 action=restore 的陈旧任务。
// 仅在“全清”模式（onlyTaskId 为空）调用；按 task_id 精确清理时不能碰别的任务。
static int DeleteTaskFilesInSeedRecoverDirs(std::string& log) {
    int n = 0;
    const DWORD mask = GetLogicalDrives();
    for (wchar_t c = L'A'; c <= L'Z'; ++c) {
        if (!(mask & (1u << (c - L'A'))))
            continue;
        wchar_t root[4] = {c, L':', L'\\', 0};
        const DWORD t = GetDriveTypeW(root);
        if (t != DRIVE_FIXED && t != DRIVE_REMOVABLE)
            continue;
        for (const wchar_t* sub : {L"SeedRecover", L"SeedRecover-logs"}) {
            const std::wstring dir = std::wstring(root) + sub;
            for (const wchar_t* nm : {L"\\restore-task.conf",
                                      L"\\restore-task.json"}) {
                const std::wstring p = dir + nm;
                if (GetFileAttributesW(p.c_str()) == INVALID_FILE_ATTRIBUTES)
                    continue;
                SetFileAttributesW(p.c_str(), FILE_ATTRIBUTE_NORMAL);
                if (DeleteFileW(p.c_str())) {
                    ++n;
                    log += "removed SeedRecover task file: " + W2U(p) + "\n";
                } else {
                    log += "cannot remove SeedRecover task file: " + W2U(p) +
                           " err=" + std::to_string(GetLastError()) + "\n";
                }
            }
        }
    }
    return n;
}

int CleanupStrayContracts(std::string& log, const std::string& onlyTaskId) {
    int n = 0;
    DWORD mask = GetLogicalDrives();
    for (wchar_t c = L'A'; c <= L'Z'; ++c) {
        if (!(mask & (1u << (c - L'A'))))
            continue;
        wchar_t root[4] = {c, L':', L'\\', 0};
        DWORD t = GetDriveTypeW(root);
        if (t != DRIVE_FIXED && t != DRIVE_REMOVABLE)
            continue;
        WIN32_FIND_DATAW fd = {};
        for (const wchar_t* pat : {L"_seedre*.log", L"_zjresy*.log"}) {
            HANDLE h = FindFirstFileW(
                (std::wstring(root) + pat).c_str(), &fd);
            if (h == INVALID_HANDLE_VALUE) continue;
            do {
                std::wstring p = std::wstring(root) + fd.cFileName;
                bool remove = true;
                if (!onlyTaskId.empty()) {
                    std::string text;
                    remove = ReadTextFile(p, text) &&
                             TextHasTaskId(text, onlyTaskId);
                    if (!remove)
                        log += "kept unrelated/unreadable task log: " +
                               W2U(p) + "\n";
                }
                if (!remove) continue;
                SetFileAttributesW(p.c_str(), FILE_ATTRIBUTE_NORMAL);
                if (DeleteFileW(p.c_str()))
                    ++n;
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
        for (const wchar_t* nm : {L"restore-task.conf", L"restore-task.json"}) {
            std::wstring p = std::wstring(root) + nm;
            bool remove = true;
            if (!onlyTaskId.empty()) {
                std::string text;
                remove = ReadTextFile(p, text) &&
                         TextHasTaskId(text, onlyTaskId);
                if (!remove && GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES)
                    log += "kept unrelated/unreadable task contract: " +
                           W2U(p) + "\n";
            }
            if (!remove) continue;
            SetFileAttributesW(p.c_str(), FILE_ATTRIBUTE_NORMAL);
            if (DeleteFileW(p.c_str()))
                ++n;
        }
    }
    if (onlyTaskId.empty())
        n += DeleteTaskFilesInSeedRecoverDirs(log);
    log += "stray contracts cleaned: " + std::to_string(n) + "\n";
    return n;
}

std::string TaskConfGet(const std::string& confText, const std::string& key) {
    const std::string want = key + "=";
    size_t pos = 0;
    while (pos <= confText.size()) {
        size_t e = confText.find('\n', pos);
        std::string line = confText.substr(
            pos, e == std::string::npos ? std::string::npos : e - pos);
        pos = (e == std::string::npos) ? confText.size() + 1 : e + 1;
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (line.empty() || line[0] == '#')
            continue;
        if (line.compare(0, want.size(), want) == 0)
            return line.substr(want.size());
    }
    return {};
}

}  // namespace seedrecover
