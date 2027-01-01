// KrkrLoad 启动配置（内嵌到生成启动器或由 KrkrTool 写到 run\ 的临时文件）。
#pragma once
#include "../core/core.h"

namespace krkr {

struct LoaderTjsEntry {
    std::wstring kind;       // "xp3" 或 "file"
    std::wstring archive;    // kind=xp3
    std::wstring entry;      // kind=xp3 归档内路径
    std::wstring path;       // kind=file 相对路径
};

struct LoaderConfig {
    int schema = 1;
    std::wstring title;
    std::wstring gameRoot = L".";     // 内嵌时相对启动器目录；外部配置时相对配置文件目录
    std::wstring mainXp3;
    LoaderTjsEntry tjsEntry;
    std::wstring engineId;
    std::wstring workDir;             // 空 = game_root；非空须为 game_root 内相对路径
    std::vector<std::wstring> arguments;
    std::vector<std::wstring> dllDirs;
    std::wstring elevate = L"auto";   // "auto" 或 "never"
    bool showSplash = true;
    std::wstring iconPath;
};

std::string SerializeLoaderConfig(const LoaderConfig& config);
bool ParseLoaderConfig(const std::string& jsonUtf8, LoaderConfig* out, std::wstring* error);

} // namespace krkr
