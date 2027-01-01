// KrkrSuite 共享控件绘制（绘制与命中测试由 UI 层统一提供）。
#pragma once
#include "canvas.h"

namespace krkr {

enum class ButtonStyle { Normal, Primary, Danger };

// 画按钮；调用方根据 hovered/pressed/disabled 态传入状态。
void WidgetButton(Canvas& canvas, const Rect& r, const std::wstring& label, ButtonStyle style = ButtonStyle::Normal,
                  bool hovered = false, bool pressed = false, bool disabled = false, bool active = false);
void WidgetCheckbox(Canvas& canvas, float x, float y, const std::wstring& label, bool checked,
                    bool hovered = false, bool disabled = false);
void WidgetBadge(Canvas& canvas, float x, float y, const std::wstring& text, D2D1_COLOR_F bg, D2D1_COLOR_F fg);
float WidgetSectionTitle(Canvas& canvas, float x, float y, float width, const std::wstring& text);

} // namespace krkr
