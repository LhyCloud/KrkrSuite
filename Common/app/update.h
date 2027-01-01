// GitHub Releases 更新检查（WinHTTP，仅 HTTPS）。
#pragma once
#include "../core/core.h"

namespace krkr {

enum class UpdateState { Unconfigured, Idle, Checking, UpToDate, Available, Failed };

struct UpdateInfo {
    UpdateState state = UpdateState::Idle;
    std::wstring version;          // 远端版本（去 v 前缀）
    std::wstring name;
    std::wstring notes;
    std::wstring publishedAt;
    std::wstring htmlUrl;
    std::wstring error;
    std::wstring currentVersion;
};

// 构建时由 KRKR_UPDATE_REPO 宏（"owner/repo"）配置；为空表示未配置。
std::wstring ConfiguredUpdateRepo();
// 校验 https://github.com/ 链接。
bool IsAllowedReleaseUrl(const std::wstring& url);
// 同步检查（调用方在后台线程调用）。仅允许 HTTPS；处理限流(403/429)为友好错误。
UpdateInfo CheckForUpdates(const std::wstring& currentVersion, const std::atomic<bool>* cancel = nullptr);
// 语义化版本比较：a > b 返回正数，a < b 返回负数，相等 0。
int CompareVersions(const std::wstring& a, const std::wstring& b);

} // namespace krkr
