// 最小 PE 依赖/版本信息读取。
#pragma once
#include "../core/core.h"

namespace krkr {

struct PeInfo {
    bool valid = false;
    bool is64 = false;
    uint32_t machine = 0;
    std::vector<std::wstring> imports;       // 导入表 DLL 名（原始大小写）
    std::vector<std::wstring> delayImports;  // 延迟导入 DLL 名
    std::wstring fileDescription;
    std::wstring productName;
    std::wstring fileVersion;
    std::wstring originalFilename;
};

bool ReadPeInfo(const std::wstring& path, PeInfo* out, std::wstring* error = nullptr);
std::vector<std::wstring> ReadPeImports(const std::wstring& path);
bool ReadPeVersionString(const std::wstring& path, const std::wstring& key, std::wstring* out);

} // namespace krkr
