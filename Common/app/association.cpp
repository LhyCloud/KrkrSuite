// KrkrSuite .xp3 文件关联（HKCU 级，可恢复）实现。
#include "association.h"
#include "../core/pathutil.h"
#include <shellapi.h>
#include <shlobj.h>

#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "shell32.lib")

namespace krkr {
namespace {

constexpr wchar_t kProgIdName[] = L"KrkrSuite.XP3";
constexpr wchar_t kExtension[] = L".xp3";
constexpr wchar_t kClassesRoot[] = L"Software\\Classes";
constexpr wchar_t kProgIdKey[] = L"Software\\Classes\\KrkrSuite.XP3";
constexpr wchar_t kProgIdIconKey[] = L"Software\\Classes\\KrkrSuite.XP3\\DefaultIcon";
constexpr wchar_t kProgIdCommandKey[] = L"Software\\Classes\\KrkrSuite.XP3\\shell\\open\\command";
constexpr wchar_t kExtKey[] = L"Software\\Classes\\.xp3";
constexpr wchar_t kOpenWithKey[] = L"Software\\Classes\\.xp3\\OpenWithProgids";
constexpr wchar_t kBackupKey[] = L"Software\\KrkrSuite\\AssociationBackup";
constexpr wchar_t kUserChoiceKey[] =
    L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\FileExts\\.xp3\\UserChoice";

bool KeyExists(HKEY root, const wchar_t* subkey) {
    HKEY h = nullptr;
    if (RegOpenKeyExW(root, subkey, 0, KEY_READ, &h) != ERROR_SUCCESS) return false;
    RegCloseKey(h);
    return true;
}

bool ValueExists(HKEY root, const wchar_t* subkey, const wchar_t* valueName) {
    HKEY h = nullptr;
    if (RegOpenKeyExW(root, subkey, 0, KEY_READ, &h) != ERROR_SUCCESS) return false;
    DWORD type = 0;
    DWORD bytes = 0;
    const LSTATUS st = RegQueryValueExW(h, valueName, nullptr, &type, nullptr, &bytes);
    RegCloseKey(h);
    return st == ERROR_SUCCESS;
}

bool ReadStringValue(HKEY root, const wchar_t* subkey, const wchar_t* valueName, std::wstring* out) {
    HKEY h = nullptr;
    if (RegOpenKeyExW(root, subkey, 0, KEY_READ, &h) != ERROR_SUCCESS) return false;
    DWORD type = 0;
    DWORD bytes = 0;
    LSTATUS st = RegQueryValueExW(h, valueName, nullptr, &type, nullptr, &bytes);
    if (st != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ)) {
        RegCloseKey(h);
        return false;
    }
    std::vector<wchar_t> buffer(bytes / sizeof(wchar_t) + 2, L'\0');
    st = RegQueryValueExW(h, valueName, nullptr, &type, reinterpret_cast<BYTE*>(buffer.data()), &bytes);
    RegCloseKey(h);
    if (st != ERROR_SUCCESS) return false;
    size_t length = bytes / sizeof(wchar_t);
    while (length > 0 && buffer[length - 1] == L'\0') --length;
    out->assign(buffer.data(), length);
    return true;
}

bool ReadDwordValue(HKEY root, const wchar_t* subkey, const wchar_t* valueName, DWORD* out) {
    HKEY h = nullptr;
    if (RegOpenKeyExW(root, subkey, 0, KEY_READ, &h) != ERROR_SUCCESS) return false;
    DWORD type = 0;
    DWORD bytes = sizeof(DWORD);
    DWORD data = 0;
    const LSTATUS st = RegQueryValueExW(h, valueName, nullptr, &type,
                                        reinterpret_cast<BYTE*>(&data), &bytes);
    RegCloseKey(h);
    if (st != ERROR_SUCCESS || type != REG_DWORD) return false;
    *out = data;
    return true;
}

LSTATUS SetStringValue(HKEY root, const wchar_t* subkey, const wchar_t* valueName,
                       const std::wstring& data) {
    HKEY h = nullptr;
    LSTATUS st = RegCreateKeyExW(root, subkey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &h, nullptr);
    if (st != ERROR_SUCCESS) return st;
    st = RegSetValueExW(h, valueName, 0, REG_SZ,
                        reinterpret_cast<const BYTE*>(data.c_str()),
                        static_cast<DWORD>((data.size() + 1) * sizeof(wchar_t)));
    RegCloseKey(h);
    return st;
}

bool WriteBackup(const std::wstring& toolPath, DWORD existingOpenWith, DWORD registeredBefore) {
    (void)toolPath;
    HKEY h = nullptr;
    LSTATUS st = RegCreateKeyExW(HKEY_CURRENT_USER, kBackupKey, 0, nullptr, 0,
                                 KEY_SET_VALUE, nullptr, &h, nullptr);
    if (st != ERROR_SUCCESS) return false;

    const DWORD hadBackup = 1;
    st = RegSetValueExW(h, L"existingProgId", 0, REG_DWORD,
                        reinterpret_cast<const BYTE*>(&existingOpenWith), sizeof(existingOpenWith));
    if (st == ERROR_SUCCESS) {
        st = RegSetValueExW(h, L"registeredBefore", 0, REG_DWORD,
                            reinterpret_cast<const BYTE*>(&registeredBefore), sizeof(registeredBefore));
    }
    if (st == ERROR_SUCCESS) {
        st = RegSetValueExW(h, L"hadBackup", 0, REG_DWORD,
                            reinterpret_cast<const BYTE*>(&hadBackup), sizeof(hadBackup));
    }
    RegCloseKey(h);
    return st == ERROR_SUCCESS;
}

void DeleteValueQuietly(HKEY root, const wchar_t* subkey, const wchar_t* valueName) {
    HKEY h = nullptr;
    if (RegOpenKeyExW(root, subkey, 0, KEY_SET_VALUE, &h) != ERROR_SUCCESS) return;
    RegDeleteValueW(h, valueName);
    RegCloseKey(h);
}

void DeleteKeyQuietly(HKEY root, const wchar_t* subkey) {
    RegDeleteTreeW(root, subkey);
}

std::wstring RegErrorText(const std::wstring& what, LSTATUS code) {
    return what + Format(L"（注册表错误码 %lu）。", static_cast<unsigned long>(code));
}

} // namespace

