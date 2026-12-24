#pragma once
#include <string>
#include <vector>
#include <functional>

namespace seedrecover {
// Lazy, per-variable journal. Snapshot only values this transaction actually
// writes. Never restore over a value changed by another writer.
class BootVariableJournal {
public:
    using Bytes = std::vector<unsigned char>;
    using Read = std::function<bool(const std::wstring&, bool&, Bytes&)>;
    using Write = std::function<bool(const std::wstring&, bool, const Bytes&)>;
    BootVariableJournal(Read r, Write w) : read_(r), write_(w) {}
    bool Set(const std::wstring& name, bool exists, const Bytes& value) {
        bool oldExists = false; Bytes old;
        if (!read_(name, oldExists, old)) return false;
        if (oldExists == exists && old == value) return true;
        Change* c = nullptr;
        for (auto& item : changes_) if (item.name == name) c = &item;
        if (!c) {
            changes_.push_back({name, oldExists, old, oldExists, old});
            c = &changes_.back();
        } else if (oldExists != c->afterExists || old != c->after) return false;
        const bool ok = write_(name, exists, value);
        // A failed call may still have written. Only our exact requested value
        // or the last known value is compensable, not arbitrary foreign data.
        bool nowExists = false; Bytes now;
        if (!read_(name, nowExists, now)) return false;
        if (nowExists == exists && now == value) {
            c->afterExists = exists; c->after = value;
        } else if (nowExists != oldExists || now != old) return false;
        return ok && nowExists == exists && now == value;
    }
    bool Rollback() {
        bool ok = true;
        for (auto it = changes_.rbegin(); it != changes_.rend(); ++it) {
            bool exists = false; Bytes value;
            if (!read_(it->name, exists, value)) { ok = false; continue; }
            if (exists == it->beforeExists && value == it->before) {
                it->afterExists = exists; it->after = value; continue;
            }
            if (exists != it->afterExists || value != it->after) { ok = false; continue; }
            if (!write_(it->name, it->beforeExists, it->before) ||
                !read_(it->name, exists, value) ||
                exists != it->beforeExists || value != it->before) ok = false;
            else { it->afterExists = exists; it->after = value; }
        }
        return ok;
    }
    // A failed payload replacement has deliberately invalidated this option.
    // Restore other original state, but do not resurrect a known dangling entry
    // or put it back at BootOrder[0]/BootNext (the payload is not backed up).
    void RetireBrokenOption(const std::wstring& name, unsigned short number) {
        for (auto& c : changes_) {
            if (c.name == name) { c.beforeExists = false; c.before.clear(); }
            if (c.name == L"BootNext" && c.before.size() == 2 &&
                (static_cast<unsigned>(c.before[0]) | (static_cast<unsigned>(c.before[1]) << 8)) == number) {
                c.beforeExists = false; c.before.clear();
            }
            if (c.name == L"BootOrder" && c.before.size() % 2 == 0) {
                Bytes safe;
                for (size_t i = 0; i < c.before.size(); i += 2)
                    if ((static_cast<unsigned>(c.before[i]) |
                        (static_cast<unsigned>(c.before[i + 1]) << 8)) != number) {
                        safe.push_back(c.before[i]); safe.push_back(c.before[i + 1]);
                    }
                c.before.swap(safe);
            }
        }
    }
private:
    struct Change { std::wstring name; bool beforeExists; Bytes before;
                    bool afterExists; Bytes after; };
    Read read_; Write write_; std::vector<Change> changes_;
};
struct BootResumeSnapshot {
    bool valid = false;
    bool uefi = false;
    int previousNext = -1;  // absent
    int armedNext = -1;     // exact option on the selected ESP
    std::wstring previousSequence;
};
// Shared transaction ordering; real storage remains in boot/app. Failure may
// have partially written state, so both failure and cancellation compensate.
template<class Read, class Arm, class Undo, class Cancel>
int ResumeBootTransaction(Read read, Arm arm, Undo undo, Cancel cancel) {
    if (cancel()) return 6;
    if (!read()) return 1;
    if (cancel()) return 6;
    const bool ok = arm();
    if (!ok || cancel()) {
        if (!undo()) return 1;
        return ok ? 6 : 1;
    }
    return 0;
}
}  // namespace seedrecover
