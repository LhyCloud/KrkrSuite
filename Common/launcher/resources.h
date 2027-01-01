// 生成启动器资源读写：内嵌配置、标记、图标、版本信息。
#pragma once
#include "../core/core.h"

namespace krkr {

struct LauncherResourceOptions {
    std::wstring iconPath;         // .ico 或 .png；空表示保留原图标
    std::wstring title;
    std::wstring version = L"0.1.0";
    std::string configJson;
    std::wstring originalFilename; // 生成后的 exe 文件名，可空
};

// 读取 RT_RCDATA 102 配置与 101 标记。
bool ReadLauncherConfigResource(const std::wstring& exePath, std::string* configJson, bool* hasMarker, std::wstring* error);
// 仅当 101 标记等于 kLauncherMarkerText 且 102 配置能被 ParseLoaderConfig 解析时返回 true。
bool IsGeneratedLauncherResource(const std::wstring& exePath);
// 在 UpdateResource 基础上写入标记、配置、图标与版本资源。
bool PatchLauncherResources(const std::wstring& exePath, const LauncherResourceOptions& options, std::wstring* error);

} // namespace krkr
