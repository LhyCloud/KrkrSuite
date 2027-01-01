// KrkrSuite 共享控件绘制实现。纯立即模式，状态由调用方传入。
#include "widgets.h"
#include <algorithm>

namespace krkr {
namespace {

constexpr float kBodyFontSize = 14.0f;
constexpr float kSmallFontSize = 12.0f;
constexpr float kTitleFontSize = 16.0f;
constexpr float kButtonRadius = 6.0f;

D2D1_COLOR_F MixColor(D2D1_COLOR_F a, D2D1_COLOR_F b, float t) {
    return D2D1::ColorF(a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t, a.a);
}

} // namespace

void WidgetButton(Canvas& canvas, const Rect& r, const std::wstring& label, ButtonStyle style,
                  bool hovered, bool pressed, bool disabled, bool active) {
    const ThemeColors& c = canvas.Colors();
    const float radius = kButtonRadius;

    D2D1_COLOR_F bg = c.bg;
    D2D1_COLOR_F border = c.border;
    D2D1_COLOR_F fg = c.text;
    bool bold = false;

    if (disabled) {
        bg = c.bg;
        border = c.border;
        fg = c.disabledText;
        bold = (style == ButtonStyle::Primary);
    } else if (style == ButtonStyle::Primary) {
        const bool dark = (c.bg.r + c.bg.g + c.bg.b) < 1.5f;
        const D2D1_COLOR_F toward = dark ? D2D1::ColorF(1.0f, 1.0f, 1.0f, 1.0f) : D2D1::ColorF(0.0f, 0.0f, 0.0f, 1.0f);
        bg = pressed ? MixColor(c.accent, toward, 0.24f) : (hovered ? MixColor(c.accent, toward, 0.12f) : c.accent);
        border = bg;
        fg = c.accentText;
        bold = true;
    } else if (style == ButtonStyle::Danger) {
        bg = pressed ? c.pressed : (hovered ? c.hover : c.bg);
        border = c.danger;
        fg = c.danger;
    } else {
        if (active) {
            bg = c.selectedBg;
            border = c.accent;
        } else {
            bg = pressed ? c.pressed : (hovered ? c.hover : c.bg);
            border = c.border;
        }
        fg = active ? c.accent : c.text;
        bold = active;
    }

    canvas.FillRoundRect(r, radius, bg);
    canvas.StrokeRoundRect(r, radius, border, 1.0f);

    if (!label.empty()) {
        const float textH = canvas.MeasureTextHeight(label, kBodyFontSize, 0.0f, bold, false);
        const float y = r.top + (r.Height() - textH) * 0.5f;
        const Rect clip = r.Inset(1.0f);
        canvas.PushClip(clip);
        canvas.DrawText(label, r.left, y, kBodyFontSize, fg, bold, r.Width(), false, 1);
        canvas.PopClip();
    }
}

void WidgetCheckbox(Canvas& canvas, float x, float y, const std::wstring& label, bool checked,
                    bool hovered, bool disabled) {
    const ThemeColors& c = canvas.Colors();
    const float boxSize = 16.0f;
    const float boxRadius = 3.0f;
    const float gap = 8.0f; // 方框到文字之间的间距：x+16+8 = x+24

    float textH = 0.0f;
    if (!label.empty()) {
        textH = canvas.MeasureTextHeight(label, kBodyFontSize, 0.0f, false, false);
    }
    const float rowH = std::max(boxSize, textH);
    const float boxTop = y + (rowH - boxSize) * 0.5f;

    const Rect box{x, boxTop, x + boxSize, boxTop + boxSize};
    D2D1_COLOR_F border = c.border;
    if (disabled) {
        if (checked) {
            canvas.FillRoundRect(box, boxRadius, c.border);
        } else {
            canvas.FillRoundRect(box, boxRadius, c.bg);
        }
        border = c.border;
    } else if (checked) {
        canvas.FillRoundRect(box, boxRadius, c.accent);
        border = c.accent;
    } else {
        canvas.FillRoundRect(box, boxRadius, hovered ? c.hover : c.bg);
        border = hovered ? c.accent : c.border;
    }
    canvas.StrokeRoundRect(box, boxRadius, border, 1.0f);

    if (checked) {
        const D2D1_COLOR_F mark = disabled ? c.disabledText : c.accentText;
        canvas.DrawLine(x + 4.0f, boxTop + 8.0f, x + 7.0f, boxTop + 11.0f, mark, 2.0f);
        canvas.DrawLine(x + 7.0f, boxTop + 11.0f, x + 12.0f, boxTop + 5.0f, mark, 2.0f);
    }

    if (!label.empty()) {
        const D2D1_COLOR_F fg = disabled ? c.disabledText : c.text;
        const float textY = y + (rowH - textH) * 0.5f;
        canvas.DrawText(label, x + boxSize + gap, textY, kBodyFontSize, fg, false, 0.0f, false, 0);
    }
}

void WidgetBadge(Canvas& canvas, float x, float y, const std::wstring& text, D2D1_COLOR_F bg, D2D1_COLOR_F fg) {
    const float padX = 8.0f;
    const float padY = 4.0f;
    const float textW = canvas.MeasureTextWidth(text, kSmallFontSize, false);
    const float textH = canvas.MeasureTextHeight(text, kSmallFontSize, 0.0f, false, false);
    const float w = textW + padX * 2.0f;
    const float h = textH + padY * 2.0f;
    const Rect r{x, y, x + w, y + h};
    canvas.FillRoundRect(r, 6.0f, bg);
    if (!text.empty()) {
        canvas.DrawText(text, x, y + padY, kSmallFontSize, fg, false, w, false, 1);
    }
}

float WidgetSectionTitle(Canvas& canvas, float x, float y, float width, const std::wstring& text) {
    if (text.empty()) return 0.0f;
    const ThemeColors& c = canvas.Colors();
    return canvas.DrawText(text, x, y, kTitleFontSize, c.text, true, width, false, 0);
}

} // namespace krkr
