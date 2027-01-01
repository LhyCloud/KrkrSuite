// KrkrSuite TJS 配置中的静态字符串读取（不执行脚本）。
#pragma once
#include "../core/core.h"

namespace krkr {

struct KrkrConfigMeta {
    std::wstring title;
    std::wstring rawTitle;
    std::wstring exeName;
    std::wstring saveDataLocation;
    bool hasTitle = false;
    bool hasExeName = false;
    bool hasSaveData = false;
};

// 在 TJS 文本中查找 `System.<key> = <字符串表达式>;`，支持字符串字面量、'+' 拼接与常见转义。
std::wstring TjsExtractStringAssignment(const std::wstring& text, const std::wstring& key, bool* found = nullptr);
bool ParseKrkrConfig(const std::wstring& text, KrkrConfigMeta* out);
// 去掉 TJS 名称中的 ruby 标记（如 "标题[たいとる]" -> "标题"）并处理转义。
std::wstring TjsNormalizeDisplayText(const std::wstring& raw);

} // namespace krkr
