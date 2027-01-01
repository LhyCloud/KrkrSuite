// 进程启动与命令行工具。
#include "process.h"

#include <shellapi.h>

#include <algorithm>
#include <vector>

namespace krkr {
namespace {

bool NeedsQuoting(wchar_t c) {
    return c == L' ' || c == L'\t' || c == L'"' || c == L'\n' || c == L'\r';
}

std::wstring DirectoryKey(const std::wstring& dir) {
    std::wstring s = dir;
    while (s.size() > 3 && (s.back() == L'\\' || s.back() == L'/')) s.pop_back();
    return ToLower(s);
}

std::wstring EnvironmentVariableName(const std::wstring& entry) {
    if (entry.size() >= 1 && entry[0] == L'=') {
        const size_t eq = entry.find(L'=', 1);
        return eq == std::wstring::npos ? entry : entry.substr(0, eq);
    }
    const size_t eq = entry.find(L'=');
    return eq == std::wstring::npos ? entry : entry.substr(0, eq);
}

} // namespace

std::wstring QuoteArg(const std::wstring& arg) {
    if (arg.empty()) return L"\"\"";
    bool needQuote = false;
    for (wchar_t c : arg) {
        if (NeedsQuoting(c)) {
            needQuote = true;
            break;
        }
    }
    if (!needQuote) return arg;

    std::wstring out;
    out.reserve(arg.size() + 8);
    out.push_back(L'"');
    size_t i = 0;
    while (i < arg.size()) {
        size_t backslashes = 0;
        while (i < arg.size() && arg[i] == L'\\') {
            ++backslashes;
            ++i;
        }
        if (i == arg.size()) {
            // 末尾反斜杠在关闭引号前必须加倍，避免被解释为转义引号。
            out.append(backslashes * 2, L'\\');
            break;
        }
        if (arg[i] == L'"') {
            out.append(backslashes * 2 + 1, L'\\');
            out.push_back(L'"');
            ++i;
        } else {
            out.append(backslashes, L'\\');
            out.push_back(arg[i]);
            ++i;
        }
    }
    out.push_back(L'"');
    return out;
}

std::wstring BuildCommandLine(const std::wstring& exePath, const std::vector<std::wstring>& args) {
    std::wstring line = QuoteArg(exePath);
    for (const auto& arg : args) {
        line.push_back(L' ');
        line += QuoteArg(arg);
    }
    return line;
}

void AppendPathDirectories(std::vector<std::wstring>& dirs, const std::wstring& dir) {
    if (dir.empty()) return;
    const std::wstring key = DirectoryKey(dir);
    if (key.empty()) return;
    for (const auto& existing : dirs) {
        if (DirectoryKey(existing) == key) return;
    }
    dirs.push_back(dir);
}

std::wstring BuildEnvironmentBlock(const std::wstring& pathPrepend, DWORD* error) {
    if (error) *error = 0;
    if (pathPrepend.empty()) return std::wstring();

    LPWCH env = GetEnvironmentStringsW();
    if (!env) {
        if (error) *error = GetLastError();
        return std::wstring();
    }

    std::vector<std::wstring> entries;
    bool foundPath = false;
    std::wstring pathName = L"PATH";
    std::wstring pathValue;
    const wchar_t* p = env;
    while (*p != L'\0') {
        std::wstring entry(p);
        p += entry.size() + 1;
        if (entry.empty()) continue;
        if (entry[0] == L'=') {
            // 形如 "=C:=C:\..." 的每驱动器当前目录变量，原样保留。
            entries.push_back(entry);
            continue;
        }
        const size_t eq = entry.find(L'=');
        if (eq == std::wstring::npos) {
            entries.push_back(entry);
            continue;
        }
        const std::wstring name = entry.substr(0, eq);
        if (ToLower(name) == L"path") {
            const std::wstring value = entry.substr(eq + 1);
            if (!foundPath) {
                foundPath = true;
                pathName = name;
                pathValue = value;
            } else if (pathValue.empty() && !value.empty()) {
                // 环境块中可能存在仅大小写不同的重复 PATH 项，优先保留有值的那一项。
                pathValue = value;
            }
            continue;
        }
        entries.push_back(entry);
    }
    FreeEnvironmentStringsW(env);

    if (!foundPath) {
        entries.push_back(L"PATH=" + pathPrepend);
    } else {
        std::wstring combined = pathPrepend;
        if (!pathValue.empty()) {
            if (!combined.empty() && combined.back() != L';') combined.push_back(L';');
            combined += pathValue;
        }
        entries.push_back(pathName + L"=" + combined);
    }

    // 环境块要求按变量名不区分大小写排序。
    std::sort(entries.begin(), entries.end(), [](const std::wstring& a, const std::wstring& b) {
        const std::wstring na = ToLower(EnvironmentVariableName(a));
        const std::wstring nb = ToLower(EnvironmentVariableName(b));
        if (na != nb) return na < nb;
        return ToLower(a) < ToLower(b);
    });

    std::wstring block;
    for (const auto& entry : entries) {
        block += entry;
        block.push_back(L'\0');
    }
    block.push_back(L'\0'); // 末尾双 NUL
    return block;
}

void FreeEnvironmentBlock(std::wstring* block) {
    if (!block) return;
    block->clear();
    block->shrink_to_fit();
}

ProcessLaunchResult LaunchProcess(const std::wstring& exePath, const std::wstring& workDir,
                                  const std::vector<std::wstring>& args,
                                  const std::vector<std::wstring>& prependDirs,
                                  bool wait, bool inheritHandles, bool newConsole) {
    ProcessLaunchResult result;

    // 去重后拼接 PATH 前缀。
    std::vector<std::wstring> dirs;
    for (const auto& d : prependDirs) AppendPathDirectories(dirs, d);
    std::wstring pathPrepend;
    for (size_t i = 0; i < dirs.size(); ++i) {
        if (i > 0) pathPrepend.push_back(L';');
        pathPrepend += dirs[i];
    }

    DWORD envError = 0;
    std::wstring envBlock = BuildEnvironmentBlock(pathPrepend, &envError);
    if (envError != 0) {
        result.ok = false;
        result.lastError = envError;
        return result;
    }

    std::wstring commandLine = BuildCommandLine(exePath, args);
    std::vector<wchar_t> cmdBuffer(commandLine.begin(), commandLine.end());
    cmdBuffer.push_back(L'\0');

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};

