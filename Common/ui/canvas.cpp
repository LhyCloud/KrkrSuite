// KrkrSuite 2D 画布实现：Direct2D + DirectWrite。
// 说明：Canvas::Impl 只在 canvas.cpp 内定义；跨 TU 的 Begin/End 走 ui_internal 接口。
#include "canvas.h"
#include <algorithm>
#include <cmath>
#include <map>
#include <unordered_map>

namespace krkr {
namespace ui_internal {

// 画布的实际状态放在这里，供 canvas.cpp 的成员函数与内部 Begin/End 共用。
struct CanvasState {
    ID2D1RenderTarget* rt = nullptr;
    ID2D1Factory* d2d = nullptr;
    IDWriteFactory* dwrite = nullptr;
    ThemeColors colors{};
    float widthDip = 0.0f;
    float heightDip = 0.0f;
    float scale = 1.0f;
    float dpi = 96.0f;
    bool dark = false;
    std::vector<Rect> clips;
    std::wstring fontFamily;
    std::map<std::pair<int, bool>, IDWriteTextFormat*> formats;

    ~CanvasState();

    IDWriteTextFormat* GetFormat(float fontSize, bool bold);
    IDWriteTextLayout* MakeLayout(const std::wstring& text, float fontSize, bool bold, float layoutWidth);
    float DrawText(const std::wstring& text, float x, float y, float fontSize, D2D1_COLOR_F color,
                   bool bold, float maxWidth, bool wrap, int align);
    float MeasureTextWidth(const std::wstring& text, float fontSize, bool bold);
    float MeasureTextHeight(const std::wstring& text, float fontSize, float maxWidth, bool bold, bool wrap);
    void FillRect(const Rect& r, D2D1_COLOR_F c);
    void FillRoundRect(const Rect& r, float radius, D2D1_COLOR_F c);
    void StrokeRoundRect(const Rect& r, float radius, D2D1_COLOR_F c, float strokeWidth);
    void DrawLine(float x1, float y1, float x2, float y2, D2D1_COLOR_F c, float width);
    void FillCircle(float cx, float cy, float radius, D2D1_COLOR_F c);
    void DrawCircle(float cx, float cy, float radius, D2D1_COLOR_F c, float width);
    void PushClip(const Rect& r);
    void PopClip();
    void DrawBitmap(ID2D1Bitmap* bitmap, const Rect& dest, float opacity);
    ID2D1Bitmap* CreateBgraBitmap(int width, int height, const std::vector<uint8_t>& bgra);
};

namespace {

// 仅用于把 Canvas* 映射到状态（ui_internal 的自由函数访问不到 Canvas 的私有成员）。
std::unordered_map<const Canvas*, CanvasState*>& StateMap() {
    static auto* m = new std::unordered_map<const Canvas*, CanvasState*>();
    return *m;
}

bool FamilyExists(IDWriteFactory* dw, const wchar_t* family) {
    if (!dw) return false;
    IDWriteFontCollection* coll = nullptr;
    if (FAILED(dw->GetSystemFontCollection(&coll, FALSE)) || !coll) return false;
    UINT32 idx = 0;
    BOOL exists = FALSE;
    HRESULT hr = coll->FindFamilyName(family, &idx, &exists);
    coll->Release();
    return SUCCEEDED(hr) && exists != FALSE;
}

} // namespace

CanvasState::~CanvasState() {
    for (auto& kv : formats) {
        if (kv.second) kv.second->Release();
    }
    formats.clear();
}

IDWriteTextFormat* CanvasState::GetFormat(float fontSize, bool bold) {
    if (!dwrite) return nullptr;
    if (fontSize <= 0.0f) fontSize = 12.0f;
    int key = static_cast<int>(lroundf(fontSize * 100.0f));
    auto k = std::make_pair(key, bold);
    auto it = formats.find(k);
    if (it != formats.end()) return it->second;

    if (fontFamily.empty()) {
        // Win7 没有 "Microsoft YaHei UI" 时回退到 "Microsoft YaHei"，再回退到 "Segoe UI"。
        static const wchar_t* kCandidates[] = {L"Microsoft YaHei UI", L"Microsoft YaHei", L"Segoe UI", L"SimSun"};
        for (const wchar_t* cand : kCandidates) {
            if (FamilyExists(dwrite, cand)) {
                fontFamily = cand;
                break;
            }
        }
        if (fontFamily.empty()) fontFamily = L"Microsoft YaHei UI";
    }

    const DWRITE_FONT_WEIGHT weight = bold ? DWRITE_FONT_WEIGHT_BOLD : DWRITE_FONT_WEIGHT_NORMAL;
    IDWriteTextFormat* fmt = nullptr;
    HRESULT hr = dwrite->CreateTextFormat(fontFamily.c_str(), nullptr, weight, DWRITE_FONT_STYLE_NORMAL,
                                          DWRITE_FONT_STRETCH_NORMAL, fontSize, L"zh-CN", &fmt);
    if ((FAILED(hr) || !fmt) && fontFamily != L"Segoe UI") {
        fmt = nullptr;
        hr = dwrite->CreateTextFormat(L"Segoe UI", nullptr, weight, DWRITE_FONT_STYLE_NORMAL,
                                      DWRITE_FONT_STRETCH_NORMAL, fontSize, L"zh-CN", &fmt);
    }
    if (FAILED(hr) || !fmt) return nullptr;
    fmt->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
    fmt->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    fmt->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    formats[k] = fmt;
    return fmt;
}

IDWriteTextLayout* CanvasState::MakeLayout(const std::wstring& text, float fontSize, bool bold, float layoutWidth) {
    if (!dwrite) return nullptr;
    IDWriteTextFormat* fmt = GetFormat(fontSize, bold);
    if (!fmt) return nullptr;
    if (layoutWidth <= 0.0f) layoutWidth = 1000000.0f;
    IDWriteTextLayout* layout = nullptr;
    HRESULT hr = dwrite->CreateTextLayout(text.c_str(), static_cast<UINT32>(text.size()), fmt, layoutWidth, 1000000.0f, &layout);
    if (FAILED(hr) || !layout) return nullptr;
    layout->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    return layout;
}

float CanvasState::DrawText(const std::wstring& text, float x, float y, float fontSize, D2D1_COLOR_F color,
                            bool bold, float maxWidth, bool wrap, int align) {
    if (!rt || text.empty()) return 0.0f;
    const bool limited = maxWidth > 0.0f;
    const float layoutWidth = limited ? maxWidth : 1000000.0f;
    IDWriteTextLayout* layout = MakeLayout(text, fontSize, bold, layoutWidth);
    if (!layout) return 0.0f;

    layout->SetWordWrapping((wrap && limited) ? DWRITE_WORD_WRAPPING_WRAP : DWRITE_WORD_WRAPPING_NO_WRAP);
    if (limited) {
        DWRITE_TEXT_ALIGNMENT ta = DWRITE_TEXT_ALIGNMENT_LEADING;
        if (align == 1) ta = DWRITE_TEXT_ALIGNMENT_CENTER;
        else if (align == 2) ta = DWRITE_TEXT_ALIGNMENT_TRAILING;
        layout->SetTextAlignment(ta);
    } else {
        layout->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
    }

    DWRITE_TEXT_METRICS m{};
    layout->GetMetrics(&m);
    float drawX = x;
    if (!limited && (align == 1 || align == 2)) {
        float w = m.widthIncludingTrailingWhitespace > 0.0f ? m.widthIncludingTrailingWhitespace : m.width;
        if (align == 1) drawX = x - w * 0.5f;
        else drawX = x - w;
    }

    ID2D1SolidColorBrush* brush = nullptr;
    if (SUCCEEDED(rt->CreateSolidColorBrush(color, &brush)) && brush) {
        rt->DrawTextLayout(D2D1::Point2F(drawX, y), layout, brush, D2D1_DRAW_TEXT_OPTIONS_NONE);
        brush->Release();
    }
    const float height = m.height;
    layout->Release();
    return height;
}

float CanvasState::MeasureTextWidth(const std::wstring& text, float fontSize, bool bold) {
    if (text.empty()) return 0.0f;
    IDWriteTextLayout* layout = MakeLayout(text, fontSize, bold, 1000000.0f);
    if (!layout) return 0.0f;
    DWRITE_TEXT_METRICS m{};
    layout->GetMetrics(&m);
    layout->Release();
    return m.widthIncludingTrailingWhitespace > 0.0f ? m.widthIncludingTrailingWhitespace : m.width;
}

float CanvasState::MeasureTextHeight(const std::wstring& text, float fontSize, float maxWidth, bool bold, bool wrap) {
    if (text.empty()) return 0.0f;
    const bool limited = maxWidth > 0.0f;
    IDWriteTextLayout* layout = MakeLayout(text, fontSize, bold, limited ? maxWidth : 1000000.0f);
    if (!layout) return 0.0f;
    layout->SetWordWrapping((wrap && limited) ? DWRITE_WORD_WRAPPING_WRAP : DWRITE_WORD_WRAPPING_NO_WRAP);
    DWRITE_TEXT_METRICS m{};
    layout->GetMetrics(&m);
    layout->Release();
    return m.height;
}

void CanvasState::FillRect(const Rect& r, D2D1_COLOR_F c) {
    if (!rt) return;
    ID2D1SolidColorBrush* brush = nullptr;
    if (SUCCEEDED(rt->CreateSolidColorBrush(c, &brush)) && brush) {
        rt->FillRectangle(D2D1::RectF(r.left, r.top, r.right, r.bottom), brush);
        brush->Release();
    }
}

void CanvasState::FillRoundRect(const Rect& r, float radius, D2D1_COLOR_F c) {
    if (!rt) return;
    const float w = r.Width();
    const float h = r.Height();
    if (w <= 0.0f || h <= 0.0f) return;
    if (radius < 0.0f) radius = 0.0f;
    const float maxRadius = std::min(w, h) * 0.5f;
    if (radius > maxRadius) radius = maxRadius;
    ID2D1SolidColorBrush* brush = nullptr;
    if (SUCCEEDED(rt->CreateSolidColorBrush(c, &brush)) && brush) {
        rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(r.left, r.top, r.right, r.bottom), radius, radius), brush);
        brush->Release();
    }
}

