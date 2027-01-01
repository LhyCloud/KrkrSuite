// KrkrSuite 主题实现：系统深浅色探测、颜色解析与主题色表。
#include "theme.h"
#include <cmath>
#include <cstdio>
#include <cwchar>
#include <cwctype>

#pragma comment(lib, "advapi32.lib")

namespace krkr {

namespace {

int HexDigit(wchar_t c) {
    if (c >= L'0' && c <= L'9') return static_cast<int>(c - L'0');
    if (c >= L'a' && c <= L'f') return static_cast<int>(c - L'a') + 10;
    if (c >= L'A' && c <= L'F') return static_cast<int>(c - L'A') + 10;
    return -1;
}

bool ParseHexColor(const std::wstring& text, D2D1_COLOR_F* out) {
    size_t b = 0;
    size_t e = text.size();
    while (b < e && iswspace(text[b]) != 0) ++b;
    while (e > b && iswspace(text[e - 1]) != 0) --e;
    std::wstring s = text.substr(b, e - b);
    if (!s.empty() && s[0] == L'#') s.erase(s.begin());
    if (s.size() != 6 && s.size() != 8) return false;
    uint32_t v = 0;
    for (wchar_t c : s) {
        int d = HexDigit(c);
        if (d < 0) return false;
        v = (v << 4) | static_cast<uint32_t>(d);
    }
    float a = 1.0f;
    uint32_t rgb = v;
    if (s.size() == 8) {
        a = static_cast<float>((v >> 24) & 0xFFu) / 255.0f;
        rgb = v & 0xFFFFFFu;
    }
    *out = D2D1::ColorF(rgb, a);
    return true;
}

uint8_t ToByte(float f) {
    if (!(f >= 0.0f)) return 0;
    if (f > 1.0f) f = 1.0f;
    long v = lroundf(f * 255.0f);
    if (v < 0) v = 0;
    if (v > 255) v = 255;
    return static_cast<uint8_t>(v);
}

D2D1_COLOR_F DefaultAccent() {
    return D2D1::ColorF(0x0078D4, 1.0f);
}

D2D1_COLOR_F Rgb(uint32_t rgb) {
    return D2D1::ColorF(rgb, 1.0f);
}

} // namespace

bool SystemPrefersDark() {
    DWORD value = 1;
    DWORD size = sizeof(value);
    LONG r = RegGetValueW(HKEY_CURRENT_USER,
                          L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                          L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &value, &size);
    if (r != ERROR_SUCCESS) return false;
    return value == 0;
}

D2D1_COLOR_F ColorFromHex(const std::wstring& hex, D2D1_COLOR_F fallback) {
    D2D1_COLOR_F c = fallback;
    if (!ParseHexColor(hex, &c)) return fallback;
    return c;
}

D2D1_COLOR_F ColorFromHex(const std::wstring& hex) {
    return ColorFromHex(hex, DefaultAccent());
}

std::wstring ColorToHex(D2D1_COLOR_F color) {
    unsigned r = ToByte(color.r);
    unsigned g = ToByte(color.g);
    unsigned b = ToByte(color.b);
    unsigned a = ToByte(color.a);
    wchar_t buf[16];
    if (a >= 255) {
        swprintf_s(buf, L"#%02X%02X%02X", r, g, b);
    } else {
        swprintf_s(buf, L"#%02X%02X%02X%02X", a, r, g, b);
    }
    return std::wstring(buf);
}

ThemeColors BuildTheme(bool dark, D2D1_COLOR_F accent) {
    ThemeColors c{};
    // 设计约束：纯色不透明，无渐变、无半透明（强调色强制不透明）。
    accent.a = 1.0f;
    if (dark) {
        c.bg = Rgb(0x000000);
        c.text = Rgb(0xF5F5F5);
        c.subtext = Rgb(0xA0A0A0);
        c.border = Rgb(0x333333);
        c.accent = accent;
        c.accentText = Rgb(0xFFFFFF);
        c.hover = Rgb(0x1E1E1E);
        c.pressed = Rgb(0x2A2A2A);
        c.disabledText = Rgb(0x6E6E6E);
        c.danger = Rgb(0xFF6B6B);
        c.selectedBg = Rgb(0x10263B);
    } else {
        c.bg = Rgb(0xFFFFFF);
        c.text = Rgb(0x1A1A1A);
        c.subtext = Rgb(0x666666);
        c.border = Rgb(0xE0E0E0);
        c.accent = accent;
        c.accentText = Rgb(0xFFFFFF);
        c.hover = Rgb(0xF2F2F2);
        c.pressed = Rgb(0xE6E6E6);
        c.disabledText = Rgb(0xB0B0B0);
        c.danger = Rgb(0xC42B1C);
        c.selectedBg = Rgb(0xE8F1FB);
    }
    return c;
}

} // namespace krkr
