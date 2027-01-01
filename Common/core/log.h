// KrkrSuite 轻量日志（%LOCALAPPDATA%\KrkrSuite\logs\）。
#pragma once
#include "core.h"

namespace krkr {

enum class LogLevel { Info, Warn, Error };

void LogInit(const std::wstring& name);
void LogWrite(LogLevel level, const std::wstring& message);
std::wstring GetLogFilePath();

inline void LogInfo(const std::wstring& m) { LogWrite(LogLevel::Info, m); }
inline void LogWarn(const std::wstring& m) { LogWrite(LogLevel::Warn, m); }
inline void LogError(const std::wstring& m) { LogWrite(LogLevel::Error, m); }

} // namespace krkr
