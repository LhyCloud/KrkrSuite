// KrkrTool 生成/更新启动器：复制模板、写资源、复制引擎运行时与依赖、校验、回滚。
#pragma once
#include "../core/core.h"
#include "launcher_config.h"

namespace krkr {

struct DependencyItem {
    std::wstring name;
    std::wstring sourcePath;   // 源文件绝对路径
    std::wstring category;     // "引擎运行时" / "外部 DLL" / "外部目录" / "系统组件"
    uint64_t size = 0;
    bool copy = true;
    std::wstring targetRel;    // 相对启动器目录（或引擎目录）的目标位置；引擎文件由 builder 处理
};

struct LauncherBuildRequest {
    std::wstring gameRoot;
    std::wstring title;
    std::wstring outputFileName;   // 仅文件名，默认 <标题>.exe
    std::wstring iconSource;       // 可空
    LoaderConfig config;           // gameRoot 相对启动器目录
    std::wstring releaseDir;       // 含 KrkrLoad.exe 与 engines 子目录
    std::wstring krkrLoadPath;     // 可空；默认 releaseDir\KrkrLoad.exe
    bool showSplash = true;
    bool allowOverwriteGenerated = true;
    std::vector<DependencyItem> extraDependencies; // 仅 copy=true 的项被复制（targetRel 相对启动器目录）
};

struct LauncherBuildResult {
    std::wstring launcherPath;
    std::wstring builtConfigJson;
    size_t copiedFiles = 0;
    uint64_t copiedBytes = 0;
};

bool ValidateLauncherFileName(const std::wstring& name, std::wstring* outName, std::wstring* error);
// 依赖预检：列出引擎文件与外部非系统导入 DLL（只读，不修改任何文件）。
std::vector<DependencyItem> CollectLauncherDependencies(const LoaderConfig& config, const std::wstring& releaseDir,
                                                        std::wstring* error = nullptr);
// 执行生成；失败回滚到生成前状态。进度回调 (percent 0-100, 描述)。
bool BuildGeneratedLauncher(const LauncherBuildRequest& request, LauncherBuildResult* result,
                            const std::function<void(int, const std::wstring&)>& progress,
                            const std::atomic<bool>* cancel, std::wstring* error);

} // namespace krkr
