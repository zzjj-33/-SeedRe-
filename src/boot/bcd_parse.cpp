#include "bcd_parse.h"

#include <cctype>
#include <algorithm>
#include <cstring>
#include <string>

namespace seedrecover {
namespace {

std::string Lower(const std::string& s) {
    std::string o;
    o.reserve(s.size());
    for (char c : s)
        o += (char)std::tolower((unsigned char)c);
    return o;
}

// label（已小写）出现在**行首**（允许前导空格），且同一行里跟了 `{…}`（≥1 字符）。
// bcdedit 的输出形如：
//   displayorder            {default}
//                           {18c8dcd6-…}
// —— 只要第一个 GUID 在同一行就够判"非空"。
// 也接受中文标签（部分语言/版本会本地化字段名，UTF-8 字节写死在这里）。
bool LabelLineHasGuid(const std::string& lowerText, const char* label) {
    const size_t len = std::strlen(label);
    for (size_t pos = lowerText.find(label); pos != std::string::npos;
         pos = lowerText.find(label, pos + 1)) {
        size_t lineStart = lowerText.rfind('\n', pos);
        lineStart = (lineStart == std::string::npos) ? 0 : lineStart + 1;
        bool onlyIndent = true;
        for (size_t i = lineStart; i < pos; ++i) {
            if (!std::isspace((unsigned char)lowerText[i])) {
                onlyIndent = false;
                break;
            }
        }
        if (!onlyIndent)
            continue;
        size_t lineEnd = lowerText.find('\n', pos);
        if (lineEnd == std::string::npos)
            lineEnd = lowerText.size();
        size_t b = lowerText.find('{', pos);
        if (b == std::string::npos || b > lineEnd)
            continue;
        size_t e = lowerText.find('}', b);
        if (e != std::string::npos && e > b + 1)
            return true;
    }
    (void)len;
    return false;
}

// 中文标签 "显示顺序"（UTF-8），以及 "启动管理器" 之类不参与判定。
const char kDisplayOrderZh[] = "\xe6\x98\xbe\xe7\xa4\xba\xe9\xa1\xba\xe5\xba\x8f";

}  // namespace

bool BcdEnumShowsOsEntry(const std::string& enumText, std::string* why) {
    auto fail = [&](const char* m) {
        if (why)
            *why = m;
        return false;
    };
    if (enumText.empty())
        return fail("bcdedit produced no output");

    const std::string low = Lower(enumText);
    if (!LabelLineHasGuid(low, "displayorder") &&
        !LabelLineHasGuid(low, kDisplayOrderZh))
        return fail("BCD has no non-empty displayorder");

    if (low.find("winload.") == std::string::npos)
        return fail("BCD has no Windows Boot Loader (winload) entry");

    return true;
}

// ── PIT-208：BCD 的启动项到底指向哪个分区 / 用的是不是 UEFI 加载器 ────────
namespace {

std::string TrimCopy(const std::string& s) {
    size_t b = s.find_first_not_of(" \t");
    if (b == std::string::npos)
        return std::string();
    size_t e = s.find_last_not_of(" \t");
    return s.substr(b, e - b + 1);
}

// bcdedit 的输出是"字段名 + 值"，值的续行是缩进的（displayorder 后面几行
// 只有 {GUID}）。压成逻辑行后，一个字段就只剩一条，便于按记录切分。
struct LogicalLine {
    std::string key;    // 已小写
    std::string value;
    bool sep = false;   // "--------" 分隔线：一个对象块从这里开始
};

std::vector<LogicalLine> ToLogicalLines(const std::string& text) {
    std::vector<LogicalLine> out;
    size_t i = 0;
    while (i < text.size()) {
        size_t e = text.find('\n', i);
        if (e == std::string::npos)
            e = text.size();
        std::string raw = text.substr(i, e - i);
        if (!raw.empty() && raw.back() == '\r')
            raw.pop_back();
        const size_t first = raw.find_first_not_of(" \t");
        const bool blank = (first == std::string::npos);
        // "Windows Boot Manager" 下面的那行 ----- 是分隔线，不是字段
        const bool dashes =
            !blank && raw.find_first_not_of(" -\t") == std::string::npos;
        if (dashes) {
            LogicalLine ll;
            ll.sep = true;
            out.push_back(ll);
        } else if (!blank) {
            if (first > 0 && !out.empty() && !out.back().sep) {
                if (!out.back().value.empty())
                    out.back().value += ' ';
                out.back().value += raw.substr(first);
            } else {
                LogicalLine ll;
                const size_t sp = raw.find_first_of(" \t");
                ll.key = Lower(sp == std::string::npos ? raw
                                                       : raw.substr(0, sp));
                if (sp != std::string::npos)
                    ll.value = TrimCopy(raw.substr(sp + 1));
                out.push_back(ll);
            }
        }
        if (e >= text.size())
            break;
        i = e + 1;
    }
    return out;
}

struct BcdRecord {
    std::string id;                     // 含花括号，原样
    std::vector<std::string> devices;   // device + osdevice 的值
    std::vector<std::string> paths;     // winload 路径（原样）
    std::vector<std::string> order;     // displayorder + default 里的 GUID
    std::string def;                    // default 指向的 GUID（可空）
    std::string desc;                   // description（可空）
    std::string device, osdevice, systemroot, path;
    std::vector<std::string> extraOptions;
    bool isLoader = false;              // path 含 winload.
    bool isBootMgr = false;             // path 含 bootmgfw / bootmgr
};

// 字段名在部分语言/版本会本地化；值（路径）不会。
bool KeyIs(const std::string& k, const char* en, const char* zh) {
    return k == en || (zh && k == zh);
}

std::vector<std::string> GuidsIn(const std::string& v) {
    std::vector<std::string> out;
    size_t p = 0;
    while ((p = v.find('{', p)) != std::string::npos) {
        const size_t q = v.find('}', p);
        if (q == std::string::npos)
            break;
        out.push_back(v.substr(p, q - p + 1));
        p = q + 1;
    }
    return out;
}

std::vector<BcdRecord> ParseRecords(const std::string& text) {
    std::vector<BcdRecord> recs;
    // 块的**第一行永远是 identifier**（bcdedit 的固定排版），但字段名本身
    // 会本地化（中文 Windows 上是"标识符"）——所以这里不看字段名，直接取
    // 这一行里的第一个 {…}。2026-11-02 实验室实测：只认英文 "identifier"
    // 会在中文系统上一个记录都解析不出来（等于校验形同虚设）。
    bool atBlockStart = false;
    const auto lines = ToLogicalLines(text);
    for (size_t i = 0; i < lines.size(); ++i) {
        const auto& ll = lines[i];
        if (i + 1 < lines.size() && lines[i + 1].sep) continue; // section heading, not an option
        if (ll.sep) {
            atBlockStart = true;
            continue;
        }
        // 两种起点都认：分隔线后的第一行（语言无关），或直接认出 identifier 字段
        // （测试/精简输出里可能没有分隔线）。
        const bool idKey =
            KeyIs(ll.key, "identifier",
                  "\xe6\xa0\x87\xe8\xaf\x86\xe7\xac\xa6");  // 标识符
        if (atBlockStart || idKey) {
            atBlockStart = false;
            const std::vector<std::string> ids = GuidsIn(ll.value);
            if (!ids.empty()) {
                BcdRecord r;
                r.id = ids.front();
                recs.push_back(r);
            }
            continue;
        }
        if (recs.empty())
            continue;
        BcdRecord& r = recs.back();
        if (ll.key != "device" && ll.key != "osdevice" && ll.key != "path" &&
            ll.key != "systemroot" && ll.key != "description")
            r.extraOptions.push_back(ll.key + "=" + Lower(TrimCopy(ll.value)));
        // device / osdevice / filedevice 的值都长这样，与字段名语言无关
        if (ll.value.find("partition=") != std::string::npos)
            r.devices.push_back(ll.value);
        if (KeyIs(ll.key, "device", nullptr)) r.device = ll.value;
        if (KeyIs(ll.key, "osdevice", nullptr)) r.osdevice = ll.value;
        if (KeyIs(ll.key, "systemroot", nullptr)) r.systemroot = ll.value;
        if (KeyIs(ll.key, "path", nullptr)) r.path = ll.value;
        if (KeyIs(ll.key, "displayorder",
                  "\xe6\x98\xbe\xe7\xa4\xba\xe9\xa1\xba\xe5\xba\x8f")) {  // 显示顺序
            for (const auto& g : GuidsIn(ll.value))
                r.order.push_back(g);
        } else if (KeyIs(ll.key, "default", "\xe9\xbb\x98\xe8\xae\xa4")) {  // 默认
            for (const auto& g : GuidsIn(ll.value)) {
                r.order.push_back(g);
                if (r.def.empty())
                    r.def = g;
            }
        }
        if (KeyIs(ll.key, "description", nullptr))
            r.desc = ll.value;
        // 路径值不本地化：直接按内容认
        const std::string lowv = Lower(ll.value);
        if (KeyIs(ll.key, "path", nullptr) && lowv.find("winload.") != std::string::npos) {
            r.isLoader = true;
            r.paths.push_back(ll.value);
        }
        if (lowv.find("bootmgfw") != std::string::npos ||
            lowv.find("bootmgr.efi") != std::string::npos ||
            lowv.find("\\bootmgr") != std::string::npos)
            r.isBootMgr = true;
    }
    return recs;
}

struct ReachResult {
    std::vector<const BcdRecord*> loaders;   // 可达的 Windows Boot Loader
    std::vector<const BcdRecord*> visited;   // 可达的全部条目（含 memtest 等）
    const BcdRecord* defaultRec = nullptr;   // {bootmgr} 的 default 解析结果
    int dangling = 0;                        // displayorder 指向不存在的条目
    bool hasOrder = false;
};

ReachResult CollectReachable(const std::vector<BcdRecord>& recs) {
    ReachResult rr;
    auto find = [&](const std::string& id) -> const BcdRecord* {
        const std::string low = Lower(id);
        for (const auto& r : recs)
            if (Lower(r.id) == low)
                return &r;
        return nullptr;
    };

    // 起点 = 启动管理器（path 含 bootmgfw/bootmgr）。找不到就当所有记录都是起点
    //（BIOS BCD 里 {bootmgr} 的 path 是 \bootmgr，同样能认出来）。
    std::vector<const BcdRecord*> roots;
    for (const auto& r : recs)
        if (r.isBootMgr)
            roots.push_back(&r);
    if (roots.empty())
        for (const auto& r : recs)
            roots.push_back(&r);

    // 广度优先沿 displayorder/default 走，允许嵌套（多 Windows / 链式引导）。
    std::vector<std::string> queue;
    for (const auto* r : roots) {
        for (const auto& g : r->order)
            queue.push_back(g);
        if (!r->def.empty() && !rr.defaultRec)
            rr.defaultRec = find(r->def);
    }
    rr.hasOrder = !queue.empty();
    // 极少见：根记录自己就是加载器（BCD 里没有 {bootmgr} 时）
    if (!rr.hasOrder)
        for (const auto* r : roots)
            if (r->isLoader) {
                rr.loaders.push_back(r);
                rr.visited.push_back(r);
            }

    std::vector<std::string> seen;
    while (!queue.empty()) {
        const std::string id = queue.back();
        queue.pop_back();
        const std::string low = Lower(id);
        bool dup = false;
        for (const auto& s : seen)
            if (s == low) {
                dup = true;
                break;
            }
        if (dup)
            continue;
        seen.push_back(low);
        const BcdRecord* r = find(id);
        if (!r) {
            ++rr.dangling;
            continue;
        }
        rr.visited.push_back(r);
        if (r->isLoader)
            rr.loaders.push_back(r);
        for (const auto& g : r->order)
            queue.push_back(g);
    }
    return rr;
}

}  // namespace

bool BcdEnumeratedObjectIds(const std::string& text, std::vector<std::string>& ids) {
    ids.clear();
    bool expectId = false, inObject = false, hasManager = false;
    unsigned blocks = 0;
    const auto lines = ToLogicalLines(text);
    for (size_t i = 0; i < lines.size(); ++i) {
        const auto& line = lines[i];
        if (line.sep) {
            if (expectId) return false;
            expectId = true; inObject = false; ++blocks; continue;
        }
        if (!expectId && i + 1 < lines.size() && lines[i + 1].sep) continue;
        if (!expectId) { if (!inObject) return false; continue; }
        const auto found = GuidsIn(line.value);
        if (found.size() != 1 || found[0].size() != 38) return false;
        const auto id = Lower(found[0]);
        for (size_t j = 1; j < 37; ++j) {
            if (j == 9 || j == 14 || j == 19 || j == 24) {
                if (id[j] != '-') return false;
            } else if (!std::isxdigit(static_cast<unsigned char>(id[j]))) return false;
        }
        if (std::find(ids.begin(), ids.end(), id) != ids.end()) return false;
        ids.push_back(id);
        hasManager = hasManager || id == "{9dea862c-5cdd-4e70-acc1-f32b344d4795}";
        expectId = false; inObject = true;
    }
    return !expectId && hasManager && blocks == ids.size();
}

bool BcdBootmgrField(const std::string& text, const std::string& field,
                    bool& exists, std::string& value) {
    exists = false; value.clear();
    // 只从 {bootmgr} **这一块**取字段。UEFI 的 store 里还有 {fwbootmgr}（固件
    // 启动管理器），它同样带 displayorder；按全文本找字段会把第二处误判成
    // "字段重复"（返回 false 且不写日志）。2026-11-14 初心Win10x64 现场：
    // 暂存还原在"补建标准 Windows 启动项"处中止，报错冒号后为空，就是这条。
    const auto lines = ToLogicalLines(text);
    bool atBlockStart = false;
    bool inBootmgr = false;
    bool sawBootmgr = false;
    for (size_t i = 0; i < lines.size(); ++i) {
        const auto& ll = lines[i];
        if (ll.sep) {
            atBlockStart = true;
            inBootmgr = false;
            continue;
        }
        // 两种起点都认：分隔线后的第一行，或直接认出 identifier 字段
        // （`/enum {bootmgr} /v` 这类单对象输出、测试精简输出可能没有分隔线）。
        if (atBlockStart ||
            KeyIs(ll.key, "identifier", "\xe6\xa0\x87\xe8\xaf\x86\xe7\xac\xa6")) {
            atBlockStart = false;
            const auto ids = GuidsIn(ll.value);
            const std::string id = ids.empty() ? std::string() : Lower(ids.front());
            inBootmgr = id == "{bootmgr}" ||
                        id == "{9dea862c-5cdd-4e70-acc1-f32b344d4795}";
            if (inBootmgr) sawBootmgr = true;
            continue;
        }
        if (!inBootmgr) continue;
        const bool matched = ll.key == field ||
            (field == "default" && ll.key == "\xe9\xbb\x98\xe8\xae\xa4") ||
            (field == "displayorder" && ll.key == "\xe6\x98\xbe\xe7\xa4\xba\xe9\xa1\xba\xe5\xba\x8f");
        if (!matched) continue;
        if (exists) return false;  // 同一块里重复出现同名字段：口径不确定
        exists = true; value = Lower(TrimCopy(ll.value));
    }
    return sawBootmgr;
}

bool BcdOsEntryTargetsVolume(const std::string& enumText,
                             const std::vector<std::string>& candidates,
                             std::string* why) {
    auto fail = [&](const std::string& m) {
        if (why)
            *why = m;
        return false;
    };
    if (enumText.empty())
        return fail("bcdedit produced no output");

    const std::vector<BcdRecord> recs = ParseRecords(enumText);
    if (recs.empty())
        return fail("bcdedit output has no identifier records");

    const ReachResult rr = CollectReachable(recs);
    if (rr.loaders.empty()) {
        if (!rr.hasOrder)
            return fail("BCD has no displayorder/default entry to boot");
        if (rr.dangling > 0)
            return fail("displayorder/default points at entries that do not "
                        "exist");
        return fail("displayorder/default has no Windows Boot Loader (winload) "
                    "entry");
    }

    // 收集实际 device 值；有 device 行才可比。
    // ★ 优先只看 {bootmgr} 的 default：开机默认进的就是它。以前对"所有可达
    //   条目"取并集 —— 默认项指向死分区、旁边挂着一个好条目时也会判"有效"，
    //   结果跳过重建、开机直接失败。
    std::vector<const BcdRecord*> check = rr.loaders;
    if (rr.defaultRec && rr.defaultRec->isLoader)
        check.assign(1, rr.defaultRec);
    std::vector<std::string> devs;
    for (const auto* r : check)
        for (const auto& d : r->devices)
            devs.push_back(d);
    if (devs.empty()) {
        if (why)
            *why = "BCD has no device/osdevice lines; device check skipped";
        return true;
    }
    if (candidates.empty()) {
        if (why)
            *why = "target volume identity unavailable; device check skipped";
        return true;
    }

    // All available device/osdevice values of one selected loader must agree.
    // A matching device must not mask a stale osdevice pointing at another disk.
    for (const auto* r : check) {
        bool seen = false, match = true;
        for (const auto& d : r->devices) {
            seen = true;
            if (!BcdDeviceMatchesVolume(d, candidates)) match = false;
        }
        if (seen && match) return true;
    }
    std::string actual;
    for (const auto& d : devs) actual += (actual.empty() ? "" : ", ") + d;
    return fail("device/osdevice values do not all target the restored partition: " + actual);
}

bool BcdOsEntryIsUefiLoader(const std::string& enumText, std::string* why) {
    auto fail = [&](const std::string& m) {
        if (why)
            *why = m;
        return false;
    };
    if (enumText.empty())
        return fail("bcdedit produced no output");

    const std::vector<BcdRecord> recs = ParseRecords(enumText);
    if (recs.empty())
        return fail("bcdedit output has no identifier records");

    const ReachResult rr = CollectReachable(recs);
    if (rr.loaders.empty())
        return fail("no reachable Windows Boot Loader (winload) entry");

    // 优先只看 {bootmgr} 的 default —— 开机默认进的就是它。
    std::vector<const BcdRecord*> check;
    if (rr.defaultRec && rr.defaultRec->isLoader)
        check.push_back(rr.defaultRec);
    else
        check = rr.loaders;

    for (const auto* r : check) {
        for (const auto& p : r->paths) {
            if (Lower(p).find("winload.efi") != std::string::npos)
                return true;
        }
    }
    std::string sample = check.empty() || check.front()->paths.empty()
                             ? std::string("?")
                             : check.front()->paths.front();
    return fail("boot loader path is \"" + sample +
                "\", not winload.efi (BCD was built for BIOS boot?)");
}

std::vector<BcdEntryInfo> BcdListEntries(const std::string& enumText) {
    std::vector<BcdEntryInfo> out;
    if (enumText.empty())
        return out;
    const std::vector<BcdRecord> recs = ParseRecords(enumText);
    if (recs.empty())
        return out;
    const ReachResult rr = CollectReachable(recs);
    const std::string defId =
        rr.defaultRec ? Lower(rr.defaultRec->id) : std::string();

    for (const auto& r : recs) {
        BcdEntryInfo e;
        e.id = r.id;
        e.device = !r.device.empty() ? r.device :
            (r.devices.empty() ? std::string() : r.devices.front());
        e.osdevice = r.osdevice;
        e.systemroot = r.systemroot;
        e.path = r.path;
        e.description = r.desc;
        e.extraOptions = r.extraOptions;
        std::sort(e.extraOptions.begin(), e.extraOptions.end());
        e.isLoader = r.isLoader;
        for (const auto* L : rr.visited)
            if (L == &r)
                e.reachable = true;
        e.isDefault = !defId.empty() && Lower(r.id) == defId;
        out.push_back(e);
    }
    return out;
}

bool BcdDeviceMatchesVolume(const std::string& device,
                           const std::vector<std::string>& aliases) {
    const auto normalize = [](std::string value) {
        value = Lower(TrimCopy(value));
        if (value.rfind("partition=", 0) == 0) value.erase(0, 10);
        for (char& c : value) if (c == '/') c = '\\';
        while (!value.empty() && value.back() == '\\') value.pop_back();
        if (value.rfind("\\\\?\\", 0) == 0) value.erase(0, 4);
        return value;
    };
    const auto wanted = normalize(device);
    if (wanted.empty()) return false;
    for (const auto& alias : aliases)
        if (!alias.empty() && wanted == normalize(alias)) return true;
    return false;
}

bool BcdEntryTargetsVolume(const BcdEntryInfo& entry,
                          const std::vector<std::string>& aliases) {
    return BcdDeviceMatchesVolume(entry.device, aliases) &&
           BcdDeviceMatchesVolume(entry.osdevice, aliases);
}

bool BcdLoaderFieldsMatch(const BcdEntryInfo& e, const std::string& device,
                         const std::string& path, const std::string& root,
                         std::string* why) {
    const auto same = [](const std::string& a, const std::string& b) {
        return !a.empty() && Lower(TrimCopy(a)) == Lower(TrimCopy(b));
    };
    if (!same(e.device, device) || !same(e.osdevice, device) ||
        !same(e.path, path) || !same(e.systemroot, root)) {
        if (why) *why = "standard loader device/osdevice/path/systemroot readback mismatch";
        return false;
    }
    return true;
}

std::vector<BcdEntryInfo> BcdListOsEntries(const std::string& enumText) {
    std::vector<BcdEntryInfo> all = BcdListEntries(enumText);
    std::vector<BcdEntryInfo> out;
    for (const auto& e : all)
        if (e.isLoader)
            out.push_back(e);
    return out;
}

std::vector<std::string> BcdObjectIds(const std::string& enumText) {
    std::vector<std::string> ids;
    for (const auto& r : ParseRecords(enumText)) {
        const std::string id = Lower(r.id);
        if (std::find(ids.begin(), ids.end(), id) == ids.end())
            ids.push_back(id);
    }
    return ids;
}

namespace {

// 固件里这几个对象永远不删：删掉 {bootmgr} 等于把 Windows 启动管理器从固件
// 启动项里抹掉（用户自用的那个 .bat 也是明确排掉 bootmgr/default/current）。
bool IsProtectedFirmwareRecord(const BcdRecord& r) {
    const std::string id = Lower(r.id);
    if (id == "{bootmgr}" || id == "{fwbootmgr}" || id == "{default}" ||
        id == "{current}")
        return true;
    // 二者的固定 GUID（部分输出会把别名解析成 GUID）
    if (id == "{9dea862c-5cdd-4e70-acc1-f32b344d4795}" ||
        id == "{a5a30fa2-3d06-4e9f-b5f4-a01df9d1fcba}")
        return true;
    // 加载 Windows Boot Manager 的对象一律保留（即使暂时没排在启动顺序里，
    // 也可能是「修复引导」刚补上的那一项）。
    const std::string path = Lower(r.path);
    if (path.find("bootmgfw") != std::string::npos ||
        path.find("bootmgr.efi") != std::string::npos)
        return true;
    return Lower(r.desc).find("windows boot manager") != std::string::npos;
}

}  // namespace

bool BcdFirmwareCleanupIds(const std::string& firmwareEnum,
                           const std::string& fwbootmgrEnum,
                           std::vector<std::string>& deleteIds) {
    deleteIds.clear();
    if (firmwareEnum.empty() || fwbootmgrEnum.empty())
        return false;
    // {fwbootmgr} 必须可见：否则这份输出不是固件启动管理器（旧固件/精简输出），
    // "谁没被引用"无从判断 —— 宁可什么都不删。
    bool sawFwBootMgr = false;
    for (const auto& ll : ToLogicalLines(fwbootmgrEnum))
        for (const auto& g : GuidsIn(ll.value)) {
            const std::string id = Lower(g);
            if (id == "{fwbootmgr}" || id == "{a5a30fa2-3d06-4e9f-b5f4-a01df9d1fcba}")
                sawFwBootMgr = true;
        }
    if (!sawFwBootMgr)
        return false;
    const std::vector<BcdRecord> recs = ParseRecords(firmwareEnum);
    if (recs.size() < 2)  // 至少要有 {fwbootmgr} 块 + 一个对象
        return false;

    // 被引用集合 = {fwbootmgr} 输出里出现的**全部** GUID（displayorder /
    // bootsequence / default …）。宁可少删，也不删会影响开机顺序的对象。
    std::vector<std::string> referenced;
    for (const auto& ll : ToLogicalLines(fwbootmgrEnum))
        for (const auto& g : GuidsIn(ll.value))
            referenced.push_back(Lower(g));
    const auto isReferenced = [&](const std::string& id) {
        return std::find(referenced.begin(), referenced.end(), Lower(id)) !=
               referenced.end();
    };
    // 等价键：同一设备 + 同一路径 + 同一描述 + 同一组其它字段 = 真重复项。
    // 只是名字相同、参数不同的条目不算重复（可能是有意保留的两个启动配置）。
    const auto keyOf = [](const BcdRecord& r) {
        std::string k = Lower(r.device) + "\n" + Lower(r.osdevice) + "\n" +
                        Lower(r.path) + "\n" + Lower(r.desc);
        for (const auto& o : r.extraOptions) k += "\n" + o;
        return k;
    };

    std::vector<bool> drop(recs.size(), false);
    for (size_t i = 0; i < recs.size(); ++i) {
        if (IsProtectedFirmwareRecord(recs[i]))
            continue;
        // ⓪ 旧版临时救援项：\EFI\ZJRESTORE\（LEGACY 技术标识）。当前版本
        // 不再生成该路径，且旧载荷已由 InstallUefiBootEntry 回收；即使它还
        // 在固件 BootOrder 里，也只是一条指向已删除 vmlinuz-zjtemp.efi 的
        // 死项。只删该前缀，不动其它第三方/Windows 项（2026-12-06 现场）。
        if (Lower(recs[i].path).rfind("\\efi\\zjrestore\\", 0) == 0) {
            drop[i] = true;
            continue;
        }
        // ① 没被启动顺序引用 → 固件本来就不会用它，删掉不改变任何启动行为。
        if (!isReferenced(recs[i].id))
            drop[i] = true;
    }
    // ② 组内保留**第一条被引用**的等价项，其余被引用的等价项只删多余的那几条。
    std::vector<size_t> kept;
    for (size_t i = 0; i < recs.size(); ++i) {
        if (drop[i] || IsProtectedFirmwareRecord(recs[i]))
            continue;
        const std::string key = keyOf(recs[i]);
        bool duplicate = false;
        for (size_t j : kept)
            if (keyOf(recs[j]) == key) {
                duplicate = true;
                break;
            }
        if (duplicate)
            drop[i] = true;
        else
            kept.push_back(i);
    }
    for (size_t i = 0; i < recs.size(); ++i)
        if (drop[i])
            deleteIds.push_back(recs[i].id);
    return true;
}

}  // namespace seedrecover
