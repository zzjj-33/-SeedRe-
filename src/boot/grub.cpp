// GRUB4DOS 部署实现。
#include "../common/i18n.h"
#include "grub.h"

#include <windows.h>

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include <map>

#include "bcd.h"
#include "bootnames.h"
#include "uefi.h"
#include "../disk/disk.h"
#include "../common/process.h"
#include "../common/selfarch.h"
#include "../common/pathutil.h"  // BootAssetDirFor（单文件救援资产按需物化）
#include "../common/i18n.h"  // W2U（全项目唯一实现）
#include "../common/version.h"
#include "../common/zip.h"  // Crc32（部署后校验，A6）

namespace seedrecover {
namespace {
thread_local std::map<std::wstring, std::wstring> ownedEspMounts;
std::wstring EspMountDevice(const std::wstring& root) {
    wchar_t device[1024]{};
    if (root.size() < 2 || !QueryDosDeviceW(root.substr(0,2).c_str(),device,1024)) return {};
    return device;
}

// 文件 CRC32（部署后校验用，A6：救援文件必须与 bootfiles 源一致 —— 防旧版残留/
// 半截拷贝导致"旧救援配新契约"混用；用户 2026-10-04 要求杜绝）。
bool FileCrc32(const std::wstring& path, uint32_t& out) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return false;
    std::vector<char> buf;
    char tmp[1 << 20];
    DWORD rd = 0;
    while (ReadFile(h, tmp, sizeof(tmp), &rd, nullptr) && rd > 0)
        buf.insert(buf.end(), tmp, tmp + rd);
    CloseHandle(h);
    out = Crc32(buf.data(), buf.size());
    return true;
}

bool WriteTextFile(const std::wstring& path, const std::string& utf8) {
    // 已存在的 menu.lst 带 Hidden+System 属性 —— 这种文件用 CREATE_ALWAYS 打开会
    // 直接被拒（实测 ERROR_ACCESS_DENIED=5），于是"第一次装成功、第二次起必失败"
    // （PIT-037 的同一个坑，CopyOne 早已处理，这里当时漏了）。先归零属性再写。
    SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_NORMAL);
    HANDLE h =
        CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                    FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return false;
    DWORD written = 0;
    BOOL ok = WriteFile(h, utf8.data(), (DWORD)utf8.size(), &written, nullptr);
    CloseHandle(h);
    return ok && written == utf8.size();
}

bool CopyOne(const std::wstring& src, const std::wstring& dst,
             std::string& log) {
    std::string s = W2U(src);
    // 目标若已存在且带只读/隐藏属性，先归零，保证能覆盖（PIT-037 每次重装）
    SetFileAttributesW(dst.c_str(), FILE_ATTRIBUTE_NORMAL);
    if (CopyFileW(src.c_str(), dst.c_str(), FALSE)) {
        log += "copy OK " + s + "\n";
        return true;
    }
    log += "copy FAIL " + s + " (err=" + std::to_string(GetLastError()) +
           ")\n";
    return false;
}

// B 优化（2026-10-18，用户实测"安装菜单点了没反应"）：重复部署时**跳过未
// 变化的载荷** —— 原实现每次都把 28MB 内核+initramfs 重新拷贝并双读校验
//（≈56MB I/O，慢盘上拖出数秒的"无响应"窗）。现在先比 CRC：目标与源一致 →
// keep 跳过（连校验都不用）；不一致才复制，复制后拿**已算过的源 CRC**只读回
// 目标一次校验（省掉旧 VerifyCopy 再读一遍源）。A6 的校验语义不变。
bool CopyIfChanged(const std::wstring& src, const std::wstring& dst,
                   std::string& log) {
    uint32_t sc = 0, dc = 0;
    bool srcOk = FileCrc32(src, sc);
    if (srcOk && FileCrc32(dst, dc) && sc == dc) {
        log += "keep " + W2U(dst) + " (unchanged)\n";
        return true;
    }
    if (!CopyOne(src, dst, log))
        return false;
    // 源当时读不出（srcOk=false）才重读源；目标一律读回校验。
    if ((!srcOk && !FileCrc32(src, sc)) || !FileCrc32(dst, dc) || sc != dc) {
        log += "verify FAIL " + W2U(dst) + "\n";
        return false;
    }
    return true;
}

