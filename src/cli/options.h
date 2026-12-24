#pragma once
// CLI 实际使用的参数规则与前置策略；纯逻辑，单测不启动产品或触碰磁盘。
#include <cstddef>
#include <string>
#include <vector>
#include "app/restore_plan.h"

namespace seedrecover {
namespace cli {

struct CommandOptions {
    bool known = true;
    std::vector<const char*> flags;
    std::vector<const char*> values;
};

inline CommandOptions OptionsFor(const std::string& cmd) {
    CommandOptions o;
    if (cmd == "backup") {
        o.flags = {"--append", "--verify", "--snapshot", "--no-snapshot", "--esp",
                   "--yes", "-y", "--allow-skipped"};
        o.values = {"--dest", "--source", "--compress", "--name", "--password"};
    } else if (cmd == "restore") {
        o.flags = {"--no-repair-boot", "--repair-boot", "--universal", "--yes",
                   "-y", "--keep-old", "--no-keep-old", "--keep-existing-old", "--reboot", "--verify-image"};
        o.values = {"--image", "--disk", "--part", "--index", "--engine",
                    "--drivers", "--password", "--computer-name"};
    } else if (cmd == "verify") {
        o.values = {"--image", "--password"};
    } else if (cmd == "repair-boot") {
        o.values = {"--disk", "--part"};
    } else if (cmd == "returnold") {
        o.flags = {"--yes", "-y"};
        o.values = {"--disk", "--part"};
    } else if (cmd == "images") {
        o.values = {"--file", "--password"};
    } else if (cmd == "export-drivers") {
        o.values = {"--dest"};
    } else if (cmd == "extract") {
        o.flags = {"--all"};
        o.values = {"--file", "--image", "--path", "--dest", "--index", "--password"};
    } else if (cmd == "pack-self") {
        o.values = {"--out", "--stub"};
    } else if (cmd == "unpack-self") {
        o.values = {"--dest"};
    } else if (cmd == "diag") {
        o.flags = {"--zip"};
        o.values = {"--out"};
    } else if (cmd == "vssprobe") {
        o.flags = {"--ensure"};
        o.values = {"--source"};
    } else if (cmd == "vssdiag") {
        o.values = {"--source"};
    } else if (cmd == "support" || cmd == "scan-ea") {
        o.values = {"--out", "--root"};
    } else if (cmd == "shortcut") {
        o.flags = {"--startmenu"};
        o.values = {"--target", "--args", "--name"};
    } else if (cmd == "list") {
        o.flags = {"--json"};
    } else if (cmd == "history") {
        o.values = {"--last"};
    } else if (cmd == "cleanup-old-job") {
        o.values = {"--job"};
    } else if (cmd != "version" && cmd != "check-staged") {
        o.known = false;
    }
    return o;
}

inline bool Contains(const std::vector<const char*>& names, const std::string& token) {
    for (const char* name : names)
        if (token == name) return true;
    return false;
}

inline std::string CanonicalOption(const std::string& token) {
    return token.size() > 2 && token[0] == '-' && token[1] != '-'
               ? "-" + token : token;
}

struct NormalizedArguments {
    std::vector<std::string> args;
    std::string language;
};

// 只在选项位置修正单横线。值逐字保留：密码、名称、路径及 shortcut --args
// 可以以 '-' 开头，也可以恰好是 '--lang=...'；不能当作全局开关消费。
inline NormalizedArguments NormalizeArguments(const std::vector<std::string>& raw) {
    NormalizedArguments out;
    CommandOptions spec;
    bool haveCommand = false;
    for (std::size_t i = 0; i < raw.size(); ++i) {
        const std::string token = CanonicalOption(raw[i]);
        if (token == "--lang" && i + 1 < raw.size()) {
            out.language = raw[++i];
            continue;
        }
        if (token.rfind("--lang=", 0) == 0) {
            out.language = token.substr(7);
            continue;
        }
        if (!haveCommand) {
            out.args.push_back(token);
            spec = OptionsFor(token);
            haveCommand = true;
            continue;
        }
        out.args.push_back(token);
        if (Contains(spec.values, token) && i + 1 < raw.size())
            out.args.push_back(raw[++i]);
    }
    return out;
}

enum class ArgumentIssue { None, MissingValue, UnknownOption };
struct ArgumentCheck {
    ArgumentIssue issue = ArgumentIssue::None;
    std::size_t index = 0;
};

inline bool LiteralTextValue(const std::string& option) {
    // 这些字段允许任意文本，哪怕恰好等于另一个选项名；仍必须实际提供一个 token。
    return option == "--password" || option == "--name" || option == "--args";
}

inline ArgumentCheck CheckArguments(const std::vector<std::string>& args) {
    if (args.empty()) return {};
    const auto spec = OptionsFor(args[0]);
    if (!spec.known) return {};  // 未知命令由 Usage 处理，绝不进入启动维护。
    for (std::size_t i = 1; i < args.size(); ++i) {
        if (Contains(spec.values, args[i])) {
            if (i + 1 >= args.size() ||
                (!LiteralTextValue(args[i]) &&
                 (Contains(spec.values, args[i + 1]) || Contains(spec.flags, args[i + 1]))))
                return {ArgumentIssue::MissingValue, i};
            ++i;
        } else if (!Contains(spec.flags, args[i])) {
            return {ArgumentIssue::UnknownOption, i};
        }
    }
    return {};
}

inline std::string OptionValue(const std::vector<std::string>& args,
                               const std::string& key, const std::string& fallback = "") {
    if (args.empty()) return fallback;
    const auto spec = OptionsFor(args[0]);
    for (std::size_t i = 1; i < args.size(); ++i) {
        if (!Contains(spec.values, args[i])) continue;
        if (i + 1 >= args.size()) return fallback;
        if (args[i] == key) return args[i + 1];
        ++i;
    }
    return fallback;
}

inline bool HasFlag(const std::vector<std::string>& args, const std::string& key) {
    if (args.empty()) return false;
    const auto spec = OptionsFor(args[0]);
    for (std::size_t i = 1; i < args.size(); ++i) {
        if (Contains(spec.values, args[i])) {
            if (i + 1 < args.size()) ++i;
        } else if (args[i] == key && Contains(spec.flags, key)) {
            return true;
        }
    }
    return false;
}

// 维护会消费回执/删除残留/询问回退，不能挂在只读、诊断或导出命令之前。
inline bool AllowsStartupMaintenance(const std::string& cmd) {
    return cmd == "backup" || cmd == "restore" || cmd == "repair-boot" ||
           cmd == "returnold";
}

inline int RestoreExitCode(int rc, bool cancelled) {
    if (rc == 0) return 0;
    if (RestoreFilesApplied(rc)) return 1;
    if (cancelled || rc == 6) return 6;
    return rc == 2 || rc == 4 || rc == 5 ? rc : 1;
}

enum class RestoreSuccess { InPlaceComplete, StagedKeepOld, StagedAutoCleanup };
inline RestoreSuccess RestoreSuccessFor(bool needReboot, bool keepOld) {
    if (!needReboot) return RestoreSuccess::InPlaceComplete;
    return keepOld ? RestoreSuccess::StagedKeepOld : RestoreSuccess::StagedAutoCleanup;
}

}  // namespace cli
}  // namespace seedrecover