AssociationStatus QueryXp3Association() {
    AssociationStatus status;
    status.progIdRegistered = KeyExists(HKEY_CURRENT_USER, kProgIdKey);
    status.xp3OpenWith = ValueExists(HKEY_CURRENT_USER, kOpenWithKey, kProgIdName);

    std::wstring progId;
    if (ReadStringValue(HKEY_CURRENT_USER, kUserChoiceKey, L"ProgId", &progId)) {
        status.currentDefaultProgId = progId;
    }
    if (!status.currentDefaultProgId.empty()) {
        const std::wstring classKey = std::wstring(kClassesRoot) + L"\\" + status.currentDefaultProgId;
        std::wstring name;
        if (ReadStringValue(HKEY_CURRENT_USER, classKey.c_str(), nullptr, &name) && !name.empty()) {
            status.currentDefaultName = name;
        } else {
            status.currentDefaultName = status.currentDefaultProgId;
        }
    }
    status.isOurDefault = !status.currentDefaultProgId.empty() &&
                          ToLower(status.currentDefaultProgId) == ToLower(kProgIdName);
    return status;
}

bool RegisterXp3Association(const std::wstring& xp3ToolPath, std::wstring* error) {
    if (error) error->clear();

    std::wstring rawPath = Trim(xp3ToolPath);
    if (rawPath.empty() || !FileExists(rawPath)) {
        if (error) *error = L"XP3Tool 路径不存在：" + xp3ToolPath;
        return false;
    }
    const std::wstring toolPath = NormalizePath(rawPath);

    // 记录修改前的状态，用于只备份一次与失败清理。
    const bool progIdBefore = KeyExists(HKEY_CURRENT_USER, kProgIdKey);
    const bool openWithBefore = ValueExists(HKEY_CURRENT_USER, kOpenWithKey, kProgIdName);
    DWORD hadBackupFlag = 0;
    const bool hadBackup = ReadDwordValue(HKEY_CURRENT_USER, kBackupKey, L"hadBackup", &hadBackupFlag) &&
                           hadBackupFlag != 0;

    if (!hadBackup) {
        if (!WriteBackup(toolPath, openWithBefore ? 1u : 0u, progIdBefore ? 1u : 0u)) {
            DeleteKeyQuietly(HKEY_CURRENT_USER, kBackupKey);
            if (error) *error = L"注册文件关联失败：无法写入关联备份。";
            return false;
        }
    }

    const auto fail = [&](const std::wstring& what, LSTATUS code) -> bool {
        // 尽量清理本次写入的部分，已存在的数据保持原样。
        if (!progIdBefore) DeleteKeyQuietly(HKEY_CURRENT_USER, kProgIdKey);
        if (!openWithBefore) DeleteValueQuietly(HKEY_CURRENT_USER, kOpenWithKey, kProgIdName);
        if (!hadBackup) DeleteKeyQuietly(HKEY_CURRENT_USER, kBackupKey);
        if (error) *error = L"注册文件关联失败：" + RegErrorText(what, code);
        return false;
    };

    LSTATUS st = SetStringValue(HKEY_CURRENT_USER, kProgIdKey, nullptr, L"XP3 归档");
    if (st != ERROR_SUCCESS) return fail(L"无法写入程序标识", st);

    const std::wstring iconValue = L"\"" + toolPath + L"\",0";
    st = SetStringValue(HKEY_CURRENT_USER, kProgIdIconKey, nullptr, iconValue);
    if (st != ERROR_SUCCESS) return fail(L"无法写入默认图标", st);

    const std::wstring commandValue = L"\"" + toolPath + L"\" \"%1\"";
    st = SetStringValue(HKEY_CURRENT_USER, kProgIdCommandKey, nullptr, commandValue);
    if (st != ERROR_SUCCESS) return fail(L"无法写入打开命令", st);

    // 确保 .xp3 键存在（不写默认值，不覆盖用户已有选择）。
    {
        HKEY hExt = nullptr;
        st = RegCreateKeyExW(HKEY_CURRENT_USER, kExtKey, 0, nullptr, 0,
                             KEY_READ, nullptr, &hExt, nullptr);
        if (st != ERROR_SUCCESS) return fail(L"无法创建 .xp3 注册项", st);
        RegCloseKey(hExt);
    }

    {
        HKEY hOpenWith = nullptr;
        st = RegCreateKeyExW(HKEY_CURRENT_USER, kOpenWithKey, 0, nullptr, 0,
                             KEY_SET_VALUE, nullptr, &hOpenWith, nullptr);
        if (st != ERROR_SUCCESS) return fail(L"无法创建 OpenWithProgids 注册项", st);
        st = RegSetValueExW(hOpenWith, kProgIdName, 0, REG_NONE, nullptr, 0);
        RegCloseKey(hOpenWith);
        if (st != ERROR_SUCCESS) return fail(L"无法写入 OpenWithProgids", st);
    }

    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    return true;
}

