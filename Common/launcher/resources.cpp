// 生成启动器资源读写：内嵌配置、标记、图标、版本信息。
#include "resources.h"
#include "launcher_config.h"
#include "../core/pathutil.h"

#include <winver.h>
#include <cstring>
#include <utility>
#include <vector>

namespace krkr {
namespace {

constexpr WORD kResLang = MAKELANGID(LANG_ENGLISH, SUBLANG_ENGLISH_US); // 0x0409
constexpr WORD kRtIcon = 3;
constexpr WORD kRtGroupIcon = 14;
constexpr WORD kRtVersion = 16;
constexpr WORD kRtRcData = 10;
constexpr size_t kMaxConfigBytes = 1024 * 1024;
constexpr size_t kMaxIconBytes = 32 * 1024 * 1024;

bool FailRes(std::wstring* error, const std::wstring& message) {
    if (error) *error = message;
    return false;
}

uint16_t Le16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0] | (static_cast<uint16_t>(p[1]) << 8));
}

uint32_t Le32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

uint32_t Be32(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) | static_cast<uint32_t>(p[3]);
}

void AppendU16(std::vector<uint8_t>& v, uint16_t value) {
    v.push_back(static_cast<uint8_t>(value & 0xFF));
    v.push_back(static_cast<uint8_t>((value >> 8) & 0xFF));
}

void AppendU32(std::vector<uint8_t>& v, uint32_t value) {
    v.push_back(static_cast<uint8_t>(value & 0xFF));
    v.push_back(static_cast<uint8_t>((value >> 8) & 0xFF));
    v.push_back(static_cast<uint8_t>((value >> 16) & 0xFF));
    v.push_back(static_cast<uint8_t>((value >> 24) & 0xFF));
}

void Align4(std::vector<uint8_t>& v) {
    while ((v.size() % 4) != 0) v.push_back(0);
}

void AppendWideZ(std::vector<uint8_t>& v, const std::wstring& s) {
    for (wchar_t c : s) AppendU16(v, static_cast<uint16_t>(c));
    AppendU16(v, 0);
}

// 版本资源块：WORD wLength, WORD wValueLength, WORD wType, WCHAR szKey[],
// 对齐到 4 字节, Value, 对齐, Children。返回空表示大小超出 WORD 上限。
std::vector<uint8_t> MakeVersionBlock(const std::wstring& key, uint16_t valueLen, uint16_t type,
                                      const std::vector<uint8_t>& value,
                                      const std::vector<uint8_t>& children) {
    std::vector<uint8_t> block;
    AppendU16(block, 0);
    AppendU16(block, valueLen);
    AppendU16(block, type);
    AppendWideZ(block, key);
    Align4(block);
    block.insert(block.end(), value.begin(), value.end());
    Align4(block);
    block.insert(block.end(), children.begin(), children.end());
    Align4(block);
    if (block.size() > 0xFFFF) return std::vector<uint8_t>();
    const uint16_t length = static_cast<uint16_t>(block.size());
    block[0] = static_cast<uint8_t>(length & 0xFF);
    block[1] = static_cast<uint8_t>((length >> 8) & 0xFF);
    return block;
}

std::vector<uint8_t> MakeVersionStringBlock(const std::wstring& key, const std::wstring& value) {
    if (value.size() + 1 > 0xFFFF) return std::vector<uint8_t>();
    std::vector<uint8_t> raw;
    for (wchar_t c : value) AppendU16(raw, static_cast<uint16_t>(c));
    AppendU16(raw, 0);
    return MakeVersionBlock(key, static_cast<uint16_t>(value.size() + 1), 1, raw,
                            std::vector<uint8_t>());
}

void ParseVersionParts(const std::wstring& s, uint16_t parts[4]) {
    parts[0] = parts[1] = parts[2] = parts[3] = 0;
    size_t start = 0;
    int index = 0;
    while (start <= s.size() && index < 4) {
        const size_t dot = s.find(L'.', start);
        const std::wstring segment =
            (dot == std::wstring::npos) ? s.substr(start) : s.substr(start, dot - start);
        unsigned value = 0;
        for (wchar_t c : segment) {
            if (c >= L'0' && c <= L'9') {
                value = value * 10u + static_cast<unsigned>(c - L'0');
                if (value > 65535u) value = 65535u;
            } else {
                break;
            }
        }
        parts[index++] = static_cast<uint16_t>(value);
        if (dot == std::wstring::npos) break;
        start = dot + 1;
    }
}

