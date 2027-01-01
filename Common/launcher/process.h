// 进程启动与命令行工具。
#pragma once
#include "../core/core.h"

namespace krkr {

struct ProcessLaunchResult {
    bool ok = false;
    bool elevationRequired = false; // ERROR_ELEVATION_REQUIRED (740)
    DWORD lastError = 0;
    DWORD processId = 0;
    DWORD exitCode = 0;
};

std::wstring QuoteArg(const std::wstring& arg);
std::wstring BuildCommandLine(const std::wstring& exePath, const std::vector<std::wstring>& args);

// 以 prependDirs 前置于子进程 PATH；wait=true 时等待退出并填 exitCode。
ProcessLaunchResult LaunchProcess(const std::wstring& exePath, const std::wstring& workDir,
                                  const std::vector<std::wstring>& args,
                                  const std::vector<std::wstring>& prependDirs,
                                  bool wait, bool inheritHandles, bool newConsole = false);
// UAC 提权启动（ShellExecuteExW runas），返回是否发起成功（740 错误通过 lastError 报告）。
ProcessLaunchResult LaunchElevated(const std::wstring& exePath, const std::wstring& workDir,
                                   const std::vector<std::wstring>& args);
void AppendPathDirectories(std::vector<std::wstring>& dirs, const std::wstring& dir);
std::wstring BuildEnvironmentBlock(const std::wstring& pathPrepend, DWORD* error);
void FreeEnvironmentBlock(std::wstring* block);

} // namespace krkr
