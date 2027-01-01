// KrkrSuite 游戏库（games.json）实现。
#include "library.h"
#include "settings.h"
#include "../core/pathutil.h"

namespace krkr {
namespace {

constexpr uint64_t kMaxLibraryBytes = 32ull * 1024 * 1024;

std::wstring ReadString(const JsonValue& v, const wchar_t* key, const std::wstring& def) {
    const JsonValue* p = v.Find(key);
    if (!p || !p->IsString()) return def;
    return p->AsString(def);
}

bool ReadBool(const JsonValue& v, const wchar_t* key, bool def) {
    const JsonValue* p = v.Find(key);
    if (!p || !p->IsBool()) return def;
    return p->AsBool(def);
}

int ReadInt(const JsonValue& v, const wchar_t* key, int def) {
    const JsonValue* p = v.Find(key);
    if (!p || !p->IsNumber()) return def;
    int64_t value = p->AsInt(def);
    if (value < INT_MIN) value = INT_MIN;
    if (value > INT_MAX) value = INT_MAX;
    return static_cast<int>(value);
}

std::wstring NormalizeRootKey(const std::wstring& root) {
    if (root.empty()) return std::wstring();
    std::wstring normalized = NormalizePath(root);
    while (normalized.size() > 3 && normalized.back() == L'\\') normalized.pop_back();
    return ToLower(normalized);
}

bool TryLoadLibraryFile(const std::wstring& path, GameLibrary* out, std::wstring* error) {
    std::string text;
    std::wstring readError;
    if (!ReadTextFile(path, text, kMaxLibraryBytes, &readError)) {
        *error = readError.empty() ? std::wstring(L"读取文件失败") : readError;
        return false;
    }
    JsonValue root;
    std::wstring parseError;
    if (!ParseJson(text, &root, &parseError)) {
        *error = parseError.empty() ? std::wstring(L"JSON 解析失败") : parseError;
        return false;
    }
    if (!root.IsObject()) {
        *error = L"JSON 根节点不是对象";
        return false;
    }
    const JsonValue* games = root.Find(L"games");
    if (!games || !games->IsArray()) {
        *error = L"缺少 games 数组";
        return false;
    }
    GameLibrary library;
    library.schema = 1;
    for (const JsonValue& item : games->Items()) {
        if (!item.IsObject()) continue;
        library.games.push_back(GameFromJson(item));
    }
    *out = std::move(library);
    return true;
}

} // namespace

std::wstring LibraryFilePath() {
    return JoinPath(SettingsDir(), L"games.json");
}

std::wstring NewGameId() {
    return NewGuidString();
}

JsonValue GameToJson(const GameEntry& g) {
    JsonValue v = JsonValue::Object();
    v.Set(L"id", JsonValue::Str(g.id));
    v.Set(L"title", JsonValue::Str(g.title));
    v.Set(L"raw_title", JsonValue::Str(g.rawTitle));
    v.Set(L"root", JsonValue::Str(g.root));
    v.Set(L"exe", JsonValue::Str(g.exe));
    v.Set(L"generated_launcher", JsonValue::Str(g.generatedLauncher));
    v.Set(L"main_xp3", JsonValue::Str(g.mainXp3));
    v.Set(L"engine_id", JsonValue::Str(g.engineId));

    JsonValue tjs = JsonValue::Object();
    tjs.Set(L"kind", JsonValue::Str(g.tjsEntry.kind));
    if (g.tjsEntry.kind == L"file") {
        tjs.Set(L"path", JsonValue::Str(g.tjsEntry.path));
    } else {
        tjs.Set(L"archive", JsonValue::Str(g.tjsEntry.archive));
        tjs.Set(L"entry", JsonValue::Str(g.tjsEntry.entry));
        tjs.Set(L"path", JsonValue::Str(g.tjsEntry.path));
    }
    v.Set(L"tjs_entry", tjs);

    v.Set(L"save_dir", JsonValue::Str(g.saveDir));
    v.Set(L"icon_cache", JsonValue::Str(g.iconCache));
    v.Set(L"last_launch", JsonValue::Str(g.lastLaunch));
    v.Set(L"launch_count", JsonValue::Int(g.launchCount));
    v.Set(L"added_at", JsonValue::Str(g.addedAt));
    v.Set(L"title_edited", JsonValue::Bool(g.titleEdited));
    v.Set(L"save_dir_edited", JsonValue::Bool(g.saveDirEdited));
    return v;
}

GameEntry GameFromJson(const JsonValue& v) {
    GameEntry g;
    if (!v.IsObject()) return g;

    g.id = ReadString(v, L"id", g.id);
    g.title = ReadString(v, L"title", g.title);
    g.rawTitle = ReadString(v, L"raw_title", g.rawTitle);
    g.root = ReadString(v, L"root", g.root);
    g.exe = ReadString(v, L"exe", g.exe);
    g.generatedLauncher = ReadString(v, L"generated_launcher", g.generatedLauncher);
    g.mainXp3 = ReadString(v, L"main_xp3", g.mainXp3);
    g.engineId = ReadString(v, L"engine_id", g.engineId);

    const JsonValue* tjs = v.Find(L"tjs_entry");
    if (tjs && tjs->IsObject()) {
        g.tjsEntry.kind = ReadString(*tjs, L"kind", g.tjsEntry.kind);
        g.tjsEntry.archive = ReadString(*tjs, L"archive", g.tjsEntry.archive);
        g.tjsEntry.entry = ReadString(*tjs, L"entry", g.tjsEntry.entry);
        g.tjsEntry.path = ReadString(*tjs, L"path", g.tjsEntry.path);
    }

    g.saveDir = ReadString(v, L"save_dir", g.saveDir);
    g.iconCache = ReadString(v, L"icon_cache", g.iconCache);
    g.lastLaunch = ReadString(v, L"last_launch", g.lastLaunch);
    g.launchCount = ReadInt(v, L"launch_count", g.launchCount);
    if (g.launchCount < 0) g.launchCount = 0;
    g.addedAt = ReadString(v, L"added_at", g.addedAt);
    g.titleEdited = ReadBool(v, L"title_edited", g.titleEdited);
    g.saveDirEdited = ReadBool(v, L"save_dir_edited", g.saveDirEdited);
    return g;
}

GameLibrary GameLibrary::Load(std::wstring* error) {
    if (error) error->clear();

    const std::wstring path = LibraryFilePath();
    const std::wstring backupPath = path + L".bak";
    const bool mainExists = FileExists(path);
    const bool backupExists = FileExists(backupPath);
    if (!mainExists && !backupExists) return GameLibrary{};

    std::wstring mainError;
    GameLibrary library;
    if (mainExists && TryLoadLibraryFile(path, &library, &mainError)) {
        return library;
    }

    std::wstring backupError;
    if (backupExists && TryLoadLibraryFile(backupPath, &library, &backupError)) {
        return library;
    }

    if (error) {
        std::wstring message = L"读取游戏库失败：";
        if (mainExists) {
            message += L"主文件无法解析（" + mainError + L"）";
            if (backupExists) {
                message += L"，备份文件也无法解析（" + backupError + L"）。";
            } else {
                message += L"，没有可用的备份文件。";
            }
        } else {
            message += L"备份文件无法解析（" + backupError + L"）。";
        }
        *error = message;
    }
    return GameLibrary{};
}

bool GameLibrary::Save(std::wstring* error) const {
    if (error) error->clear();

    if (!EnsureDirectory(SettingsDir())) {
        if (error) *error = L"无法创建数据目录：" + SettingsDir();
        return false;
    }

    JsonValue root = JsonValue::Object();
    root.Set(L"schema", JsonValue::Int(1));
    JsonValue gamesJson = JsonValue::Array();
    for (const GameEntry& g : games) {
        gamesJson.Push(GameToJson(g));
    }
    root.Set(L"games", gamesJson);

    const std::string data = root.DumpUtf8(2);
    std::wstring writeError;
    const bool ok = WriteFileAtomic(
        LibraryFilePath(), data, true,
        [](const std::string& text) {
            JsonValue v;
            if (!ParseJson(text, &v, nullptr) || !v.IsObject()) return false;
            const JsonValue* games = v.Find(L"games");
            return games != nullptr && games->IsArray();
        },
        &writeError);
    if (!ok && error) {
        *error = writeError.empty() ? std::wstring(L"写入游戏库失败。") : writeError;
    }
    return ok;
}

GameEntry* GameLibrary::FindById(const std::wstring& id) {
    for (GameEntry& g : games) {
        if (g.id == id) return &g;
    }
    return nullptr;
}

const GameEntry* GameLibrary::FindById(const std::wstring& id) const {
    for (const GameEntry& g : games) {
        if (g.id == id) return &g;
    }
    return nullptr;
}

GameEntry* GameLibrary::FindByRoot(const std::wstring& root) {
    const std::wstring key = NormalizeRootKey(root);
    for (GameEntry& g : games) {
        if (key.empty()) {
            if (g.root.empty()) return &g;
        } else if (!g.root.empty() && NormalizeRootKey(g.root) == key) {
            return &g;
        }
    }
    return nullptr;
}

const GameEntry* GameLibrary::FindByRoot(const std::wstring& root) const {
    const std::wstring key = NormalizeRootKey(root);
    for (const GameEntry& g : games) {
        if (key.empty()) {
            if (g.root.empty()) return &g;
        } else if (!g.root.empty() && NormalizeRootKey(g.root) == key) {
            return &g;
        }
    }
    return nullptr;
}

bool GameLibrary::RemoveById(const std::wstring& id) {
    for (auto it = games.begin(); it != games.end(); ++it) {
        if (it->id == id) {
            games.erase(it);
            return true;
        }
    }
    return false;
}

} // namespace krkr