// 引导文件平时不该在资源管理器里晃眼（还原完成后会被清掉；失败时也尽量不碍眼）
void Hide(const std::wstring& path) {
    SetFileAttributesW(path.c_str(),
                       FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM);
}

// 递归删除文件/目录（先清只读/隐藏属性，否则删不掉）。
bool RemoveTree(const std::wstring& path) {
    DWORD a = GetFileAttributesW(path.c_str());
    if (a == INVALID_FILE_ATTRIBUTES)
        return true;  // 不存在 = 已达成目的
    if (!(a & FILE_ATTRIBUTE_DIRECTORY)) {
        SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_NORMAL);
        return DeleteFileW(path.c_str()) != 0;
    }
    // 目录联接/挂载点只移除链接本身，绝不下钻到目标目录删用户文件。
    if (a & FILE_ATTRIBUTE_REPARSE_POINT) {
        SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_NORMAL);
        return RemoveDirectoryW(path.c_str()) != 0;
    }
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((path + L"\\*").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (wcscmp(fd.cFileName, L".") == 0 ||
                wcscmp(fd.cFileName, L"..") == 0)
                continue;
            RemoveTree(path + L"\\" + fd.cFileName);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_NORMAL);
    return RemoveDirectoryW(path.c_str()) != 0;
}

}  // namespace

std::wstring ExeDir() {
    // 实现已下沉到 common（common 层的 i18n 也要定位 <root>\lang\，不能反向依赖 boot）；
    // 本包装保留在原声明处（grub.h），全仓调用点无需改动。
    return AppDir();
}

std::wstring FindDataDrive(wchar_t avoidLetter) {
    wchar_t avoid = (wchar_t)towupper(avoidLetter);
    UINT type = GetDriveTypeW(L"D:\\");
    if (type == DRIVE_FIXED && (avoid == 0 || avoid != L'D'))
        return L"D:\\";
    wchar_t sysDir[MAX_PATH] = {};
    GetWindowsDirectoryW(sysDir, MAX_PATH);
    wchar_t sysLetter = sysDir[0];
    DWORD mask = GetLogicalDrives();
    for (wchar_t c = L'C'; c <= L'Z'; ++c) {
        if (!(mask & (1u << (c - L'A'))))
            continue;
        if (c == sysLetter)
            continue;
        if (avoid && c == avoid)
            continue;
        wchar_t root[4] = {c, L':', L'\\', 0};
        if (GetDriveTypeW(root) == DRIVE_FIXED)
            return root;
    }
    return L"";
}

std::wstring SystemDrive() {
    wchar_t winDir[MAX_PATH] = {};
    if (!GetWindowsDirectoryW(winDir, MAX_PATH))
        return L"C:\\";
    return std::wstring(winDir).substr(0, 3);  // "C:\"
}

// 部署引导链（PIT-058）：`grldr.mbr` 与 `grldr` 都放在数据盘**根目录**——
// GRUB4DOS 的 grldr.mbr 只会在分区根目录找 grldr（硬限制）。根目录因此有
// grldr + grldr.mbr + menu.lst 三个隐藏文件，还原成功后全部删除。
// 返回成功数（0-2）。
int DeployGrldr(const std::wstring& dataDrive, const std::wstring& exeDir,
                std::string& log) {
    int ok = 0;
    const wchar_t* files[] = {L"grldr.mbr", L"grldr"};
    for (const wchar_t* f : files) {
        std::wstring src = exeDir + L"\\bootfiles\\" + f;
        std::wstring dst = dataDrive + f;
        if (CopyOne(src, dst, log)) {
            Hide(dst);
            ++ok;
        }
    }
    return ok;
}

// 小工具：读文件前 N 字节找 ASCII 子串（menu.lst 只有几行，不引额外依赖）。
static bool FileHasUtf8(const std::wstring& path, const char* needle);

