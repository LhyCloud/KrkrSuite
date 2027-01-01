// KrkrLoad 引擎启动流程：解析路径、校验、加载引擎运行时。
#pragma once
#include "../core/core.h"
#include "launcher_config.h"
#include "engine.h"

namespace krkr {

struct ResolvedLaunch {
    std::wstring launcherDir;     // 启动器所在目录（配置基准）
    std::wstring configBaseDir;   // 相对路径解析基准
    std::wstring gameRoot;        // 绝对路径
    std::wstring mainXp3;         // 绝对路径（可为空）
    std::wstring workDir;         // 绝对路径
    std::wstring engineDir;       // 绝对路径
    std::wstring engineEntry;     // 绝对路径（exe 或 dll）
    std::wstring tjsPath;         // kind=file：绝对路径；kind=xp3：归档绝对路径
    LoaderConfig config;
    EngineManifest manifest;
};

bool ResolveLoaderPaths(const LoaderConfig& config, const std::wstring& configBaseDir,
                        const std::wstring& launcherDir, ResolvedLaunch* out, std::wstring* error,
                        bool loaderIs64 = (sizeof(void*) == 8));

// 启动引擎并返回退出码；config 校验错误填 error（调用者映射到退出码）。
// waitHost=true 时等待独立宿主退出并返回其退出码；DLL 引擎返回其返回值。
int RunEngine(const LoaderConfig& config, const std::wstring& configBaseDir,
              const std::wstring& launcherDir, const std::wstring& extraArgs,
              std::wstring* error, bool* cancelledElevation = nullptr);

// 拆分额外参数字符串（支持双引号）。
std::vector<std::wstring> SplitArgumentString(const std::wstring& s);
std::wstring JoinArguments(const std::vector<std::wstring>& args);

} // namespace krkr
