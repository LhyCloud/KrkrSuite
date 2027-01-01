// KrkrSuite 游戏目录扫描与自动识别实现。
#include "scanner.h"
#include "../core/pathutil.h"
#include "../launcher/launcher_config.h"
#include "../launcher/pe.h"
#include "../launcher/resources.h"
#include "../xp3/xp3.h"

#include <algorithm>
#include <cstring>
#include <set>

namespace krkr {
namespace {

constexpr uint64_t kMaxTjsBytes = 4ull * 1024ull * 1024ull;
constexpr int kMaxFilesPerDir = 20000;
constexpr int kMaxTotalEntries = 100000;
constexpr size_t kMaxWarnings = 50;
constexpr size_t kMaxExeCandidates = 20;
constexpr size_t kMaxXp3Candidates = 30;
constexpr size_t kMaxTjsCandidates = 60;
constexpr size_t kMaxXp3OtherRootTjs = 15;
constexpr int kMaxLooseNonConfigTjsRead = 120;
constexpr uint64_t kMaxXp3IconBytes = 3ull * 1024ull * 1024ull;
constexpr uint64_t kMaxXp3IconShallowBytes = 1024ull * 1024ull;
constexpr size_t kMaxXp3IconCandidates = 4;
constexpr size_t kMaxXp3IconPerArchive = 4;
constexpr wchar_t kScanLimitWarning[] = L"目录过大，已限制扫描范围";

struct FileItem {
    std::wstring name;
    std::wstring nameLower;
    std::wstring stemLower;
    std::wstring rel;
    std::wstring relLower;
    std::wstring full;
    std::wstring dirLeafLower;
    int depth = 0;
    uint64_t size = 0;
};

struct LooseTjs {
    FileItem file;
    int baseScore = 0;
    bool parsed = false;
    KrkrConfigMeta meta;
};

struct ExeInfo {
    FileItem file;
    PeInfo pe;
    bool peOk = false;
    int score = 0;
    bool nameMatched = false;
    std::wstring evidence;
};

struct Xp3TjsEntryInfo {
    std::wstring entry;
    std::wstring lowerBase;
    bool rootLevel = false;
    int score = 0;
    std::wstring desc;
    bool parsed = false;
    KrkrConfigMeta meta;
};

struct Xp3IconMeta {
    size_t index = 0;
    int score = 0;
    std::wstring entry;
    std::wstring entryLower;
    std::wstring evidence;
};

struct Xp3Info {
    FileItem file;
    bool opened = false;
    std::wstring openError;
    size_t entryCount = 0;
    bool hasRootConfig = false;
    bool hasStartup = false;
    std::wstring detection;
    int score = 0;
    std::wstring evidence;
    std::vector<Xp3TjsEntryInfo> tjsEntries;
    std::vector<Xp3IconMeta> iconCandidates;
};

bool IsScanCancelled(const std::atomic<bool>* cancel) {
    return cancel && cancel->load();
}

void AddWarning(GameScanResult& result, const std::wstring& message) {
    if (result.warnings.size() < kMaxWarnings) result.warnings.push_back(message);
}

bool IsBlankChar(wchar_t c) {
    return c == L' ' || c == L'\t' || c == L'\r' || c == L'\n' || c == L'\v' || c == L'\f' || c == 0x3000;
}

std::wstring TrimBlank(const std::wstring& s) {
    size_t a = 0;
    size_t b = s.size();
    while (a < b && IsBlankChar(s[a])) ++a;
    while (b > a && IsBlankChar(s[b - 1])) --b;
    return s.substr(a, b - a);
}

std::wstring BaseNameOf(const std::wstring& path) {
    size_t p = path.find_last_of(L"\\/");
    return p == std::wstring::npos ? path : path.substr(p + 1);
}

std::wstring JoinEvidence(const std::vector<std::wstring>& items) {
    std::wstring out;
    for (size_t i = 0; i < items.size(); ++i) {
        if (i > 0) out += L"；";
        out += items[i];
    }
    return out;
}

bool IsXp3IconExtension(const std::wstring& ext) {
    return ext == L".png" || ext == L".ico" || ext == L".jpg" || ext == L".jpeg" || ext == L".bmp" ||
           ext == L".gif";
}

// 素材目录里的成百上千张图不可能是图标，直接跳过（image/logos 等目录不在此列）。
bool IsBulkImageDirectory(const std::wstring& dirLower) {
    static const wchar_t* const kExact[] = {
        L"bg", L"fg", L"bgm", L"se", L"voice", L"sound", L"movie", L"video", L"rule",
        L"cg", L"chara", L"character", L"face", L"event", L"scenario", L"sysscn",
        L"uipsd", L"parts", L"effect", L"effects", L"background", L"backgrounds",
    };
    for (const wchar_t* d : kExact) {
        if (dirLower == d) return true;
    }
    static const wchar_t* const kBulkParts[] = {
        L"bgeffect", L"bgimage", L"fgimage", L"faceimage", L"background",
    };
    for (const wchar_t* d : kBulkParts) {
        if (dirLower.find(d) != std::wstring::npos) return true;
    }
    return false;
}

// 给 XP3 内图片打分；返回 <=0 表示不视为图标候选。
int ScoreXp3IconEntry(const std::wstring& pathLower, uint64_t size, std::wstring* evidence) {
    if (evidence) evidence->clear();
    if (size == 0 || size > kMaxXp3IconBytes) return 0;
    const std::wstring base = BaseNameOf(pathLower);
    const std::wstring ext = PathExtension(base);
    if (!IsXp3IconExtension(ext)) return 0;
    // UI 拼图部件（@item%button;thumb.png 之类）不是图标。
    if (base.find(L'@') != std::wstring::npos || base.find(L'%') != std::wstring::npos ||
        base.find(L';') != std::wstring::npos) {
        return 0;
    }
    std::vector<std::wstring> dirs;
    size_t start = 0;
    while (true) {
        const size_t slash = pathLower.find(L'\\', start);
        if (slash == std::wstring::npos) break;
        if (slash > start) dirs.push_back(pathLower.substr(start, slash - start));
        start = slash + 1;
    }
    for (const std::wstring& dir : dirs) {
        if (IsBulkImageDirectory(dir)) return 0;
    }
    const int depth = static_cast<int>(dirs.size());
    const std::wstring stem = PathStem(base);
    std::vector<std::wstring> ev;
    int score = 0;
    bool named = false;
    if (stem == L"icon") {
        score += 100;
        named = true;
        ev.push_back(L"显式图标文件");
    } else if (stem.find(L"icon") != std::wstring::npos) {
        score += 50;
        named = true;
        ev.push_back(L"名称含 icon");
    }
    if (stem.find(L"logo") != std::wstring::npos) {
        score += 40;
        named = true;
        ev.push_back(L"名称含 logo");
    }
    if (stem.find(L"thumb") != std::wstring::npos) {
        score += 28;
        named = true;
        ev.push_back(L"名称含 thumb");
    }
    if (stem.find(L"avatar") != std::wstring::npos) {
        score += 28;
        named = true;
        ev.push_back(L"名称含 avatar");
    }
    if (stem.find(L"banner") != std::wstring::npos) {
        score += 24;
        named = true;
        ev.push_back(L"名称含 banner");
    }
    if (stem.find(L"title") != std::wstring::npos) {
        score += 20;
        named = true;
        ev.push_back(L"名称含 title");
    }
    for (const std::wstring& dir : dirs) {
        if (dir.find(L"icon") != std::wstring::npos) {
            score += 25;
            named = true;
            ev.push_back(L"目录含 icon");
        } else if (dir.find(L"logo") != std::wstring::npos) {
            score += 20;
            named = true;
            ev.push_back(L"目录含 logo");
        } else if (dir.find(L"thumb") != std::wstring::npos || dir.find(L"avatar") != std::wstring::npos ||
                   dir.find(L"banner") != std::wstring::npos) {
            score += 10;
            named = true;
            ev.push_back(L"目录含图标关键词");
        }
    }
    // 未命中关键词时只接受根目录/一层子目录的小图。
    if (!named) {
        if (depth > 1) return 0;
        if (size > kMaxXp3IconShallowBytes) return 0;
    }
    if (depth == 0) {
        score += 20;
        ev.push_back(L"位于归档根目录");
    } else if (depth == 1) {
        score += 10;
    } else if (depth == 2) {
        score += 5;
    } else {
        score += 2;
    }
    if (ext == L".ico") score += 14;
    else if (ext == L".png") score += 8;
    else if (ext == L".bmp") score += 4;
    else if (ext == L".jpg" || ext == L".jpeg") score += 2;
    else if (ext == L".gif") score -= 4;
    if (size <= 64ull * 1024ull) score += 12;
    else if (size <= 256ull * 1024ull) score += 8;
    else if (size <= 1024ull * 1024ull) score += 4;
    else if (size <= 2ull * 1024ull * 1024ull) score += 1;
    else score -= 8;
    if (stem.find(L"_cn") != std::wstring::npos || stem.find(L"chs") != std::wstring::npos ||
        stem.find(L"_zh") != std::wstring::npos) {
        score += 2;
        ev.push_back(L"中文版本");
    }
    if (evidence) *evidence = JoinEvidence(ev);
    return score;
}

bool Xp3IconMetaBetter(const Xp3IconMeta& a, const Xp3IconMeta& b) {
    if (a.score != b.score) return a.score > b.score;
    return a.entryLower < b.entryLower;
}

std::wstring RelDirPart(const std::wstring& rel) {
    size_t p = rel.find_last_of(L"\\/");
    return p == std::wstring::npos ? std::wstring() : rel.substr(0, p);
}

std::wstring RootLeafName(const std::wstring& root) {
    std::wstring s = root;
    while (s.size() > 1 && (s.back() == L'\\' || s.back() == L'/')) s.pop_back();
    size_t p = s.find_last_of(L"\\/");
    if (p == std::wstring::npos) return s;
    return s.substr(p + 1);
}

bool FileItemLess(const FileItem& a, const FileItem& b) {
    if (a.depth != b.depth) return a.depth < b.depth;
    if (a.nameLower != b.nameLower) return a.nameLower < b.nameLower;
    return a.relLower < b.relLower;
}

bool IsSkippedDirectory(const std::wstring& name) {
    static const wchar_t* kSkipped[] = {
        L"savedata", L"save", L"saves", L"log", L"logs", L"cache", L"temp", L"tmp",
        L"__macosx", L"system volume information", L"$recycle.bin"
    };
    std::wstring lower = ToLower(name);
    for (const wchar_t* s : kSkipped) {
        if (lower == s) return true;
    }
    return false;
}

// ---------- TJS 文本编码解码 ----------

bool DecodeWithCodePage(const uint8_t* data, size_t size, UINT codePage, DWORD flags, std::wstring& out) {
    out.clear();
    if (size == 0) return true;
    if (size > 0x7FFFFFFFull) return false;
    int len = MultiByteToWideChar(codePage, flags, reinterpret_cast<const char*>(data), (int)size, nullptr, 0);
    if (len <= 0) return false;
    std::wstring buffer;
    buffer.resize((size_t)len);
    int written = MultiByteToWideChar(codePage, flags, reinterpret_cast<const char*>(data), (int)size, &buffer[0], len);
    if (written <= 0) return false;
    buffer.resize((size_t)written);
    out.swap(buffer);
    return true;
}

std::wstring DecodeTjsBytes(const std::vector<uint8_t>& bytes) {
    size_t n = bytes.size();
    if (n == 0) return L"";
    const uint8_t* p = bytes.data();
    if (n >= 3 && p[0] == 0xEF && p[1] == 0xBB && p[2] == 0xBF) {
        std::wstring out;
        if (DecodeWithCodePage(p + 3, n - 3, CP_UTF8, 0, out)) return out;
        return L"";
    }
    if (n >= 2 && p[0] == 0xFF && p[1] == 0xFE) {
        std::wstring out;
        size_t chars = (n - 2) / 2;
        out.resize(chars);
        if (chars > 0) std::memcpy(&out[0], p + 2, chars * 2);
        return out;
    }
    if (n >= 2 && p[0] == 0xFE && p[1] == 0xFF) {
        std::wstring out;
        size_t chars = (n - 2) / 2;
        out.resize(chars);
        for (size_t i = 0; i < chars; ++i) {
            out[i] = (wchar_t)(((uint32_t)p[2 + i * 2] << 8) | (uint32_t)p[3 + i * 2]);
        }
        return out;
    }
    std::wstring out;
    if (DecodeWithCodePage(p, n, CP_UTF8, MB_ERR_INVALID_CHARS, out)) return out;
    // 吉里吉里脚本常见 Shift-JIS；再回退到系统 ANSI。
    if (DecodeWithCodePage(p, n, 932, MB_ERR_INVALID_CHARS, out)) return out;
    if (DecodeWithCodePage(p, n, CP_ACP, 0, out)) return out;
    if (DecodeWithCodePage(p, n, CP_UTF8, 0, out)) return out;
    return L"";
}

bool ReadTjsTextFromFile(const FileItem& file, std::wstring& text, std::wstring* error) {
    if (file.size > kMaxTjsBytes) {
        if (error) *error = L"文件大小超过 4MB";
        return false;
    }
    std::vector<uint8_t> bytes;
    std::wstring err;
    if (!ReadFileAll(file.full, bytes, kMaxTjsBytes, &err)) {
        if (error) *error = err.empty() ? L"读取失败" : err;
        return false;
    }
    text = DecodeTjsBytes(bytes);
    return true;
}

// ---------- 目录枚举 ----------

struct EnumContext {
    const std::atomic<bool>* cancel = nullptr;
    GameScanResult* result = nullptr;
    int totalEntries = 0;
    bool stop = false;
    bool limitWarned = false;
    std::vector<FileItem> exeFiles;
    std::vector<FileItem> xp3Files;
    std::vector<FileItem> tjsFiles;
    std::vector<FileItem> imageFiles;
};

void EnumerateDirectory(const std::wstring& dirFull, const std::wstring& dirRel, int depth, EnumContext& ctx) {
    if (ctx.stop) return;
    std::wstring pattern = dirFull;
    if (!pattern.empty() && pattern.back() != L'\\' && pattern.back() != L'/') pattern.push_back(L'\\');
    pattern += L"*";
    WIN32_FIND_DATAW fd;
    HANDLE handle = FindFirstFileW(pattern.c_str(), &fd);
    if (handle == INVALID_HANDLE_VALUE) return;
    std::wstring dirLeafLower = ToLower(BaseNameOf(dirFull));
    int filesInDir = 0;
    do {
        if (IsScanCancelled(ctx.cancel)) {
            if (ctx.result) ctx.result->cancelled = true;
            ctx.stop = true;
            break;
        }
        std::wstring name = fd.cFileName;
        if (name == L"." || name == L"..") continue;
        if (ctx.totalEntries >= kMaxTotalEntries) {
            ctx.stop = true;
            if (ctx.result && !ctx.limitWarned) {
                AddWarning(*ctx.result, kScanLimitWarning);
                ctx.limitWarned = true;
            }
            break;
        }
        ++ctx.totalEntries;
        bool isDir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        std::wstring full = dirFull;
        if (!full.empty() && full.back() != L'\\' && full.back() != L'/') full.push_back(L'\\');
        full += name;
        std::wstring rel = dirRel.empty() ? name : dirRel + L"\\" + name;
        if (isDir) {
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) continue; // 不跟随联接/符号链接
            if (depth < 2 && !IsSkippedDirectory(name)) {
                EnumerateDirectory(full, rel, depth + 1, ctx);
                if (ctx.stop) break;
            }
            continue;
        }
        ++filesInDir;
        if (filesInDir > kMaxFilesPerDir) {
            ctx.stop = true;
            if (ctx.result && !ctx.limitWarned) {
                AddWarning(*ctx.result, kScanLimitWarning);
                ctx.limitWarned = true;
            }
            break;
        }
        std::wstring ext = ToLower(PathExtension(name));
        bool relevant = ext == L".exe" || ext == L".xp3" || ext == L".tjs" || ext == L".ico" || ext == L".png";
        if (!relevant) continue;
        FileItem item;
        item.name = name;
        item.nameLower = ToLower(name);
        item.stemLower = ToLower(PathStem(name));
        item.rel = rel;
        item.relLower = ToLower(rel);
        item.full = full;
        item.dirLeafLower = dirLeafLower;
        item.depth = depth;
        item.size = ((uint64_t)fd.nFileSizeHigh << 32) | (uint64_t)fd.nFileSizeLow;
        if (ext == L".exe") ctx.exeFiles.push_back(std::move(item));
        else if (ext == L".xp3") ctx.xp3Files.push_back(std::move(item));
        else if (ext == L".tjs") ctx.tjsFiles.push_back(std::move(item));
        else ctx.imageFiles.push_back(std::move(item));
    } while (FindNextFileW(handle, &fd));
    FindClose(handle);
}

// ---------- exe 相关 ----------

bool IsExcludedExeStem(const std::wstring& stemLower) {
    static const wchar_t* kExcluded[] = {
        L"uninstall", L"setup", L"install", L"update", L"updater", L"config", L"register",
        L"vcredist", L"dxsetup", L"crashreport", L"crashhandler", L"readme", L"manual"
    };
    for (const wchar_t* s : kExcluded) {
        if (stemLower.find(s) != std::wstring::npos) return true;
    }
    return false;
}

bool IsEngineImportDll(const std::wstring& dllLower) {
    static const wchar_t* kDlls[] = {L"tjs2.dll", L"krkr.dll", L"krkrz.dll", L"tvp.dll", L"tjs.dll"};
    for (const wchar_t* s : kDlls) {
        if (dllLower == s) return true;
    }
    return false;
}

bool MatchesConfigExeName(const KrkrConfigMeta& meta, const FileItem& exe) {
    std::wstring cfg = TrimBlank(meta.exeName);
    if (cfg.empty()) return false;
    for (wchar_t& c : cfg) {
        if (c == L'/') c = L'\\';
    }
    std::wstring lower = ToLower(cfg);
    while (lower.size() >= 2 && lower[0] == L'.' && lower[1] == L'\\') lower.erase(0, 2);
    if (!lower.empty() && lower[0] == L'\\') lower.erase(0, 1);
    if (lower == exe.nameLower || lower == exe.relLower || lower == exe.stemLower) return true;
    std::wstring base = BaseNameOf(lower);
    if (!base.empty() && base == exe.nameLower) return true;
    return false;
}

const KrkrConfigMeta* FindLooseExeConfigMeta(const std::vector<LooseTjs>& loose, const FileItem& exe) {
    std::wstring dir = RelDirPart(exe.rel);
    for (const auto& t : loose) {
        if (t.file.nameLower != L"config.tjs" || !t.parsed) continue;
        if (RelDirPart(t.file.rel) != dir) continue;
        if (!TrimBlank(t.meta.exeName).empty()) return &t.meta;
    }
    for (const auto& t : loose) {
        if (t.file.nameLower != L"config.tjs" || !t.parsed) continue;
        if (t.file.depth != 0) continue;
        if (!TrimBlank(t.meta.exeName).empty()) return &t.meta;
    }
    return nullptr;
}

bool GeneratedLauncherPointsToRoot(const std::wstring& exeFull, const std::wstring& rootNorm) {
    std::string json;
    bool hasMarker = false;
    std::wstring err;
    if (!ReadLauncherConfigResource(exeFull, &json, &hasMarker, &err)) return false;
    if (!hasMarker) return false;
    LoaderConfig cfg;
    if (!ParseLoaderConfig(json, &cfg, &err)) return false;
    std::wstring gameRoot = cfg.gameRoot.empty() ? L"." : cfg.gameRoot;
    std::wstring resolved = NormalizePath(JoinPath(PathDirName(exeFull), gameRoot));
    return ToLower(resolved) == ToLower(rootNorm);
}

bool IsUsableVersionTitle(const std::wstring& value) {
    std::wstring t = TrimBlank(value);
    if (t.empty()) return false;
    std::wstring lower = ToLower(t);
    static const wchar_t* kGeneric[] = {
        L"program", L"programma", L"application", L"app", L"game", L"unnamed", L"untitled",
        L"no title", L"noname", L"无标题", L"未命名", L"無題", L"テンプレート",
        L"kirikiri", L"krkr", L"krkrz", L"tvp"
    };
    for (const wchar_t* s : kGeneric) {
        if (lower == s) return false;
    }
    return true;
}

// ---------- XP3 TJS 候选 ----------

int RootTjsNamePreference(const std::wstring& lowerBase) {
    static const wchar_t* kKeywords[] = {L"config", L"startup", L"main", L"system", L"init"};
    for (const wchar_t* k : kKeywords) {
        if (lowerBase.find(k) != std::wstring::npos) return 0;
    }
    return 1;
}

} // namespace