bool BuildVersionInfo(const std::wstring& title, const std::wstring& version,
                      const std::wstring& originalFilename, std::vector<uint8_t>* out) {
    uint16_t parts[4] = {0, 0, 0, 0};
    ParseVersionParts(version, parts);
    const std::wstring versionStr = Format(L"%u.%u.%u.%u", static_cast<unsigned>(parts[0]),
                                           static_cast<unsigned>(parts[1]),
                                           static_cast<unsigned>(parts[2]),
                                           static_cast<unsigned>(parts[3]));

    const std::wstring orig = originalFilename.empty() ? L"KrkrLoad.exe" : originalFilename;
    std::wstring internal = PathStem(orig);
    if (internal.empty()) internal = L"KrkrLoad";

    const std::vector<std::pair<std::wstring, std::wstring>> items = {
        {L"CompanyName", L"KrkrSuite"},
        {L"FileDescription", title},
        {L"FileVersion", versionStr},
        {L"InternalName", internal},
        {L"OriginalFilename", orig},
        {L"ProductName", title},
        {L"ProductVersion", versionStr},
    };

    std::vector<uint8_t> stringChildren;
    for (const auto& item : items) {
        const std::vector<uint8_t> block = MakeVersionStringBlock(item.first, item.second);
        if (block.empty()) return false;
        stringChildren.insert(stringChildren.end(), block.begin(), block.end());
    }

    const std::vector<uint8_t> table =
        MakeVersionBlock(L"040904b0", 0, 1, std::vector<uint8_t>(), stringChildren);
    if (table.empty()) return false;
    const std::vector<uint8_t> stringFileInfo =
        MakeVersionBlock(L"StringFileInfo", 0, 1, std::vector<uint8_t>(), table);
    if (stringFileInfo.empty()) return false;

    std::vector<uint8_t> translation;
    AppendU32(translation, 0x04B00409u); // 语言 0x0409，代码页 0x04B0
    const std::vector<uint8_t> var =
        MakeVersionBlock(L"Translation", 4, 0, translation, std::vector<uint8_t>());
    if (var.empty()) return false;
    const std::vector<uint8_t> varFileInfo =
        MakeVersionBlock(L"VarFileInfo", 0, 1, std::vector<uint8_t>(), var);
    if (varFileInfo.empty()) return false;

    std::vector<uint8_t> children = stringFileInfo;
    children.insert(children.end(), varFileInfo.begin(), varFileInfo.end());

    const uint32_t versionMS =
        (static_cast<uint32_t>(parts[0]) << 16) | static_cast<uint32_t>(parts[1]);
    const uint32_t versionLS =
        (static_cast<uint32_t>(parts[2]) << 16) | static_cast<uint32_t>(parts[3]);
    std::vector<uint8_t> fixed;
    AppendU32(fixed, 0xFEEF04BDu); // dwSignature
    AppendU32(fixed, 0x00010000u); // dwStrucVersion
    AppendU32(fixed, versionMS);   // dwFileVersionMS
    AppendU32(fixed, versionLS);   // dwFileVersionLS
    AppendU32(fixed, versionMS);   // dwProductVersionMS
    AppendU32(fixed, versionLS);   // dwProductVersionLS
    AppendU32(fixed, 0x0000003Fu); // dwFileFlagsMask
    AppendU32(fixed, 0);           // dwFileFlags
    AppendU32(fixed, 0x00040004u); // dwFileOS = VOS_NT_WINDOWS32
    AppendU32(fixed, 1);           // dwFileType = VFT_APP
    AppendU32(fixed, 0);           // dwFileSubtype
    AppendU32(fixed, 0);           // dwFileDateMS
    AppendU32(fixed, 0);           // dwFileDateLS

    const std::vector<uint8_t> root =
        MakeVersionBlock(L"VS_VERSION_INFO", 52, 0, fixed, children);
    if (root.empty()) return false;
    *out = root;
    return true;
}

