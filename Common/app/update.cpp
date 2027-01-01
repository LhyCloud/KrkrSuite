// KrkrSuite GitHub Releases 更新检查实现（WinHTTP，仅 HTTPS）。
#include "update.h"
#include "../core/json.h"
#include <winhttp.h>
#include <climits>

#pragma comment(lib, "winhttp.lib")

#ifndef KRKR_UPDATE_REPO
#define KRKR_UPDATE_REPO ""
#endif

namespace krkr {
namespace {

constexpr wchar_t kUserAgent[] = L"KrkrSuite/0.1.0";
constexpr size_t kMaxBodyBytes = 2 * 1024 * 1024;

struct WinHttpHandle {
    HINTERNET handle = nullptr;

    WinHttpHandle() = default;
    explicit WinHttpHandle(HINTERNET h) : handle(h) {}
    ~WinHttpHandle() {
        if (handle) WinHttpCloseHandle(handle);
    }
    WinHttpHandle(const WinHttpHandle&) = delete;
    WinHttpHandle& operator=(const WinHttpHandle&) = delete;

    HINTERNET get() const { return handle; }
    explicit operator bool() const { return handle != nullptr; }
};

std::wstring StripLeadingV(std::wstring value) {
    value = Trim(value);
    if (!value.empty() && (value[0] == L'v' || value[0] == L'V')) {
        value.erase(0, 1);
        value = Trim(value);
    }
    return value;
}

// 取段开头的数字（无数字视为 0）。
unsigned long long LeadingNumber(const std::wstring& segment) {
    unsigned long long value = 0;
    for (wchar_t c : segment) {
        if (c < L'0' || c > L'9') break;
        const unsigned digit = static_cast<unsigned>(c - L'0');
        if (value > (ULLONG_MAX - digit) / 10) {
            value = ULLONG_MAX;
        } else {
            value = value * 10 + digit;
        }
    }
    return value;
}

std::wstring DescribeWinHttpError(DWORD code) {
    if (code == 0) return L"未知错误";
    wchar_t* buffer = nullptr;
    const DWORD count = FormatMessageW(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, code, 0, reinterpret_cast<LPWSTR>(&buffer), 0, nullptr);
    std::wstring text;
    if (count != 0 && buffer != nullptr) {
        text.assign(buffer, count);
        LocalFree(buffer);
        text = Trim(text);
    }
    if (text.empty()) {
        return Format(L"错误码 %lu", static_cast<unsigned long>(code));
    }
    return text + Format(L"（错误码 %lu）", static_cast<unsigned long>(code));
}

} // namespace

std::wstring ConfiguredUpdateRepo() {
    std::wstring repo = Utf8ToWide(KRKR_UPDATE_REPO);
    repo = Trim(repo);
    if (repo.empty()) return std::wstring();

    const size_t slash = repo.find(L'/');
    if (slash == std::wstring::npos || slash == 0 || slash + 1 >= repo.size()) return std::wstring();
    if (repo.find(L'/', slash + 1) != std::wstring::npos) return std::wstring();
    for (wchar_t c : repo) {
        if (c <= 0x20 || c == 0x7F) return std::wstring();
    }
    return repo;
}

bool IsAllowedReleaseUrl(const std::wstring& url) {
    const std::wstring trimmed = Trim(url);
    if (trimmed.empty()) return false;
    for (wchar_t c : trimmed) {
        if (c <= 0x20 || c == 0x7F) return false;
    }
    return StartsWith(ToLower(trimmed), L"https://github.com/");
}

int CompareVersions(const std::wstring& a, const std::wstring& b) {
    const std::wstring va = StripLeadingV(a);
    const std::wstring vb = StripLeadingV(b);

    const size_t dashA = va.find(L'-');
    const size_t dashB = vb.find(L'-');
    const std::wstring mainA = (dashA == std::wstring::npos) ? va : va.substr(0, dashA);
    const std::wstring mainB = (dashB == std::wstring::npos) ? vb : vb.substr(0, dashB);
    const std::wstring suffixA = (dashA == std::wstring::npos) ? std::wstring() : Trim(va.substr(dashA + 1));
    const std::wstring suffixB = (dashB == std::wstring::npos) ? std::wstring() : Trim(vb.substr(dashB + 1));

    const std::vector<std::wstring> partsA = Split(mainA, L'.');
    const std::vector<std::wstring> partsB = Split(mainB, L'.');
    const size_t count = (std::max)(partsA.size(), partsB.size());
    for (size_t i = 0; i < count; ++i) {
        const unsigned long long na = (i < partsA.size()) ? LeadingNumber(Trim(partsA[i])) : 0ull;
        const unsigned long long nb = (i < partsB.size()) ? LeadingNumber(Trim(partsB[i])) : 0ull;
        if (na != nb) return (na < nb) ? -1 : 1;
    }

    const bool hasA = !suffixA.empty();
    const bool hasB = !suffixB.empty();
    if (!hasA && !hasB) return 0;
    if (!hasA && hasB) return 1;   // 正式版高于带后缀的预发布版
    if (hasA && !hasB) return -1;

    const std::wstring lowerA = ToLower(suffixA);
    const std::wstring lowerB = ToLower(suffixB);
    if (lowerA == lowerB) return 0;
    return (lowerA < lowerB) ? -1 : 1;
}

UpdateInfo CheckForUpdates(const std::wstring& currentVersion, const std::atomic<bool>* cancel) {
    UpdateInfo info;
    info.currentVersion = StripLeadingV(currentVersion);

    const std::wstring repo = ConfiguredUpdateRepo();
    if (repo.empty()) {
        info.state = UpdateState::Unconfigured;
        return info;
    }
    info.state = UpdateState::Checking;

    const auto cancelled = [cancel]() { return cancel != nullptr && cancel->load(); };
    const auto fail = [&info](const std::wstring& message) -> UpdateInfo {
        info.state = UpdateState::Failed;
        info.error = message;
        return info;
    };
    const auto failWinHttp = [&info, &fail](DWORD code) -> UpdateInfo {
        return fail(L"更新检查失败：" + DescribeWinHttpError(code));
    };

    if (cancelled()) return fail(L"已取消");

    WinHttpHandle session(WinHttpOpen(kUserAgent, WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                      WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session) return failWinHttp(GetLastError());
    if (!WinHttpSetTimeouts(session.get(), 10000, 10000, 10000, 15000)) {
        return failWinHttp(GetLastError());
    }

    if (cancelled()) return fail(L"已取消");

    WinHttpHandle connect(WinHttpConnect(session.get(), L"api.github.com", INTERNET_DEFAULT_HTTPS_PORT, 0));
    if (!connect) return failWinHttp(GetLastError());

    const std::wstring path = L"/repos/" + repo + L"/releases/latest";
    WinHttpHandle request(WinHttpOpenRequest(connect.get(), L"GET", path.c_str(), nullptr,
                                             WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                             WINHTTP_FLAG_SECURE));
    if (!request) return failWinHttp(GetLastError());

    if (!WinHttpAddRequestHeaders(request.get(), L"Accept: application/vnd.github+json",
                                  static_cast<DWORD>(-1),
                                  WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE)) {
        return failWinHttp(GetLastError());
    }
    if (!WinHttpAddRequestHeaders(request.get(), L"User-Agent: KrkrSuite/0.1.0",
                                  static_cast<DWORD>(-1),
                                  WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE)) {
        return failWinHttp(GetLastError());
    }

    if (cancelled()) return fail(L"已取消");
    if (!WinHttpSendRequest(request.get(), WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                            WINHTTP_NO_REQUEST_DATA, 0, 0, 0)) {
        return failWinHttp(GetLastError());
    }
    if (cancelled()) return fail(L"已取消");
    if (!WinHttpReceiveResponse(request.get(), nullptr)) return failWinHttp(GetLastError());

    DWORD statusCode = 0;
    DWORD statusSize = sizeof(statusCode);
    if (!WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX, &statusCode, &statusSize,
                             WINHTTP_NO_HEADER_INDEX)) {
        return failWinHttp(GetLastError());
    }

    if (statusCode == 403 || statusCode == 429) {
        return fail(L"更新服务暂时不可用（可能触发 GitHub 限流），请稍后重试。");
    }
    if (statusCode == 404) {
        return fail(L"未找到发布信息（请检查更新源配置）。");
    }
    if (statusCode != 200) {
        return fail(Format(L"更新服务暂时不可用（HTTP %lu）。", static_cast<unsigned long>(statusCode)));
    }

    std::string body;
    char buffer[16384];
    for (;;) {
        if (cancelled()) return fail(L"已取消");
        DWORD available = 0;
        if (!WinHttpQueryDataAvailable(request.get(), &available)) {
            return failWinHttp(GetLastError());
        }
        if (available == 0) break;
        DWORD want = available;
        if (want > sizeof(buffer)) want = static_cast<DWORD>(sizeof(buffer));
        DWORD received = 0;
        if (!WinHttpReadData(request.get(), buffer, want, &received)) {
            return failWinHttp(GetLastError());
        }
        if (received == 0) break;
        if (body.size() + received > kMaxBodyBytes) {
            return fail(L"更新检查失败：响应数据超过大小限制。");
        }
        body.append(buffer, received);
    }
    if (cancelled()) return fail(L"已取消");

    JsonValue root;
    std::wstring parseError;
    if (!ParseJson(body, &root, &parseError)) {
        std::wstring message = L"更新检查失败：无法解析更新信息";
        message += parseError.empty() ? std::wstring(L"。") : (L"（" + parseError + L"）。");
        return fail(message);
    }
    if (!root.IsObject()) {
        return fail(L"更新检查失败：更新信息格式无效。");
    }

    const std::wstring version = StripLeadingV(root.GetString(L"tag_name"));
    const bool draft = root.GetBool(L"draft", false);
    const bool prerelease = root.GetBool(L"prerelease", false);
    if (draft || prerelease) {
        info.state = UpdateState::UpToDate;
        info.version = version;
        return info;
    }
    if (version.empty()) {
        return fail(L"更新检查失败：发布信息缺少版本号。");
    }

    info.version = version;
    info.name = root.GetString(L"name");
    info.notes = root.GetString(L"body");
    info.publishedAt = root.GetString(L"published_at");
    std::wstring htmlUrl = Trim(root.GetString(L"html_url"));
    if (!IsAllowedReleaseUrl(htmlUrl)) htmlUrl.clear();
    info.htmlUrl = htmlUrl;

    if (CompareVersions(version, info.currentVersion) > 0) {
        info.state = UpdateState::Available;
    } else {
        info.state = UpdateState::UpToDate;
    }
    return info;
}

} // namespace krkr
