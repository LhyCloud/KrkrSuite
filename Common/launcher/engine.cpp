// 引擎运行时清单与发现：<exeDir>\engines\<id>\engine.json。
#include "engine.h"
#include "../core/json.h"
#include "../core/pathutil.h"

#include <algorithm>

namespace krkr {
namespace {

bool FailEngine(std::wstring* error, const std::wstring& message) {
    if (error) *error = message;
    return false;
}

bool IsValidEngineId(const std::wstring& id) {
    if (id.empty() || id == L"." || id == L"..") return false;
    if (id.back() == L'.') return false;
    for (wchar_t c : id) {
        const bool ok = (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') ||
                        (c >= L'0' && c <= L'9') || c == L'_' || c == L'-' || c == L'.';
        if (!ok) return false;
    }
    return true;
}

bool IsValidExportName(const std::wstring& name) {
    if (name.empty()) return false;
    for (size_t i = 0; i < name.size(); ++i) {
        const wchar_t c = name[i];
        const bool alpha = (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') || c == L'_';
        const bool digit = (c >= L'0' && c <= L'9');
        if (i == 0 && !alpha) return false;
        if (!alpha && !digit) return false;
    }
    return true;
}

// entry 必须是引擎目录内的纯文件名。
bool IsValidEntryName(const std::wstring& name) {
    if (name.empty() || name == L"." || name == L"..") return false;
    if (name.find(L"..") != std::wstring::npos) return false;
    if (name.back() == L'.' || name.back() == L' ') return false;
    for (wchar_t c : name) {
        if (c == L'/' || c == L'\\' || c == L':') return false;
        if (c == L'<' || c == L'>' || c == L'"' || c == L'|' || c == L'?' || c == L'*') return false;
        if (c < 0x20) return false;
    }
    return true;
}

// 引擎清单中的相对路径：允许子目录，禁止绝对路径、盘符与 ".."。
bool IsValidRelativePath(const std::wstring& path) {
    if (path.empty()) return false;
    if (path[0] == L'\\' || path[0] == L'/') return false;
    if (path.find(L':') != std::wstring::npos) return false;
    size_t start = 0;
    while (start <= path.size()) {
        const size_t pos = path.find_first_of(L"\\/", start);
        const std::wstring segment =
            (pos == std::wstring::npos) ? path.substr(start) : path.substr(start, pos - start);
        if (segment.empty()) return false;
        if (segment == L"..") return false;
        for (wchar_t c : segment) {
            if (c == L'<' || c == L'>' || c == L'"' || c == L'|' || c == L'?' || c == L'*') {
                return false;
            }
            if (c < 0x20) return false;
        }
        if (pos == std::wstring::npos) break;
        start = pos + 1;
    }
    return true;
}

} // namespace

bool LoadEngineManifest(const std::wstring& manifestPath, EngineManifest* out,
                        std::wstring* error) {
    if (error) error->clear();
    if (out) *out = EngineManifest();

    std::string text;
    std::wstring readError;
    if (!ReadTextFile(manifestPath, text, 512 * 1024, &readError)) {
        std::wstring msg = L"无法读取引擎清单文件：" + manifestPath;
        if (!readError.empty()) msg += L"（" + readError + L"）";
        return FailEngine(error, msg);
    }

    JsonValue root;
    std::wstring parseError;
    if (!ParseJson(text, &root, &parseError)) {
        return FailEngine(error, L"解析引擎清单失败：" +
                                      (parseError.empty() ? std::wstring(L"JSON 格式错误") : parseError));
    }
    if (!root.IsObject()) {
        return FailEngine(error, L"engine.json 必须是一个 JSON 对象");
    }

    auto getString = [&](const wchar_t* key, std::wstring* dst) -> bool {
        const JsonValue* v = root.Find(key);
        if (!v) return true;
        if (!v->IsString()) {
            return FailEngine(error, Format(L"engine.json 的 %s 必须是字符串", key));
        }
        *dst = v->AsString();
        return true;
    };

    EngineManifest manifest;
    if (!getString(L"id", &manifest.id)) return false;
    if (!getString(L"name", &manifest.name)) return false;
    if (!getString(L"version", &manifest.version)) return false;
    if (!getString(L"description", &manifest.description)) return false;
    if (!getString(L"kind", &manifest.kind)) return false;
    if (!getString(L"entry", &manifest.entry)) return false;
    if (!getString(L"export", &manifest.exportName)) return false;
    if (!getString(L"argument_mode", &manifest.argumentMode)) return false;

    if (manifest.id.empty()) {
        return FailEngine(error, L"engine.json 缺少 id");
    }
    if (!IsValidEngineId(manifest.id)) {
        return FailEngine(error, Format(L"engine.json 的 id 非法：%s（只能包含字母、数字、下划线、点和连字符）",
                                        manifest.id.c_str()));
    }
    if (manifest.name.empty()) manifest.name = manifest.id;

    manifest.kind = ToLower(Trim(manifest.kind));
    if (manifest.kind != L"host" && manifest.kind != L"dll") {
        return FailEngine(error, L"engine.json 的 kind 必须是 host 或 dll");
    }
    manifest.argumentMode = ToLower(Trim(manifest.argumentMode));
    if (manifest.argumentMode.empty()) manifest.argumentMode = L"standard";
    if (manifest.argumentMode != L"standard" && manifest.argumentMode != L"raw") {
        return FailEngine(error, L"engine.json 的 argument_mode 必须是 standard 或 raw");
    }
    if (manifest.entry.empty()) {
        return FailEngine(error, L"engine.json 缺少 entry");
    }
    if (!IsValidEntryName(manifest.entry)) {
        return FailEngine(error, Format(L"engine.json 的 entry 必须是引擎目录内的纯文件名：%s",
                                        manifest.entry.c_str()));
    }
    manifest.exportName = Trim(manifest.exportName);
    if (manifest.exportName.empty()) manifest.exportName = L"KrkrEngineStartW";
    if (!IsValidExportName(manifest.exportName)) {
        return FailEngine(error, Format(L"engine.json 的 export 非法：%s", manifest.exportName.c_str()));
    }

    if (const JsonValue* v = root.Find(L"bits")) {
        if (!v->IsNumber()) {
            return FailEngine(error, L"engine.json 的 bits 必须是 32 或 64");
        }
        manifest.bits = static_cast<int>(v->AsInt(32));
    } else {
        manifest.bits = 32;
    }
    if (manifest.bits != 32 && manifest.bits != 64) {
        return FailEngine(error, L"engine.json 的 bits 必须是 32 或 64");
    }

    if (const JsonValue* v = root.Find(L"required_files")) {
        if (!v->IsArray()) {
            return FailEngine(error, L"engine.json 的 required_files 必须是字符串数组");
        }
        for (const JsonValue& item : v->Items()) {
            if (!item.IsString()) continue;
            const std::wstring rel = item.AsString();
            if (!IsValidRelativePath(rel)) {
                return FailEngine(error, Format(L"engine.json 的 required_files 包含非法路径：%s",
                                                rel.c_str()));
            }
            manifest.requiredFiles.push_back(rel);
        }
    }
    if (const JsonValue* v = root.Find(L"default_arguments")) {
        if (!v->IsArray()) {
            return FailEngine(error, L"engine.json 的 default_arguments 必须是字符串数组");
        }
        for (const JsonValue& item : v->Items()) {
            if (item.IsString()) manifest.defaultArguments.push_back(item.AsString());
        }
    }

    if (out) *out = manifest;
    return true;
}

std::vector<EngineManifest> ListEngineManifests(const std::wstring& enginesDir) {
    std::vector<EngineManifest> list;
    const std::vector<std::wstring> dirs = ListSubDirectories(enginesDir);
    for (const auto& dir : dirs) {
        const std::wstring manifestPath = JoinPath(dir, L"engine.json");
        EngineManifest manifest;
        std::wstring err;
        if (LoadEngineManifest(manifestPath, &manifest, &err)) {
            list.push_back(std::move(manifest));
        }
    }
    std::sort(list.begin(), list.end(), [](const EngineManifest& a, const EngineManifest& b) {
        const std::wstring la = ToLower(a.id);
        const std::wstring lb = ToLower(b.id);
        if (la != lb) return la < lb;
        return a.id < b.id;
    });
    return list;
}

bool ResolveEngineDirectory(const std::wstring& launcherExeDir, const std::wstring& engineId,
                            std::wstring* engineDir, std::wstring* error) {
    if (error) error->clear();
    if (engineId.empty()) return FailEngine(error, L"engine_id 不能为空");
    if (!IsValidEngineId(engineId)) {
        return FailEngine(error, Format(L"engine_id 非法：%s", engineId.c_str()));
    }
    const std::wstring dir =
        NormalizePath(JoinPath(JoinPath(launcherExeDir, L"engines"), engineId));
    if (!DirectoryExists(dir) || !FileExists(JoinPath(dir, L"engine.json"))) {
        return FailEngine(error,
                          Format(L"未找到引擎运行时：%s（请在 Release\\engines\\%s\\ 中安装 engine.json 与运行时文件）",
                                 engineId.c_str(), engineId.c_str()));
    }
    if (engineDir) *engineDir = dir;
    return true;
}

} // namespace krkr