struct ParsedIcon {
    std::vector<std::vector<uint8_t>> images;
    std::vector<uint16_t> ids;
    std::vector<uint8_t> group;
};

bool ParseIconFile(const std::wstring& path, ParsedIcon* out, std::wstring* error) {
    const std::wstring ext = PathExtension(path);
    if (ext != L".ico" && ext != L".png") {
        return FailRes(error, L"图标仅支持 .ico 或 .png");
    }
    std::vector<uint8_t> data;
    std::wstring readError;
    if (!ReadFileAll(path, data, kMaxIconBytes, &readError)) {
        std::wstring msg = L"无法读取图标文件：" + path;
        if (!readError.empty()) msg += L"（" + readError + L"）";
        return FailRes(error, msg);
    }

    if (ext == L".ico") {
        if (data.size() < 6) return FailRes(error, L"无效的 ICO 文件：文件过小");
        const uint16_t reserved = Le16(data.data());
        const uint16_t type = Le16(data.data() + 2);
        const uint16_t count = Le16(data.data() + 4);
        if (reserved != 0 || type != 1) {
            return FailRes(error, L"无效的 ICO 文件：文件头不正确");
        }
        if (count == 0) return FailRes(error, L"无效的 ICO 文件：没有图像");
        if (count > 64) return FailRes(error, L"图标文件包含过多图像（最多 64 个）");
        if (6u + static_cast<size_t>(count) * 16u > data.size()) {
            return FailRes(error, L"无效的 ICO 文件：目录超出文件范围");
        }
        std::vector<uint8_t> group;
        AppendU16(group, 0);
        AppendU16(group, 1);
        AppendU16(group, count);
        for (uint16_t i = 0; i < count; ++i) {
            const uint8_t* entry = data.data() + 6 + static_cast<size_t>(i) * 16;
            const uint8_t width = entry[0];
            const uint8_t height = entry[1];
            const uint8_t colorCount = entry[2];
            const uint8_t entryReserved = entry[3];
            if (entryReserved != 0) return FailRes(error, L"无效的 ICO 文件：图像目录保留字段非零");
            const uint16_t planes = Le16(entry + 4);
            const uint16_t bitCount = Le16(entry + 6);
            const uint32_t bytes = Le32(entry + 8);
            const uint32_t offset = Le32(entry + 12);
            if (bytes == 0) return FailRes(error, L"无效的 ICO 文件：图像数据为空");
            if (offset > data.size() || bytes > data.size() - offset) {
                return FailRes(error, L"无效的 ICO 文件：图像数据超出文件范围");
            }
            const uint16_t id = static_cast<uint16_t>(500 + i);
            out->images.emplace_back(data.begin() + offset, data.begin() + offset + bytes);
            out->ids.push_back(id);

            group.push_back(width);
            group.push_back(height);
            group.push_back(colorCount);
            group.push_back(0);
            AppendU16(group, planes);
            AppendU16(group, bitCount);
            AppendU32(group, bytes);
            AppendU16(group, id);
        }
        out->group = std::move(group);
        return true;
    }

    // PNG 图标（Vista+ 支持以 PNG 压缩格式存放 RT_ICON）。
    if (data.size() < 24) return FailRes(error, L"无效的 PNG 文件：文件过小");
    static const uint8_t kPngSignature[8] = {0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A};
    if (std::memcmp(data.data(), kPngSignature, 8) != 0) {
        return FailRes(error, L"无效的 PNG 文件：签名不正确");
    }
    if (Be32(data.data() + 8) != 13 || std::memcmp(data.data() + 12, "IHDR", 4) != 0) {
        return FailRes(error, L"无效的 PNG 文件：缺少 IHDR 块");
    }
    const uint32_t width = Be32(data.data() + 16);
    const uint32_t height = Be32(data.data() + 20);
    if (width == 0 || height == 0) {
        return FailRes(error, L"无效的 PNG 图标：尺寸无效");
    }
    if (width > 256 || height > 256) {
        return FailRes(error, L"PNG 图标尺寸不能超过 256");
    }
    if (data.size() > 0xFFFFFFFFull) {
        return FailRes(error, L"PNG 图标文件过大");
    }
    out->images.push_back(std::move(data));
    out->ids.push_back(500);

    std::vector<uint8_t> group;
    AppendU16(group, 0);
    AppendU16(group, 1);
    AppendU16(group, 1);
    group.push_back(width >= 256 ? 0 : static_cast<uint8_t>(width));
    group.push_back(height >= 256 ? 0 : static_cast<uint8_t>(height));
    group.push_back(0); // colorCount
    group.push_back(0); // reserved
    AppendU16(group, 1);  // planes
    AppendU16(group, 32); // bitCount
    AppendU32(group, static_cast<uint32_t>(out->images.back().size()));
    AppendU16(group, 500);
    out->group = std::move(group);
    return true;
}

