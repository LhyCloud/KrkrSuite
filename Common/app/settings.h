// KrkrSuite 全局设置与数据目录。
#pragma once
#include "../core/core.h"
#include "../core/json.h"

namespace krkr {

std::wstring SettingsDir();     // %APPDATA%\KrkrSuite
std::wstring SettingsFilePath();
std::wstring IconsDir();
std::wstring ProfilesDir();
std::wstring LocalDataDir();    // %LOCALAPPDATA%\KrkrSuite
std::wstring LogDir();
std::wstring RunDir();
std::wstring PreviewTempDir();

struct Settings {
    int schema = 1;
    int theme = 0;                    // ThemeMode: 0 系统 1 浅色 2 深色
    std::wstring accentHex = L"#0078D4";
    bool checkDepsOnLaunch = true;
    bool checkEngineOnLaunch = true;
    bool launcherShowSplash = true;
    std::wstring krkrLoadPath;        // 空 = 使用 Release 目录
    bool autoPlayAudio = false;
    bool textWrap = true;
    int hexBytesPerLine = 16;
    bool autoCheckUpdates = false;
    std::wstring lastUpdateCheck;     // ISO 时间
    std::vector<std::wstring> recentArchives;

    static Settings Default();
    static Settings Load(std::wstring* error = nullptr);
    bool Save(std::wstring* error = nullptr) const;
    static JsonValue ToJson(const Settings& s);
    static Settings FromJson(const JsonValue& v);
};

} // namespace krkr