// 文件内容全等（用于只删与本包资产一致的 grldr/grldr.mbr）。
static bool FileEquals(const std::wstring& a, const std::wstring& b) {
    HANDLE ha = CreateFileW(a.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (ha == INVALID_HANDLE_VALUE) return false;
    HANDLE hb = CreateFileW(b.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hb == INVALID_HANDLE_VALUE) {
        CloseHandle(ha);
        return false;
    }
    LARGE_INTEGER sa{}, sb{};
    bool same = GetFileSizeEx(ha, &sa) && GetFileSizeEx(hb, &sb) &&
                sa.QuadPart == sb.QuadPart;
    char ba[65536], bb[65536];
    while (same) {
        DWORD na = 0, nb = 0;
        if (!ReadFile(ha, ba, sizeof(ba), &na, nullptr) ||
            !ReadFile(hb, bb, sizeof(bb), &nb, nullptr) || na != nb) {
            same = false;
            break;
        }
        if (na == 0) break;
        if (memcmp(ba, bb, na) != 0) {
            same = false;
            break;
        }
    }
    CloseHandle(ha);
    CloseHandle(hb);
    return same;
}

// 只把带本程序载荷/构建戳/回写标记的 SeedRecover 当成自己的目录；仅有 logs
// 或其他用户文件时保留，避免卸载/清理误删用户数据。
static bool RecoveryDirIsOurs(const std::wstring& dir) {
    const auto exists = [](const std::wstring& p) {
        return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES;
    };
    return exists(dir + L"\\boot\\vmlinuz-zjrestore") ||
           exists(dir + L"\\rescue-build.txt") ||
           exists(dir + L"\\menu-redeploy.txt") ||
           exists(dir + L"\\vmlinuz-zjrestore.efi") ||
           exists(dir + L"\\vmlinuz-zjtemp.efi") ||
           exists(dir + L"\\initramfs-zjrestore.cpio.gz") ||
           exists(dir + L"\\shimx64.efi") ||
           exists(dir + L"\\grubx64.efi") ||
           exists(dir + L"\\grub.cfg") ||
           exists(dir + L"\\efiloader.efi") ||
           exists(dir + L"\\zjrestore-uki.efi");
}

bool WriteMenuLst(const std::wstring& dataDrive, std::string& log,
                  bool temporary) {
    // 菜单文本必须为 ASCII：GRUB4DOS 显示中文需额外加载字体文件（fontfile +
    // GBK 码表），本项目未随包分发字体，写中文会显示为乱码（PIT-036）。
    // PIT-246：title 只引用 bootnames.h 的同一常量，不再各写一套（门禁
    // check-brand.py 会校验 kMenuEntryDescAnsi 与 kMenuEntryDesc 一致）。
    const char* entryKind = temporary ? "temp" : "menu";
    std::string content =
        "# SeedRecover GRUB4DOS menu (auto-generated)\n"
        "timeout 0\n"
        "default 0\n"
        "\n"
        "title " + std::string(kMenuEntryDescAnsi) + "\n"
        "kernel /SeedRecover/boot/vmlinuz-zjrestore vga=0x345 nvme_core.io_timeout=1 quiet loglevel=3 zjre=1 zjentry=" + entryKind + "\n"
        "initrd /SeedRecover/boot/initramfs-zjrestore.cpio.gz\n";
    // Do not clobber a third-party menu.lst.  Only a menu carrying our
    // generated header may be refreshed/replaced; anything else is preserved
    // and the deployment is reported as failed so the user can resolve it.
    // 2026-11-15：早期版本的头是 `# SeedRecover GRUB4DOS menu`（改名前）；
    // 旧版失败留下的文件必须能被新版认出并刷新，否则重试永远被自己拦住。
    const std::wstring menuPath = dataDrive + L"menu.lst";
    if (GetFileAttributesW(menuPath.c_str()) != INVALID_FILE_ATTRIBUTES &&
        !FileHasUtf8(menuPath, "# SeedRecover GRUB4DOS menu (auto-generated)") &&
        !FileHasUtf8(menuPath, "# SeedRecover GRUB4DOS menu") &&
        !FileHasUtf8(menuPath, "# Nine" "Restore GRUB4DOS menu") &&
        !FileHasUtf8(menuPath, "# Sys" "Recover GRUB4DOS menu")) {
        log += "write menu.lst: existing file is not ours; refusing to overwrite\n";
        return false;
    }
    bool ok = WriteTextFile(menuPath, content);
    if (ok)
        Hide(menuPath);
    log += ok ? "write menu.lst OK\n" : "write menu.lst FAIL\n";
    return ok;
}

bool CopyBootFiles(const std::wstring& dataDrive, const std::wstring& exeDir,
                   std::string& log) {
    std::wstring rec = dataDrive + kRecoveryDir;
    std::wstring boot = rec + L"\\boot";
    std::wstring scripts = rec + L"\\scripts";
    CreateDirectoryW(rec.c_str(), nullptr);
    CreateDirectoryW(boot.c_str(), nullptr);
    CreateDirectoryW(scripts.c_str(), nullptr);
    Hide(rec);  // 整个 SeedRecover 隐藏，不在资源管理器里晃眼
    bool ok = true;
    // B（2026-10-18）：CopyIfChanged = "内容一致就不写盘"，内含 A6 的复制后
    // CRC 校验（详见函数头注释）。
    ok &= CopyIfChanged(exeDir + L"\\bootfiles\\vmlinuz-zjrestore",
                        boot + L"\\vmlinuz-zjrestore", log);
    ok &= CopyIfChanged(exeDir + L"\\bootfiles\\initramfs-zjrestore.cpio.gz",
                        boot + L"\\initramfs-zjrestore.cpio.gz", log);
    ok &= CopyIfChanged(exeDir + L"\\bootfiles\\zjrestore-lite.sh",
                        scripts + L"\\zjrestore-lite.sh", log);
    // 明文构建戳：diag/收集器可读，一眼核对盘上救援是哪一版
    WriteTextFile(rec + L"\\rescue-build.txt",
                  std::string(SEEDRECOVER_VERSION) + "\n");
    return ok;
}

bool NeedsInstall(std::string& detail) {
    char line[256];
    std::wstring drive = SystemDrive();
    bool hasRec = false, hasGrldr = false, hasMenu = false;
    if (!drive.empty()) {
        DWORD a = GetFileAttributesW((drive + kRecoveryDir).c_str());
        if (a == INVALID_FILE_ATTRIBUTES) {
            // LEGACY: old installs used \ZJRESTORE; count them as installed so
            // the delete entry is available during upgrade.
            a = GetFileAttributesW((drive + L"ZJ" L"RESTORE").c_str());
        }
        hasRec = (a != INVALID_FILE_ATTRIBUTES) &&
                 (a & FILE_ATTRIBUTE_DIRECTORY);
        a = GetFileAttributesW((drive + L"grldr.mbr").c_str());
        hasGrldr = (a != INVALID_FILE_ATTRIBUTES);
        a = GetFileAttributesW((drive + L"menu.lst").c_str());
        hasMenu = (a != INVALID_FILE_ATTRIBUTES);
    }
    bool hasBcd = BcdEntryExists(RecoveryGuid());
    snprintf(line, sizeof(line),
             "recovery=%d grldr.mbr=%d menu.lst=%d bcd=%d\n", (int)hasRec,
             (int)hasGrldr, (int)hasMenu, (int)hasBcd);
    detail = line;
    return !(hasRec && hasGrldr && hasMenu && hasBcd);
}

bool InstallBootLayer(const std::wstring& deployDrive,
                      const std::wstring& exeDir, std::string& log,
                      bool temporary) {
    std::wstring drive = deployDrive;
    if (drive.empty()) {
        log += "no deploy drive\n";
        return false;
    }
    char line[128];
    snprintf(line, sizeof(line), "deploy drive=%c (%s)\n", (char)drive[0],
             temporary ? "temporary" : "menu");
    log += line;
    bool ok = true;
    ok &= CopyBootFiles(drive, exeDir, log);
    // Refuse before touching grldr/BCD: a menu.lst we do not own means this
    // drive already has a third-party boot menu, and our rescue entry would
    // otherwise point at it.
    if (!WriteMenuLst(drive, log, temporary)) {
        log += "boot layer not installed: existing menu.lst is not ours\n";
        return false;
    }
    ok &= (DeployGrldr(drive, exeDir, log) == 2);
    std::string bcdLog;
    wchar_t dl = drive[0];
    // 描述用 ASCII：bootmgr 菜单里中文描述在部分机器上显示成方框（PIT-054）。
    // 临时条目必须与常驻菜单用不同的 GUID + 名称，首启清理只删临时条目。
    const wchar_t* guid = temporary ? TemporaryGuid() : RecoveryGuid();
    const wchar_t* desc = temporary ? kTempEntryDesc : kMenuBcdDesc;
    if (!BcdCreateBootsector(guid, desc, dl, bcdLog))
        ok = false;
    log += bcdLog;
    return ok;
}

// 小工具：读文件前 N 字节找 ASCII 子串（menu.lst 只有几行，不引额外依赖）。
static bool FileHasUtf8(const std::wstring& path, const char* needle) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    char buf[2048] = {0};
    DWORD n = 0;
    ReadFile(h, buf, sizeof(buf) - 1, &n, nullptr);
    CloseHandle(h);
    return strstr(buf, needle) != nullptr;
}

