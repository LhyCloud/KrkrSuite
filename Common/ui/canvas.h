// KrkrSuite 2D 绘制画布（Direct2D + DirectWrite）。所有坐标与字号均为 DIP。
#pragma once
#include "../core/core.h"
#include "theme.h"
#include <d2d1.h>
#include <dwrite.h>

namespace krkr {

struct Rect {
    float left = 0, top = 0, right = 0, bottom = 0;
    Rect() = default;
    Rect(float l, float t, float r, float b) : left(l), top(t), right(r), bottom(b) {}
    float Width() const { return right - left; }
    float Height() const { return bottom - top; }
    bool Contains(float x, float y) const { return x >= left && x < right && y >= top && y < bottom; }
    Rect Inset(float d) const { return Rect(left + d, top + d, right - d, bottom - d); }
    Rect Offset(float dx, float dy) const { return Rect(left + dx, top + dy, right + dx, bottom + dy); }
};

class UiWindow;

class Canvas {
public:
    Canvas();
    ~Canvas();
    Canvas(const Canvas&) = delete;
    Canvas& operator=(const Canvas&) = delete;

    // ---- 基础图形 ----
    void FillRect(const Rect& r, D2D1_COLOR_F c);
    void FillRoundRect(const Rect& r, float radius, D2D1_COLOR_F c);
    void StrokeRoundRect(const Rect& r, float radius, D2D1_COLOR_F c, float strokeWidth = 1.0f);
    void DrawLine(float x1, float y1, float x2, float y2, D2D1_COLOR_F c, float width = 1.0f);
    void FillCircle(float cx, float cy, float radius, D2D1_COLOR_F c);
    void DrawCircle(float cx, float cy, float radius, D2D1_COLOR_F c, float width = 1.0f);

    // ---- 文本 ----
    // 在 (x, y)（左上角）绘制；maxWidth>0 时在该宽度内布局；wrap=true 时换行；返回占用高度。
    // align: 0 左对齐，1 居中，2 右对齐（相对 maxWidth；maxWidth<=0 时按文本宽度）。
    float DrawText(const std::wstring& text, float x, float y, float fontSize, D2D1_COLOR_F color,
                   bool bold = false, float maxWidth = 0.0f, bool wrap = false, int align = 0);
    float MeasureTextWidth(const std::wstring& text, float fontSize, bool bold = false);
    float MeasureTextHeight(const std::wstring& text, float fontSize, float maxWidth, bool bold = false, bool wrap = true);

    // ---- 裁剪与图像 ----
    void PushClip(const Rect& r);
    void PopClip();
    // dest 为 DIP 目标矩形；bitmap 需由 CreateBgraBitmap 创建。
    void DrawBitmap(ID2D1Bitmap* bitmap, const Rect& dest, float opacity = 1.0f);
    // 创建与当前渲染目标兼容的 BGRA 位图（非预乘 Alpha，行序自上而下）；调用方负责 Release()。
    ID2D1Bitmap* CreateBgraBitmap(int width, int height, const std::vector<uint8_t>& bgra);

    // ---- 状态 ----
    ID2D1RenderTarget* RenderTarget() const;
    const ThemeColors& Colors() const;
    bool IsDark() const;
    float Width() const;   // DIP
    float Height() const;  // DIP
    float Scale() const;   // dpi / 96

private:
    friend class UiWindow;
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace krkr
