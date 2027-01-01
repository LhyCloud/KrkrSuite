// KrkrLoad 最小启动器入口（Win32 + GDI 启动画面/错误框）。
#pragma once
#include "../core/core.h"

namespace krkr {

// 退出码：0 正常；2 配置错误；3 入口/运行时不存在或不可读；4 启动失败；5 取消提权；6 引擎初始化/加载失败。
int LoaderMain(HINSTANCE instance, const std::wstring& commandLine);

// GDI 启动画面（无边框、居中、约 300ms、纯白/纯黑）；owner 可空。
void ShowSplashWindow(HINSTANCE instance, const std::wstring& title, const std::wstring& iconPath, bool dark, UINT durationMs);
// 简洁 GDI 错误对话框（中文）。
void ShowLoaderError(HINSTANCE instance, const std::wstring& title, const std::wstring& message);

} // namespace krkr
