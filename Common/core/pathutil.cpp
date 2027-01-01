// KrkrSuite 核心实现：路径、文件系统、归档路径与 Shell 辅助函数。
#include "pathutil.h"
#include "core.h"
#include <shlobj.h>
#include <shellapi.h>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <limits>
#include <string>
#include <utility>
#include <vector>

#pragma comment(lib, "shell32.lib")

namespace krkr {

namespace {

bool IsSep(wchar_t c) { return c == L'\\' || c == L'/'; }

bool IsDriveLetter(wchar_t c) {
    return (c >= L'A' && c <= L'Z') || (c >= L'a' && c <= L'z');
}

bool IsDriveAbsolute(const std::wstring& p) {
    return p.size() >= 2 && p[1] == L':' && IsDriveLetter(p[0]);
}

bool IsUncPath(const std::wstring& p) {
    if (p.size() < 2 || !IsSep(p[0]) || !IsSep(p[1])) return false;
    if (p.size() >= 3 && (p[2] == L'?' || p[2] == L'.')) return false;
    return true;
}

bool IsAbsolutePath(const std::wstring& p) {
    return IsDriveAbsolute(p) || IsUncPath(p);
}

std::wstring ConvertSlashes(std::wstring s) {
    for (wchar_t& c : s) {
        if (c == L'/') c = L'\\';
    }
    return s;
}

std::wstring StripExtendedPrefix(const std::wstring& p) {
    if (p.size() >= 8 && p.compare(0, 8, L"\\\\?\\UNC\\") == 0) {
        return L"\\\\" + p.substr(8);
    }
    if (p.size() >= 4 && p.compare(0, 4, L"\\\\?\\") == 0) {
        return p.substr(4);
    }
    return p;
}

// 为 Win32 文件 API 准备路径：绝对路径过长时添加 \\?\ 前缀。
std::wstring ToLongPath(const std::wstring& path) {
    if (path.empty()) return path;
    if (path.size() >= 4 && path.compare(0, 4, L"\\\\?\\") == 0) return path;
    std::wstring p = ConvertSlashes(path);
    if (p.size() < 248) return p;
    if (IsDriveAbsolute(p) && p.size() >= 3 && IsSep(p[2])) {
        return L"\\\\?\\" + p;
    }
    if (IsUncPath(p)) {
        return L"\\\\?\\UNC\\" + p.substr(2);
    }
    return p;
}

bool TryGetFullPathName(const std::wstring& path, std::wstring* out) {
    DWORD needed = GetFullPathNameW(path.c_str(), 0, nullptr, nullptr);
    if (needed == 0) return false;
    for (int attempt = 0; attempt < 2; ++attempt) {
        std::wstring buffer(static_cast<size_t>(needed), L'\0');
        const DWORD n = GetFullPathNameW(path.c_str(), needed, buffer.data(), nullptr);
        if (n == 0) return false;
        if (n < needed) {
            buffer.resize(n);
            *out = buffer;
            return true;
        }
        needed = n;
    }
    return false;
}

std::wstring ReadEnvironmentVariable(const wchar_t* name) {
    const DWORD needed = GetEnvironmentVariableW(name, nullptr, 0);
    if (needed == 0) return std::wstring();
    std::wstring value(static_cast<size_t>(needed), L'\0');
    const DWORD n = GetEnvironmentVariableW(name, value.data(), needed);
    if (n == 0 || n >= needed) return std::wstring();
    value.resize(n);
    return value;
}

void SetError(std::wstring* error, const std::wstring& message) {
    if (error) *error = message;
}

std::wstring Win32ErrorText(DWORD code) {
    LPWSTR buffer = nullptr;
    const DWORD n = FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
                                       FORMAT_MESSAGE_IGNORE_INSERTS,
                                   nullptr, code, 0, reinterpret_cast<LPWSTR>(&buffer), 0, nullptr);
    std::wstring text;
    if (n > 0 && buffer != nullptr) {
        text.assign(buffer, n);
        LocalFree(buffer);
        while (!text.empty() &&
               (text.back() == L'\r' || text.back() == L'\n' || text.back() == L' ' || text.back() == L'\t')) {
            text.pop_back();
        }
    }
    return text;
}

std::wstring Win32ErrorSuffix(DWORD code) {
    const std::wstring message = Win32ErrorText(code);
    if (message.empty()) {
        return Format(L"Win32 错误 %lu", static_cast<unsigned long>(code));
    }
    return Format(L"Win32 错误 %lu：%s", static_cast<unsigned long>(code), message.c_str());
}

bool NameLess(const std::wstring& a, const std::wstring& b) {
    const int cmp = CompareStringOrdinal(a.c_str(), static_cast<int>(a.size()),
                                         b.c_str(), static_cast<int>(b.size()), TRUE);
    if (cmp == CSTR_LESS_THAN) return true;
    if (cmp == CSTR_GREATER_THAN) return false;
    return a < b;
}

bool WriteFileData(const std::wstring& path, const std::string& data, DWORD disposition, std::wstring* error) {
    const std::wstring longPath = ToLongPath(path);
    HANDLE handle = CreateFileW(longPath.c_str(), GENERIC_WRITE, 0, nullptr, disposition,
                                FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        const DWORD err = GetLastError();
        SetError(error, Format(L"创建文件失败：%s（%s）", path.c_str(), Win32ErrorSuffix(err).c_str()));
        return false;
    }
    size_t offset = 0;
    while (offset < data.size()) {
        const DWORD chunk = static_cast<DWORD>((std::min)(data.size() - offset, static_cast<size_t>(1u << 20)));
        DWORD written = 0;
        if (!WriteFile(handle, data.data() + offset, chunk, &written, nullptr)) {
            const DWORD err = GetLastError();
            CloseHandle(handle);
            SetError(error, Format(L"写入文件失败：%s（%s）", path.c_str(), Win32ErrorSuffix(err).c_str()));
            return false;
        }
        if (written == 0) {
            CloseHandle(handle);
            SetError(error, Format(L"写入文件失败：%s（写入 0 字节）", path.c_str()));
            return false;
        }
        offset += written;
    }
    if (!FlushFileBuffers(handle)) {
        const DWORD err = GetLastError();
        CloseHandle(handle);
        SetError(error, Format(L"刷新文件缓冲失败：%s（%s）", path.c_str(), Win32ErrorSuffix(err).c_str()));
        return false;
    }
    CloseHandle(handle);
    return true;
}

} // namespace

