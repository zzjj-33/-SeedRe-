#pragma once
// VSS 现场诊断：把“下次现场还失败”时最需要的东西一次性收齐。
// 只在热备开始/失败/导出支持包时调用；每条外部命令都有超时，诊断本身
// 不能把备份线程或支持包线程挂死。
#include <string>
#include <cstdint>
#include <vector>

namespace vss {

// UTC FILETIME ticks. The time window is stored with the first failure so a
// later support export can query that episode again, not the current session.
struct IncidentWindow {
    std::uint64_t from = 0;
    std::uint64_t through = 0;
};

std::string EncodeIncidentWindow(IncidentWindow window);
bool DecodeIncidentWindow(const std::string& header, IncidentWindow& window);
std::wstring SanitizeVssEventText(const std::wstring& text);
// Extract selected system and payload fields from bounded Windows event XML.
// Returns true for a complete query document, even when no events matched.
bool FormatVssEventXml(const std::string& xml, std::string& out, unsigned& count);

class HotBackupIncident {
public:
    explicit HotBackupIncident(const std::wstring& logDir) : logDir_(logDir) {}
    // In-memory only, before releasing the requester. Detail is technical
    // metadata supplied by the requester, not a file name or user string.
    void Observe(const char* step, long code, const std::string& detail,
                 const char* codeKind = "hresult");
    // Persist first failure and first Add failure before trying another mode.
    bool Commit();
    // After all requester/service cleanup. No additional VSS request.
    void CollectEvents();

private:
    std::wstring logDir_;
    std::wstring stem_;
    std::uint64_t first_ = 0;
    std::uint64_t firstAdd_ = 0;
    std::string details_;
    bool dirty_ = false;
};

// 完整报告（UTF-8，多行）：环境/特权/服务/卷/提供程序/写入程序/卷影存储/
// 过滤驱动/VSS 事件/组件版本。source 为空时用系统盘。
std::string CollectDiagnostics(const std::wstring& source,
                               const std::vector<std::wstring>& logDirs = {});

// 热备开始时的轻量快照：环境/卷/特权/服务/提供程序注册表/组件版本/过滤驱动。
// 不运行 vssadmin list writers，避免正常备份被拖慢。
void LogEnvironment(const std::wstring& source);

}  // namespace vss
