// KrkrSuite 核心基础头文件：公共常量、Unicode 转换与通用字符串工具。
#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <cstdint>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>
#include <array>
#include <atomic>
#include <memory>
#include <functional>
#include <algorithm>
#include <utility>

namespace krkr {

constexpr wchar_t kAppName[] = L"KrkrSuite";
constexpr wchar_t kAppVersion[] = L"0.1.0";
constexpr wchar_t kAppBuildDate[] = L"2026-12-30";

// 生成启动器的固定资源：RT_RCDATA 101 为标记，RT_RCDATA 102 为内嵌 JSON 配置。
constexpr wchar_t kLauncherMarkerResource[] = L"KRKRSUITE_LAUNCHER";
constexpr int kLauncherMarkerResourceId = 101;
constexpr int kLauncherConfigResourceId = 102;
constexpr wchar_t kLauncherMarkerText[] = L"KrkrSuite.GeneratedLauncher.v1";
constexpr int kLauncherIconGroupId = 1;

std::wstring Utf8ToWide(std::string_view s);
std::string WideToUtf8(std::wstring_view s);
std::wstring Format(const wchar_t* fmt, ...);
std::wstring Trim(const std::wstring& s);
std::wstring ToLower(const std::wstring& s);
std::wstring ToUpper(const std::wstring& s);
bool StartsWith(const std::wstring& s, const std::wstring& prefix);
bool EndsWith(const std::wstring& s, const std::wstring& suffix);
bool ContainsCaseInsensitive(const std::wstring& haystack, const std::wstring& needle);
std::wstring ReplaceAll(std::wstring s, const std::wstring& from, const std::wstring& to);
std::vector<std::wstring> Split(const std::wstring& s, wchar_t delim);
std::wstring NewGuidString();
std::wstring NowIso8601Local();

} // namespace krkr