void CanvasState::StrokeRoundRect(const Rect& r, float radius, D2D1_COLOR_F c, float strokeWidth) {
    if (!rt) return;
    const float w = r.Width();
    const float h = r.Height();
    if (w <= 0.0f || h <= 0.0f) return;
    if (radius < 0.0f) radius = 0.0f;
    const float maxRadius = std::min(w, h) * 0.5f;
    if (radius > maxRadius) radius = maxRadius;
    if (strokeWidth <= 0.0f) strokeWidth = 1.0f;
    ID2D1SolidColorBrush* brush = nullptr;
    if (SUCCEEDED(rt->CreateSolidColorBrush(c, &brush)) && brush) {
        rt->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(r.left, r.top, r.right, r.bottom), radius, radius),
                                 brush, strokeWidth);
        brush->Release();
    }
}

void CanvasState::DrawLine(float x1, float y1, float x2, float y2, D2D1_COLOR_F c, float width) {
    if (!rt) return;
    if (width <= 0.0f) width = 1.0f;
    ID2D1SolidColorBrush* brush = nullptr;
    if (SUCCEEDED(rt->CreateSolidColorBrush(c, &brush)) && brush) {
        rt->DrawLine(D2D1::Point2F(x1, y1), D2D1::Point2F(x2, y2), brush, width);
        brush->Release();
    }
}

