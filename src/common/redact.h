#pragma once

// Redact credentials before diagnostics leave memory.  This is deliberately
// independent of logging/Win32 so the same policy covers CLI logs and crashes.
#include <string>
#include <vector>

namespace seedrecover {
namespace redact_detail {

template <typename Char>
bool Space(Char c) {
    return c == Char(' ') || c == Char('\t') ||
           c == Char('\r') || c == Char('\n');
}

template <typename Char>
std::basic_string<Char> Ascii(const char* text) {
    std::basic_string<Char> out;
    while (*text) out.push_back(Char(*text++));
    return out;
}

template <typename Char>
bool PasswordOption(const std::basic_string<Char>& token, bool* attached) {
    auto lower = token;
    for (auto& c : lower)
        if (c >= Char('A') && c <= Char('Z')) c += Char('a' - 'A');
    for (const char* option : {"--password", "-password"}) {
        const auto prefix = Ascii<Char>(option);
        if (lower == prefix) {
            *attached = false;
            return true;
        }
        if (lower.size() > prefix.size() &&
            lower.compare(0, prefix.size(), prefix) == 0 &&
            lower[prefix.size()] == Char('=')) {
            *attached = true;
            return true;
        }
    }
    return false;
}

// Windows command-line tokenization, retaining source spans for replacement.
// Backslashes only escape a quote when their run length is odd.
template <typename Char>
std::basic_string<Char> Token(const std::basic_string<Char>& text,
                             size_t& pos) {
    std::basic_string<Char> out;
    bool quoted = false;
    while (pos < text.size() && (quoted || !Space(text[pos]))) {
        if (text[pos] == Char('\\')) {
            size_t first = pos;
            while (pos < text.size() && text[pos] == Char('\\')) ++pos;
            const size_t count = pos - first;
            if (pos < text.size() && text[pos] == Char('"')) {
                out.append(count / 2, Char('\\'));
                if (count % 2) out.push_back(Char('"'));
                else quoted = !quoted;
                ++pos;
            } else {
                out.append(count, Char('\\'));
            }
        } else if (text[pos] == Char('"')) {
            quoted = !quoted;
            ++pos;
        } else {
            out.push_back(text[pos++]);
        }
    }
    return out;
}

}  // namespace redact_detail

template <typename Char>
std::vector<std::basic_string<Char>> RedactSensitiveArguments(
    const std::vector<std::basic_string<Char>>& args) {
    auto out = args;
    bool redactNext = false;
    for (auto& arg : out) {
        bool attached = false;
        const bool password = redact_detail::PasswordOption(arg, &attached);
        if (redactNext) {
            arg = redact_detail::Ascii<Char>("<redacted>");
            // A metadata value may itself be "--password".  Conservatively
            // redact overlapping occurrences too, or it could hide the real
            // option token and leave the following credential in plaintext.
            redactNext = password && !attached;
            continue;
        }
        if (password) {
            if (attached) {
                arg.resize(arg.find(Char('=')) + 1);
                arg += redact_detail::Ascii<Char>("<redacted>");
            } else {
                redactNext = true;
            }
        }
    }
    return out;
}

// Use this overload on the original quoted command line, not on joined raw
// argv values: a password containing spaces must be redacted as a whole.
template <typename Char>
std::basic_string<Char> RedactSensitiveCommandLine(
    const std::basic_string<Char>& text) {
    std::basic_string<Char> out;
    size_t pos = 0;
    bool redactNext = false;
    while (pos < text.size()) {
        if (redact_detail::Space(text[pos])) {
            out.push_back(text[pos++]);
            continue;
        }
        const size_t start = pos;
        const auto token = redact_detail::Token(text, pos);
        bool attached = false;
        const bool password = redact_detail::PasswordOption(token, &attached);
        if (redactNext) {
            out += redact_detail::Ascii<Char>("<redacted>");
            redactNext = password && !attached;
        } else if (password) {
            if (attached) {
                out += token.substr(0, token.find(Char('=')) + 1);
                out += redact_detail::Ascii<Char>("<redacted>");
            } else {
                out.append(text, start, pos - start);
                redactNext = true;
            }
        } else {
            out.append(text, start, pos - start);
        }
    }
    return out;
}

}  // namespace seedrecover
