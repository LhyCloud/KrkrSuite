// KrkrTool 生成/更新启动器：复制模板、写资源、复制引擎运行时与依赖、校验、回滚。
#include "launcher_builder.h"
#include "engine.h"
#include "pe.h"
#include "resources.h"
#include "../core/pathutil.h"
#include "../ui/image.h"

#include <algorithm>
#include <map>
#include <set>
#include <vector>

namespace krkr {
namespace {

bool FailBuild(std::wstring* error, const std::wstring& message) {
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

bool ContainsIllegalFileNameChar(wchar_t c) {
    return c == L'<' || c == L'>' || c == L':' || c == L'"' || c == L'/' || c == L'\\' ||
           c == L'|' || c == L'?' || c == L'*';
}

// 系统 DLL 白名单（去扩展名后比较，不区分大小写）。
bool IsSystemDll(const std::wstring& dllName) {
    const std::wstring base = ToLower(PathStem(dllName));
    static const wchar_t* const kExact[] = {
        L"kernel32", L"user32", L"gdi32", L"advapi32", L"shell32", L"shlwapi", L"ole32",
        L"oleaut32", L"comdlg32", L"comctl32", L"ws2_32", L"wsock32", L"winmm", L"version",
        L"uxtheme", L"dwmapi", L"imm32", L"rpcrt4", L"msimg32", L"dsound", L"d3d9", L"d3d10",
        L"d3d11", L"d3d12", L"dxgi", L"opengl32", L"winspool", L"psapi", L"dbghelp", L"setupapi",
        L"cfgmgr32", L"crypt32", L"winhttp", L"bcrypt", L"ntdll", L"msvcrt", L"ucrtbase",
        L"d2d1", L"dwrite", L"windowscodecs", L"wintrust", L"sspicli", L"secur32", L"netapi32",
        L"mpr", L"iphlpapi", L"wininet", L"urlmon", L"oledlg", L"gdiplus", L"ddraw", L"dinput8",
        L"wldap32", L"msacm32", L"avrt", L"mfplat", L"mfreadwrite", L"mfuuid", L"normaliz",
        L"propsys", L"userenv", L"wer", L"dcomp", L"msdmo", L"quartz", L"wdmaud", L"mmdevapi",
        L"audiodev",
    };
    for (const wchar_t* name : kExact) {
        if (base == name) return true;
    }
    static const wchar_t* const kPrefixes[] = {L"d3dx9", L"msvcp", L"vcruntime", L"api-ms-",
                                               L"xinput"};
    for (const wchar_t* prefix : kPrefixes) {
        if (StartsWith(base, prefix)) return true;
    }
    return false;
}

std::wstring FindFileInDirIgnoreCase(const std::wstring& dir, const std::wstring& fileName) {
    if (dir.empty() || fileName.empty()) return std::wstring();
    const std::wstring direct = JoinPath(dir, fileName);
    if (FileExists(direct)) return direct;
    const std::wstring pattern = JoinPath(dir, L"*");
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW(pattern.c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return std::wstring();
    std::wstring found;
    const std::wstring target = ToLower(fileName);
    do {
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) continue;
        if (ToLower(fd.cFileName) == target) {
            found = JoinPath(dir, fd.cFileName);
            break;
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return found;
}

bool EnsureParentDirsTracked(const std::wstring& filePath, std::vector<std::wstring>* createdDirs,
                             std::wstring* error) {
    std::wstring parent = PathDirName(filePath);
    if (parent.empty()) return true;
    std::vector<std::wstring> missing;
    std::wstring cur = parent;
    while (!cur.empty() && !DirectoryExists(cur)) {
        missing.push_back(cur);
        const std::wstring up = PathDirName(cur);
        if (up.empty() || up == cur) break;
        cur = up;
    }
    for (auto it = missing.rbegin(); it != missing.rend(); ++it) {
        if (DirectoryExists(*it)) continue;
        if (CreateDirectoryW(it->c_str(), nullptr)) {
            if (createdDirs) createdDirs->push_back(*it);
        } else {
            const DWORD e = GetLastError();
            if (e != ERROR_ALREADY_EXISTS) {
                return FailBuild(error, Format(L"无法创建目录：%s（Win32 错误 %lu）", it->c_str(),
                                               static_cast<unsigned long>(e)));
            }
        }
    }
    return true;
}

struct CopyJob {
    std::wstring src;
    std::wstring dst;
    uint64_t size = 0;
};

struct BuildTransaction {
    std::wstring tempLauncher;
    std::wstring target;
    std::wstring backupPath;
    bool backupActive = false;
    bool committed = false;
    std::vector<std::wstring> createdFiles;
    std::vector<std::wstring> createdDirs;

    ~BuildTransaction() {
        if (!committed) Rollback();
    }

    void Rollback() {
        if (!tempLauncher.empty()) DeleteFileW(tempLauncher.c_str());
        for (auto it = createdFiles.rbegin(); it != createdFiles.rend(); ++it) {
            DeleteFileW(it->c_str());
        }
        for (auto it = createdDirs.rbegin(); it != createdDirs.rend(); ++it) {
            RemoveDirectoryW(it->c_str());
        }
        if (backupActive && !backupPath.empty() && FileExists(backupPath)) {
            MoveFileExW(backupPath.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING);
        }
    }
};

} // namespace

bool ValidateLauncherFileName(const std::wstring& name, std::wstring* outName,
                              std::wstring* error) {
    if (error) error->clear();
    if (outName) outName->clear();

    std::wstring s = Trim(name);
    // Windows 不允许文件名以点或空格结尾。
    while (!s.empty() && (s.back() == L'.' || s.back() == L' ')) s.pop_back();
    if (s.empty()) return FailBuild(error, L"启动器文件名不能为空");

    for (wchar_t c : s) {
        if (ContainsIllegalFileNameChar(c)) {
            return FailBuild(error, L"启动器文件名包含非法字符（<>:\"/\\|?*）");
        }
        if (c < 0x20) return FailBuild(error, L"启动器文件名包含控制字符");
    }
    bool onlyDots = true;
    for (wchar_t c : s) {
        if (c != L'.') {
            onlyDots = false;
            break;
        }
    }
    if (onlyDots) return FailBuild(error, L"启动器文件名不能只由点组成");

    std::wstring base = s;
    const size_t dot = base.find(L'.');
    if (dot != std::wstring::npos) base = base.substr(0, dot);
    base = ToUpper(Trim(base));
    static const wchar_t* const kReserved[] = {
        L"CON", L"PRN", L"AUX", L"NUL", L"COM1", L"COM2", L"COM3", L"COM4", L"COM5",
        L"COM6", L"COM7", L"COM8", L"COM9", L"LPT1", L"LPT2", L"LPT3", L"LPT4",
        L"LPT5", L"LPT6", L"LPT7", L"LPT8", L"LPT9",
    };
    for (const wchar_t* reserved : kReserved) {
        if (base == reserved) {
            return FailBuild(error, Format(L"启动器文件名不能使用系统保留设备名：%s", s.c_str()));
        }
    }

    if (!EndsWith(ToLower(s), L".exe")) s += L".exe";
    if (s.size() > 200) return FailBuild(error, L"启动器文件名过长（最多 200 个字符）");

    if (outName) *outName = s;
    return true;
}

std::vector<DependencyItem> CollectLauncherDependencies(const LoaderConfig& config,
                                                        const std::wstring& releaseDir,
                                                        std::wstring* error) {
    if (error) error->clear();
    std::vector<DependencyItem> items;

    std::wstring engineDir;
    std::wstring resolveError;
    if (!ResolveEngineDirectory(releaseDir, config.engineId, &engineDir, &resolveError)) {
        if (error) *error = resolveError;
        return items;
    }
    EngineManifest manifest;
    std::wstring manifestError;
    if (!LoadEngineManifest(JoinPath(engineDir, L"engine.json"), &manifest, &manifestError)) {
        if (error) *error = manifestError;
        return items;
    }

    // 1) 引擎运行时全部文件。
    struct RelFile {
        std::wstring rel;
        std::wstring full;
    };
    std::vector<RelFile> engineFiles;
    for (const auto& full : ListDirectory(engineDir, true)) {
        if (DirectoryExists(full)) continue;
        std::wstring rel = RelativePath(engineDir, full);
        if (rel.empty()) rel = PathFileName(full);
        if (rel.empty()) continue;
        rel = ReplaceAll(rel, L"/", L"\\");
        engineFiles.push_back({rel, full});
    }
    std::sort(engineFiles.begin(), engineFiles.end(), [](const RelFile& a, const RelFile& b) {
        return ToLower(a.rel) < ToLower(b.rel);
    });
    for (const auto& rf : engineFiles) {
        DependencyItem item;
        item.name = rf.rel;
        item.sourcePath = rf.full;
        item.category = L"引擎运行时";
        const uint64_t size = FileSize(rf.full);
        item.size = (size == UINT64_MAX) ? 0 : size;
        item.copy = true;
        item.targetRel = L"engines\\" + config.engineId + L"\\" + rf.rel;
        items.push_back(std::move(item));
    }

    // 2) 引擎入口的非系统导入 DLL。
    const std::wstring entryPath = JoinPath(engineDir, manifest.entry);
    PeInfo pe;
    std::wstring peError;
    std::vector<std::wstring> importNames;
    if (ReadPeInfo(entryPath, &pe, &peError)) {
        importNames.insert(importNames.end(), pe.imports.begin(), pe.imports.end());
        importNames.insert(importNames.end(), pe.delayImports.begin(), pe.delayImports.end());
    }

    const std::wstring releaseRoot = NormalizePath(releaseDir);
    std::set<std::wstring> seen;
    for (const auto& dll : importNames) {
        const std::wstring key = ToLower(dll);
        if (!seen.insert(key).second) continue;
        if (IsSystemDll(dll)) continue;

        std::wstring found = FindFileInDirIgnoreCase(engineDir, dll);
        if (found.empty()) found = FindFileInDirIgnoreCase(releaseRoot, dll);

        DependencyItem item;
        item.name = dll;
        if (!found.empty()) {
            item.sourcePath = NormalizePath(found);
            item.category = L"外部 DLL（来自 Release）";
            const uint64_t size = FileSize(found);
            item.size = (size == UINT64_MAX) ? 0 : size;
            item.copy = true;
            item.targetRel = PathFileName(found);
        } else {
            item.sourcePath.clear();
            item.category = L"外部 DLL（缺失）";
            item.size = 0;
            item.copy = false;
            item.targetRel = dll;
        }
        items.push_back(std::move(item));
    }
    return items;
}

bool BuildGeneratedLauncher(const LauncherBuildRequest& request, LauncherBuildResult* result,
                            const std::function<void(int, const std::wstring&)>& progress,
                            const std::atomic<bool>* cancel, std::wstring* error) {
    if (error) error->clear();
    if (result) *result = LauncherBuildResult();

    auto fail = [&](const std::wstring& message) -> bool {
        if (error) *error = message;
        return false;
    };
    auto isCancelled = [&]() -> bool { return cancel != nullptr && cancel->load(); };
    auto report = [&](int percent, const std::wstring& text) {
        if (progress) progress(percent, text);
    };

    report(0, L"准备生成启动器");

    // ---------------- 校验 ----------------
    if (request.gameRoot.empty()) return fail(L"游戏目录为空");
    const std::wstring gameRoot = NormalizePath(request.gameRoot);
    if (!DirectoryExists(gameRoot)) return fail(Format(L"找不到游戏目录：%s", gameRoot.c_str()));
    if (isCancelled()) return fail(L"已取消");

    std::wstring outName;
    if (!ValidateLauncherFileName(request.outputFileName, &outName, error)) return false;

    std::wstring templatePath =
        request.krkrLoadPath.empty() ? JoinPath(request.releaseDir, L"KrkrLoad.exe")
                                     : request.krkrLoadPath;
    templatePath = NormalizePath(templatePath);
    if (!FileExists(templatePath)) {
        return fail(Format(L"找不到 KrkrLoad 模板：%s", templatePath.c_str()));
    }
    if (IsGeneratedLauncherResource(templatePath)) {
        return fail(L"KrkrLoad 模板异常：看起来是已生成启动器");
    }

    const std::wstring target = NormalizePath(JoinPath(gameRoot, outName));
    if (ToLower(target) == ToLower(templatePath)) {
        return fail(L"目标文件与 KrkrLoad 模板相同，已拒绝覆盖");
    }
    if (DirectoryExists(target)) {
        return fail(Format(L"目标路径是一个目录：%s", target.c_str()));
    }
    if (FileExists(target)) {
        if (!request.allowOverwriteGenerated) {
            return fail(Format(L"目标文件已存在：%s", target.c_str()));
        }
        if (!IsGeneratedLauncherResource(target)) {
            return fail(L"目标文件已存在且不是本工具生成的启动器，已拒绝覆盖：" + target);
        }
    }

    // main_xp3 校验：只能为空或游戏目录内的相对路径，且不穿透。
    if (!request.config.mainXp3.empty()) {
        const std::wstring& rawMain = request.config.mainXp3;
        if (IsAbsoluteFSPath(rawMain) || HasDriveSpec(rawMain)) {
            return fail(Format(L"main_xp3 必须是游戏目录内的相对路径：%s", rawMain.c_str()));
        }
        const std::wstring fullMain =
            NormalizePath(JoinPath(gameRoot, ReplaceAll(rawMain, L"/", L"\\")));
        if (!IsSubPath(gameRoot, fullMain)) {
            return fail(Format(L"main_xp3 超出游戏目录：%s", rawMain.c_str()));
        }
        if (ToLower(fullMain) == ToLower(target)) {
            return fail(L"目标文件与 main_xp3 冲突，已拒绝覆盖：" + target);
        }
    }

    // 引擎运行时校验。
    std::wstring engineDir;
    std::wstring engineError;
    if (!ResolveEngineDirectory(request.releaseDir, request.config.engineId, &engineDir,
                                &engineError)) {
        if (error) *error = engineError;
        return false;
    }
    EngineManifest manifest;
    std::wstring manifestError;
    if (!LoadEngineManifest(JoinPath(engineDir, L"engine.json"), &manifest, &manifestError)) {
        if (error) *error = manifestError;
        return false;
    }
    const std::wstring engineEntry = JoinPath(engineDir, manifest.entry);
    if (!FileExists(engineEntry)) {
        return fail(Format(L"找不到引擎入口文件：%s", engineEntry.c_str()));
    }
    for (const auto& rel : manifest.requiredFiles) {
        if (!FileExists(JoinPath(engineDir, rel))) {
            return fail(Format(L"引擎运行时缺少文件：%s", rel.c_str()));
        }
    }
    if (manifest.kind == L"dll") {
        PeInfo tplInfo;
        PeInfo dllInfo;
        std::wstring peError;
        if (!ReadPeInfo(templatePath, &tplInfo, &peError)) {
            return fail(L"无法读取 KrkrLoad 模板的文件头：" +
                        (peError.empty() ? templatePath : peError));
        }
        if (!ReadPeInfo(engineEntry, &dllInfo, &peError)) {
            return fail(L"无法读取引擎 DLL 的文件头：" +
                        (peError.empty() ? engineEntry : peError));
        }
        if (tplInfo.is64 != dllInfo.is64) {
            // 32 位 DLL 引擎自动改用同目录的 KrkrLoad32.exe；64 位 DLL 用 KrkrLoad.exe。
            const std::wstring altPath = JoinPath(
                PathDirName(templatePath), dllInfo.is64 ? L"KrkrLoad.exe" : L"KrkrLoad32.exe");
            if (FileExists(altPath) && ToLower(altPath) != ToLower(templatePath)) {
                if (IsGeneratedLauncherResource(altPath)) {
                    return fail(L"KrkrLoad 模板异常：看起来是已生成启动器");
                }
                templatePath = NormalizePath(altPath);
                if (!ReadPeInfo(templatePath, &tplInfo, &peError)) {
                    return fail(L"无法读取 KrkrLoad 模板的文件头：" +
                                (peError.empty() ? templatePath : peError));
                }
            }
        }
        if (tplInfo.is64 != dllInfo.is64) {
            return fail(Format(L"引擎 DLL 为 %s，但找不到匹配位数的 KrkrLoad 模板（%s）",
                               dllInfo.is64 ? L"64 位" : L"32 位",
                               (dllInfo.is64 ? L"KrkrLoad.exe" : L"KrkrLoad32.exe")));
        }
    } else if (manifest.kind != L"host") {
        return fail(Format(L"不支持的引擎类型：%s", manifest.kind.c_str()));
    }
    if (isCancelled()) return fail(L"已取消");

    // ---------------- 准备内嵌配置 ----------------
    LoaderConfig cfg = request.config;
    cfg.schema = 1;
    cfg.gameRoot = L".";
    if (cfg.title.empty()) cfg.title = request.title;
    cfg.showSplash = request.showSplash;
    cfg.elevate = (ToLower(cfg.elevate) == L"never") ? L"never" : L"auto";

    const std::string configJson = SerializeLoaderConfig(cfg);
    if (configJson.empty()) return fail(L"无法序列化启动器配置");
    if (configJson.size() > 1024 * 1024) return fail(L"启动器配置超过 1 MB 大小上限");

    const std::wstring pid = std::to_wstring(GetCurrentProcessId());
    // 启动器图标资源中的 PNG 图标最大支持 256x256。游戏缓存图标可能更大
    // （例如 363x363 的 Logo），这里按比例缩小后再交给资源写入。
    std::wstring preparedIconPath;
    struct TemporaryIcon {
        std::wstring path;
        ~TemporaryIcon() {
            if (!path.empty()) DeleteFileW(path.c_str());
        }
    } temporaryIcon;
    if (!request.iconSource.empty()) {
        const std::wstring source = NormalizePath(request.iconSource);
        if (ToLower(PathExtension(source)) == L".png") {
            SimpleImage icon;
            if (DecodeImageFileToBgra(source, &icon) &&
                (icon.width > 256 || icon.height > 256)) {
                SimpleImage scaled;
                if (ResizeImageToMaxSide(icon, 256, &scaled) && scaled.width > 0 && scaled.height > 0) {
                    // 临时文件放在游戏目录内：构建流程本就需要该目录写权限，
                    // 且沙箱/受限环境下 %TEMP% 可能不可写。
                    const std::wstring tempIcon =
                        JoinPath(gameRoot, L".krkrs-icon-" + pid + L"-" +
                                               std::to_wstring(GetTickCount64()) + L".png");
                    if (SaveBgraToPngFile(tempIcon, scaled.width, scaled.height, scaled.bgra)) {
                        preparedIconPath = tempIcon;
                        temporaryIcon.path = tempIcon;
                    }
                }
            }
        }
    }

    LauncherResourceOptions options;
    options.iconPath = !preparedIconPath.empty()
                           ? preparedIconPath
                           : (request.iconSource.empty() ? std::wstring()
                                                         : NormalizePath(request.iconSource));
    options.title = cfg.title;
    options.version = kAppVersion;
    options.configJson = configJson;
    options.originalFilename = outName;

    const std::wstring tempLauncher = JoinPath(gameRoot, outName + L".tmp-" + pid + L".krkrs");
    const uint64_t templateSize = FileSize(templatePath);

    // ---------------- 复制计划 ----------------
    std::vector<CopyJob> engineJobs;
    std::vector<CopyJob> extraJobs;
    std::map<std::wstring, std::wstring> jobByDst;

    auto registerJob = [&](const std::wstring& src, const std::wstring& dst, uint64_t size,
                           std::vector<CopyJob>* list, const wchar_t* category) -> bool {
        const std::wstring key = ToLower(dst);
        if (key == ToLower(target) || key == ToLower(tempLauncher)) {
            return FailBuild(error, Format(L"复制计划与生成的启动器同名（%s）：%s", category,
                                           dst.c_str()));
        }
        const auto it = jobByDst.find(key);
        if (it != jobByDst.end()) {
            if (ToLower(it->second) == ToLower(src)) return true; // 同一文件的重复项跳过
            return FailBuild(error, Format(L"复制计划存在重复目标：%s", dst.c_str()));
        }
        jobByDst.emplace(key, src);
        CopyJob job;
        job.src = src;
        job.dst = dst;
        job.size = size;
        list->push_back(std::move(job));
        return true;
    };

    // 引擎运行时文件 -> engines\<id>\...
    {
        const std::vector<std::wstring> files = ListDirectory(engineDir, true);
        struct RelFile {
            std::wstring rel;
            std::wstring full;
        };
        std::vector<RelFile> relFiles;
        for (const auto& full : files) {
            if (DirectoryExists(full)) continue;
            std::wstring rel = RelativePath(engineDir, full);
            if (rel.empty()) rel = PathFileName(full);
            if (rel.empty()) continue;
            rel = ReplaceAll(rel, L"/", L"\\");
            relFiles.push_back({rel, full});
        }
        std::sort(relFiles.begin(), relFiles.end(),
                  [](const RelFile& a, const RelFile& b) { return ToLower(a.rel) < ToLower(b.rel); });
        for (const auto& rf : relFiles) {
            const std::wstring dstRel =
                L"engines\\" + request.config.engineId + L"\\" + rf.rel;
            const std::wstring dst = NormalizePath(JoinPath(gameRoot, dstRel));
            const uint64_t size = FileSize(rf.full);
            if (size == UINT64_MAX) {
                return fail(Format(L"无法读取引擎运行时文件：%s", rf.full.c_str()));
            }
            if (!IsSubPath(gameRoot, dst)) {
                return fail(Format(L"引擎运行时文件目标路径非法：%s", dstRel.c_str()));
            }
            if (!registerJob(rf.full, dst, size, &engineJobs, L"引擎运行时")) return false;
        }
    }

    // 额外依赖项。
    const std::wstring enginePrefix = ToLower(L"engines/" + request.config.engineId + L"/");
    auto addExtraFile = [&](const std::wstring& srcFile, const std::wstring& relForward) -> bool {
        if (StartsWith(ToLower(relForward), enginePrefix)) return true; // 引擎目录整体复制，跳过
        const std::wstring relBack = ReplaceAll(relForward, L"/", L"\\");
        const std::wstring dst = NormalizePath(JoinPath(gameRoot, relBack));
        if (!IsSubPath(gameRoot, dst)) {
            return FailBuild(error, Format(L"依赖项目标路径超出游戏目录：%s", relForward.c_str()));
        }
        const uint64_t size = FileSize(srcFile);
        if (size == UINT64_MAX) {
            return FailBuild(error, Format(L"依赖项源文件不存在：%s", srcFile.c_str()));
        }
        return registerJob(srcFile, dst, size, &extraJobs, L"外部依赖");
    };

    for (const auto& dep : request.extraDependencies) {
        if (!dep.copy || dep.sourcePath.empty()) continue;
        if (isCancelled()) return fail(L"已取消");
        const std::wstring src = NormalizePath(dep.sourcePath);
        const bool isDir = DirectoryExists(src);
        if (!isDir && !FileExists(src)) {
            return fail(Format(L"依赖项源文件不存在：%s", src.c_str()));
        }
        const std::wstring relRaw = ReplaceAll(dep.targetRel, L"\\", L"/");
        if (isDir) {
            std::wstring baseRel;
            if (relRaw.empty() || relRaw == L".") {
                baseRel.clear();
            } else {
                std::wstring normError;
                if (!NormalizeArchivePath(relRaw, &baseRel, &normError)) {
                    return fail(Format(L"依赖项目标路径非法：%s", dep.targetRel.c_str()));
                }
            }
            for (const auto& child : ListDirectory(src, true)) {
                if (DirectoryExists(child)) continue;
                std::wstring childRel = RelativePath(src, child);
                if (childRel.empty()) childRel = PathFileName(child);
                if (childRel.empty()) continue;
                childRel = ReplaceAll(childRel, L"/", L"/");
                const std::wstring relFull =
                    baseRel.empty() ? childRel : (baseRel + L"/" + childRel);
                if (!addExtraFile(child, relFull)) return false;
            }
        } else {
            std::wstring relNorm;
            std::wstring normError;
            if (!NormalizeArchivePath(relRaw, &relNorm, &normError)) {
                return fail(Format(L"依赖项目标路径非法：%s", dep.targetRel.c_str()));
            }
            if (!addExtraFile(src, relNorm)) return false;
        }
    }

    // ---------------- 生成 ----------------
    BuildTransaction tx;
    tx.tempLauncher = tempLauncher;
    tx.target = target;
    uint64_t copiedFiles = 0;
    uint64_t copiedBytes = 0;

    report(5, L"复制启动器模板");
    if (isCancelled()) return fail(L"已取消");
    if (!CopyFileW(templatePath.c_str(), tempLauncher.c_str(), FALSE)) {
        const DWORD e = GetLastError();
        return fail(Format(L"复制 KrkrLoad 模板失败（Win32 错误 %lu）：%s",
                           static_cast<unsigned long>(e), tempLauncher.c_str()));
    }
    if (isCancelled()) return fail(L"已取消");

    report(25, L"写入启动器资源");
    {
        std::wstring patchError;
        if (!PatchLauncherResources(tempLauncher, options, &patchError)) {
            return fail(L"写入启动器资源失败：" +
                        (patchError.empty() ? std::wstring(L"未知错误") : patchError));
        }
    }
    if (isCancelled()) return fail(L"已取消");

    auto runJobs = [&](const std::vector<CopyJob>& jobs) -> bool {
        for (const auto& job : jobs) {
            if (isCancelled()) return false;
            if (!EnsureParentDirsTracked(job.dst, &tx.createdDirs, error)) return false;
            if (FileExists(job.dst)) {
                const uint64_t existing = FileSize(job.dst);
                if (existing == job.size) continue; // 同大小视为同内容，跳过
                return FailBuild(error, Format(L"目标位置已有不同内容的文件：%s", job.dst.c_str()));
            }
            if (isCancelled()) return false;
            if (!CopyFileW(job.src.c_str(), job.dst.c_str(), FALSE)) {
                const DWORD e = GetLastError();
                return FailBuild(error, Format(L"复制文件失败：%s → %s（Win32 错误 %lu）",
                                               job.src.c_str(), job.dst.c_str(),
                                               static_cast<unsigned long>(e)));
            }
            tx.createdFiles.push_back(job.dst);
            ++copiedFiles;
            copiedBytes += job.size;
        }
        return true;
    };

    report(45, L"复制引擎运行时");
    if (!runJobs(engineJobs)) {
        if (isCancelled()) return fail(L"已取消");
        return false;
    }
    if (isCancelled()) return fail(L"已取消");

    report(70, L"复制外部依赖");
    if (!runJobs(extraJobs)) {
        if (isCancelled()) return fail(L"已取消");
        return false;
    }
    if (isCancelled()) return fail(L"已取消");

    report(85, L"校验启动器");
    {
        std::string writtenJson;
        bool hasMarker = false;
        std::wstring readError;
        if (!ReadLauncherConfigResource(tempLauncher, &writtenJson, &hasMarker, &readError)) {
            return fail(L"校验生成的启动器失败：" +
                        (readError.empty() ? std::wstring(L"无法读取内嵌配置") : readError));
        }
        if (!hasMarker) return fail(L"校验生成的启动器失败：缺少生成物标记");
        LoaderConfig parsed;
        std::wstring parseError;
        if (!ParseLoaderConfig(writtenJson, &parsed, &parseError)) {
            return fail(L"校验生成的启动器失败：" +
                        (parseError.empty() ? std::wstring(L"内嵌配置无法解析") : parseError));
        }
        if (parsed.engineId != cfg.engineId) {
            return fail(L"校验生成的启动器失败：内嵌配置的 engine_id 不一致");
        }
    }
    if (isCancelled()) return fail(L"已取消");

    report(92, L"替换目标文件");
    if (FileExists(target)) {
        tx.backupPath = target + L".old-" + pid;
        if (!MoveFileExW(target.c_str(), tx.backupPath.c_str(), MOVEFILE_REPLACE_EXISTING)) {
            const DWORD e = GetLastError();
            return fail(Format(L"备份已有目标文件失败（Win32 错误 %lu）：%s",
                               static_cast<unsigned long>(e), target.c_str()));
        }
        tx.backupActive = true;
    }
    if (!MoveFileExW(tx.tempLauncher.c_str(), target.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        const DWORD e = GetLastError();
        return fail(Format(L"写入目标启动器失败（Win32 错误 %lu）：%s",
                           static_cast<unsigned long>(e), target.c_str()));
    }
    // 提交成功：不再回滚。
    tx.committed = true;
    if (tx.backupActive) {
        DeleteFileW(tx.backupPath.c_str());
        tx.backupActive = false;
    }

    if (result) {
        result->launcherPath = target;
        result->builtConfigJson = Utf8ToWide(configJson);
        result->copiedFiles = static_cast<size_t>(copiedFiles + 1);
        result->copiedBytes =
            copiedBytes + (templateSize == UINT64_MAX ? 0 : templateSize);
    }
    report(100, L"完成");
    return true;
}

} // namespace krkr