void CanvasState::FillCircle(float cx, float cy, float radius, D2D1_COLOR_F c) {
    if (!rt || radius <= 0.0f) return;
    ID2D1SolidColorBrush* brush = nullptr;
    if (SUCCEEDED(rt->CreateSolidColorBrush(c, &brush)) && brush) {
        rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), radius, radius), brush);
        brush->Release();
    }
}

void CanvasState::DrawCircle(float cx, float cy, float radius, D2D1_COLOR_F c, float width) {
    if (!rt || radius <= 0.0f) return;
    if (width <= 0.0f) width = 1.0f;
    ID2D1SolidColorBrush* brush = nullptr;
    if (SUCCEEDED(rt->CreateSolidColorBrush(c, &brush)) && brush) {
        rt->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), radius, radius), brush, width);
        brush->Release();
    }
}

void CanvasState::PushClip(const Rect& r) {
    if (!rt) return;
    rt->PushAxisAlignedClip(D2D1::RectF(r.left, r.top, r.right, r.bottom), D2D1_ANTIALIAS_MODE_ALIASED);
    clips.push_back(r);
}

void CanvasState::PopClip() {
    if (!rt || clips.empty()) return;
    rt->PopAxisAlignedClip();
    clips.pop_back();
}

void CanvasState::DrawBitmap(ID2D1Bitmap* bitmap, const Rect& dest, float opacity) {
    if (!rt || !bitmap) return;
    rt->DrawBitmap(bitmap, D2D1::RectF(dest.left, dest.top, dest.right, dest.bottom), opacity,
                   D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
}

ID2D1Bitmap* CanvasState::CreateBgraBitmap(int width, int height, const std::vector<uint8_t>& bgra) {
    if (!rt || width <= 0 || height <= 0) return nullptr;
    const size_t pixelCount = static_cast<size_t>(width) * static_cast<size_t>(height);
    if (bgra.size() < pixelCount * 4) return nullptr;
    // 输入是非预乘 BGRA；D2D 位图要求预乘 alpha。
    std::vector<uint8_t> premul;
    try {
        premul.resize(pixelCount * 4);
    } catch (...) {
        return nullptr;
    }
    const uint8_t* src = bgra.data();
    uint8_t* dst = premul.data();
    for (size_t i = 0; i < pixelCount; ++i) {
        const uint8_t a = src[3];
        if (a == 255) {
            dst[0] = src[0];
            dst[1] = src[1];
            dst[2] = src[2];
            dst[3] = 255;
        } else if (a == 0) {
            dst[0] = dst[1] = dst[2] = dst[3] = 0;
        } else {
            dst[0] = static_cast<uint8_t>((src[0] * a + 127) / 255);
            dst[1] = static_cast<uint8_t>((src[1] * a + 127) / 255);
            dst[2] = static_cast<uint8_t>((src[2] * a + 127) / 255);
            dst[3] = a;
        }
        src += 4;
        dst += 4;
    }
    const D2D1_BITMAP_PROPERTIES props = D2D1::BitmapProperties(
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    ID2D1Bitmap* bitmap = nullptr;
    const HRESULT hr = rt->CreateBitmap(D2D1::SizeU(static_cast<UINT32>(width), static_cast<UINT32>(height)),
                                        premul.data(), static_cast<UINT32>(width * 4), props, &bitmap);
    if (FAILED(hr) || !bitmap) return nullptr;
    return bitmap;
}

void CanvasBegin(Canvas& canvas, ID2D1RenderTarget* rt, bool dark, D2D1_COLOR_F accent,
                 float widthDip, float heightDip, float dpi) {
    auto it = StateMap().find(&canvas);
    if (it == StateMap().end() || !it->second) return;
    CanvasState* s = it->second;
    s->rt = rt;
    s->dark = dark;
    s->colors = BuildTheme(dark, accent);
    s->widthDip = widthDip;
    s->heightDip = heightDip;
    s->dpi = dpi > 0.0f ? dpi : 96.0f;
    s->scale = s->dpi / 96.0f;
    s->clips.clear();
}

void CanvasEnd(Canvas& canvas) {
    auto it = StateMap().find(&canvas);
    if (it == StateMap().end() || !it->second) return;
    CanvasState* s = it->second;
    if (s->rt) {
        while (!s->clips.empty()) {
            s->rt->PopAxisAlignedClip();
            s->clips.pop_back();
        }
    }
    s->clips.clear();
    s->rt = nullptr;
}

} // namespace ui_internal

struct Canvas::Impl : ui_internal::CanvasState {};

Canvas::Canvas() : impl_(new Impl()) {
    D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &impl_->d2d);
    DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                        reinterpret_cast<IUnknown**>(&impl_->dwrite));
    impl_->colors = BuildTheme(false, ColorFromHex(L"#0078D4"));
    impl_->dpi = 96.0f;
    impl_->scale = 1.0f;
    ui_internal::StateMap()[this] = impl_.get();
}

