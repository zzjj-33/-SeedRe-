#pragma once
#include <string>
#include <cwchar>

// Navigation and execution gates are deliberately independent of Win32.
// The UI and the isolated demo use exactly the same transition table.
namespace wizard {
enum class Task { Install, Restore, Backup, Boot, Verify };
enum class Page { Home, File, Partition, Review, Advanced, Tools, Group, Help, Result };
inline Page first(Task t) { return t == Task::Backup ? Page::Partition : Page::File; }
inline Page second(Task t) { return t == Task::Backup ? Page::File : Page::Partition; }

struct State {
    Page page = Page::Home;
    Task task = Task::Install;
    bool busy = false;
    bool file = false;
    bool partition = false;
    bool checked = false;
    int group = 0;
    bool inTask() const {
        return page == Page::File || page == Page::Partition ||
               page == Page::Review || page == Page::Advanced || page == Page::Result;
    }
    int step() const {
        return page==Page::Result ? 4 : !inTask() ? 0 : page == first(task) ? 1 : page == second(task) ? 2 : 3;
    }
    void visit(Page p) { if (!busy) { page = p; checked = false; } }
    void open(Task t) {
        if (busy) return;
        task = t;
        file = false;
        visit(first(task));
    }
    bool acceptDrop() const {
        return !busy && (page == Page::Home || (page == Page::File && task != Task::Backup));
    }
    bool canNext() const {
        if (busy || task == Task::Verify) return false;
        if (page == second(task)) return file && partition;
        if (page != first(task)) return false;
        return task == Task::Backup ? partition : file;
    }
    bool next() {
        if (!canNext()) return false;
        visit(page == first(task) ? second(task) : Page::Review);
        return true;
    }
    bool back() {
        if (busy || page == Page::Home) return false;
        if (page == Page::Advanced) visit(Page::Review);
        else if (page == Page::Review) visit(second(task));
        else if (page == second(task)) visit(first(task));
        else if (page == Page::Group) visit(Page::Tools);
        else visit(Page::Home);
        return true;
    }
    void advanced() {
        if (page == Page::Review && task != Task::Boot && task != Task::Verify && file && partition) visit(Page::Advanced);
    }
    bool canRun() const {
        return !busy && task != Task::Verify && page == Page::Review && checked && file && partition;
    }
};

// Mirror the exact encrypted file extension used by the backup engine.
inline bool hasExt(const std::wstring& s,const wchar_t* suffix) {
    const size_t len=std::wcslen(suffix);
    return s.size()>=len && !_wcsicmp(s.c_str()+s.size()-len,suffix);
}
// Lexical feedback only. The application layer still checks the real volume and file.
enum class SaveProblem { None, Missing, Incomplete, SameVolume, WrongType };
inline SaveProblem checkSavePath(const std::wstring& path, const std::wstring& source, bool encrypt) {
    if (path.empty()) return SaveProblem::Missing;
    std::wstring p=path;
    for (auto& ch : p) if (ch==L'/') ch=L'\\';
    if (p.compare(0,8,L"\\\\?\\UNC\\")==0) p=L"\\\\"+p.substr(8);
    else if (p.compare(0,4,L"\\\\?\\")==0) p.erase(0,4);
    auto upper=[](wchar_t c) {return c>=L'a' && c<=L'z'?c-L'a'+L'A':int(c);};
    size_t pos=0;
    if (p.size()>=3 && upper(p[0])>=L'A' && upper(p[0])<=L'Z' && p[1]==L':' && p[2]==L'\\') {
        if (!source.empty() && upper(source[0])==upper(p[0])) return SaveProblem::SameVolume;
        pos=3;
    } else if (p.compare(0,2,L"\\\\")==0) {
        size_t server=p.find(L'\\',2);
        if (server==std::wstring::npos || server<=2 || p.find(L'\\',server+1)==std::wstring::npos)
            return SaveProblem::Incomplete;
        pos=2;
    } else return SaveProblem::Incomplete;
    if (p.find_first_of(L"<>|:*?\"\r\n\t",pos)!=std::wstring::npos) return SaveProblem::Incomplete;
    for (;;) {
        const size_t end=p.find(L'\\',pos);
        const auto part=p.substr(pos,end-pos);
        if (part.empty() || part.back()==L'.' || part.back()==L' ') return SaveProblem::Incomplete;
        if (end==std::wstring::npos) break;
        pos=end+1;
    }
    if (p.size()-pos<=4) return SaveProblem::Incomplete;
    if (!hasExt(p,L".esd") && !hasExt(p,L".wim") && !(encrypt && hasExt(p,L".zje")))
        return SaveProblem::WrongType;
    return SaveProblem::None;
}

inline std::wstring outputPath(std::wstring dest, bool encrypt, int format) {
    if (dest.empty()) return {};
    const auto slash = dest.find_last_of(L"\\/");
    const auto base = slash == std::wstring::npos ? 0 : slash + 1;
    const auto dot = dest.find_last_of(L'.');
    if (encrypt) {
        if (dot != std::wstring::npos && dot > base) dest.resize(dot);
        return dest + L".zje";
    }
    if (dest.size() >= 4 && _wcsicmp(dest.c_str() + dest.size() - 4, L".zje") == 0)
        return dest.substr(0, dest.size() - 4) + (format == 0 ? L".esd" : L".wim");
    return dest;
}
} // namespace wizard
