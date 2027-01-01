// 原生文件对话框与文本格式化工具。
#pragma once
#include "../core/core.h"

namespace krkr {

// filter 形如 L"XP3 归档|*.xp3|所有文件|*.*"，可为空。
bool PickOpenFile(HWND owner, const std::wstring& title, const std::wstring& filter,
                  const std::wstring& initialDir, std::wstring* out);
bool PickSaveFile(HWND owner, const std::wstring& title, const std::wstring& filter,
                  const std::wstring& defaultExt, const std::wstring& defaultName, std::wstring* out);
bool PickFolder(HWND owner, const std::wstring& title, const std::wstring& initialDir, std::wstring* out);

std::wstring FormatSize(uint64_t bytes);
std::wstring ElideMiddle(const std::wstring& s, size_t maxChars);
std::wstring ElideEnd(const std::wstring& s, size_t maxChars);
std::wstring FormatIsoLocal(const std::wstring& isoUtc);

} // namespace krkr
