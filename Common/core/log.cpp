// KrkrSuite 核心实现：轻量文件日志。
#include "log.h"
#include "core.h"
#include "pathutil.h"
#include <algorithm>
#include <cstdint>
#include <string>

namespace krkr {

namespace {

constexpr uint64_t kMaxLogBytes = 2ull * 1024ull * 1024ull;

CRITICAL_SECTION g_logLock;
INIT_ONCE g_logOnce = INIT_ONCE_STATIC_INIT;
std::wstring g_logPath;

BOOL CALLBACK InitLogLock(PINIT_ONCE, PVOID, PVOID*) {
    InitializeCriticalSection(&g_logLock);
    return TRUE;
}

void EnsureLogLock() {
    InitOnceExecuteOnce(&g_logOnce, InitLogLock, nullptr, nullptr);
}

class LogGuard {
public:
    LogGuard() {
        EnsureLogLock();
        EnterCriticalSection(&g_logLock);
    }
    ~LogGuard() {
        LeaveCriticalSection(&g_logLock);
    }
    LogGuard(const LogGuard&) = delete;
    LogGuard& operator=(const LogGuard&) = delete;
};

void RotateLogLocked(const std::wstring& path) {
    if (path.empty()) return;
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data)) return;
    const uint64_t size = (static_cast<uint64_t>(data.nFileSizeHigh) << 32) |
                          static_cast<uint64_t>(data.nFileSizeLow);
    if (size <= kMaxLogBytes) return;
    const std::wstring suffix = L".log";
    std::wstring oldPath;
    if (path.size() > suffix.size() &&
        path.compare(path.size() - suffix.size(), suffix.size(), suffix) == 0) {
        oldPath = path.substr(0, path.size() - suffix.size()) + L".old.log";
    } else {
        oldPath = path + L".old.log";
    }
    MoveFileExW(path.c_str(), oldPath.c_str(), MOVEFILE_REPLACE_EXISTING);
}

} // namespace

void LogInit(const std::wstring& name) {
    const std::wstring logsDir = JoinPath(GetLocalAppDataDir(), L"logs");
    EnsureDirectory(logsDir);
    std::wstring safeName = SanitizeFileName(name);
    if (safeName.empty()) safeName = L"_";
    const std::wstring path = JoinPath(logsDir, safeName + L".log");

    LogGuard guard;
    RotateLogLocked(path);
    g_logPath = path;
}

void LogWrite(LogLevel level, const std::wstring& message) {
    SYSTEMTIME st{};
    GetLocalTime(&st);
    const wchar_t* tag = L"INFO";
    switch (level) {
    case LogLevel::Warn:
        tag = L"WARN";
        break;
    case LogLevel::Error:
        tag = L"ERROR";
        break;
    default:
        tag = L"INFO";
        break;
    }
    std::wstring line = Format(L"%04u-%02u-%02u %02u:%02u:%02u.%03u [%s] ",
                               static_cast<unsigned>(st.wYear),
                               static_cast<unsigned>(st.wMonth),
                               static_cast<unsigned>(st.wDay),
                               static_cast<unsigned>(st.wHour),
                               static_cast<unsigned>(st.wMinute),
                               static_cast<unsigned>(st.wSecond),
                               static_cast<unsigned>(st.wMilliseconds),
                               tag);
    line += message;
    line += L"\r\n";
    const std::string utf8 = WideToUtf8(line);

    LogGuard guard;
    if (g_logPath.empty()) return;
    RotateLogLocked(g_logPath);
    HANDLE handle = CreateFileW(g_logPath.c_str(), FILE_APPEND_DATA,
                                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) return;
    size_t offset = 0;
    while (offset < utf8.size()) {
        const DWORD chunk = static_cast<DWORD>((std::min)(utf8.size() - offset, static_cast<size_t>(1u << 20)));
        DWORD written = 0;
        if (!WriteFile(handle, utf8.data() + offset, chunk, &written, nullptr) || written == 0) break;
        offset += written;
    }
    CloseHandle(handle);
}

std::wstring GetLogFilePath() {
    LogGuard guard;
    return g_logPath;
}

} // namespace krkr
