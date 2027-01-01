// KrkrLoad 启动配置（内嵌到生成启动器或由 KrkrTool 写到 run\ 的临时文件）。
#include "launcher_config.h"
#include "../core/json.h"

namespace krkr {
namespace {

JsonValue MakeStringArray(const std::vector<std::wstring>& items) {
    JsonValue arr = JsonValue::Array();
    for (const auto& s : items) arr.Push(JsonValue::Str(s));
    return arr;
}

bool FailConfig(std::wstring* error, const std::wstring& message) {
    if (error) *error = message;
    return false;
}

} // namespace

std::string SerializeLoaderConfig(const LoaderConfig& config) {
    JsonValue root = JsonValue::Object();
    root.Set(L"schema", JsonValue::Int(1));
    root.Set(L"title", JsonValue::Str(config.title));
    root.Set(L"game_root", JsonValue::Str(config.gameRoot));
    root.Set(L"main_xp3", JsonValue::Str(config.mainXp3));

    JsonValue tjs = JsonValue::Object();
    std::wstring kind = ToLower(config.tjsEntry.kind);
    tjs.Set(L"kind", JsonValue::Str(kind));
    tjs.Set(L"archive", JsonValue::Str(config.tjsEntry.archive));
    tjs.Set(L"entry", JsonValue::Str(config.tjsEntry.entry));
    tjs.Set(L"path", JsonValue::Str(config.tjsEntry.path));
    root.Set(L"tjs_entry", tjs);

    root.Set(L"engine_id", JsonValue::Str(config.engineId));
    root.Set(L"work_dir", JsonValue::Str(config.workDir));
    root.Set(L"arguments", MakeStringArray(config.arguments));
    root.Set(L"dll_dirs", MakeStringArray(config.dllDirs));
    root.Set(L"elevate", JsonValue::Str(ToLower(config.elevate) == L"never" ? L"never" : L"auto"));
    root.Set(L"show_splash", JsonValue::Bool(config.showSplash));
    root.Set(L"icon_path", JsonValue::Str(config.iconPath));
    return root.DumpUtf8(2);
}

bool ParseLoaderConfig(const std::string& jsonUtf8, LoaderConfig* out, std::wstring* error) {
    if (error) error->clear();
    JsonValue root;
    std::wstring err;
    if (!ParseJson(jsonUtf8, &root, &err)) {
        return FailConfig(error, err.empty() ? L"启动器配置不是有效的 JSON" : err);
    }
    if (!root.IsObject()) {
        return FailConfig(error, L"启动器配置必须是一个 JSON 对象");
    }

    int64_t schema = 1;
    if (const JsonValue* v = root.Find(L"schema")) {
        if (!v->IsNumber()) return FailConfig(error, L"配置字段 schema 必须是数字");
        schema = v->AsInt(1);
    }
    if (schema != 1) {
        if (schema > 1) {
            return FailConfig(error, Format(L"启动器配置版本过高（schema=%lld），请使用更新版本的 KrkrLoad",
                                            static_cast<long long>(schema)));
        }
        return FailConfig(error, Format(L"不支持的启动器配置版本：schema=%lld",
                                        static_cast<long long>(schema)));
    }

    LoaderConfig cfg;
    cfg.schema = 1;

    auto getString = [&](const wchar_t* key, std::wstring* dst) -> bool {
        const JsonValue* v = root.Find(key);
        if (!v) return true;
        if (!v->IsString()) {
            return FailConfig(error, Format(L"配置字段 %s 必须是字符串", key));
        }
        *dst = v->AsString();
        return true;
    };

    if (!getString(L"title", &cfg.title)) return false;
    if (!getString(L"game_root", &cfg.gameRoot)) return false;
    if (!getString(L"main_xp3", &cfg.mainXp3)) return false;
    if (!getString(L"engine_id", &cfg.engineId)) return false;
    if (!getString(L"work_dir", &cfg.workDir)) return false;
    if (!getString(L"icon_path", &cfg.iconPath)) return false;

    std::wstring elevate;
    if (!getString(L"elevate", &elevate)) return false;
    cfg.elevate = (ToLower(Trim(elevate)) == L"never") ? L"never" : L"auto";

    if (const JsonValue* v = root.Find(L"show_splash")) {
        if (v->IsBool()) {
            cfg.showSplash = v->AsBool(true);
        } else if (v->IsNumber()) {
            cfg.showSplash = v->AsInt(1) != 0;
        } else {
            return FailConfig(error, L"配置字段 show_splash 必须是布尔值");
        }
    }

    auto getStringArray = [&](const wchar_t* key, std::vector<std::wstring>* dst) -> bool {
        const JsonValue* v = root.Find(key);
        if (!v) return true;
        if (!v->IsArray()) {
            return FailConfig(error, Format(L"配置字段 %s 必须是字符串数组", key));
        }
        for (const JsonValue& item : v->Items()) {
            if (item.IsString()) dst->push_back(item.AsString());
        }
        return true;
    };
    if (!getStringArray(L"arguments", &cfg.arguments)) return false;
    if (!getStringArray(L"dll_dirs", &cfg.dllDirs)) return false;

    if (const JsonValue* tjs = root.Find(L"tjs_entry")) {
        if (!tjs->IsNull()) {
            if (!tjs->IsObject()) return FailConfig(error, L"配置字段 tjs_entry 必须是对象");
            const std::wstring rawKind = tjs->GetString(L"kind", L"");
            const std::wstring kind = ToLower(Trim(rawKind));
            if (kind != L"" && kind != L"xp3" && kind != L"file") {
                return FailConfig(error, Format(L"不支持的 tjs_entry.kind：%s（仅支持 xp3 或 file）",
                                                rawKind.c_str()));
            }
            cfg.tjsEntry.kind = kind;
            auto getTjsString = [&](const wchar_t* key, std::wstring* dst) -> bool {
                const JsonValue* v = tjs->Find(key);
                if (!v) return true;
                if (!v->IsString()) {
                    return FailConfig(error, Format(L"配置字段 tjs_entry.%s 必须是字符串", key));
                }
                *dst = v->AsString();
                return true;
            };
            if (!getTjsString(L"archive", &cfg.tjsEntry.archive)) return false;
            if (!getTjsString(L"entry", &cfg.tjsEntry.entry)) return false;
            if (!getTjsString(L"path", &cfg.tjsEntry.path)) return false;
            if (kind == L"xp3") {
                // archive 允许为空：表示回退到 main_xp3。
                if (cfg.tjsEntry.entry.empty()) {
                    return FailConfig(error, L"tjs_entry 使用 xp3 时必须提供 entry");
                }
            } else if (kind == L"file") {
                if (cfg.tjsEntry.path.empty()) {
                    return FailConfig(error, L"tjs_entry 使用 file 时必须提供 path");
                }
            }
        }
    }

    if (out) *out = cfg;
    return true;
}

} // namespace krkr
