// KrkrLoad 引擎启动流程：解析路径、校验、加载引擎运行时。
#include "engine.h" // 必须在 launch.h 之前：ResolvedLaunch 使用了 EngineManifest
#include "launch.h"
#include "pe.h"
#include "process.h"
#include "../core/pathutil.h"

#include <algorithm>
#include <vector>

namespace krkr {
namespace {

bool FailLaunch(std::wstring* error, const std::wstring& message) {
    if (error) *error = message;
    return false;
}

bool HasDriveSpec(const std::wstring& p) {
    if (p.size() < 2) return false;
    const wchar_t c = p[0];
    return ((c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z')) && p[1] == L':';
}

bool IsAbsoluteFSPath(const std::wstring& p) {
    if (p.empty()) return false;
    if (p[0] == L'\\' || p[0] == L'/') return true;
    return HasDriveSpec(p) && p.size() >= 3 && (p[2] == L'\\' || p[2] == L'/');
}

bool IsSpaceChar(wchar_t c) {
    return c == L' ' || c == L'\t' || c == L'\r' || c == L'\n';
}

// 将相对路径 rel 解析到 base 内；不允许盘符、绝对路径或 ".." 逃逸。
bool ResolveUnderBase(const std::wstring& base, const std::wstring& rel, std::wstring* out) {
    if (rel.empty()) return false;
    if (IsAbsoluteFSPath(rel) || HasDriveSpec(rel)) return false;
    const std::wstring normalizedRel = ReplaceAll(rel, L"/", L"\\");
    const std::wstring joined = NormalizePath(JoinPath(base, normalizedRel));
    if (!IsSubPath(base, joined)) return false;
    *out = joined;
    return true;
}

std::wstring Win32ErrorText(DWORD e) {
    LPWSTR buffer = nullptr;
    const DWORD n = FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
                                       FORMAT_MESSAGE_IGNORE_INSERTS,
                                   nullptr, e, MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
                                   reinterpret_cast<LPWSTR>(&buffer), 0, nullptr);
    std::wstring text;
    if (n > 0 && buffer) {
        text.assign(buffer, n);
        LocalFree(buffer);
        text = Trim(text);
    }
    if (text.empty()) text = Format(L"错误 %lu", static_cast<unsigned long>(e));
    return text;
}

} // namespace

std::vector<std::wstring> SplitArgumentString(const std::wstring& s) {
    std::vector<std::wstring> args;
    size_t i = 0;
    const size_t n = s.size();
    while (i < n) {
        while (i < n && IsSpaceChar(s[i])) ++i;
        if (i >= n) break;
        std::wstring arg;
        bool inQuotes = false;
        while (i < n) {
            const wchar_t c = s[i];
            if (!inQuotes && IsSpaceChar(c)) break;
            if (c == L'\\') {
                size_t backslashes = 0;
                while (i < n && s[i] == L'\\') {
                    ++backslashes;
                    ++i;
                }
                if (i < n && s[i] == L'"') {
                    arg.append(backslashes / 2, L'\\');
                    if ((backslashes % 2) == 1) {
                        arg.push_back(L'"');
                        ++i;
                    } else {
                        inQuotes = !inQuotes;
                        ++i;
                    }
                } else {
                    arg.append(backslashes, L'\\');
                }
                continue;
            }
            if (c == L'"') {
                inQuotes = !inQuotes;
                ++i;
                continue;
            }
            arg.push_back(c);
            ++i;
        }
        args.push_back(arg);
    }
    return args;
}

std::wstring JoinArguments(const std::vector<std::wstring>& args) {
    std::wstring result;
    for (size_t i = 0; i < args.size(); ++i) {
        if (i > 0) result.push_back(L' ');
        result += QuoteArg(args[i]);
    }
    return result;
}

bool ResolveLoaderPaths(const LoaderConfig& config, const std::wstring& configBaseDir,
                        const std::wstring& launcherDir, ResolvedLaunch* out, std::wstring* error,
                        bool loaderIs64) {
    if (error) error->clear();
    if (!out) return FailLaunch(error, L"内部错误：ResolvedLaunch 为空");
    *out = ResolvedLaunch();

    const std::wstring base = NormalizePath(configBaseDir.empty() ? launcherDir : configBaseDir);
    const std::wstring launcher = NormalizePath(launcherDir);

    // game_root
    std::wstring gameRoot;
    {
        const std::wstring& raw = config.gameRoot;
        if (raw.empty() || raw == L".") {
            gameRoot = NormalizePath(JoinPath(base, L"."));
        } else if (IsAbsoluteFSPath(raw)) {
            gameRoot = NormalizePath(raw);
        } else {
            if (HasDriveSpec(raw)) {
                return FailLaunch(error, Format(L"game_root 路径无效：%s", raw.c_str()));
            }
            gameRoot = NormalizePath(JoinPath(base, ReplaceAll(raw, L"/", L"\\")));
        }
    }
    if (!DirectoryExists(gameRoot)) {
        return FailLaunch(error, Format(L"找不到游戏目录：%s", gameRoot.c_str()));
    }

    // main_xp3
    std::wstring mainXp3;
    if (!config.mainXp3.empty()) {
        if (IsAbsoluteFSPath(config.mainXp3)) {
            mainXp3 = NormalizePath(config.mainXp3);
        } else {
            if (!ResolveUnderBase(gameRoot, config.mainXp3, &mainXp3)) {
                return FailLaunch(error, Format(L"main_xp3 必须是游戏目录内的相对路径：%s",
                                                config.mainXp3.c_str()));
            }
        }
        if (!FileExists(mainXp3)) {
            return FailLaunch(error, Format(L"找不到主 XP3 文件：%s", mainXp3.c_str()));
        }
    }

    // tjs_entry
    std::wstring tjsPath;
    const std::wstring kind = ToLower(config.tjsEntry.kind);
    if (kind.empty()) {
        // 不使用 TJS 入口。
    } else if (kind == L"file") {
        const std::wstring& rel = config.tjsEntry.path;
        if (rel.empty()) return FailLaunch(error, L"tjs_entry.path 不能为空（kind=file）");
        if (IsAbsoluteFSPath(rel)) {
            return FailLaunch(error, Format(L"tjs_entry.path 必须是游戏目录内的相对路径：%s",
                                            rel.c_str()));
        }
        std::wstring full;
        if (!ResolveUnderBase(gameRoot, rel, &full)) {
            return FailLaunch(error, Format(L"tjs_entry.path 超出游戏目录：%s", rel.c_str()));
        }
        if (!FileExists(full)) {
            return FailLaunch(error, Format(L"找不到 TJS 入口文件：%s", full.c_str()));
        }
        tjsPath = full;
    } else if (kind == L"xp3") {
        if (config.tjsEntry.entry.empty()) {
            return FailLaunch(error, L"tjs_entry.entry 不能为空（kind=xp3）");
        }
        const std::wstring& archive = config.tjsEntry.archive;
        if (archive.empty()) {
            // 未单独指定归档时回退到 main_xp3。
            if (mainXp3.empty()) {
                return FailLaunch(error, L"tjs_entry.archive 为空且未指定 main_xp3，无法解析 XP3 入口");
            }
            tjsPath = mainXp3;
        } else if (IsAbsoluteFSPath(archive)) {
            tjsPath = NormalizePath(archive);
            if (!FileExists(tjsPath)) {
                return FailLaunch(error, Format(L"找不到 TJS 入口所在的 XP3 归档：%s", tjsPath.c_str()));
            }
        } else {
            std::wstring full;
            if (!ResolveUnderBase(gameRoot, archive, &full)) {
                return FailLaunch(error, Format(L"tjs_entry.archive 超出游戏目录：%s", archive.c_str()));
            }
            if (!FileExists(full)) {
                return FailLaunch(error, Format(L"找不到 TJS 入口所在的 XP3 归档：%s", full.c_str()));
            }
            tjsPath = full;
        }
    } else {
        return FailLaunch(error, Format(L"不支持的 tjs_entry.kind：%s（仅支持 xp3 或 file）",
                                        config.tjsEntry.kind.c_str()));
    }

    // work_dir
    std::wstring workDir;
    if (config.workDir.empty()) {
        workDir = gameRoot;
    } else {
        if (IsAbsoluteFSPath(config.workDir)) {
            return FailLaunch(error, Format(L"work_dir 必须是游戏目录内的相对路径：%s",
                                            config.workDir.c_str()));
        }
        std::wstring full;
        if (!ResolveUnderBase(gameRoot, config.workDir, &full)) {
            return FailLaunch(error, L"work_dir 必须在游戏目录内");
        }
        if (!DirectoryExists(full)) {
            return FailLaunch(error, Format(L"找不到工作目录：%s", full.c_str()));
        }
        workDir = full;
    }

    // engine_id 与引擎运行时校验
    if (config.engineId.empty()) return FailLaunch(error, L"engine_id 不能为空");
    std::wstring engineDir;
    std::wstring engineError;
    if (!ResolveEngineDirectory(launcher, config.engineId, &engineDir, &engineError)) {
        if (error) *error = engineError;
        return false;
    }
    std::wstring manifestError;
    EngineManifest manifest;
    if (!LoadEngineManifest(JoinPath(engineDir, L"engine.json"), &manifest, &manifestError)) {
        if (error) *error = manifestError;
        return false;
    }
    if (manifest.id != config.engineId) {
        return FailLaunch(error, Format(L"engine.json 的 id（%s）与配置的 engine_id（%s）不一致",
                                        manifest.id.c_str(), config.engineId.c_str()));
    }
    const std::wstring engineEntry = JoinPath(engineDir, manifest.entry);
    if (!FileExists(engineEntry)) {
        return FailLaunch(error, Format(L"找不到引擎入口文件：%s", engineEntry.c_str()));
    }
    for (const auto& rel : manifest.requiredFiles) {
        const std::wstring full = JoinPath(engineDir, rel);
        if (!FileExists(full)) {
            return FailLaunch(error, Format(L"引擎运行时缺少文件：%s", rel.c_str()));
        }
    }
    if (manifest.kind == L"dll") {
        PeInfo info;
        std::wstring peError;
        if (!ReadPeInfo(engineEntry, &info, &peError)) {
            return FailLaunch(error, L"无法读取引擎 DLL 的文件头：" +
                                         (peError.empty() ? engineEntry : peError));
        }
        const bool self64 = loaderIs64;
        if (info.is64 != self64) {
            return FailLaunch(error,
                              Format(L"DLL 引擎位数与 KrkrLoad 不一致（DLL 为 %s，KrkrLoad 为 %s）",
                                     info.is64 ? L"64 位" : L"32 位",
                                     self64 ? L"64 位" : L"32 位"));
        }
    } else if (manifest.kind != L"host") {
        return FailLaunch(error, Format(L"不支持的引擎类型：%s", manifest.kind.c_str()));
    }

    out->launcherDir = launcher;
    out->configBaseDir = base;
    out->gameRoot = gameRoot;
    out->mainXp3 = mainXp3;
    out->workDir = workDir;
    out->engineDir = engineDir;
    out->engineEntry = engineEntry;
    out->tjsPath = tjsPath;
    out->config = config;
    out->manifest = manifest;
    return true;
}

int RunEngine(const LoaderConfig& config, const std::wstring& configBaseDir,
              const std::wstring& launcherDir, const std::wstring& extraArgs,
              std::wstring* error, bool* cancelledElevation) {
    if (error) error->clear();
    if (cancelledElevation) *cancelledElevation = false;

    ResolvedLaunch r;
    std::wstring err;
    if (!ResolveLoaderPaths(config, configBaseDir, launcherDir, &r, &err)) {
        if (error) *error = err;
        return -1;
    }

    // dll_dirs：相对 game_root 转绝对并去重。
    std::vector<std::wstring> dllDirsAbs;
    {
        std::vector<std::wstring> keys;
        for (const auto& raw : r.config.dllDirs) {
            if (raw.empty()) continue;
            std::wstring abs;
            if (IsAbsoluteFSPath(raw)) {
                abs = NormalizePath(raw);
            } else {
                abs = NormalizePath(JoinPath(r.gameRoot, ReplaceAll(raw, L"/", L"\\")));
            }
            const std::wstring key = ToLower(abs);
            bool duplicate = false;
            for (const auto& k : keys) {
                if (k == key) {
                    duplicate = true;
                    break;
                }
            }
            if (duplicate) continue;
            keys.push_back(key);
            dllDirsAbs.push_back(abs);
        }
    }
    std::wstring dllDirsJoined;
    for (size_t i = 0; i < dllDirsAbs.size(); ++i) {
        if (i > 0) dllDirsJoined.push_back(L';');
        dllDirsJoined += dllDirsAbs[i];
    }

    const std::wstring kind = ToLower(r.config.tjsEntry.kind);
    const std::wstring tjsEntry = (kind == L"xp3") ? r.config.tjsEntry.entry : std::wstring();

    // 额外游戏参数 = 配置中的默认附加参数 + 命令行追加参数。
    std::vector<std::wstring> allExtra;
    for (const auto& a : r.config.arguments) allExtra.push_back(a);
    for (const auto& a : SplitArgumentString(extraArgs)) allExtra.push_back(a);

    if (r.manifest.kind == L"dll") {
        const std::wstring extraString = JoinArguments(allExtra);
        HMODULE module = LoadLibraryExW(r.engineEntry.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        if (!module) {
            const DWORD e = GetLastError();
            if (error) {
                *error = Format(L"引擎运行时加载失败：%s（Win32 错误 %lu）", Win32ErrorText(e).c_str(),
                                static_cast<unsigned long>(e));
            }
            return -1;
        }
        const std::string exportName = WideToUtf8(r.manifest.exportName);
        FARPROC proc = GetProcAddress(module, exportName.c_str());
        if (!proc) {
            const DWORD e = GetLastError();
            FreeLibrary(module);
            if (error) {
                *error = Format(L"引擎运行时缺少导出函数：%s（Win32 错误 %lu）",
                                r.manifest.exportName.c_str(), static_cast<unsigned long>(e));
            }
            return -1;
        }
        using EngineStartFn = int(__cdecl*)(const wchar_t*, const wchar_t*, const wchar_t*,
                                            const wchar_t*, const wchar_t*, const wchar_t*,
                                            const wchar_t*, const wchar_t*);
        EngineStartFn fn = reinterpret_cast<EngineStartFn>(proc);
        const int rc = fn(r.gameRoot.c_str(), r.mainXp3.c_str(), kind.c_str(), r.tjsPath.c_str(),
                          tjsEntry.c_str(), r.workDir.c_str(), extraString.c_str(),
                          dllDirsJoined.c_str());
        FreeLibrary(module);
        return rc;
    }

    // 独立宿主 exe。
    const bool rawMode = (r.manifest.argumentMode == L"raw");
    std::vector<std::wstring> args;
    if (!rawMode) {
        args.push_back(L"--game-root");
        args.push_back(r.gameRoot);
        args.push_back(L"--main-xp3");
        args.push_back(r.mainXp3);
        args.push_back(L"--tjs-kind");
        args.push_back(kind);
        args.push_back(L"--tjs-path");
        args.push_back(r.tjsPath);
        args.push_back(L"--tjs-entry");
        args.push_back(tjsEntry);
        args.push_back(L"--work-dir");
        args.push_back(r.workDir);
        args.push_back(L"--dll-dirs");
        args.push_back(dllDirsJoined);
    }

    for (const auto& tmpl : r.manifest.defaultArguments) {
        std::wstring a = tmpl;
        a = ReplaceAll(a, L"{game_root}", r.gameRoot);
        a = ReplaceAll(a, L"{main_xp3}", r.mainXp3);
        a = ReplaceAll(a, L"{tjs_kind}", kind);
        a = ReplaceAll(a, L"{tjs_path}", r.tjsPath);
        a = ReplaceAll(a, L"{tjs_entry}", tjsEntry);
        a = ReplaceAll(a, L"{work_dir}", r.workDir);
        a = ReplaceAll(a, L"{dll_dirs}", dllDirsJoined);
        args.push_back(a);
    }
    if (!allExtra.empty()) {
        if (!rawMode) args.push_back(L"--");
        for (const auto& a : allExtra) args.push_back(a);
    }

    std::vector<std::wstring> prependDirs;
    AppendPathDirectories(prependDirs, r.engineDir);
    AppendPathDirectories(prependDirs, r.gameRoot);
    for (const auto& d : dllDirsAbs) AppendPathDirectories(prependDirs, d);

    ProcessLaunchResult pr = LaunchProcess(r.engineEntry, r.workDir, args, prependDirs, true, false,
                                           false);
    if (pr.ok) return static_cast<int>(pr.exitCode);

    if (pr.elevationRequired) {
        if (ToLower(r.config.elevate) == L"never") {
            if (error) *error = L"引擎需要管理员权限，但配置禁止提权（elevate=never）";
            return -1;
        }
        ProcessLaunchResult elevated = LaunchElevated(r.engineEntry, r.workDir, args);
        if (!elevated.ok) {
            if (elevated.lastError == ERROR_CANCELLED) {
                if (cancelledElevation) *cancelledElevation = true;
                if (error) *error = L"已取消管理员权限请求";
                return -1;
            }
            if (error) {
                *error = Format(L"请求管理员权限失败（Win32 错误 %lu）：%s",
                                static_cast<unsigned long>(elevated.lastError),
                                Win32ErrorText(elevated.lastError).c_str());
            }
            return -1;
        }
        return static_cast<int>(elevated.exitCode);
    }

    if (error) {
        *error = Format(L"启动引擎运行时失败（Win32 错误 %lu）：%s",
                        static_cast<unsigned long>(pr.lastError),
                        Win32ErrorText(pr.lastError).c_str());
    }
    return -1;
}

} // namespace krkr
