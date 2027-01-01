// KrkrSuite 主题：纯白/纯黑、无渐变、无半透明（除禁用态）。间距 4 基准，圆角 6px。
#pragma once
#include "../core/core.h"
#include <d2d1.h>

namespace krkr {

enum class ThemeMode { System = 0, Light = 1, Dark = 2 };

struct ThemeColors {
    D2D1_COLOR_F bg;
    D2D1_COLOR_F text;
    D2D1_COLOR_F subtext;
    D2D1_COLOR_F border;
    D2D1_COLOR_F accent;
    D2D1_COLOR_F accentText;
    D2D1_COLOR_F hover;
    D2D1_COLOR_F pressed;
    D2D1_COLOR_F disabledText;
    D2D1_COLOR_F danger;
    D2D1_COLOR_F selectedBg;
};

bool SystemPrefersDark();
D2D1_COLOR_F ColorFromHex(const std::wstring& hex, D2D1_COLOR_F fallback);
D2D1_COLOR_F ColorFromHex(const std::wstring& hex);
std::wstring ColorToHex(D2D1_COLOR_F color);
ThemeColors BuildTheme(bool dark, D2D1_COLOR_F accent);

} // namespace krkr