bool RefreshBootLayerNames(const std::wstring& deployDrive,
                           const std::wstring& exeDir, std::string& log) {
    if (deployDrive.empty()) return true;
    std::wstring menu = deployDrive + L"menu.lst";
    // 没装过菜单 → 什么都不做（绝不因为升级就给别人装一个启动项）。
    if (GetFileAttributesW(menu.c_str()) == INVALID_FILE_ATTRIBUTES) return true;
    bool dirty = !FileHasUtf8(menu, "title SeedRecover") ||
                 !FileHasUtf8(menu, "quiet loglevel=3") ||
                 !FileHasUtf8(menu, "vga=0x345") ||
                 !FileHasUtf8(menu, "zjentry=");
    if (!dirty) return true;
    // 升级刷新时保留原有入口类型：旧 menu.lst 可能是一次性暂存写下的 temp。
    const bool temporary = FileHasUtf8(menu, "zjentry=temp");
    log += "boot layer refresh: legacy menu.lst on " +
           std::string(1, deployDrive[0]) + ":, rewriting names/cmdline\n";
    if (!WriteMenuLst(deployDrive, log, temporary)) return false;
    bool ok = true;
    ok &= (DeployGrldr(deployDrive, exeDir, log) == 2);
    if (BcdEntryExists(RecoveryGuid())) {
        std::string bcdLog;
        ok &= BcdCreateBootsector(RecoveryGuid(), kMenuBcdDesc,
                                  deployDrive[0], bcdLog);
        log += bcdLog;
    }
    return ok;
}

