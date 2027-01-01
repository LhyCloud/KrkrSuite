// 引擎运行时清单与发现：<exeDir>\engines\<id>\engine.json。
#pragma once
#include "../core/core.h"
#include "launcher_config.h"

namespace krkr {

struct EngineManifest {
    std::wstring id;
    std::wstring name;
    std::wstring version;
    std::wstring description;
    std::wstring kind;        // "host" 独立宿主 exe 或 "dll" 同进程 DLL
    std::wstring entry;       // 相对 engine 目录的 exe/dll 文件名
    std::wstring exportName = L"KrkrEngineStartW";
    int bits = 32;
    std::vector<std::wstring> requiredFiles;
    std::vector<std::wstring> defaultArguments; // 宿主附加参数模板，支持 {game_root} {main_xp3} {tjs_path} {tjs_entry} {work_dir}
    // host 参数模式：standard 传 KrkrSuite 固定协议参数（默认）；raw 只传展开后的
    // default_arguments（用于直接接受游戏目录参数的原生引擎 exe）。
    std::wstring argumentMode = L"standard";
};

bool LoadEngineManifest(const std::wstring& manifestPath, EngineManifest* out, std::wstring* error);
std::vector<EngineManifest> ListEngineManifests(const std::wstring& enginesDir);
bool ResolveEngineDirectory(const std::wstring& launcherExeDir, const std::wstring& engineId, std::wstring* engineDir, std::wstring* error);

// KrkrLoop 调用约定：
// Dll 导出函数签名：int __cdecl KrkrEngineStartW(const wchar_t* gameRoot, const wchar_t* mainXp3,
//     const wchar_t* tjsKind, const wchar_t* tjsPath, const wchar_t* tjsEntry,
//     const wchar_t* workDir, const wchar_t* extraArgs, const wchar_t* dllDirs);
// 宿主 exe 参数：--game-root <dir> --main-xp3 <name> --tjs-kind <file|xp3> --tjs-path <rel>
//     --tjs-entry <rel> --work-dir <rel> --dll-dirs <a;b> -- <额外参数...>

} // namespace krkr