// ---------------------------------------------------------------------------
// 目录与路径辅助
// ---------------------------------------------------------------------------

std::wstring GetExePath() {
    std::wstring buffer(260, L'\0');
    for (;;) {
        const DWORD n = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (n == 0) return std::wstring();
        if (static_cast<size_t>(n) < buffer.size()) {
            buffer.resize(n);
            return buffer;
        }
        if (buffer.size() >= 65536) {
            buffer.resize(n);
            return buffer;
        }
        buffer.resize(buffer.size() * 2);
    }
}

std::wstring GetExeDir() {
    return PathDirName(GetExePath());
}

namespace {

std::wstring GetKnownAppDataDir(int csidl, const wchar_t* envName) {
    wchar_t folder[MAX_PATH] = {};
    std::wstring base;
    if (SUCCEEDED(SHGetFolderPathW(nullptr, csidl, nullptr, SHGFP_TYPE_CURRENT, folder)) && folder[0] != L'\0') {
        base = folder;
    }
    if (base.empty()) {
        base = ReadEnvironmentVariable(envName);
    }
    if (base.empty()) return std::wstring();
    return JoinPath(base, kAppName);
}

} // namespace

std::wstring GetAppDataDir() {
    return GetKnownAppDataDir(CSIDL_APPDATA, L"APPDATA");
}

std::wstring GetLocalAppDataDir() {
    return GetKnownAppDataDir(CSIDL_LOCAL_APPDATA, L"LOCALAPPDATA");
}

