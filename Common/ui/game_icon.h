// 游戏图标缓存归一化：裁掉透明边距并居中放入正方形画布。
#pragma once
#include "image.h"

#include <algorithm>
#include <cstdint>
#include <utility>

namespace krkr {

// 游戏 Logo 通常是整张 1280x720 场景图，Logo 只占左下/右下角一小块；
// 直接缩放成列表图标会只剩一个小点。这里在存在透明像素时，把可见内容裁出、
// 居中放入正方形透明画布，列表按正方形绘制时才能看清。
// 不透明图片保持原样（不猜测背景色）。返回 false 表示没有可见像素或参数无效。
inline bool NormalizeGameIcon(SimpleImage* image) {
    if (!image || image->width <= 0 || image->height <= 0) return false;
    const size_t w = static_cast<size_t>(image->width);
    const size_t h = static_cast<size_t>(image->height);
    if (image->bgra.size() < w * h * 4) return false;
    int minX = image->width;
    int minY = image->height;
    int maxX = -1;
    int maxY = -1;
    size_t transparent = 0;
    for (int y = 0; y < image->height; ++y) {
        const uint8_t* row = image->bgra.data() + static_cast<size_t>(y) * w * 4;
        for (int x = 0; x < image->width; ++x) {
            if (row[x * 4 + 3] < 16) {
                ++transparent;
                continue;
            }
            minX = std::min(minX, x);
            maxX = std::max(maxX, x);
            minY = std::min(minY, y);
            maxY = std::max(maxY, y);
        }
    }
    if (maxX < minX || maxY < minY) return false;
    const size_t pixels = w * h;
    if (transparent * 100 < pixels * 8) return true; // 基本不透明的图标不做裁剪
    const int contentW = maxX - minX + 1;
    const int contentH = maxY - minY + 1;
    if (contentW >= image->width - 2 && contentH >= image->height - 2) return true;
    const int padding = std::max(2, std::max(contentW, contentH) / 16);
    const int side = std::max(contentW, contentH) + padding * 2;
    SimpleImage out;
    out.width = side;
    out.height = side;
    out.bgra.assign(static_cast<size_t>(side) * static_cast<size_t>(side) * 4, 0);
    const int offX = (side - contentW) / 2;
    const int offY = (side - contentH) / 2;
    for (int y = 0; y < contentH; ++y) {
        const uint8_t* src =
            image->bgra.data() + (static_cast<size_t>(minY + y) * w + static_cast<size_t>(minX)) * 4;
        uint8_t* dst = out.bgra.data() +
                       (static_cast<size_t>(offY + y) * static_cast<size_t>(side) + static_cast<size_t>(offX)) * 4;
        std::copy(src, src + static_cast<size_t>(contentW) * 4, dst);
    }
    *image = std::move(out);
    return true;
}

// 图标候选的可见度接近时保留扫描器的排序（显式 icon、中文版本等优先级），
// 只有可见度明显更高（超过 5 个百分点）才替换，避免繁体/简体等极小差异改变语言选择。
inline bool IsClearlyMoreVisibleGameIcon(float candidateScore, float bestScore) {
    return candidateScore > bestScore + 0.05f;
}

} // namespace krkr
