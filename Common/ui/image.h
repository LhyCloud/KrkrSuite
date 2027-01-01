// WIC 图片读写辅助（图标缓存、窗口图标）。
#pragma once
#include "../core/core.h"

namespace krkr {

struct SimpleImage {
    int width = 0;
    int height = 0;
    std::vector<uint8_t> bgra; // 非预乘，自上而下
};

bool DecodeImageBytesToBgra(const uint8_t* data, size_t size, SimpleImage* out);
bool DecodeImageFileToBgra(const std::wstring& path, SimpleImage* out);
// 按比例缩小到最长边不超过 maxSide（不放大；透明边缘按预乘方式缩放）。
bool ResizeImageToMaxSide(const SimpleImage& src, int maxSide, SimpleImage* out);
bool SaveBgraToPngFile(const std::wstring& path, int width, int height, const std::vector<uint8_t>& bgra);
bool SaveBgraToIcoFile(const std::wstring& path, int width, int height, const std::vector<uint8_t>& bgra);
HICON LoadHIconFromFile(const std::wstring& path, int size);
bool ExtractExeIconToPng(const std::wstring& exePath, const std::wstring& pngPath, int size);

} // namespace krkr
