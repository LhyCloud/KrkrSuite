// KrkrTool 单实例（命名互斥体 + 激活已有窗口）实现。
#include "single_instance.h"

#pragma comment(lib, "user32.lib")

namespace krkr {
namespace {

HANDLE g_mutex = nullptr;

} // namespace

bool AcquireSingleInstance(const std::wstring& mutexName, bool* alreadyRunning) {
    if (alreadyRunning) *alreadyRunning = false;

    HANDLE mutex = CreateMutexW(nullptr, TRUE, mutexName.c_str());
    if (mutex == nullptr) {
        return false;
    }
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        if (alreadyRunning) *alreadyRunning = true;
        CloseHandle(mutex);
        g_mutex = nullptr;
        return true;
    }
    if (alreadyRunning) *alreadyRunning = false;
    g_mutex = mutex;
    return true;
}

void ReleaseSingleInstance() {
    if (g_mutex != nullptr) {
        CloseHandle(g_mutex);
        g_mutex = nullptr;
    }
}

bool ActivateExistingWindow(const std::wstring& windowClass) {
    HWND hwnd = FindWindowW(windowClass.c_str(), nullptr);
    if (hwnd == nullptr) return false;
    if (IsIconic(hwnd) != 0) {
        ShowWindow(hwnd, SW_RESTORE);
    }
    ShowWindow(hwnd, SW_SHOW);
    SetForegroundWindow(hwnd);
    BringWindowToTop(hwnd);
    return true;
}

} // namespace krkr