bool IsGeneratedLauncherFile(const std::wstring& exePath) {
    if (exePath.empty()) return false;
    if (!FileExists(exePath)) return false;
    return IsGeneratedLauncherResource(exePath);
}

std::wstring ResolveSaveDirectory(const std::wstring& root, const std::wstring& rawSaveDir) {
    std::wstring raw = TrimBlank(rawSaveDir);
    if (raw.empty()) return L"";
    raw = TrimBlank(ExpandEnvironmentVars(raw));
    if (raw.empty()) return L"";
    for (wchar_t& c : raw) {
        if (c == L'/') c = L'\\';
    }
    bool absolute = false;
    if (raw.size() >= 2 && raw[1] == L':') absolute = true; // 盘符
    if (raw.size() >= 2 && raw[0] == L'\\' && raw[1] == L'\\') absolute = true; // UNC
    if (absolute) return NormalizePath(raw);
    return NormalizePath(JoinPath(root, raw));
}

GameScanResult ScanGame(const std::wstring& root, const std::atomic<bool>* cancel) {
    GameScanResult result;
    std::wstring rootNorm = root.empty() ? std::wstring() : NormalizePath(root);
    result.root = rootNorm.empty() ? root : rootNorm;
    if (IsScanCancelled(cancel)) {
        result.cancelled = true;
        return result;
    }
    if (rootNorm.empty() || !DirectoryExists(rootNorm)) {
        AddWarning(result, L"游戏目录不存在");
        return result;
    }

    // 1. 枚举根目录及最多 2 层子目录。
    EnumContext ctx;
    ctx.cancel = cancel;
    ctx.result = &result;
    EnumerateDirectory(rootNorm, L"", 0, ctx);
    if (result.cancelled || ctx.stop) {
        if (result.cancelled) return result;
        // 超出限制时停止；保留已有结果继续评分。
    }
    std::sort(ctx.exeFiles.begin(), ctx.exeFiles.end(), FileItemLess);
    std::sort(ctx.xp3Files.begin(), ctx.xp3Files.end(), FileItemLess);
    std::sort(ctx.tjsFiles.begin(), ctx.tjsFiles.end(), FileItemLess);
    std::sort(ctx.imageFiles.begin(), ctx.imageFiles.end(), FileItemLess);

    // 2. 松散 TJS：先读所有 config.tjs（深度 0..2，大小 <= 4MB），供 exe 匹配和标题/存档解析。
    std::vector<LooseTjs> looseTjs;
    looseTjs.reserve(ctx.tjsFiles.size());
    for (const FileItem& f : ctx.tjsFiles) {
        LooseTjs t;
        t.file = f;
        if (f.nameLower == L"config.tjs") {
            t.baseScore = f.depth == 0 ? 100 : 80;
        } else if (f.nameLower == L"startup.tjs") {
            t.baseScore = 70 - 5 * f.depth;
        } else if (f.nameLower == L"main.tjs") {
            t.baseScore = 40 - 5 * f.depth;
        } else {
            t.baseScore = 10 - 5 * f.depth;
        }
        if (t.baseScore < 0) t.baseScore = 0;
        looseTjs.push_back(std::move(t));
    }
    for (auto& t : looseTjs) {
        if (t.file.nameLower != L"config.tjs") continue;
        if (IsScanCancelled(cancel)) {
            result.cancelled = true;
            return result;
        }
        if (t.file.size > kMaxTjsBytes) continue;
        std::wstring text;
        std::wstring err;
        if (!ReadTjsTextFromFile(t.file, text, &err)) {
            AddWarning(result, L"无法读取 TJS 文件 " + t.file.rel + L"：" + err);
            continue;
        }
        t.parsed = true;
        ParseKrkrConfig(text, &t.meta);
    }

    // 3. exe 分析（生成启动器与候选评分）。
    std::vector<ExeInfo> exeInfos;
    std::wstring generatedRel;
    int generatedPriority = 100;
    for (const FileItem& f : ctx.exeFiles) {
        if (IsScanCancelled(cancel)) {
            result.cancelled = true;
            return result;
        }
        if (IsGeneratedLauncherFile(f.full)) {
            int priority = 3;
            bool pointsRoot = GeneratedLauncherPointsToRoot(f.full, rootNorm);
            if (f.depth == 0 && pointsRoot) priority = 0;
            else if (f.depth == 0) priority = 1;
            else if (pointsRoot) priority = 2;
            if (priority < generatedPriority ||
                (priority == generatedPriority && (generatedRel.empty() || f.relLower < ToLower(generatedRel)))) {
                generatedPriority = priority;
                generatedRel = f.rel;
            }
            continue;
        }
        if (IsExcludedExeStem(f.stemLower)) continue;

        ExeInfo info;
        info.file = f;
        std::vector<std::wstring> ev;
        if (const KrkrConfigMeta* cfg = FindLooseExeConfigMeta(looseTjs, f)) {
            if (MatchesConfigExeName(*cfg, f)) {
                info.score += 60;
                info.nameMatched = true;
                ev.push_back(L"匹配 System.exeName（" + TrimBlank(cfg->exeName) + L"）");
            }
        }
        std::wstring peErr;
        if (ReadPeInfo(f.full, &info.pe, &peErr)) {
            info.peOk = true;
            for (const std::wstring& imp : info.pe.imports) {
                std::wstring lower = ToLower(imp);
                if (IsEngineImportDll(lower)) {
                    info.score += 30;
                    ev.push_back(L"PE 导入 " + lower);
                    break;
                }
            }
            if (!info.pe.fileDescription.empty() || !info.pe.productName.empty()) {
                info.score += 2;
                std::wstring ver = !info.pe.fileDescription.empty() ? info.pe.fileDescription : info.pe.productName;
                ev.push_back(L"版本信息：" + TrimBlank(ver));
            }
        }
        // 位置
        if (f.depth == 0) {
            info.score += 8;
            ev.push_back(L"位于根目录");
        } else if (f.depth == 1) {
            info.score += 4;
            ev.push_back(L"位于第 1 层子目录");
        } else {
            info.score += 2;
            ev.push_back(L"位于第 2 层子目录");
        }
        // 名称
        static const wchar_t* kExactNames[] = {L"krkr", L"krkrz", L"tvp", L"start", L"game", L"play", L"boot"};
        bool exactName = false;
        for (const wchar_t* n : kExactNames) {
            if (f.stemLower == n) {
                exactName = true;
                break;
            }
        }
        if (exactName) {
            info.score += 25;
            ev.push_back(L"名称匹配 " + f.stemLower);
        } else {
            if (f.stemLower.find(L"krkr") != std::wstring::npos) {
                info.score += 20;
                ev.push_back(L"名称含 krkr");
            }
            if (f.stemLower.find(L"game") != std::wstring::npos) {
                info.score += 10;
                ev.push_back(L"名称含 game");
            }
            if (f.stemLower.find(L"start") != std::wstring::npos) {
                info.score += 15;
                ev.push_back(L"名称含 start");
            }
            if (f.stemLower.find(L"play") != std::wstring::npos) {
                info.score += 10;
                ev.push_back(L"名称含 play");
            }
        }
        info.evidence = JoinEvidence(ev);
        exeInfos.push_back(std::move(info));
    }
    std::sort(exeInfos.begin(), exeInfos.end(), [](const ExeInfo& a, const ExeInfo& b) {
        if (a.score != b.score) return a.score > b.score;
        if (a.file.depth != b.file.depth) return a.file.depth < b.file.depth;
        if (a.file.nameLower != b.file.nameLower) return a.file.nameLower < b.file.nameLower;
        return a.file.relLower < b.file.relLower;
    });
    for (const ExeInfo& info : exeInfos) {
        if (result.exeCandidates.size() >= kMaxExeCandidates) break;
        if (info.score <= 0) continue;
        ScanCandidate c;
        c.value = info.file.rel;
        c.score = info.score;
        c.evidence = info.evidence;
        result.exeCandidates.push_back(std::move(c));
    }
    for (const ExeInfo& info : exeInfos) {
        if (info.score >= 15 || info.nameMatched) {
            result.exe = info.file.rel;
            break;
        }
    }
    result.generatedLauncher = generatedRel;

    // 4. XP3 分析：打开归档、读取 TJS 候选、评分。
    std::vector<Xp3Info> xp3Infos;
    xp3Infos.reserve(ctx.xp3Files.size());
    for (const FileItem& f : ctx.xp3Files) {
        if (IsScanCancelled(cancel)) {
            result.cancelled = true;
            return result;
        }
        Xp3Info info;
        info.file = f;
        Xp3Archive archive;
        std::wstring openErr;
        if (archive.Open(f.full, L"", &openErr)) {
            info.opened = true;
            info.entryCount = archive.Entries().size();
            info.detection = archive.DetectionState();
            struct EntryCand {
                size_t index = 0;
                int score = 0;
                int pref = 0;
                std::wstring lowerBase;
                std::wstring pathLower;
                std::wstring desc;
            };
            std::vector<EntryCand> cands;
            std::vector<EntryCand> others;
            const std::vector<Xp3Entry>& entries = archive.Entries();
            for (size_t ei = 0; ei < entries.size(); ++ei) {
                if (IsScanCancelled(cancel)) {
                    result.cancelled = true;
                    return result;
                }
                std::wstring norm = entries[ei].path;
                for (wchar_t& c : norm) {
                    if (c == L'/') c = L'\\';
                }
                while (!norm.empty() && norm.front() == L'\\') norm.erase(0, 1);
                std::wstring base = BaseNameOf(norm);
                std::wstring lowerBase = ToLower(base);
                bool rootLevel = norm.find(L'\\') == std::wstring::npos;
                EntryCand c;
                c.index = ei;
                c.lowerBase = lowerBase;
                c.pathLower = ToLower(norm);
                if (!lowerBase.empty() && IsXp3IconExtension(PathExtension(lowerBase))) {
                    std::wstring iconEvidence;
                    const int iconScore = ScoreXp3IconEntry(c.pathLower, entries[ei].unpackedSize, &iconEvidence);
                    if (iconScore > 0) {
                        Xp3IconMeta im;
                        im.index = ei;
                        im.score = iconScore;
                        im.entry = entries[ei].path;
                        im.entryLower = c.pathLower;
                        im.evidence = std::move(iconEvidence);
                        std::vector<Xp3IconMeta>& icons = info.iconCandidates;
                        icons.push_back(std::move(im));
                        std::sort(icons.begin(), icons.end(), Xp3IconMetaBetter);
                        if (icons.size() > kMaxXp3IconPerArchive) icons.resize(kMaxXp3IconPerArchive);
                    }
                }
                if (lowerBase == L"config.tjs") {
                    if (rootLevel) info.hasRootConfig = true;
                    c.score = rootLevel ? 100 : 80;
                    c.desc = rootLevel ? L"根目录 config.tjs" : L"子目录 config.tjs";
                    cands.push_back(std::move(c));
                } else if (lowerBase == L"startup.tjs") {
                    info.hasStartup = true;
                    c.score = rootLevel ? 70 : 50;
                    c.desc = rootLevel ? L"根目录 startup.tjs" : L"子目录 startup.tjs";
                    cands.push_back(std::move(c));
                } else if (rootLevel && lowerBase == L"main.tjs") {
                    c.score = 40;
                    c.desc = L"根目录 main.tjs";
                    cands.push_back(std::move(c));
                } else if (rootLevel && lowerBase.size() > 4 &&
                           lowerBase.compare(lowerBase.size() - 4, 4, L".tjs") == 0) {
                    c.score = 10;
                    c.pref = RootTjsNamePreference(lowerBase);
                    c.desc = L"根目录脚本";
                    others.push_back(std::move(c));
                }
            }
            std::sort(others.begin(), others.end(), [](const EntryCand& a, const EntryCand& b) {
                if (a.pref != b.pref) return a.pref < b.pref;
                if (a.lowerBase != b.lowerBase) return a.lowerBase < b.lowerBase;
                return a.pathLower < b.pathLower;
            });
            for (size_t i = 0; i < others.size() && i < kMaxXp3OtherRootTjs; ++i) {
                cands.push_back(others[i]);
            }
            std::sort(cands.begin(), cands.end(), [](const EntryCand& a, const EntryCand& b) {
                if (a.score != b.score) return a.score > b.score;
                if (a.pref != b.pref) return a.pref < b.pref;
                if (a.lowerBase != b.lowerBase) return a.lowerBase < b.lowerBase;
                return a.pathLower < b.pathLower;
            });
            for (const EntryCand& c : cands) {
                if (IsScanCancelled(cancel)) {
                    result.cancelled = true;
                    return result;
                }
                const Xp3Entry& entry = entries[c.index];
                std::vector<uint8_t> data;
                std::wstring readErr;
                if (!archive.ReadEntry(entry, data, kMaxTjsBytes, &readErr)) continue;
                std::wstring text = DecodeTjsBytes(data);
                Xp3TjsEntryInfo em;
                em.entry = entry.path;
                em.lowerBase = c.lowerBase;
                em.rootLevel = c.pathLower.find(L'\\') == std::wstring::npos;
                em.score = c.score;
                em.desc = c.desc;
                em.parsed = ParseKrkrConfig(text, &em.meta);
                info.tjsEntries.push_back(std::move(em));
            }
        } else {
            info.opened = false;
            info.openError = openErr;
            AddWarning(result, L"无法解析归档 " + f.rel + L"：" +
                                   (openErr.empty() ? L"未知错误" : openErr));
        }
        xp3Infos.push_back(std::move(info));
    }

    // XP3 评分（体积名次在全部归档中计算）。
    std::vector<uint64_t> sizes;
    sizes.reserve(xp3Infos.size());
    for (const Xp3Info& info : xp3Infos) sizes.push_back(info.file.size);
    std::sort(sizes.begin(), sizes.end(), std::greater<uint64_t>());
    sizes.erase(std::unique(sizes.begin(), sizes.end()), sizes.end());
    uint64_t maxSize = sizes.empty() ? 0 : sizes[0];
    bool hasSecondSize = sizes.size() >= 2;
    uint64_t secondSize = hasSecondSize ? sizes[1] : 0;
    for (Xp3Info& info : xp3Infos) {
        std::vector<std::wstring> ev;
        const std::wstring& n = info.file.nameLower;
        if (n == L"data.xp3") {
            info.score += 40;
            ev.push_back(L"名称 data.xp3");
        } else if (n == L"data2.xp3") {
            info.score += 15;
            ev.push_back(L"名称 data2.xp3");
        } else {
            info.score += 5;
            ev.push_back(L"名称 " + info.file.name);
        }
        if (info.hasRootConfig) {
            info.score += 60;
            ev.push_back(L"包含根目录 config.tjs");
        }
        if (info.hasStartup) {
            info.score += 20;
            ev.push_back(L"包含 startup.tjs");
        }
        if (info.file.depth == 0) {
            info.score += 10;
            ev.push_back(L"位于根目录");
        }
        if (info.file.size == maxSize) {
            info.score += 15;
            ev.push_back(L"体积最大");
        } else if (hasSecondSize && info.file.size == secondSize) {
            info.score += 8;
            ev.push_back(L"体积次大");
        }
        if (info.entryCount > 0) {
            info.score += 5;
            ev.push_back(L"含 " + std::to_wstring(info.entryCount) + L" 个条目");
        }
        if (info.opened) {
            if (!info.detection.empty()) ev.push_back(L"加密状态：" + info.detection);
        } else {
            ev.push_back(L"归档解析失败");
        }
        info.evidence = JoinEvidence(ev);
    }
    std::sort(xp3Infos.begin(), xp3Infos.end(), [](const Xp3Info& a, const Xp3Info& b) {
        if (a.score != b.score) return a.score > b.score;
        if (a.file.nameLower != b.file.nameLower) return a.file.nameLower < b.file.nameLower;
        return a.file.relLower < b.file.relLower;
    });
    for (const Xp3Info& info : xp3Infos) {
        if (result.xp3Candidates.size() >= kMaxXp3Candidates) break;
        ScanCandidate c;
        c.value = info.file.rel;
        c.score = info.score;
        c.evidence = info.evidence;
        result.xp3Candidates.push_back(std::move(c));
    }
    if (!result.xp3Candidates.empty()) result.mainXp3 = result.xp3Candidates.front().value;

    // 5. 解析其余松散 TJS（按基础分排序，限制读取数量以控制耗时）。
    {
        std::vector<size_t> order;
        for (size_t i = 0; i < looseTjs.size(); ++i) {
            if (looseTjs[i].file.nameLower != L"config.tjs") order.push_back(i);
        }
        std::sort(order.begin(), order.end(), [&looseTjs](size_t a, size_t b) {
            const LooseTjs& x = looseTjs[a];
            const LooseTjs& y = looseTjs[b];
            if (x.baseScore != y.baseScore) return x.baseScore > y.baseScore;
            if (x.file.depth != y.file.depth) return x.file.depth < y.file.depth;
            return x.file.relLower < y.file.relLower;
        });
        int readCount = 0;
        for (size_t idx : order) {
            if (readCount >= kMaxLooseNonConfigTjsRead) break;
            if (IsScanCancelled(cancel)) {
                result.cancelled = true;
                return result;
            }
            LooseTjs& t = looseTjs[idx];
            if (t.file.size > kMaxTjsBytes) continue;
            ++readCount;
            std::wstring text;
            std::wstring err;
            if (!ReadTjsTextFromFile(t.file, text, &err)) {
                AddWarning(result, L"无法读取 TJS 文件 " + t.file.rel + L"：" + err);
                continue;
            }
            t.parsed = true;
            ParseKrkrConfig(text, &t.meta);
        }
    }

    // 6. 汇总 TJS 候选（松散 + XP3），去重并排序。
    std::vector<TjsCandidate> allTjs;
    for (const LooseTjs& t : looseTjs) {
        bool hasTitle = t.parsed && t.meta.hasTitle && !TrimBlank(t.meta.rawTitle).empty();
        TjsCandidate c;
        c.kind = L"file";
        c.path = t.file.rel;
        c.score = t.baseScore + (hasTitle ? 10 : 0);
        c.evidence = L"松散文件：" + t.file.rel;
        if (hasTitle) c.evidence += L"；包含 System.title";
        allTjs.push_back(std::move(c));
    }
    for (const Xp3Info& info : xp3Infos) {
        for (const Xp3TjsEntryInfo& em : info.tjsEntries) {
            TjsCandidate c;
            c.kind = L"xp3";
            c.path = info.file.rel;
            c.entry = em.entry;
            c.score = em.score;
            c.evidence = L"XP3 " + info.file.rel + L"：" + em.desc;
            allTjs.push_back(std::move(c));
        }
    }
    std::sort(allTjs.begin(), allTjs.end(), [](const TjsCandidate& a, const TjsCandidate& b) {
        if (a.score != b.score) return a.score > b.score;
        if (a.kind != b.kind) return a.kind < b.kind;
        if (a.path != b.path) return a.path < b.path;
        return a.entry < b.entry;
    });
    {
        std::set<std::wstring> seen;
        for (const TjsCandidate& c : allTjs) {
            if (result.tjsCandidates.size() >= kMaxTjsCandidates) break;
            std::wstring key = c.kind + L"|" + ToLower(c.path) + L"|" + ToLower(c.entry);
            if (!seen.insert(key).second) continue;
            result.tjsCandidates.push_back(c);
        }
    }

    // 7. 按优先级采纳配置字段：松散 config.tjs / XP3 config.tjs（标题只取 config.tjs），
    //    exeName/saveDataLocation 再回退到 startup.tjs。
    std::vector<const KrkrConfigMeta*> titleSources;
    std::vector<const KrkrConfigMeta*> metaSources;
    for (const LooseTjs& t : looseTjs) {
        if (t.file.nameLower != L"config.tjs") continue;
        titleSources.push_back(&t.meta);
        metaSources.push_back(&t.meta);
    }
    for (const Xp3Info& info : xp3Infos) {
        for (const Xp3TjsEntryInfo& em : info.tjsEntries) {
            if (em.lowerBase != L"config.tjs") continue;
            titleSources.push_back(&em.meta);
            metaSources.push_back(&em.meta);
        }
    }
    for (const LooseTjs& t : looseTjs) {
        if (t.file.nameLower != L"startup.tjs") continue;
        metaSources.push_back(&t.meta);
    }
    for (const Xp3Info& info : xp3Infos) {
        for (const Xp3TjsEntryInfo& em : info.tjsEntries) {
            if (em.lowerBase != L"startup.tjs") continue;
            metaSources.push_back(&em.meta);
        }
    }
    std::wstring tjsRawTitle;
    std::wstring tjsTitle;
    for (const KrkrConfigMeta* m : titleSources) {
        if (!m->hasTitle) continue;
        if (TrimBlank(m->rawTitle).empty()) continue;
        std::wstring normalized = TjsNormalizeDisplayText(m->rawTitle);
        if (normalized.empty()) continue;
        tjsRawTitle = m->rawTitle;
        tjsTitle = normalized;
        break;
    }
    std::wstring cfgExeName;
    std::wstring cfgSaveRaw;
    for (const KrkrConfigMeta* m : metaSources) {
        if (cfgExeName.empty() && m->hasExeName && !TrimBlank(m->exeName).empty()) {
            cfgExeName = TrimBlank(m->exeName);
        }
        if (cfgSaveRaw.empty() && m->hasSaveData && !TrimBlank(m->saveDataLocation).empty()) {
            cfgSaveRaw = TrimBlank(m->saveDataLocation);
        }
        if (!cfgExeName.empty() && !cfgSaveRaw.empty()) break;
    }

    // 8. 标题：TJS title -> 原启动器版本信息 -> 目录名。
    if (!tjsTitle.empty()) {
        result.title = tjsTitle;
        result.rawTitle = tjsRawTitle;
        result.titleFromOriginalTitle = true;
    } else {
        std::wstring fallback;
        if (!result.exe.empty()) {
            for (const ExeInfo& info : exeInfos) {
                if (info.file.rel != result.exe) continue;
                if (info.peOk) {
                    if (IsUsableVersionTitle(info.pe.fileDescription)) {
                        fallback = TrimBlank(info.pe.fileDescription);
                    } else if (IsUsableVersionTitle(info.pe.productName)) {
                        fallback = TrimBlank(info.pe.productName);
                    }
                }
                break;
            }
        }
        if (fallback.empty()) fallback = RootLeafName(rootNorm);
        if (fallback.empty()) fallback = rootNorm;
        result.title = fallback;
        result.rawTitle.clear();
        result.titleFromOriginalTitle = false;
    }

    // 9. 存档路径：保留 TJS 原始/展开值（相对路径由 ResolveSaveDirectory 基于 root 解析）。
    if (!cfgSaveRaw.empty()) {
        result.saveDir = TrimBlank(ExpandEnvironmentVars(cfgSaveRaw));
    }

    // 10. 图标：优先目录内 ico/png，其次 selected exe。
    std::wstring titleLower = ToLower(result.title);
    std::wstring exeStemLower = result.exe.empty() ? std::wstring() : ToLower(PathStem(result.exe));
    const FileItem* bestIcon = nullptr;
    int bestIconScore = 0;
    for (const FileItem& img : ctx.imageFiles) {
        const std::wstring& name = img.nameLower;
        const std::wstring& stem = img.stemLower;
        int score = 0;
        bool named = false;
        if (name == L"icon.ico" || name == L"icon.png") {
            score += 60;
            named = true;
        } else if (name.find(L"icon") != std::wstring::npos) {
            score += 30;
            named = true;
        }
        if (name.find(L"logo") != std::wstring::npos) {
            score += 20;
            named = true;
        }
        if (!titleLower.empty() && stem == titleLower) {
            score += 40;
            named = true;
        }
        if (!exeStemLower.empty() && stem == exeStemLower) {
            score += 30;
            named = true;
        }
        if (!img.dirLeafLower.empty() && stem == img.dirLeafLower) {
            score += 25;
            named = true;
        }
        if (img.depth == 0) score += 20;
        else if (img.depth == 1) score += 10;
        else score += 5;
        if (img.depth > 0 && !named) continue;
        bool better = false;
        if (!bestIcon) {
            better = true;
        } else if (score > bestIconScore) {
            better = true;
        } else if (score == bestIconScore) {
            if (img.depth != bestIcon->depth) better = img.depth < bestIcon->depth;
            else if (img.nameLower != bestIcon->nameLower) better = img.nameLower < bestIcon->nameLower;
            else better = img.relLower < bestIcon->relLower;
        }
        if (better) {
            bestIcon = &img;
            bestIconScore = score;
        }
    }
    if (bestIcon) {
        result.iconPath = bestIcon->full;
    } else if (!result.exe.empty()) {
        std::wstring exeFull = JoinPath(rootNorm, result.exe);
        for (const ExeInfo& info : exeInfos) {
            if (info.file.rel == result.exe) {
                exeFull = info.file.full;
                break;
            }
        }
        result.iconPath = exeFull;
    }

    // 11. XP3 图标候选：没有目录内 ico/png 时，按需读取少量候选（exe 仅作为优先尝试）。
    //     读取失败保持安静，不影响扫描结果与 warning。
    if (!bestIcon) {
        struct PickedIcon {
            size_t xp3Index = 0;
            const Xp3IconMeta* meta = nullptr;
        };
        std::vector<PickedIcon> picked;
        for (size_t i = 0; i < xp3Infos.size(); ++i) {
            for (const Xp3IconMeta& meta : xp3Infos[i].iconCandidates) {
                PickedIcon p;
                p.xp3Index = i;
                p.meta = &meta;
                picked.push_back(p);
            }
        }
        std::sort(picked.begin(), picked.end(), [&xp3Infos](const PickedIcon& a, const PickedIcon& b) {
            if (a.meta->score != b.meta->score) return a.meta->score > b.meta->score;
            const Xp3Info& xa = xp3Infos[a.xp3Index];
            const Xp3Info& xb = xp3Infos[b.xp3Index];
            if (xa.score != xb.score) return xa.score > xb.score;
            if (xa.file.nameLower != xb.file.nameLower) return xa.file.nameLower < xb.file.nameLower;
            return a.meta->entryLower < b.meta->entryLower;
        });
        if (picked.size() > kMaxXp3IconCandidates) picked.resize(kMaxXp3IconCandidates);
        std::vector<IconCandidate> found(picked.size());
        std::vector<bool> have(picked.size(), false);
        for (size_t pi = 0; pi < picked.size(); ++pi) {
            bool seenArchive = false;
            for (size_t pj = 0; pj < pi; ++pj) {
                if (picked[pj].xp3Index == picked[pi].xp3Index) {
                    seenArchive = true;
                    break;
                }
            }
            if (seenArchive) continue;
            if (IsScanCancelled(cancel)) {
                result.cancelled = true;
                return result;
            }
            const Xp3Info& info = xp3Infos[picked[pi].xp3Index];
            Xp3Archive archive;
            std::wstring openErr;
            if (!archive.Open(info.file.full, L"", &openErr)) continue;
            for (size_t k = 0; k < picked.size(); ++k) {
                if (picked[k].xp3Index != picked[pi].xp3Index) continue;
                if (IsScanCancelled(cancel)) {
                    result.cancelled = true;
                    return result;
                }
                const Xp3Entry* entry = archive.Find(picked[k].meta->entry);
                if (!entry || entry->unpackedSize == 0 || entry->unpackedSize > kMaxXp3IconBytes) continue;
                std::vector<uint8_t> data;
                std::wstring readErr;
                if (!archive.ReadEntry(*entry, data, kMaxXp3IconBytes, &readErr)) continue;
                if (data.empty()) continue;
                IconCandidate c;
                c.archive = info.file.rel;
                c.entry = entry->path;
                c.score = picked[k].meta->score;
                c.evidence = picked[k].meta->evidence;
                c.data = std::move(data);
                found[k] = std::move(c);
                have[k] = true;
            }
        }
        for (size_t k = 0; k < picked.size(); ++k) {
            if (have[k]) result.iconCandidates.push_back(std::move(found[k]));
        }
    }

    return result;
}

} // namespace krkr
