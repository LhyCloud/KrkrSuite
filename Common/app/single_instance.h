// KrkrTool 单实例（命名互斥体 + 激活已有窗口）。
#pragma once
#include "../core/core.h"

namespace krkr {

constexpr wchar_t kKrkrToolWindowClass[] = L"KrkrToolMainWindow";

bool AcquireSingleInstance(const std::wstring& mutexName, bool* alreadyRunning);
void ReleaseSingleInstance();
bool ActivateExistingWindow(const std::wstring& windowClass);

} // namespace krkr
