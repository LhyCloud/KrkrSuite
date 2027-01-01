// .xp3 文件关联（HKCU 级，可恢复）。
#pragma once
#include "../core/core.h"

namespace krkr {

struct AssociationStatus {
    bool progIdRegistered = false;
    bool xp3OpenWith = false;
    bool isOurDefault = false;
    std::wstring currentDefaultProgId;
    std::wstring currentDefaultName;
};

AssociationStatus QueryXp3Association();
// 在 HKCU 注册 KrkrSuite.XP3 ProgId 并写入 .xp3\OpenWithProgids（备份原值）。不修改 UserChoice。
bool RegisterXp3Association(const std::wstring& xp3ToolPath, std::wstring* error);
// 移除本项目写入的注册项与 OpenWithProgids 项并恢复备份。
bool RestoreXp3Association(std::wstring* error);
// 打开系统默认应用设置（Win10+ ms-settings:defaultapps；Win7 控制面板）。
void OpenDefaultAppsSettings();

} // namespace krkr
