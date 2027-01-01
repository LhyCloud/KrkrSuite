// KrkrSuite 游戏库（games.json）与添加/去重逻辑。
#pragma once
#include "../core/core.h"
#include "../core/json.h"
#include "../launcher/launcher_config.h"

namespace krkr {

struct GameEntry {
    std::wstring id;
    std::wstring title;
    std::wstring rawTitle;
    std::wstring root;
    std::wstring exe;               // 相对 root；空 = 无原启动器
    std::wstring generatedLauncher; // 相对 root；空 = 无
    std::wstring mainXp3;           // 相对 root；可空
    std::wstring engineId;
    LoaderTjsEntry tjsEntry;
    std::wstring saveDir;           // 原始/展开路径；相对则相对 root
    std::wstring iconCache;         // 图标缓存 PNG 的绝对路径
    std::wstring lastLaunch;        // ISO 时间
    int launchCount = 0;
    std::wstring addedAt;           // ISO 时间
    bool titleEdited = false;
    bool saveDirEdited = false;
    bool hasOriginalExe() const { return !exe.empty(); }
};

std::wstring LibraryFilePath();
std::wstring NewGameId();

struct GameLibrary {
    int schema = 1;
    std::vector<GameEntry> games;

    static GameLibrary Load(std::wstring* error = nullptr);
    bool Save(std::wstring* error = nullptr) const;
    GameEntry* FindById(const std::wstring& id);
    const GameEntry* FindById(const std::wstring& id) const;
    GameEntry* FindByRoot(const std::wstring& root);
    const GameEntry* FindByRoot(const std::wstring& root) const;
    bool RemoveById(const std::wstring& id);
};

JsonValue GameToJson(const GameEntry& g);
GameEntry GameFromJson(const JsonValue& v);

} // namespace krkr