    DWORD flags = CREATE_UNICODE_ENVIRONMENT;
    if (newConsole) flags |= CREATE_NEW_CONSOLE;

    const BOOL ok = CreateProcessW(exePath.c_str(), cmdBuffer.data(), nullptr, nullptr,
                                   inheritHandles ? TRUE : FALSE, flags,
                                   envBlock.empty() ? nullptr : envBlock.data(),
                                   workDir.empty() ? nullptr : workDir.c_str(), &si, &pi);
    if (!ok) {
        const DWORD e = GetLastError();
        result.ok = false;
        result.lastError = e;
        result.elevationRequired = (e == ERROR_ELEVATION_REQUIRED);
        return result;
    }

    result.ok = true;
    result.lastError = 0;
    result.processId = pi.dwProcessId;
    if (wait) {
        if (WaitForSingleObject(pi.hProcess, INFINITE) == WAIT_OBJECT_0) {
            DWORD code = 0;
            if (GetExitCodeProcess(pi.hProcess, &code)) result.exitCode = code;
        }
    }
    if (pi.hThread) CloseHandle(pi.hThread);
    if (pi.hProcess) CloseHandle(pi.hProcess);
    return result;
}

ProcessLaunchResult LaunchElevated(const std::wstring& exePath, const std::wstring& workDir,
                                   const std::vector<std::wstring>& args) {
    ProcessLaunchResult result;

    std::wstring parameters;
    for (size_t i = 0; i < args.size(); ++i) {
        if (i > 0) parameters.push_back(L' ');
        parameters += QuoteArg(args[i]);
    }

    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_FLAG_NO_UI;
    sei.lpVerb = L"runas";
    sei.lpFile = exePath.c_str();
    sei.lpParameters = parameters.empty() ? nullptr : parameters.c_str();
    sei.lpDirectory = workDir.empty() ? nullptr : workDir.c_str();
    sei.nShow = SW_SHOWNORMAL;

    if (!ShellExecuteExW(&sei)) {
        DWORD e = GetLastError();
        if (e == 0) e = ERROR_GEN_FAILURE;
        result.ok = false;
        result.lastError = e;
        // 用户取消 UAC（ERROR_CANCELLED=1223）不是“需要提权”情形。
        result.elevationRequired = false;
        return result;
    }

    result.ok = true;
    result.lastError = 0;
    if (sei.hProcess) {
        result.processId = GetProcessId(sei.hProcess);
        if (WaitForSingleObject(sei.hProcess, INFINITE) == WAIT_OBJECT_0) {
            DWORD code = 0;
            if (GetExitCodeProcess(sei.hProcess, &code)) result.exitCode = code;
        }
        CloseHandle(sei.hProcess);
    }
    return result;
}

} // namespace krkr