std::wstring NormalizePath(const std::wstring& path) {
    if (path.empty()) return std::wstring();
    std::wstring full;
    if (!TryGetFullPathName(path, &full)) {
        const std::wstring alt = ToLongPath(path);
        if (alt == path || !TryGetFullPathName(alt, &full)) return std::wstring();
    }
    full = ConvertSlashes(StripExtendedPrefix(full));
    while (full.size() > 3 && full.back() == L'\\') {
        full.pop_back();
    }
    return full;
}

std::wstring JoinPath(const std::wstring& a, const std::wstring& b) {
    if (a.empty()) return b;
    if (b.empty()) return a;
    if (IsAbsolutePath(b) || IsSep(b[0])) return b;
    std::wstring out = a;
    if (!IsSep(out.back())) out.push_back(L'\\');
    out += b;
    return out;
}

namespace {

size_t UncRootLength(const std::wstring& p) {
    if (p.size() < 2 || !IsSep(p[0]) || !IsSep(p[1])) return 0;
    if (p.size() >= 3 && (p[2] == L'?' || p[2] == L'.')) return 0;
    size_t i = 2;
    while (i < p.size() && !IsSep(p[i])) ++i;
    if (i >= p.size()) return 0;
    ++i;
    const size_t shareStart = i;
    while (i < p.size() && !IsSep(p[i])) ++i;
    if (i == shareStart) return 0;
    return i;
}

} // namespace

std::wstring PathDirName(const std::wstring& path) {
    if (path.empty()) return std::wstring();
    std::wstring p = path;
    while (p.size() > 1 && IsSep(p.back())) {
        if (p.size() == 3 && p[1] == L':' && IsSep(p[2])) break;
        p.pop_back();
    }
    if (p.empty()) return std::wstring();
    const size_t uncRoot = UncRootLength(p);
    if (uncRoot > 0 && p.size() <= uncRoot) return p;
    const size_t pos = p.find_last_of(L"\\/");
    if (pos == std::wstring::npos) return std::wstring();
    if (uncRoot > 0 && pos < uncRoot) return p;
    if (pos == 0) return p.substr(0, 1);
    if (pos == 2 && p[1] == L':' && IsSep(p[2])) return p.substr(0, 3);
    return p.substr(0, pos);
}

std::wstring PathFileName(const std::wstring& path) {
    if (path.empty()) return std::wstring();
    std::wstring p = path;
    while (!p.empty() && IsSep(p.back())) {
        if (p.size() == 3 && p[1] == L':' && IsSep(p[2])) {
            p.clear();
            break;
        }
        p.pop_back();
    }
    if (p.empty()) return std::wstring();
    const size_t pos = p.find_last_of(L"\\/");
    std::wstring name = (pos == std::wstring::npos) ? p : p.substr(pos + 1);
    if (name.size() == 2 && name[1] == L':') return std::wstring();
    return name;
}

std::wstring PathExtension(const std::wstring& path) {
    const std::wstring name = PathFileName(path);
    const size_t dot = name.find_last_of(L'.');
    if (dot == std::wstring::npos || dot == 0) return std::wstring();
    return ToLower(name.substr(dot));
}

std::wstring PathStem(const std::wstring& path) {
    const std::wstring name = PathFileName(path);
    const size_t dot = name.find_last_of(L'.');
    if (dot == std::wstring::npos || dot == 0) return name;
    return name.substr(0, dot);
}

bool IsSubPath(const std::wstring& root, const std::wstring& candidate) {
    const std::wstring r = NormalizePath(root);
    const std::wstring c = NormalizePath(candidate);
    if (r.empty() || c.empty()) return false;
    if (c.size() < r.size()) return false;
    const int cmp = CompareStringOrdinal(r.c_str(), static_cast<int>(r.size()),
                                         c.c_str(), static_cast<int>(r.size()), TRUE);
    if (cmp != CSTR_EQUAL) return false;
    if (c.size() == r.size()) return true;
    if (r.back() == L'\\') return true;
    return c[r.size()] == L'\\';
}