Canvas::~Canvas() {
    if (!impl_) return;
    auto& map = ui_internal::StateMap();
    auto it = map.find(this);
    if (it != map.end()) map.erase(it);
    impl_->rt = nullptr; // 渲染目标归窗口所有，不在这里 Release
    if (impl_->d2d) {
        impl_->d2d->Release();
        impl_->d2d = nullptr;
    }
    if (impl_->dwrite) {
        impl_->dwrite->Release();
        impl_->dwrite = nullptr;
    }
    // Impl 基类 CanvasState 析构时释放缓存的文字格式。
}

void Canvas::FillRect(const Rect& r, D2D1_COLOR_F c) { impl_->FillRect(r, c); }
void Canvas::FillRoundRect(const Rect& r, float radius, D2D1_COLOR_F c) { impl_->FillRoundRect(r, radius, c); }
void Canvas::StrokeRoundRect(const Rect& r, float radius, D2D1_COLOR_F c, float strokeWidth) {
    impl_->StrokeRoundRect(r, radius, c, strokeWidth);
}
void Canvas::DrawLine(float x1, float y1, float x2, float y2, D2D1_COLOR_F c, float width) {
    impl_->DrawLine(x1, y1, x2, y2, c, width);
}
void Canvas::FillCircle(float cx, float cy, float radius, D2D1_COLOR_F c) { impl_->FillCircle(cx, cy, radius, c); }
void Canvas::DrawCircle(float cx, float cy, float radius, D2D1_COLOR_F c, float width) {
    impl_->DrawCircle(cx, cy, radius, c, width);
}

