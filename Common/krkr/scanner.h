// KrkrSuite 游戏目录扫描与自动识别。
#pragma once
#include "../core/core.h"
#include "tjs.h"

namespace krkr {

struct ScanCandidate {
    std::wstring value;    // 相对路径（TJS 候选见 TjsCandidate）
    int score = 0;
    std::wstring evidence;
};

struct TjsCandidate {
    std::wstring kind;     // "file" 或 "xp3"
    std::wstring path;     // kind=file：相对文件路径；kind=xp3：相对归档路径
    std::wstring entry;    // kind=xp3：归档内条目路径
    int score = 0;
    std::wstring evidence;
};

// XP3 归档内的图标候选（已读取原始图片字节，按优先级排序）。
struct IconCandidate {
    std::wstring archive;  // 相对游戏根目录的归档路径
    std::wstring entry;    // 归档内条目路径
    int score = 0;
    std::wstring evidence;
    std::vector<uint8_t> data; // PNG/JPG/ICO/BMP 等原始字节
};

struct GameScanResult {
    std::wstring root;
    std::wstring title;
    std::wstring rawTitle;
    std::wstring exe;               // 相对路径，空表示无原启动器
    std::wstring generatedLauncher; // 相对路径，空表示无
    std::wstring mainXp3;           // 相对路径，空表示无
    std::wstring saveDir;           // TJS 原始/展开后的存档路径（可为相对）
    std::wstring iconPath;          // 图标源文件绝对路径（ico/png/exe）
    bool titleFromOriginalTitle = false;
    std::vector<ScanCandidate> exeCandidates;
    std::vector<ScanCandidate> xp3Candidates;
    std::vector<TjsCandidate> tjsCandidates;
    std::vector<IconCandidate> iconCandidates; // 无松散图标时从 XP3 提取的候选
    std::vector<std::wstring> warnings;
    bool cancelled = false;
};

// 扫描游戏根目录及 1~2 层子目录。可取消；扫描本身不修改文件。
GameScanResult ScanGame(const std::wstring& root, const std::atomic<bool>* cancel = nullptr);
// 判断 exe 是否为 KrkrSuite 生成启动器（资源标记 + 可解析配置）。
bool IsGeneratedLauncherFile(const std::wstring& exePath);
// 解析 TJS 存档路径：展开环境变量；相对路径基于 root。
std::wstring ResolveSaveDirectory(const std::wstring& root, const std::wstring& rawSaveDir);

} // namespace krkr