struct NameRef {
    bool isId = false;
    WORD id = 0;
    std::wstring name;
};

struct OldRes {
    WORD type = 0;
    bool nameIsId = false;
    WORD nameId = 0;
    std::wstring name;
    WORD lang = 0;
};

BOOL CALLBACK EnumNamesProc(HMODULE, LPCWSTR, LPWSTR name, LONG_PTR lParam) {
    auto* names = reinterpret_cast<std::vector<NameRef>*>(lParam);
    if (!names) return FALSE;
    NameRef ref;
    if (IS_INTRESOURCE(name)) {
        ref.isId = true;
        ref.id = static_cast<WORD>(reinterpret_cast<ULONG_PTR>(name) & 0xFFFF);
    } else {
        ref.name = name ? name : L"";
    }
    names->push_back(std::move(ref));
    return TRUE;
}

BOOL CALLBACK EnumLangsProc(HMODULE, LPCWSTR, LPCWSTR, WORD lang, LONG_PTR lParam) {
    auto* langs = reinterpret_cast<std::vector<WORD>*>(lParam);
    if (!langs) return FALSE;
    langs->push_back(lang);
    return TRUE;
}

void CollectOldResources(HMODULE module, const std::vector<WORD>& types,
                         std::vector<OldRes>* out) {
    for (WORD type : types) {
        std::vector<NameRef> names;
        EnumResourceNamesW(module, MAKEINTRESOURCEW(type), EnumNamesProc,
                           reinterpret_cast<LONG_PTR>(&names));
        for (const NameRef& ref : names) {
            std::vector<WORD> langs;
            LPCWSTR namePtr = ref.isId ? MAKEINTRESOURCEW(ref.id) : ref.name.c_str();
            EnumResourceLanguagesW(module, MAKEINTRESOURCEW(type), namePtr, EnumLangsProc,
                                   reinterpret_cast<LONG_PTR>(&langs));
            for (WORD lang : langs) {
                OldRes entry;
                entry.type = type;
                entry.nameIsId = ref.isId;
                entry.nameId = ref.id;
                entry.name = ref.name;
                entry.lang = lang;
                out->push_back(std::move(entry));
            }
        }
    }
}

HMODULE LoadDataModule(const std::wstring& exePath, std::wstring* error) {
    if (!FileExists(exePath)) {
        FailRes(error, L"目标文件不存在：" + exePath);
        return nullptr;
    }
    HMODULE module = LoadLibraryExW(
        exePath.c_str(), nullptr, LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE);
    if (!module) {
        const DWORD e = GetLastError();
        FailRes(error, Format(L"无法加载启动器文件：%s（Win32 错误 %lu）", exePath.c_str(),
                              static_cast<unsigned long>(e)));
    }
    return module;
}

bool ReadRawResource(HMODULE module, int id, size_t maxBytes, std::vector<uint8_t>* out,
                     bool* found, bool* tooLarge) {
    if (found) *found = false;
    if (tooLarge) *tooLarge = false;
    out->clear();
    HRSRC res = FindResourceW(module, MAKEINTRESOURCEW(id), MAKEINTRESOURCEW(kRtRcData));
    if (!res) return true; // 资源不存在
    if (found) *found = true;
    const DWORD size = SizeofResource(module, res);
    if (size > maxBytes) {
        if (tooLarge) *tooLarge = true;
        return true;
    }
    if (size == 0) return true;
    HGLOBAL handle = LoadResource(module, res);
    if (!handle) return false;
    const void* data = LockResource(handle);
    if (!data) return false;
    out->assign(static_cast<const uint8_t*>(data), static_cast<const uint8_t*>(data) + size);
    return true;
}