float Canvas::DrawText(const std::wstring& text, float x, float y, float fontSize, D2D1_COLOR_F color,
                       bool bold, float maxWidth, bool wrap, int align) {
    return impl_->DrawText(text, x, y, fontSize, color, bold, maxWidth, wrap, align);
}

float Canvas::MeasureTextWidth(const std::wstring& text, float fontSize, bool bold) {
    return impl_->MeasureTextWidth(text, fontSize, bold);
}

float Canvas::MeasureTextHeight(const std::wstring& text, float fontSize, float maxWidth, bool bold, bool wrap) {
    return impl_->MeasureTextHeight(text, fontSize, maxWidth, bold, wrap);
}

void Canvas::PushClip(const Rect& r) { impl_->PushClip(r); }
void Canvas::PopClip() { impl_->PopClip(); }
void Canvas::DrawBitmap(ID2D1Bitmap* bitmap, const Rect& dest, float opacity) { impl_->DrawBitmap(bitmap, dest, opacity); }

ID2D1Bitmap* Canvas::CreateBgraBitmap(int width, int height, const std::vector<uint8_t>& bgra) {
    return impl_->CreateBgraBitmap(width, height, bgra);
}

ID2D1RenderTarget* Canvas::RenderTarget() const { return impl_ ? impl_->rt : nullptr; }
const ThemeColors& Canvas::Colors() const { return impl_->colors; }
bool Canvas::IsDark() const { return impl_ && impl_->dark; }
float Canvas::Width() const { return impl_ ? impl_->widthDip : 0.0f; }
float Canvas::Height() const { return impl_ ? impl_->heightDip : 0.0f; }
float Canvas::Scale() const { return impl_ ? impl_->scale : 1.0f; }

} // namespace krkr
