// KrkrSuite 原生 EDIT 包装实现。
#include "edit.h"
#include <commctrl.h>
#include <algorithm>
#include <cmath>
#include <string>
#include <unordered_map>
#include <vector>

namespace krkr {
namespace ui_internal {

// 供 window.cpp 的 WM_CTLCOLOREDIT/WM_CTLCOLORSTATIC 查询深色状态与画刷。
struct EditState {
    bool dark = false;
    HBRUSH brush = nullptr;
    HWND hwnd = nullptr;
};

} // namespace ui_internal

namespace {

std::unordered_map<HWND, ui_internal::EditState*>& EditMap() {
    static auto* map = new std::unordered_map<HWND, ui_internal::EditState*>();
    return *map;
}

HFONT CreateEditFont(float scale) {
    const int fontHeight = -static_cast<int>(lroundf(14.0f * scale));
    return CreateFontW(fontHeight, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                       OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                       DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");
}

void ApplyRoundedEditRegion(HWND hwnd, int w, int h, float scale) {
    if (!hwnd || w <= 0 || h <= 0) return;
    // CreateRoundRectRgn 的两个尺寸是圆角椭圆的直径；输入框视觉半径为 6 DIP。
    const int diameter = std::max(6, static_cast<int>(lroundf(12.0f * scale)));
    HRGN rgn = CreateRoundRectRgn(0, 0, w + 1, h + 1, diameter, diameter);
    if (rgn && !SetWindowRgn(hwnd, rgn, TRUE)) DeleteObject(rgn);
}

void ApplyEditPadding(HWND hwnd, float scale) {
    if (!hwnd) return;
    const int pad = std::max(3, static_cast<int>(lroundf(8.0f * scale)));
    SendMessageW(hwnd, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(pad, pad));
}

} // namespace

namespace ui_internal {

HBRUSH HandleEditColor(HDC hdc, HWND control) {
    if (!control) return nullptr;
    auto& map = EditMap();
    auto it = map.find(control);
    if (it == map.end() || !it->second) return nullptr;
    EditState* state = it->second;
    if (state->dark) {
        SetTextColor(hdc, RGB(245, 245, 245));
        SetBkColor(hdc, RGB(30, 30, 30));
    } else {
        SetTextColor(hdc, RGB(26, 26, 26));
        SetBkColor(hdc, RGB(255, 255, 255));
    }
    return state->brush;
}

} // namespace ui_internal

struct NativeEdit::Impl {
    HWND hwnd = nullptr;
    ui_internal::EditState state;
    HFONT font = nullptr;
    WNDPROC oldProc = nullptr;
    bool multiline = false;
    float scale = 1.0f;

    static LRESULT CALLBACK SubclassProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
};

LRESULT CALLBACK NativeEdit::Impl::SubclassProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    Impl* self = reinterpret_cast<Impl*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
    case WM_SETFOCUS:
    case WM_KILLFOCUS: {
        // 父窗口的焦点边框依赖 GetFocus() 绘制；焦点变化时通知父窗口重绘。
        if (HWND parent = GetParent(hwnd)) InvalidateRect(parent, nullptr, FALSE);
        break;
    }
    case WM_NCDESTROY: {
        const LRESULT result = (self && self->oldProc)
                                   ? CallWindowProcW(self->oldProc, hwnd, msg, wParam, lParam)
                                   : DefWindowProcW(hwnd, msg, wParam, lParam);
        if (self) {
            EditMap().erase(hwnd);
            self->oldProc = nullptr;
            self->hwnd = nullptr;
            self->state.hwnd = nullptr;
        }
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        return result;
    }
    case WM_KEYDOWN:
        if (self && !self->multiline) {
            if (wParam == VK_RETURN) return 0;
            if (wParam == 'A' && (GetKeyState(VK_CONTROL) & 0x8000) != 0) {
                SendMessageW(hwnd, EM_SETSEL, 0, -1);
                return 0;
            }
        }
        break;
    case WM_CHAR:
        if (self && !self->multiline && (wParam == L'\r' || wParam == L'\n')) return 0;
        break;
    default:
        break;
    }
    if (self && self->oldProc) return CallWindowProcW(self->oldProc, hwnd, msg, wParam, lParam);
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

NativeEdit::NativeEdit() : impl_(new Impl()) {}

NativeEdit::~NativeEdit() { Destroy(); }

void NativeEdit::Create(HWND parent, const Rect& rectDip, float scale, const std::wstring& text,
                        bool multiline, bool dark, DWORD extraStyle) {
    if (!impl_ || !parent) return;
    if (impl_->hwnd) Destroy();
    if (scale <= 0.0f) scale = 1.0f;

    impl_->multiline = multiline;
    impl_->state.dark = dark;
    if (impl_->state.brush) {
        DeleteObject(impl_->state.brush);
        impl_->state.brush = nullptr;
    }
    impl_->state.brush = CreateSolidBrush(dark ? RGB(30, 30, 30) : RGB(255, 255, 255));

    int x = static_cast<int>(lroundf(rectDip.left * scale));
    int y = static_cast<int>(lroundf(rectDip.top * scale));
    int w = static_cast<int>(lroundf(rectDip.Width() * scale));
    int h = static_cast<int>(lroundf(rectDip.Height() * scale));
    if (w < 1) w = 1;
    if (h < 1) h = 1;

    // 边框由父窗口绘制的圆角输入框提供；原生 EDIT 自身不要方形 WS_BORDER。
    DWORD style = WS_CHILD | WS_VISIBLE | WS_TABSTOP;
    if (multiline) {
        style |= ES_MULTILINE | ES_AUTOVSCROLL | ES_WANTRETURN | WS_VSCROLL;
    } else {
        style |= ES_AUTOHSCROLL;
    }
    style |= extraStyle;

    HWND hwnd = CreateWindowExW(0, L"EDIT", text.c_str(), style, x, y, w, h, parent, nullptr,
                                GetModuleHandleW(nullptr), nullptr);
    if (!hwnd) {
        if (impl_->state.brush) {
            DeleteObject(impl_->state.brush);
            impl_->state.brush = nullptr;
        }
        return;
    }
    impl_->hwnd = hwnd;
    impl_->state.hwnd = hwnd;

    impl_->scale = scale;
    impl_->font = CreateEditFont(scale);
    if (impl_->font) SendMessageW(hwnd, WM_SETFONT, reinterpret_cast<WPARAM>(impl_->font), TRUE);

    EditMap()[hwnd] = &impl_->state;
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(impl_.get()));
    impl_->oldProc = reinterpret_cast<WNDPROC>(
        SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&Impl::SubclassProc)));
    ApplyEditPadding(hwnd, scale);
    ApplyRoundedEditRegion(hwnd, w, h, scale);
}

