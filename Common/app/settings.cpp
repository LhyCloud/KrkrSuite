// KrkrSuite 全局设置与数据目录实现。
#include "settings.h"
#include "../core/pathutil.h"
#include <unordered_set>

namespace krkr {
namespace {

constexpr uint64_t kMaxSettingsBytes = 4ull * 1024 * 1024;
constexpr size_t kMaxRecentArchives = 1000;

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

int ClampInt(int value, int lo, int hi) {
    if (value < lo) return lo;
    if (value > hi) return hi;
    return value;
}

// 尝试读取并解析一个设置文件；成功时 out 为解析后的设置。
bool TryLoadSettingsFile(const std::wstring& path, Settings* out, std::wstring* error) {
    std::string text;
    std::wstring readError;
    if (!ReadTextFile(path, text, kMaxSettingsBytes, &readError)) {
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
    *out = Settings::FromJson(root);
    return true;
}

} // namespace

namespace {

// 低完整性/受限环境下 %APPDATA% 可能不可写，此时回退到程序目录下的数据文件夹，
// 不影响正常环境继续使用 %APPDATA%\KrkrSuite。
bool DirectoryWritable(const std::wstring& dir) {
    if (dir.empty() || !EnsureDirectory(dir)) return false;
    const std::wstring probe = JoinPath(
        dir, L".write_probe_" + std::to_wstring(GetCurrentProcessId()) + L"_" +
                 std::to_wstring(GetCurrentThreadId()));
    HANDLE h = CreateFileW(probe.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    CloseHandle(h);
    DeleteFileW(probe.c_str());
    return true;
}

std::wstring FallbackDataDir() {
    return JoinPath(GetExeDir(), L"KrkrSuiteData");
}

} // namespace

std::wstring SettingsDir() {
    static const std::wstring dir = [] {
        const std::wstring primary = GetAppDataDir();
        if (DirectoryWritable(primary)) return primary;
        return FallbackDataDir();
    }();
    return dir;
}

std::wstring SettingsFilePath() {
    return JoinPath(SettingsDir(), L"settings.json");
}

std::wstring IconsDir() {
    return JoinPath(SettingsDir(), L"icons");
}

std::wstring ProfilesDir() {
    return JoinPath(SettingsDir(), L"profiles");
}

std::wstring LocalDataDir() {
    static const std::wstring dir = [] {
        const std::wstring primary = GetLocalAppDataDir();
        if (DirectoryWritable(primary)) return primary;
        return FallbackDataDir();
    }();
    return dir;
}

std::wstring LogDir() {
    return JoinPath(LocalDataDir(), L"logs");
}

std::wstring RunDir() {
    return JoinPath(LocalDataDir(), L"run");
}

std::wstring PreviewTempDir() {
    return JoinPath(LocalDataDir(), L"preview");
}

Settings Settings::Default() {
    return Settings{};
}

JsonValue Settings::ToJson(const Settings& s) {
    JsonValue v = JsonValue::Object();
    v.Set(L"schema", JsonValue::Int(s.schema));
    v.Set(L"theme", JsonValue::Int(s.theme));
    v.Set(L"accentHex", JsonValue::Str(s.accentHex));
    v.Set(L"checkDepsOnLaunch", JsonValue::Bool(s.checkDepsOnLaunch));
    v.Set(L"checkEngineOnLaunch", JsonValue::Bool(s.checkEngineOnLaunch));
    v.Set(L"launcherShowSplash", JsonValue::Bool(s.launcherShowSplash));
    v.Set(L"krkrLoadPath", JsonValue::Str(s.krkrLoadPath));
    v.Set(L"autoPlayAudio", JsonValue::Bool(s.autoPlayAudio));
    v.Set(L"textWrap", JsonValue::Bool(s.textWrap));
    v.Set(L"hexBytesPerLine", JsonValue::Int(s.hexBytesPerLine));
    v.Set(L"autoCheckUpdates", JsonValue::Bool(s.autoCheckUpdates));
    v.Set(L"lastUpdateCheck", JsonValue::Str(s.lastUpdateCheck));
    JsonValue recent = JsonValue::Array();
    for (const std::wstring& entry : s.recentArchives) {
        recent.Push(JsonValue::Str(entry));
    }
    v.Set(L"recentArchives", recent);
    return v;
}

Settings Settings::FromJson(const JsonValue& v) {
    Settings s;
    if (!v.IsObject()) return s;

    s.schema = 1;
    s.theme = ClampInt(ReadInt(v, L"theme", s.theme), 0, 2);
    s.accentHex = ReadString(v, L"accentHex", s.accentHex);
    if (s.accentHex.empty()) s.accentHex = Settings{}.accentHex;
    s.checkDepsOnLaunch = ReadBool(v, L"checkDepsOnLaunch", s.checkDepsOnLaunch);
    s.checkEngineOnLaunch = ReadBool(v, L"checkEngineOnLaunch", s.checkEngineOnLaunch);
    s.launcherShowSplash = ReadBool(v, L"launcherShowSplash", s.launcherShowSplash);
    s.krkrLoadPath = ReadString(v, L"krkrLoadPath", s.krkrLoadPath);
    s.autoPlayAudio = ReadBool(v, L"autoPlayAudio", s.autoPlayAudio);
    s.textWrap = ReadBool(v, L"textWrap", s.textWrap);
    s.hexBytesPerLine = ClampInt(ReadInt(v, L"hexBytesPerLine", s.hexBytesPerLine), 8, 64);
    s.autoCheckUpdates = ReadBool(v, L"autoCheckUpdates", s.autoCheckUpdates);
    s.lastUpdateCheck = ReadString(v, L"lastUpdateCheck", s.lastUpdateCheck);

    const JsonValue* recent = v.Find(L"recentArchives");
    if (recent && recent->IsArray()) {
        std::vector<std::wstring> list;
        std::unordered_set<std::wstring> seen;
        for (const JsonValue& item : recent->Items()) {
            if (list.size() >= kMaxRecentArchives) break;
            if (!item.IsString()) continue;
            std::wstring entry = item.AsString();
            if (entry.empty()) continue;
            std::wstring key = ToLower(entry);
            if (!seen.insert(key).second) continue;
            list.push_back(std::move(entry));
        }
        s.recentArchives = std::move(list);
    }
    return s;
}

Settings Settings::Load(std::wstring* error) {
    if (error) error->clear();

    const std::wstring path = SettingsFilePath();
    const std::wstring backupPath = path + L".bak";
    const bool mainExists = FileExists(path);
    const bool backupExists = FileExists(backupPath);
    if (!mainExists && !backupExists) return Default();

    std::wstring mainError;
    Settings loaded;
    if (mainExists && TryLoadSettingsFile(path, &loaded, &mainError)) {
        return loaded;
    }

    std::wstring backupError;
    if (backupExists && TryLoadSettingsFile(backupPath, &loaded, &backupError)) {
        return loaded;
    }

    if (error) {
        std::wstring message = L"读取设置失败：";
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
    return Default();
}

bool Settings::Save(std::wstring* error) const {
    if (error) error->clear();

    const std::wstring path = SettingsFilePath();
    if (!EnsureDirectory(SettingsDir())) {
        if (error) *error = L"无法创建设置目录：" + SettingsDir();
        return false;
    }

    const JsonValue root = ToJson(*this);
    const std::string data = root.DumpUtf8(2);
    std::wstring writeError;
    const bool ok = WriteFileAtomic(
        path, data, true,
        [](const std::string& text) {
            JsonValue v;
            return ParseJson(text, &v, nullptr) && v.IsObject();
        },
        &writeError);
    if (!ok && error) {
        *error = writeError.empty() ? std::wstring(L"写入设置文件失败。") : writeError;
    }
    return ok;
}

} // namespace krkr
