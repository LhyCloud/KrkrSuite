// KrkrSuite 路径、文件与目录工具。
#pragma once
#include "core.h"

namespace krkr {

std::wstring GetExePath();
std::wstring GetExeDir();
std::wstring GetAppDataDir();       // %APPDATA%\KrkrSuite
std::wstring GetLocalAppDataDir();  // %LOCALAPPDATA%\KrkrSuite
std::wstring NormalizePath(const std::wstring& path); // 绝对路径、统一反斜杠
std::wstring JoinPath(const std::wstring& a, const std::wstring& b);
std::wstring PathDirName(const std::wstring& path);
std::wstring PathFileName(const std::wstring& path);
std::wstring PathExtension(const std::wstring& path); // 小写、带点
std::wstring PathStem(const std::wstring& path);
std::wstring RelativePath(const std::wstring& root, const std::wstring& full); // 不在 root 下返回空
bool IsSubPath(const std::wstring& root, const std::wstring& candidate);
bool FileExists(const std::wstring& path);
bool DirectoryExists(const std::wstring& path);
uint64_t FileSize(const std::wstring& path); // 不存在返回 UINT64_MAX
bool EnsureDirectory(const std::wstring& path);
std::wstring ExpandEnvironmentVars(const std::wstring& s);

bool ReadFileAll(const std::wstring& path, std::vector<uint8_t>& out, uint64_t maxBytes, std::wstring* error = nullptr);
bool ReadTextFile(const std::wstring& path, std::string& out, uint64_t maxBytes, std::wstring* error = nullptr);
// 原子写入：同目录临时文件 -> 校验回调 -> 备份旧文件 -> 替换。
bool WriteFileAtomic(const std::wstring& path, const std::string& data, bool backupOld,
                     const std::function<bool(const std::string&)>& validator, std::wstring* error = nullptr);
bool WriteTextFile(const std::wstring& path, const std::string& data, std::wstring* error = nullptr);
bool CopyFileTo(const std::wstring& src, const std::wstring& dst, bool overwrite, std::wstring* error = nullptr);
// 递归枚举，返回完整路径。
std::vector<std::wstring> ListDirectory(const std::wstring& dir, bool recursive, int maxDepth = 64);
std::vector<std::wstring> ListSubDirectories(const std::wstring& dir);

std::wstring SanitizeFileName(const std::wstring& name);
// 归档内路径：统一 '/', 拒绝绝对路径、盘符、'..' 与空路径。
bool NormalizeArchivePath(const std::wstring& in, std::wstring* out, std::wstring* error = nullptr);
// 解压目标：在 baseDir 内拼接，非法字符替换为 '_'。
bool SafeExtractTarget(const std::wstring& baseDir, const std::wstring& entryPath, std::wstring* out, std::wstring* error = nullptr);

std::wstring QuoteArgument(const std::wstring& arg);
bool OpenInExplorer(const std::wstring& path, bool selectFile);
bool OpenUrl(const std::wstring& url);
bool OpenFileWithAssociatedApp(const std::wstring& path);

} // namespace krkr