// PIT-243：还原后启动菜单自愈。BIOS 的启动项在 \Boot\BCD 里，救援层的 Linux
// 改不了它；救援侧只把载荷（SeedRecover + grldr/mbr/menu.lst）写回新系统根，
// 并留 <系统盘>\SeedRecover\menu-redeploy.txt（bcd=pending）。这里在 Windows
// 启动时把 BCD 条目补建：成功 → 标记改 bcd=done（下次启动删掉）；失败 → 保留
// pending 并写日志，下次启动还能重试（失败必须留痕，PIT-243 第 3 条）。
bool EnsureMenuAfterRestore(std::string& log) {
    const std::wstring mark = SystemDrive() + L"SeedRecover\\menu-redeploy.txt";
    HANDLE h = CreateFileW(mark.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return true;  // 没有"载荷被还原覆盖"这件事
    char buf[512] = {0};
    DWORD n = 0;
    ReadFile(h, buf, sizeof(buf) - 1, &n, nullptr);
    CloseHandle(h);
    if (!strstr(buf, "bcd=pending")) {
        if (strstr(buf, "bcd=done"))  // 已补装过，标记用完即删
            DeleteFileW(mark.c_str());
        return true;
    }
    if (IsUefiFirmware()) {
        log += "menu-redeploy: UEFI (entry lives on ESP), marker ignored\n";
        return true;
    }
    log += "menu-redeploy: pending marker after restore, reinstalling boot entry\n";
    std::string insLog;
    bool ok = InstallBootLayer(SystemDrive(), BootAssetDirFor(ExeDir()), insLog, false);
    log += insLog;
    if (!ok) {
        log += "menu-redeploy: FAILED (entry still missing; will retry next start)\n";
        return false;
    }
    const std::wstring tmp = mark + L".new";
    HANDLE w = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (w != INVALID_HANDLE_VALUE) {
        const char body[] = "state=payload-ok\r\nbcd=done\r\n";
        DWORD wr = 0;
        WriteFile(w, body, (DWORD)strlen(body), &wr, nullptr);
        CloseHandle(w);
        MoveFileExW(tmp.c_str(), mark.c_str(), MOVEFILE_REPLACE_EXISTING);
    }
    log += "menu-redeploy: boot entry recreated\n";
    return true;
}

bool RemoveBootLayer(std::string& log) {
    log += "remove boot layer\n";
    // 0) UEFI 固件启动项（菜单 + 临时项都清），装了才删；
    //    删除失败必须计入返回值，不能再"没删掉也说成功"（PIT-252）。
    bool ok = true;
    if (!RemoveUefiBootEntry(log, false))
        ok = false;
    if (!RemoveUefiBootEntry(log, true))
        ok = false;
    // 1) BCD：删常驻菜单条目 + 临时条目 + 清除单次启动。
    //    先 /enum 判断存在性，再删，删后回读确认；不存在 = 已达成目标。
    if (!BcdRemoveRecoveryBootReferences(log))
        ok = false;
    if (!ok) {
        // A surviving/unknown reference is not permission to delete its payload.
        log += "boot references not fully removed; rescue files kept for retry\n";
        return false;
    }
    // 2) 引导文件可能落在系统盘（新布局）或数据盘（旧布局）——两处都清。
    //    只删除能证明属于本程序的文件：menu.lst 必须带生成头；grldr/mbr 必须
    //    与本包资产逐字节一致；SeedRecover 必须含本程序载荷/构建戳。第三方
    //    menu.lst 或同名文件保留并记日志，不再凭“根目录三件套”猜测归属。
    const std::wstring exeDir = ExeDir();
    const std::wstring drives[] = {SystemDrive(), FindDataDrive()};
    for (const std::wstring& drive : drives) {
        if (drive.empty())
            continue;
        const std::wstring menu = drive + L"menu.lst";
        const DWORD menuAttr = GetFileAttributesW(menu.c_str());
        const bool menuExists = menuAttr != INVALID_FILE_ATTRIBUTES;
        const bool menuOurs =
            menuExists &&
            (FileHasUtf8(menu, "# SeedRecover GRUB4DOS menu (auto-generated)") ||
             FileHasUtf8(menu, "# SeedRecover GRUB4DOS menu") ||
             FileHasUtf8(menu, "# Nine" "Restore GRUB4DOS menu") ||
             FileHasUtf8(menu, "# Sys" "Recover GRUB4DOS menu"));
        if (menuExists && menuOurs) {
            ok &= RemoveTree(menu);
        } else if (menuExists) {
            log += "preserve third-party menu.lst on " +
                   std::string(1, (char)drive[0]) + ":\\\n";
        }
        if (menuOurs) {
            for (const wchar_t* f : {L"grldr", L"grldr.mbr"}) {
                const std::wstring path = drive + f;
                if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES)
                    continue;
                if (FileEquals(path, exeDir + L"\\bootfiles\\" + f))
                    ok &= RemoveTree(path);
                else
                    log += "preserve non-owned " + std::string(1, (char)drive[0]) +
                           ":\\" + W2U(f) + "\n";
            }
        }
        for (const wchar_t* recName : {kRecoveryDir, L"ZJ" L"RESTORE"}) {
            const std::wstring rec = drive + recName;
            if (GetFileAttributesW(rec.c_str()) != INVALID_FILE_ATTRIBUTES) {
                if (RecoveryDirIsOurs(rec))
                    ok &= RemoveTree(rec);
                else
                    log += "preserve non-owned SeedRecover on " +
                           std::string(1, (char)drive[0]) + ":\\\n";
            }
        }
    }
    log += ok ? "removed files OK\n" : "removed some files FAILED\n";
    // 3) ESP 上的常驻救援文件 <ESP>\EFI\SeedRecover（约 51MB）
    //    （Q2，2026-10-18：不再看 IsUefiFirmware() —— 固件类型可能漏报（PIT-092
    //     同族），且"MBR 盘 + UEFI 固件"等组合下漏清就是残留；总是试着挂一下，
    //     纯 BIOS 机器 mountvol /s 自然失败即跳过，只多几条日志、零副作用。）
    std::wstring espRoot = MountEsp(log);
    if (!espRoot.empty()) {
        bool dirOk = true;
        for (const wchar_t* recName : {L"SeedRecover", L"ZJ" L"RESTORE"}) {
            const std::wstring rec = espRoot + L"EFI\\" + recName;
            if (GetFileAttributesW(rec.c_str()) != INVALID_FILE_ATTRIBUTES) {
                if (RecoveryDirIsOurs(rec))
                    dirOk = RemoveTree(rec) && dirOk;
                else
                    log += "preserve non-owned ESP SeedRecover\n";
            }
        }
        ok &= dirOk;
        UnmountEsp(espRoot, log);
        log += dirOk ? "removed ESP rescue dir\n"
                     : "remove ESP rescue dir FAILED\n";
    }
    return ok;
}