std::wstring RelativePath(const std::wstring& root, const std::wstring& full) {
    if (!IsSubPath(root, full)) return std::wstring();
    const std::wstring r = NormalizePath(root);
    const std::wstring f = NormalizePath(full);
    if (r.empty() || f.empty()) return std::wstring();
    if (CompareStringOrdinal(r.c_str(), static_cast<int>(r.size()),
                             f.c_str(), static_cast<int>(r.size()), TRUE) != CSTR_EQUAL) {
        return std::wstring();
    }
    if (f.size() <= r.size()) return std::wstring();
    size_t start = r.size();
    if (r.back() != L'\\' && start < f.size() && f[start] == L'\\') ++start;
    return f.substr(start);
}

// ---------------------------------------------------------------------------
// 文件系统
// ---------------------------------------------------------------------------

bool FileExists(const std::wstring& path) {
    if (path.empty()) return false;
    const DWORD attrs = GetFileAttributesW(ToLongPath(path).c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

bool DirectoryExists(const std::wstring& path) {
    if (path.empty()) return false;
    const DWORD attrs = GetFileAttributesW(ToLongPath(path).c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

uint64_t FileSize(const std::wstring& path) {
    if (path.empty()) return UINT64_MAX;
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!GetFileAttributesExW(ToLongPath(path).c_str(), GetFileExInfoStandard, &data)) {
        return UINT64_MAX;
    }
    return (static_cast<uint64_t>(data.nFileSizeHigh) << 32) | static_cast<uint64_t>(data.nFileSizeLow);
}

bool EnsureDirectory(const std::wstring& path) {
    if (path.empty()) return false;
    const std::wstring full = NormalizePath(path);
    if (full.empty()) return false;
    if (DirectoryExists(full)) return true;

    size_t start = 0;
    if (IsDriveAbsolute(full) && full.size() >= 3 && IsSep(full[2])) {
        start = 3;
    } else if (IsUncPath(full)) {
        start = UncRootLength(full);
    } else if (IsSep(full[0])) {
        start = 1;
    }

    for (size_t i = start; i <= full.size(); ++i) {
        if (i == full.size() || IsSep(full[i])) {
            if (i > start) {
                const std::wstring sub = full.substr(0, i);
                if (!CreateDirectoryW(ToLongPath(sub).c_str(), nullptr)) {
                    const DWORD err = GetLastError();
                    if (err != ERROR_ALREADY_EXISTS && !DirectoryExists(sub)) return false;
                }
            }
        }
    }
    return DirectoryExists(full);
}

std::wstring ExpandEnvironmentVars(const std::wstring& s) {
    if (s.empty()) return std::wstring();
    DWORD needed = ExpandEnvironmentStringsW(s.c_str(), nullptr, 0);
    if (needed == 0) return s;
    std::wstring buffer(static_cast<size_t>(needed), L'\0');
    DWORD n = ExpandEnvironmentStringsW(s.c_str(), buffer.data(), needed);
    if (n == 0) return s;
    if (n > needed) {
        buffer.resize(n);
        n = ExpandEnvironmentStringsW(s.c_str(), buffer.data(), n);
        if (n == 0 || n > buffer.size()) return s;
    }
    buffer.resize(n > 0 ? static_cast<size_t>(n - 1) : 0);
    return buffer;
}

bool ReadFileAll(const std::wstring& path, std::vector<uint8_t>& out, uint64_t maxBytes, std::wstring* error) {
    if (error) error->clear();
    out.clear();
    if (path.empty()) {
        SetError(error, L"读取文件失败：路径为空");
        return false;
    }
    const std::wstring longPath = ToLongPath(path);
    HANDLE handle = CreateFileW(longPath.c_str(), GENERIC_READ,
                                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        const DWORD err = GetLastError();
        SetError(error, Format(L"打开文件失败：%s（%s）", path.c_str(), Win32ErrorSuffix(err).c_str()));
        return false;
    }
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(handle, &size)) {
        const DWORD err = GetLastError();
        CloseHandle(handle);
        SetError(error, Format(L"获取文件大小失败：%s（%s）", path.c_str(), Win32ErrorSuffix(err).c_str()));
        return false;
    }
    if (size.QuadPart < 0) {
        CloseHandle(handle);
        SetError(error, Format(L"文件大小无效：%s", path.c_str()));
        return false;
    }
    const uint64_t total = static_cast<uint64_t>(size.QuadPart);
    if (total > maxBytes) {
        CloseHandle(handle);
        SetError(error, Format(L"文件过大：%s（%llu 字节，上限 %llu 字节）", path.c_str(),
                               static_cast<unsigned long long>(total),
                               static_cast<unsigned long long>(maxBytes)));
        return false;
    }
    if (total > static_cast<uint64_t>((std::numeric_limits<size_t>::max)())) {
        CloseHandle(handle);
        SetError(error, Format(L"文件过大：%s（%llu 字节）", path.c_str(),
                               static_cast<unsigned long long>(total)));
        return false;
    }

    out.resize(static_cast<size_t>(total));
    size_t offset = 0;
    while (offset < out.size()) {
        const DWORD chunk = static_cast<DWORD>((std::min)(out.size() - offset, static_cast<size_t>(1u << 20)));
        DWORD got = 0;
        if (!ReadFile(handle, out.data() + offset, chunk, &got, nullptr)) {
            const DWORD err = GetLastError();
            CloseHandle(handle);
            out.clear();
            SetError(error, Format(L"读取文件失败：%s（%s）", path.c_str(), Win32ErrorSuffix(err).c_str()));
            return false;
        }
        if (got == 0) break;
        offset += got;
    }
    CloseHandle(handle);
    out.resize(offset);
    return true;
}

bool ReadTextFile(const std::wstring& path, std::string& out, uint64_t maxBytes, std::wstring* error) {
    if (error) error->clear();
    out.clear();
    std::vector<uint8_t> bytes;
    if (!ReadFileAll(path, bytes, maxBytes, error)) return false;
    if (!bytes.empty()) {
        out.assign(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    }
    return true;
}

bool WriteFileAtomic(const std::wstring& path, const std::string& data, bool backupOld,
                     const std::function<bool(const std::string&)>& validator, std::wstring* error) {
    if (error) error->clear();
    if (path.empty()) {
        SetError(error, L"写入文件失败：路径为空");
        return false;
    }
    const std::wstring tmpPath = Format(L"%s.tmp-%lu", path.c_str(),
                                        static_cast<unsigned long>(GetCurrentProcessId()));
    if (!WriteFileData(tmpPath, data, CREATE_ALWAYS, error)) {
        DeleteFileW(ToLongPath(tmpPath).c_str());
        return false;
    }

    if (validator) {
        std::string tempContent;
        std::wstring verifyError;
        bool valid = ReadTextFile(tmpPath, tempContent, data.size(), &verifyError);
        if (valid) {
            try {
                valid = validator(tempContent);
            } catch (...) {
                valid = false;
            }
        }
        if (valid && tempContent != data) valid = false;
        if (!valid) {
            DeleteFileW(ToLongPath(tmpPath).c_str());
            std::wstring message = L"临时文件校验失败：" + tmpPath;
            if (!verifyError.empty()) message += L"（" + verifyError + L"）";
            SetError(error, message);
            return false;
        }
    }

    if (backupOld && FileExists(path)) {
        const std::wstring backupPath = path + L".bak";
        bool backupOk = false;
        DWORD backupError = 0;
        if (CopyFileW(ToLongPath(path).c_str(), ToLongPath(backupPath).c_str(), FALSE)) {
            backupOk = true;
        } else {
            backupError = GetLastError();
        }
        // 目标已存在 .bak 时允许覆盖；其余错误视为备份失败。
        if (!backupOk && (backupError == ERROR_FILE_EXISTS || backupError == ERROR_ALREADY_EXISTS)) {
            if (CopyFileW(ToLongPath(path).c_str(), ToLongPath(backupPath).c_str(), TRUE)) {
                backupOk = true;
            } else {
                backupError = GetLastError();
            }
        }
        if (!backupOk) {
            DeleteFileW(ToLongPath(tmpPath).c_str());
            SetError(error, Format(L"备份旧文件失败：%s（%s）", path.c_str(),
                                   Win32ErrorSuffix(backupError).c_str()));
            return false;
        }
    }

    if (!MoveFileExW(ToLongPath(tmpPath).c_str(), ToLongPath(path).c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        const DWORD err = GetLastError();
        DeleteFileW(ToLongPath(tmpPath).c_str());
        SetError(error, Format(L"替换目标文件失败：%s（%s）", path.c_str(), Win32ErrorSuffix(err).c_str()));
        return false;
    }
    return true;
}

bool WriteTextFile(const std::wstring& path, const std::string& data, std::wstring* error) {
    if (error) error->clear();
    if (path.empty()) {
        SetError(error, L"写入文件失败：路径为空");
        return false;
    }
    return WriteFileData(path, data, CREATE_ALWAYS, error);
}

bool CopyFileTo(const std::wstring& src, const std::wstring& dst, bool overwrite, std::wstring* error) {
    if (error) error->clear();
    if (src.empty() || dst.empty()) {
        SetError(error, L"复制文件失败：路径为空");
        return false;
    }
    if (!CopyFileW(ToLongPath(src).c_str(), ToLongPath(dst).c_str(), overwrite ? FALSE : TRUE)) {
        const DWORD err = GetLastError();
        SetError(error, Format(L"复制文件失败：%s -> %s（%s）", src.c_str(), dst.c_str(),
                               Win32ErrorSuffix(err).c_str()));
        return false;
    }
    return true;
}

namespace {

std::vector<std::wstring> ListDirRecursive(const std::wstring& dir, bool recursive, int maxDepth, int depth) {
    std::vector<std::wstring> result;
    std::wstring pattern = dir;
    if (!pattern.empty() && !IsSep(pattern.back())) pattern.push_back(L'\\');
    pattern.push_back(L'*');

    WIN32_FIND_DATAW data{};
    HANDLE handle = FindFirstFileW(ToLongPath(pattern).c_str(), &data);
    if (handle == INVALID_HANDLE_VALUE) return result;

    struct Entry {
        std::wstring name;
        DWORD attributes;
    };
    std::vector<Entry> entries;
    do {
        if (std::wcscmp(data.cFileName, L".") == 0 || std::wcscmp(data.cFileName, L"..") == 0) continue;
        Entry entry;
        entry.name = data.cFileName;
        entry.attributes = data.dwFileAttributes;
        entries.push_back(std::move(entry));
    } while (FindNextFileW(handle, &data));
    FindClose(handle);

    std::stable_sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) {
        return NameLess(a.name, b.name);
    });

    for (const Entry& entry : entries) {
        const std::wstring full = JoinPath(dir, entry.name);
        result.push_back(full);
        const bool isDir = (entry.attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        const bool isReparse = (entry.attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
        if (recursive && isDir && !isReparse && depth < maxDepth) {
            std::vector<std::wstring> sub = ListDirRecursive(full, recursive, maxDepth, depth + 1);
            result.insert(result.end(), sub.begin(), sub.end());
        }
    }
    return result;
}

} // namespace

std::vector<std::wstring> ListDirectory(const std::wstring& dir, bool recursive, int maxDepth) {
    std::vector<std::wstring> result;
    if (dir.empty()) return result;
    std::wstring base = NormalizePath(dir);
    if (base.empty()) base = dir;
    return ListDirRecursive(base, recursive, maxDepth, 0);
}

std::vector<std::wstring> ListSubDirectories(const std::wstring& dir) {
    std::vector<std::wstring> result;
    if (dir.empty()) return result;
    std::wstring base = NormalizePath(dir);
    if (base.empty()) base = dir;
    std::wstring pattern = base;
    if (!pattern.empty() && !IsSep(pattern.back())) pattern.push_back(L'\\');
    pattern.push_back(L'*');

    WIN32_FIND_DATAW data{};
    HANDLE handle = FindFirstFileW(ToLongPath(pattern).c_str(), &data);
    if (handle == INVALID_HANDLE_VALUE) return result;

    std::vector<std::wstring> names;
    do {
        if (std::wcscmp(data.cFileName, L".") == 0 || std::wcscmp(data.cFileName, L"..") == 0) continue;
        if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) continue;
        names.emplace_back(data.cFileName);
    } while (FindNextFileW(handle, &data));
    FindClose(handle);

    std::stable_sort(names.begin(), names.end(), NameLess);
    result.reserve(names.size());
    for (const std::wstring& name : names) {
        result.push_back(JoinPath(base, name));
    }
    return result;
}

// ---------------------------------------------------------------------------
// 归档安全路径
// ---------------------------------------------------------------------------

namespace {

bool IsReservedDeviceName(const std::wstring& name) {
    std::wstring base = name;
    const size_t dot = base.find(L'.');
    if (dot != std::wstring::npos) base.resize(dot);
    while (!base.empty() && (base.back() == L' ' || base.back() == L'\t')) base.pop_back();
    base = ToUpper(base);
    if (base == L"CON" || base == L"PRN" || base == L"AUX" || base == L"NUL") return true;
    if (base.size() == 4 &&
        (base.compare(0, 3, L"COM") == 0 || base.compare(0, 3, L"LPT") == 0) &&
        base[3] >= L'1' && base[3] <= L'9') {
        return true;
    }
    return false;
}

bool IsAllUnderscore(const std::wstring& s) {
    if (s.empty()) return false;
    for (wchar_t c : s) {
        if (c != L'_') return false;
    }
    return true;
}

} // namespace

std::wstring SanitizeFileName(const std::wstring& name) {
    std::wstring out;
    out.reserve(name.size());
    for (wchar_t c : name) {
        const bool invalid = c < 0x20 || c == L'<' || c == L'>' || c == L':' || c == L'"' ||
                             c == L'/' || c == L'\\' || c == L'|' || c == L'?' || c == L'*';
        out.push_back(invalid ? L'_' : c);
    }
    while (!out.empty() && (out.back() == L'.' || out.back() == L' ')) out.pop_back();
    if (out.empty() || IsAllUnderscore(out)) return L"_";
    if (IsReservedDeviceName(out)) out.insert(out.begin(), L'_');
    if (out.size() > 120) {
        size_t cut = 120;
        if (cut < out.size() && out[cut] >= 0xDC00 && out[cut] <= 0xDFFF) --cut;
        out.resize(cut);
        while (!out.empty() && (out.back() == L'.' || out.back() == L' ')) out.pop_back();
        if (out.empty() || IsAllUnderscore(out)) return L"_";
    }
    return out;
}

bool NormalizeArchivePath(const std::wstring& in, std::wstring* out, std::wstring* error) {
    if (error) error->clear();
    std::wstring s;
    s.reserve(in.size());
    for (wchar_t c : in) s.push_back(c == L'\\' ? L'/' : c);
    size_t start = 0;
    while (start < s.size() && s[start] == L'/') ++start;

    std::vector<std::wstring> components;
    size_t i = start;
    for (;;) {
        const size_t slash = s.find(L'/', i);
        const size_t end = (slash == std::wstring::npos) ? s.size() : slash;
        if (end > i) {
            std::wstring component = s.substr(i, end - i);
            if (component == L".") {
                SetError(error, L"归档路径包含当前目录组件 \".\"");
                return false;
            }
            if (component == L"..") {
                SetError(error, L"归档路径包含上级目录组件 \"..\"");
                return false;
            }
            if (component.find(L':') != std::wstring::npos) {
                SetError(error, L"归档路径包含非法盘符或流名：" + component);
                return false;
            }
            components.push_back(std::move(component));
        }
        if (slash == std::wstring::npos) break;
        i = slash + 1;
    }
    if (components.empty()) {
        SetError(error, L"归档路径为空");
        return false;
    }
    std::wstring normalized;
    for (size_t k = 0; k < components.size(); ++k) {
        if (k != 0) normalized.push_back(L'/');
        normalized += components[k];
    }
    if (out) *out = normalized;
    return true;
}

bool SafeExtractTarget(const std::wstring& baseDir, const std::wstring& entryPath, std::wstring* out,
                       std::wstring* error) {
    if (error) error->clear();
    std::wstring relative;
    std::wstring normalizeError;
    if (!NormalizeArchivePath(entryPath, &relative, &normalizeError)) {
        SetError(error, normalizeError.empty() ? L"归档路径无效" : normalizeError);
        return false;
    }
    const std::wstring base = NormalizePath(baseDir);
    if (base.empty()) {
        SetError(error, L"解压目标目录无效：" + baseDir);
        return false;
    }

    std::wstring target = base;
    bool replaced = false;
    size_t i = 0;
    for (;;) {
        const size_t slash = relative.find(L'/', i);
        const size_t end = (slash == std::wstring::npos) ? relative.size() : slash;
        const std::wstring component = relative.substr(i, end - i);
        const std::wstring safe = SanitizeFileName(component);
        if (safe != component) replaced = true;
        target = JoinPath(target, safe);
        if (slash == std::wstring::npos) break;
        i = slash + 1;
    }

    const std::wstring normalized = NormalizePath(target);
    if (normalized.empty()) {
        SetError(error, L"无法规范化解压目标路径：" + entryPath);
        return false;
    }
    if (!IsSubPath(base, normalized)) {
        SetError(error, L"解压目标超出目标目录：" + entryPath);
        return false;
    }
    if (out) *out = normalized;
    if (replaced) SetError(error, L"已替换非法字符");
    return true;
}

// ---------------------------------------------------------------------------
// 命令行与 Shell
// ---------------------------------------------------------------------------

std::wstring QuoteArgument(const std::wstring& arg) {
    if (arg.empty()) return L"\"\"";
    bool needQuote = false;
    for (wchar_t c : arg) {
        if (c == L' ' || c == L'\t' || c == L'"') {
            needQuote = true;
            break;
        }
    }
    if (!needQuote) return arg;

    std::wstring out;
    out.reserve(arg.size() + 8);
    out.push_back(L'"');
    size_t backslashes = 0;
    for (wchar_t c : arg) {
        if (c == L'\\') {
            ++backslashes;
        } else if (c == L'"') {
            out.append(backslashes * 2 + 1, L'\\');
            out.push_back(L'"');
            backslashes = 0;
        } else {
            out.append(backslashes, L'\\');
            backslashes = 0;
            out.push_back(c);
        }
    }
    out.append(backslashes * 2, L'\\');
    out.push_back(L'"');
    return out;
}

namespace {

bool ShellOpen(const std::wstring& file, const std::wstring& params, const wchar_t* verb) {
    const HINSTANCE result = ShellExecuteW(nullptr, verb, file.c_str(),
                                           params.empty() ? nullptr : params.c_str(),
                                           nullptr, SW_SHOWNORMAL);
    return reinterpret_cast<INT_PTR>(result) > 32;
}

} // namespace

bool OpenInExplorer(const std::wstring& path, bool selectFile) {
    if (path.empty()) return false;
    std::wstring full = NormalizePath(path);
    if (full.empty()) full = path;
    if (selectFile) {
        const std::wstring params = L"/select,\"" + full + L"\"";
        return ShellOpen(L"explorer.exe", params, L"open");
    }
    return ShellOpen(full, std::wstring(), L"open");
}

bool OpenUrl(const std::wstring& url) {
    if (url.empty()) return false;
    return ShellOpen(url, std::wstring(), L"open");
}

bool OpenFileWithAssociatedApp(const std::wstring& path) {
    if (path.empty()) return false;
    std::wstring full = NormalizePath(path);
    if (full.empty()) full = path;
    return ShellOpen(full, std::wstring(), L"open");
}

} // namespace krkr
