// KrkrSuite 自绘窗口：DPI 感知、D2D 软件回退、输入转发。
#pragma once
#include "../core/core.h"
#include "canvas.h"
#include "theme.h"

namespace krkr {

class UiContent {
public:
    virtual ~UiContent() = default;
    virtual void Paint(Canvas& canvas) = 0;
    virtual void OnClick(float x, float y, bool ctrl, bool shift) { (void)x; (void)y; (void)ctrl; (void)shift; }
    virtual void OnDoubleClick(float x, float y, bool ctrl, bool shift) { (void)x; (void)y; (void)ctrl; (void)shift; }
    virtual void OnMouseMove(float x, float y) { (void)x; (void)y; }
    virtual void OnMouseLeave() {}
    virtual void OnWheel(float delta, float x, float y) { (void)delta; (void)x; (void)y; }
    virtual void OnKeyDown(WPARAM vk, bool ctrl, bool shift) { (void)vk; (void)ctrl; (void)shift; }
    virtual void OnChar(wchar_t ch) { (void)ch; }
    virtual void OnResize() {}
    virtual void OnPaintEnd() {}
    virtual bool OnClose() { return true; } // 返回 false 可阻止关闭
    virtual void OnDropFiles(const std::vector<std::wstring>& files) { (void)files; }
    virtual void OnDestroy() {}
    virtual void OnActivate() {}
    virtual void OnWindowActive(bool active) { (void)active; }
    virtual void OnTimer(UINT_PTR id) { (void)id; }
    virtual void OnThemeChanged() {}
};

class UiWindow {
public:
    UiWindow();
    virtual ~UiWindow();
    UiWindow(const UiWindow&) = delete;
    UiWindow& operator=(const UiWindow&) = delete;

    // windowClass 默认 "KrkrSuiteWindow"；KrkrTool 主窗口用 "KrkrToolMainWindow"。
    bool Create(const std::wstring& title, int widthDip, int heightDip, UiContent* content,
                bool dark, D2D1_COLOR_F accent, DWORD exStyle = 0, DWORD style = WS_OVERLAPPEDWINDOW,
                int showCmd = SW_SHOW, const std::wstring& windowClass = L"");
    HWND Hwnd() const;
    Canvas& GetCanvas();
    float Dpi() const;
    float Scale() const;   // dpi / 96
    float Width() const;   // DIP
    float Height() const;  // DIP
    float MouseX() const;  // DIP
    float MouseY() const;
    bool MouseIn(const Rect& r) const;
    bool IsMouseDown() const;
    bool IsDark() const;
    const ThemeColors& Colors() const;
    void SetTheme(bool dark, D2D1_COLOR_F accent);
    void SetTitle(const std::wstring& title);
    void SetIcon(HICON icon, bool ownsIcon = false);
    void Invalidate();
    void Show(int cmd = SW_SHOW);
    void Hide();
    void Close();
    void Focus();
    void SetTimer(UINT_PTR id, UINT ms);
    void KillTimer(UINT_PTR id);
    void SetClipboardText(const std::wstring& text);
    void SetMinimumSize(int widthDip, int heightDip);
    void CenterOnScreen();

    static int RunMessageLoop();
    static void QuitMessageLoop(int exitCode = 0);
    static void Alert(HWND owner, const std::wstring& title, const std::wstring& text);
    static bool Confirm(HWND owner, const std::wstring& title, const std::wstring& text);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace krkr