// ── UEFI（GPT）分支 ──────────────────────────────────────────────
void TrackTemporaryEspMount(const std::wstring& root) {
    ownedEspMounts[root] = EspMountDevice(root);
}

std::wstring MountEsp(std::string& log) {
    DWORD mask = GetLogicalDrives();
    for (wchar_t c = L'S'; c <= L'Z'; ++c) {
        if (mask & (1u << (c - L'A')))
            continue;
        wchar_t root[4] = {c, L':', L'\\', 0};
        std::string out;
        std::wstring args = std::wstring(1, c) + L": /s";
        if (RunProcess(SysToolPath(L"mountvol.exe"), args, out) != 0)
            continue;
        if (GetFileAttributesW(root) == INVALID_FILE_ATTRIBUTES) {
            // 0.9.33：mountvol 返回 0 但卷还没就绪时，别把这个盘符永久占着
            // （下一次 mountvol /s 会因盘符已用而失败）。撤掉再试下一个。
            std::string o2;
            RunProcess(SysToolPath(L"mountvol.exe"),
                       std::wstring(1, c) + L": /d", o2);
            continue;
        }
        char line[64];
        snprintf(line, sizeof(line), "ESP mounted at %c:\\\n", (char)c);
        log += line;
        TrackTemporaryEspMount(root);
        return root;
    }
    log += "mount ESP failed (mountvol X: /s)\n";
    return L"";
}

void UnmountEsp(const std::wstring& espRoot, std::string& log) {
    if (espRoot.size() < 2)
        return;
    const auto owned = ownedEspMounts.find(espRoot);
    if (owned == ownedEspMounts.end()) { log += "ESP existing mount kept\n"; return; }
    const auto current = EspMountDevice(espRoot);
    if (owned->second.empty() || current.empty() || current != owned->second) {
        log += "ESP mount ownership unknown/changed; not unmounted\n";
        ownedEspMounts.erase(owned);
        return;
    }
    // 0.9.33：优先 Win32；精简 PE 可能没有 mountvol.exe。
    if (DeleteVolumeMountPointW(espRoot.c_str())) {
        log += "ESP unmounted (Win32)\n";
        ownedEspMounts.erase(owned);
        return;
    }
    std::string out;
    std::wstring args = espRoot.substr(0, 2) + L" /d";
    if (RunProcess(SysToolPath(L"mountvol.exe"), args, out) == 0) {
        ownedEspMounts.erase(owned);
        log += "ESP unmounted\n";
    } else log += "ESP unmount incomplete\n";
}

}  // namespace seedrecover
