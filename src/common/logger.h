#pragma once
// 日志：程序目录 logs/SeedRecover-YYYYMMDD.log 为主；写失败静默忽略。
// 同时回显到控制台（INFO/WARN 去 stdout，ERROR 去 stderr）。
#include <string>

namespace seedrecover {

void LogInit(const std::wstring& logDir);
void LogInfo(const std::string& msg);
void LogWarn(const std::string& msg);
void LogError(const std::string& msg);
// 只写日志文件、不回显控制台（给"进 LOG 备查"的冗长输出用，如启动盘表；
// 避免污染 CLI 的 stdout/脚本解析）。
void LogFileInfo(const std::string& msg);
// SEH 异常处理器专用：只做 CreateFile/WriteFile，不用 C++ 字符串、不进锁 ——
// 堆损坏/栈溢出场景下仍尽量能落一条（调用方负责拼好文本与换行）。
void LogSehNote(const char* text, unsigned long len);
// 日志总量预算（用户 2026-11-14 第 4 条）：logs 目录（含 crash/）超过 capBytes
// 就按**最旧优先**删到 targetBytes 以内；当前活动日志永不删。返回删除的文件数。
// LogInit 与「更多功能 → 删除日志」共用；纯文件操作，可在测试里用临时目录验证。
int PruneLogDirToBudget(const std::wstring& logDir, unsigned long long capBytes,
                        unsigned long long targetBytes);

}  // namespace seedrecover