struct UpdateHandleGuard {
    HANDLE handle = nullptr;
    ~UpdateHandleGuard() {
        if (handle) EndUpdateResourceW(handle, TRUE);
    }
};

} // namespace

bool ReadLauncherConfigResource(const std::wstring& exePath, std::string* configJson,
                                bool* hasMarker, std::wstring* error) {
    if (error) error->clear();
    if (configJson) configJson->clear();
    if (hasMarker) *hasMarker = false;

    HMODULE module = LoadDataModule(exePath, error);
    if (!module) return false;

    bool ok = true;
    bool markerFound = false;
    bool markerTooLarge = false;
    std::vector<uint8_t> marker;
    if (!ReadRawResource(module, kLauncherMarkerResourceId, 4096, &marker, &markerFound,
                         &markerTooLarge)) {
        FailRes(error, Format(L"读取启动器标记资源失败：%s", exePath.c_str()));
        ok = false;
    } else if (markerFound && !markerTooLarge) {
        // 容忍资源末尾附带 NUL 的写法。
        while (!marker.empty() && marker.back() == 0) marker.pop_back();
        const std::string expected = WideToUtf8(kLauncherMarkerText);
        if (marker.size() == expected.size() &&
            (expected.empty() || std::memcmp(marker.data(), expected.data(), expected.size()) == 0)) {
            if (hasMarker) *hasMarker = true;
        }
    }

    if (ok) {
        bool configFound = false;
        bool configTooLarge = false;
        std::vector<uint8_t> config;
        if (!ReadRawResource(module, kLauncherConfigResourceId, kMaxConfigBytes, &config,
                             &configFound, &configTooLarge)) {
            FailRes(error, Format(L"读取内嵌启动配置资源失败：%s", exePath.c_str()));
            ok = false;
        } else if (configTooLarge) {
            FailRes(error, L"内嵌启动配置超过 1 MB 大小上限");
            ok = false;
        } else if (configFound && !config.empty()) {
            if (configJson) {
                configJson->assign(reinterpret_cast<const char*>(config.data()), config.size());
            }
        }
    }

    FreeLibrary(module);
    return ok;
}

bool IsGeneratedLauncherResource(const std::wstring& exePath) {
    std::string json;
    bool hasMarker = false;
    std::wstring err;
    if (!ReadLauncherConfigResource(exePath, &json, &hasMarker, &err)) return false;
    if (!hasMarker || json.empty()) return false;
    LoaderConfig config;
    std::wstring parseError;
    if (!ParseLoaderConfig(json, &config, &parseError)) return false;
    return true;
}

