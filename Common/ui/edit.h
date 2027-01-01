// 原生 EDIT 控件包装（支持 DIP 定位、深色主题、多行、提示文本）。
#pragma once
#include "../core/core.h"
#include "canvas.h"

namespace krkr {

class NativeEdit {
public:
    NativeEdit();
    ~NativeEdit();
    NativeEdit(const NativeEdit&) = delete;
    NativeEdit& operator=(const NativeEdit&) = delete;

    void Create(HWND parent, const Rect& rectDip, float scale, const std::wstring& text,
                bool multiline = false, bool dark = false, DWORD extraStyle = 0);
    void Destroy();
    void SetRectDip(const Rect& rectDip, float scale);
    void SetText(const std::wstring& text);
    std::wstring GetText() const;
    void SetVisible(bool visible);
    void SetEnabled(bool enabled);
    void Focus();
    void SelectAll();
    void SetPlaceholder(const std::wstring& text);
    void SetDark(bool dark);
    void SetReadOnly(bool readOnly);
    HWND Hwnd() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace krkr