void NativeEdit::Destroy() {
    if (!impl_) return;
    if (impl_->hwnd) {
        DestroyWindow(impl_->hwnd);
        impl_->hwnd = nullptr;
    }
    if (impl_->font) {
        DeleteObject(impl_->font);
        impl_->font = nullptr;
    }
    if (impl_->state.brush) {
        DeleteObject(impl_->state.brush);
        impl_->state.brush = nullptr;
    }
    impl_->oldProc = nullptr;
    impl_->state.hwnd = nullptr;
}

void NativeEdit::SetRectDip(const Rect& rectDip, float scale) {
    if (!impl_ || !impl_->hwnd) return;
    if (scale <= 0.0f) scale = 1.0f;
    int x = static_cast<int>(lroundf(rectDip.left * scale));
    int y = static_cast<int>(lroundf(rectDip.top * scale));
    int w = static_cast<int>(lroundf(rectDip.Width() * scale));
    int h = static_cast<int>(lroundf(rectDip.Height() * scale));
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    MoveWindow(impl_->hwnd, x, y, w, h, TRUE);
    ApplyEditPadding(impl_->hwnd, scale);
    ApplyRoundedEditRegion(impl_->hwnd, w, h, scale);

    // DPI 变化时按 14 DIP 重新创建字体。
    if (fabsf(scale - impl_->scale) > 1e-4f) {
        HFONT newFont = CreateEditFont(scale);
        if (newFont) {
            HFONT oldFont = impl_->font;
            impl_->font = newFont;
            impl_->scale = scale;
            SendMessageW(impl_->hwnd, WM_SETFONT, reinterpret_cast<WPARAM>(impl_->font), TRUE);
            if (oldFont) DeleteObject(oldFont);
        }
    }
}

void NativeEdit::SetText(const std::wstring& text) {
    if (impl_ && impl_->hwnd) SetWindowTextW(impl_->hwnd, text.c_str());
}

std::wstring NativeEdit::GetText() const {
    if (!impl_ || !impl_->hwnd) return std::wstring();
    const int len = GetWindowTextLengthW(impl_->hwnd);
    if (len <= 0) return std::wstring();
    std::wstring result(static_cast<size_t>(len) + 1, L'\0');
    const int got = GetWindowTextW(impl_->hwnd, &result[0], len + 1);
    if (got <= 0) return std::wstring();
    result.resize(static_cast<size_t>(got));
    return result;
}

void NativeEdit::SetVisible(bool visible) {
    if (impl_ && impl_->hwnd) ShowWindow(impl_->hwnd, visible ? SW_SHOW : SW_HIDE);
}

void NativeEdit::SetEnabled(bool enabled) {
    if (impl_ && impl_->hwnd) EnableWindow(impl_->hwnd, enabled ? TRUE : FALSE);
}

void NativeEdit::Focus() {
    if (impl_ && impl_->hwnd) SetFocus(impl_->hwnd);
}

void NativeEdit::SelectAll() {
    if (impl_ && impl_->hwnd) SendMessageW(impl_->hwnd, EM_SETSEL, 0, -1);
}

void NativeEdit::SetPlaceholder(const std::wstring& text) {
    if (impl_ && impl_->hwnd) {
        // EM_SETCUEBANNER 定义在 commctrl.h（未包含）；值固定为 0x1501。
        constexpr UINT kEmSetCueBanner = 0x1501;
        SendMessageW(impl_->hwnd, kEmSetCueBanner, TRUE, reinterpret_cast<LPARAM>(text.c_str()));
    }
}

void NativeEdit::SetDark(bool dark) {
    if (!impl_) return;
    impl_->state.dark = dark;
    if (impl_->state.brush) {
        DeleteObject(impl_->state.brush);
        impl_->state.brush = nullptr;
    }
    impl_->state.brush = CreateSolidBrush(dark ? RGB(30, 30, 30) : RGB(255, 255, 255));
    if (impl_->hwnd) InvalidateRect(impl_->hwnd, nullptr, TRUE);
}

void NativeEdit::SetReadOnly(bool readOnly) {
    if (impl_ && impl_->hwnd) SendMessageW(impl_->hwnd, EM_SETREADONLY, readOnly ? TRUE : FALSE, 0);
}

HWND NativeEdit::Hwnd() const { return impl_ ? impl_->hwnd : nullptr; }

} // namespace krkr