bool PatchLauncherResources(const std::wstring& exePath, const LauncherResourceOptions& options,
                            std::wstring* error) {
    if (error) error->clear();
    if (!FileExists(exePath)) {
        return FailRes(error, L"目标文件不存在：" + exePath);
    }
    if (options.configJson.empty()) {
        return FailRes(error, L"启动器配置为空");
    }
    if (options.configJson.size() > kMaxConfigBytes) {
        return FailRes(error, L"启动器配置超过 1 MB 大小上限");
    }

    // 可写性 / 占用检查。
    {
        HANDLE probe = CreateFileW(exePath.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ,
                                   nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (probe == INVALID_HANDLE_VALUE) {
            const DWORD e = GetLastError();
            return FailRes(error, Format(L"目标文件不可写（目标文件可能正在运行或被占用）：%s（Win32 错误 %lu）",
                                         exePath.c_str(), static_cast<unsigned long>(e)));
        }
        CloseHandle(probe);
    }

    // 先完成图标和版本数据的解析与构建，失败时不触碰目标文件。
    ParsedIcon icon;
    const bool replaceIcon = !options.iconPath.empty();
    if (replaceIcon) {
        std::wstring iconError;
        if (!ParseIconFile(options.iconPath, &icon, &iconError)) {
            if (error) *error = iconError;
            return false;
        }
    }

    std::vector<uint8_t> versionBlob;
    const bool writeVersion = !options.title.empty();
    if (writeVersion) {
        if (!BuildVersionInfo(options.title, options.version, options.originalFilename,
                              &versionBlob)) {
            return FailRes(error, L"构建版本信息资源失败");
        }
    }

    // 收集要删除的旧资源（按名字与语言枚举）。
    std::vector<OldRes> oldResources;
    if (replaceIcon || writeVersion) {
        HMODULE module = LoadLibraryExW(exePath.c_str(), nullptr,
                                        LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE);
        if (!module) {
            const DWORD e = GetLastError();
            return FailRes(error, Format(L"无法加载目标文件以读取旧资源：%s（Win32 错误 %lu）",
                                         exePath.c_str(), static_cast<unsigned long>(e)));
        }
        std::vector<WORD> types;
        if (replaceIcon) {
            types.push_back(kRtIcon);
            types.push_back(kRtGroupIcon);
        }
        if (writeVersion) types.push_back(kRtVersion);
        CollectOldResources(module, types, &oldResources);
        FreeLibrary(module);
    }

    HANDLE update = BeginUpdateResourceW(exePath.c_str(), FALSE);
    if (!update) {
        const DWORD e = GetLastError();
        return FailRes(error, Format(L"无法打开目标文件进行资源更新（目标文件可能正在运行或被占用）：%s（Win32 错误 %lu）",
                                     exePath.c_str(), static_cast<unsigned long>(e)));
    }
    UpdateHandleGuard guard;
    guard.handle = update;

    auto writeRes = [&](WORD type, LPCWSTR name, LPVOID data, DWORD size) -> bool {
        if (!UpdateResourceW(update, MAKEINTRESOURCEW(type), name, kResLang, data, size)) {
            const DWORD e = GetLastError();
            FailRes(error, Format(L"写入启动器资源失败（目标文件可能正在运行或被占用，Win32 错误 %lu）",
                                  static_cast<unsigned long>(e)));
            return false;
        }
        return true;
    };

    // 1) 删除旧的图标资源 / 版本资源。
    for (const OldRes& old : oldResources) {
        LPCWSTR namePtr = old.nameIsId ? MAKEINTRESOURCEW(old.nameId) : old.name.c_str();
        UpdateResourceW(update, MAKEINTRESOURCEW(old.type), namePtr, old.lang, nullptr, 0);
    }

    // 2) 写入新图标。
    if (replaceIcon) {
        for (size_t i = 0; i < icon.images.size(); ++i) {
            if (!writeRes(kRtIcon, MAKEINTRESOURCEW(icon.ids[i]), icon.images[i].data(),
                          static_cast<DWORD>(icon.images[i].size()))) {
                return false;
            }
        }
        if (!icon.group.empty()) {
            if (!writeRes(kRtGroupIcon, MAKEINTRESOURCEW(kLauncherIconGroupId), icon.group.data(),
                          static_cast<DWORD>(icon.group.size()))) {
                return false;
            }
        }
    }

    // 3) 标记（UTF-8 文本，无 NUL）与配置（UTF-8 JSON）。
    {
        std::string marker = WideToUtf8(kLauncherMarkerText);
        if (!writeRes(kRtRcData, MAKEINTRESOURCEW(kLauncherMarkerResourceId), marker.data(),
                      static_cast<DWORD>(marker.size()))) {
            return false;
        }
        std::string config = options.configJson;
        if (!writeRes(kRtRcData, MAKEINTRESOURCEW(kLauncherConfigResourceId), config.data(),
                      static_cast<DWORD>(config.size()))) {
            return false;
        }
    }

    // 4) 版本资源。
    if (writeVersion && !versionBlob.empty()) {
        if (!writeRes(kRtVersion, MAKEINTRESOURCEW(1), versionBlob.data(),
                      static_cast<DWORD>(versionBlob.size()))) {
            return false;
        }
    }

    const BOOL committed = EndUpdateResourceW(update, FALSE);
    guard.handle = nullptr; // 已结束更新，不再丢弃
    if (!committed) {
        const DWORD e = GetLastError();
        return FailRes(error, Format(L"保存启动器资源失败（目标文件可能正在运行或被占用，Win32 错误 %lu）",
                                     static_cast<unsigned long>(e)));
    }
    return true;
}

} // namespace krkr