bool RestoreXp3Association(std::wstring* error) {
    if (error) error->clear();

    const auto fail = [error](const std::wstring& message) -> bool {
        if (error) *error = L"恢复文件关联失败：" + message;
        return false;
    };

    LSTATUS st = RegDeleteTreeW(HKEY_CURRENT_USER, kProgIdKey);
    if (st != ERROR_SUCCESS && st != ERROR_FILE_NOT_FOUND && st != ERROR_PATH_NOT_FOUND) {
        return fail(RegErrorText(L"无法删除程序标识", st));
    }

    // 仅当 OpenWithProgids 中的值由本项目添加时才删除；注册前已存在则保留。
    DWORD existingOpenWith = 0;
    const bool hadBackup = ReadDwordValue(HKEY_CURRENT_USER, kBackupKey, L"existingProgId",
                                           &existingOpenWith);
    if (!hadBackup || existingOpenWith == 0) {
        HKEY hOpenWith = nullptr;
        st = RegOpenKeyExW(HKEY_CURRENT_USER, kOpenWithKey, 0, KEY_SET_VALUE, &hOpenWith);
        if (st == ERROR_SUCCESS) {
            const LSTATUS deleteStatus = RegDeleteValueW(hOpenWith, kProgIdName);
            RegCloseKey(hOpenWith);
            if (deleteStatus != ERROR_SUCCESS && deleteStatus != ERROR_FILE_NOT_FOUND) {
                return fail(RegErrorText(L"无法移除 .xp3 打开方式记录", deleteStatus));
            }
        } else if (st != ERROR_FILE_NOT_FOUND && st != ERROR_PATH_NOT_FOUND) {
            return fail(RegErrorText(L"无法打开 .xp3 打开方式注册项", st));
        }
    }

    st = RegDeleteTreeW(HKEY_CURRENT_USER, kBackupKey);
    if (st != ERROR_SUCCESS && st != ERROR_FILE_NOT_FOUND && st != ERROR_PATH_NOT_FOUND) {
        return fail(RegErrorText(L"无法删除关联备份", st));
    }

    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    return true;
}

void OpenDefaultAppsSettings() {
    struct OsVersionInfo {
        ULONG dwOSVersionInfoSize;
        ULONG dwMajorVersion;
        ULONG dwMinorVersion;
        ULONG dwBuildNumber;
        ULONG dwPlatformId;
        WCHAR szCSDVersion[128];
    };

    DWORD majorVersion = 0;
    HMODULE ntdll = LoadLibraryW(L"ntdll.dll");
    if (ntdll != nullptr) {
        using RtlGetVersionFn = LONG(WINAPI*)(OsVersionInfo*);
        const auto rtlGetVersion =
            reinterpret_cast<RtlGetVersionFn>(reinterpret_cast<void*>(GetProcAddress(ntdll, "RtlGetVersion")));
        if (rtlGetVersion != nullptr) {
            OsVersionInfo info = {};
            info.dwOSVersionInfoSize = sizeof(info);
            if (rtlGetVersion(&info) == 0) {
                majorVersion = info.dwMajorVersion;
            }
        }
        FreeLibrary(ntdll);
    }

    if (majorVersion >= 10) {
        const HINSTANCE result = ShellExecuteW(nullptr, L"open", L"ms-settings:defaultapps", nullptr,
                                               nullptr, SW_SHOWNORMAL);
        if (reinterpret_cast<INT_PTR>(result) > 32) return;
    }
    ShellExecuteW(nullptr, L"open", L"control.exe", L"/name Microsoft.DefaultPrograms", nullptr,
                  SW_SHOWNORMAL);
}

} // namespace krkr
