// KrkrSuite 自绘窗口实现：Win32 窗口 + Direct2D 渲染 + 输入转发。
#include "window.h"
#include <d2d1.h>
#include <dwrite.h>
#include <objbase.h>
#include <shellapi.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <string>
#include <vector>

namespace krkr {
namespace ui_internal {
void CanvasBegin(Canvas& canvas, ID2D1RenderTarget* rt, bool dark, D2D1_COLOR_F accent,
                 float widthDip, float heightDip, float dpi);
void CanvasEnd(Canvas& canvas);
HBRUSH HandleEditColor(HDC hdc, HWND control);
} // namespace ui_internal

namespace {

int g_windowCount = 0;

std::map<std::wstring, ATOM>& ClassRegistry() {
    static auto* registry = new std::map<std::wstring, ATOM>();
    return *registry;
}

float SystemDpi() {
    HDC dc = GetDC(nullptr);
    if (!dc) return 96.0f;
    const int dpi = GetDeviceCaps(dc, LOGPIXELSX);
    ReleaseDC(nullptr, dc);
    if (dpi <= 0) return 96.0f;
    return static_cast<float>(dpi);
}

// 进程 DPI 感知只设置一次：Per-Monitor V2 → Per-Monitor V1 → System DPI。
// 失败（通常表示已设置过）静默忽略。
void InitDpiAwarenessOnce() {
    static const bool done = []() -> bool {
        using SetContextFn = BOOL(WINAPI*)(HANDLE);
        HMODULE user32 = GetModuleHandleW(L"user32.dll");
        if (user32) {
            auto fn = reinterpret_cast<SetContextFn>(
                reinterpret_cast<void*>(GetProcAddress(user32, "SetProcessDpiAwarenessContext")));
            if (fn && fn(reinterpret_cast<HANDLE>(static_cast<LONG_PTR>(-4)))) return true;
        }
        HMODULE shcore = LoadLibraryW(L"shcore.dll");
        if (shcore) {
            using SetAwarenessFn = HRESULT(WINAPI*)(int);
            auto fn = reinterpret_cast<SetAwarenessFn>(
                reinterpret_cast<void*>(GetProcAddress(shcore, "SetProcessDpiAwareness")));
            if (fn && SUCCEEDED(fn(2))) return true;
        }
        SetProcessDPIAware();
        return true;
    }();
    (void)done;
}

float QueryWindowDpiValue(HWND hwnd, float fallback) {
    using GetDpiForWindowFn = UINT(WINAPI*)(HWND);
    static GetDpiForWindowFn fn = []() -> GetDpiForWindowFn {
        HMODULE user32 = GetModuleHandleW(L"user32.dll");
        if (!user32) return nullptr;
        return reinterpret_cast<GetDpiForWindowFn>(
            reinterpret_cast<void*>(GetProcAddress(user32, "GetDpiForWindow")));
    }();
    if (fn) {
        const UINT dpi = fn(hwnd);
        if (dpi > 0) return static_cast<float>(dpi);
    }
    return fallback;
}

} // namespace

struct UiWindow::Impl {
    HWND hwnd = nullptr;
    UiContent* content = nullptr;
    Canvas canvas;
    bool dark = false;
    D2D1_COLOR_F accent{0.0f, 0.478f, 0.831f, 1.0f};
    ThemeColors colors{};
    ID2D1Factory* factory = nullptr;
    ID2D1HwndRenderTarget* rt = nullptr;
    float dpi = 96.0f;
    float widthDip = 0.0f;
    float heightDip = 0.0f;
    int minW = 0;
    int minH = 0;
    HICON icon = nullptr;
    bool ownsIcon = false;
    bool mouseDown = false;
    float mouseX = -1.0f;
    float mouseY = -1.0f;
    bool trackingMouse = false;
    bool softwareRender = false;
    bool created = false;
    bool counted = false;
    std::wstring className;

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    static void RegisterWindowClass(const std::wstring& cls);

    float Scale() const { return dpi / 96.0f; }
    void UpdateFromClientSize();
    void EnsureRenderTarget();
    void ReleaseRenderTarget();
    void ApplyTitleBar();
    void Paint();
};

void UiWindow::Impl::RegisterWindowClass(const std::wstring& cls) {
    auto& registry = ClassRegistry();
    if (registry.find(cls) != registry.end()) return;
    WNDCLASSW wc{};
    wc.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
    wc.lpfnWndProc = &UiWindow::Impl::WndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = nullptr;
    wc.lpszClassName = cls.c_str();
    ATOM atom = RegisterClassW(&wc);
    if (atom == 0 && GetLastError() == ERROR_CLASS_ALREADY_EXISTS) atom = 1;
    if (atom != 0) registry[cls] = atom;
}

void UiWindow::Impl::UpdateFromClientSize() {
    if (!hwnd) return;
    RECT rc{};
    if (!GetClientRect(hwnd, &rc)) return;
    const float s = Scale();
    widthDip = static_cast<float>(rc.right - rc.left) / s;
    heightDip = static_cast<float>(rc.bottom - rc.top) / s;
}

void UiWindow::Impl::ReleaseRenderTarget() {
    if (rt) {
        rt->Release();
        rt = nullptr;
    }
}

void UiWindow::Impl::EnsureRenderTarget() {
    if (rt) return;
    if (!factory) {
        HRESULT hr = D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory), nullptr,
                                       reinterpret_cast<void**>(&factory));
        if (FAILED(hr)) factory = nullptr;
    }
    if (!factory || !hwnd) return;
    RECT rc{};
    GetClientRect(hwnd, &rc);
    const UINT w = static_cast<UINT>(std::max<LONG>(1, rc.right - rc.left));
    const UINT h = static_cast<UINT>(std::max<LONG>(1, rc.bottom - rc.top));
    D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
        softwareRender ? D2D1_RENDER_TARGET_TYPE_SOFTWARE : D2D1_RENDER_TARGET_TYPE_DEFAULT,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), dpi, dpi);
    D2D1_HWND_RENDER_TARGET_PROPERTIES hwndProps =
        D2D1::HwndRenderTargetProperties(hwnd, D2D1::SizeU(w, h), D2D1_PRESENT_OPTIONS_NONE);
    HRESULT hr = factory->CreateHwndRenderTarget(props, hwndProps, &rt);
    if (FAILED(hr) || !rt) {
        rt = nullptr;
        if (!softwareRender) {
            softwareRender = true;
            props.type = D2D1_RENDER_TARGET_TYPE_SOFTWARE;
            hr = factory->CreateHwndRenderTarget(props, hwndProps, &rt);
        }
    }
    if (rt) {
        rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
        rt->SetDpi(dpi, dpi);
    }
}

void UiWindow::Impl::ApplyTitleBar() {
    if (!hwnd) return;
    // Win10 1809+ 用属性 19，Win10 20H1+ 用属性 20；Win7/Win8 上调用无害失败。
    using DwmSetWindowAttributeFn = HRESULT(WINAPI*)(HWND, DWORD, LPCVOID, DWORD);
    static DwmSetWindowAttributeFn fn = []() -> DwmSetWindowAttributeFn {
        HMODULE dwm = LoadLibraryW(L"dwmapi.dll");
        if (!dwm) return nullptr;
        return reinterpret_cast<DwmSetWindowAttributeFn>(
            reinterpret_cast<void*>(GetProcAddress(dwm, "DwmSetWindowAttribute")));
    }();
    if (!fn) return;
    const BOOL value = dark ? TRUE : FALSE;
    fn(hwnd, 20, &value, sizeof(value));
    fn(hwnd, 19, &value, sizeof(value));
}

void UiWindow::Impl::Paint() {
    if (!hwnd) return;
    RECT rc{};
    GetClientRect(hwnd, &rc);
    const LONG cw = rc.right - rc.left;
    const LONG ch = rc.bottom - rc.top;
    if (cw <= 0 || ch <= 0) return;

    EnsureRenderTarget();
    if (!rt) return;

    const D2D1_SIZE_U want = D2D1::SizeU(static_cast<UINT32>(cw), static_cast<UINT32>(ch));
    const D2D1_SIZE_U have = rt->GetPixelSize();
    if (have.width != want.width || have.height != want.height) {
        rt->Resize(want);
    }

    const float s = Scale();
    widthDip = static_cast<float>(cw) / s;
    heightDip = static_cast<float>(ch) / s;

    ui_internal::CanvasBegin(canvas, rt, dark, accent, widthDip, heightDip, dpi);
    rt->BeginDraw();
    rt->Clear(colors.bg);
    if (content) content->Paint(canvas);
    const HRESULT hr = rt->EndDraw();
    ui_internal::CanvasEnd(canvas);

    if (hr == D2DERR_RECREATE_TARGET) {
        ReleaseRenderTarget();
        InvalidateRect(hwnd, nullptr, FALSE);
        return;
    }
    if (SUCCEEDED(hr) && content) content->OnPaintEnd();
}

LRESULT CALLBACK UiWindow::Impl::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_NCCREATE) {
        CREATESTRUCTW* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        Impl* self = cs ? static_cast<Impl*>(cs->lpCreateParams) : nullptr;
        if (self) {
            self->hwnd = hwnd;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        }
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }

    Impl* self = reinterpret_cast<Impl*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!self) return DefWindowProcW(hwnd, msg, wParam, lParam);

    switch (msg) {
    case WM_NCDESTROY:
        self->hwnd = nullptr;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        return DefWindowProcW(hwnd, msg, wParam, lParam);

    case WM_CREATE:
        return 0;

    case WM_SIZE: {
        if (wParam == SIZE_MINIMIZED) return 0;
        self->UpdateFromClientSize();
        if (self->rt) {
            const int cw = static_cast<int>(LOWORD(lParam));
            const int ch = static_cast<int>(HIWORD(lParam));
            if (cw > 0 && ch > 0) self->rt->Resize(D2D1::SizeU(static_cast<UINT32>(cw), static_cast<UINT32>(ch)));
        }
        if (self->created && self->content) self->content->OnResize();
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }

    case WM_DPICHANGED: {
        const float newDpi = static_cast<float>(HIWORD(wParam));
        if (newDpi <= 0.0f) return 0;
        self->dpi = newDpi;
        self->ReleaseRenderTarget();
        const RECT* suggested = reinterpret_cast<const RECT*>(lParam);
        if (suggested) {
            SetWindowPos(hwnd, nullptr, suggested->left, suggested->top, suggested->right - suggested->left,
                         suggested->bottom - suggested->top, SWP_NOZORDER | SWP_NOACTIVATE);
        }
        self->UpdateFromClientSize();
        if (self->created && self->content) self->content->OnResize();
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }

    case WM_PAINT: {
        PAINTSTRUCT ps{};
        BeginPaint(hwnd, &ps);
        self->Paint();
        EndPaint(hwnd, &ps);
        return 0;
    }

    case WM_ERASEBKGND:
        return 1;

    case WM_GETMINMAXINFO: {
        if (self->minW > 0 || self->minH > 0) {
            MINMAXINFO* mmi = reinterpret_cast<MINMAXINFO*>(lParam);
            RECT wr{}, cr{};
            GetWindowRect(hwnd, &wr);
            GetClientRect(hwnd, &cr);
            const LONG frameW = (wr.right - wr.left) - (cr.right - cr.left);
            const LONG frameH = (wr.bottom - wr.top) - (cr.bottom - cr.top);
            const float s = self->Scale();
            if (self->minW > 0) {
                mmi->ptMinTrackSize.x = static_cast<LONG>(lroundf(self->minW * s)) + frameW;
            }
            if (self->minH > 0) {
                mmi->ptMinTrackSize.y = static_cast<LONG>(lroundf(self->minH * s)) + frameH;
            }
        }
        return 0;
    }

    case WM_LBUTTONDOWN: {
        // 点在自绘控件上时把键盘焦点收回主窗口，避免 EDIT 的焦点边框残留。
        SetFocus(hwnd);
        SetCapture(hwnd);
        self->mouseDown = true;
        const float s = self->Scale();
        self->mouseX = static_cast<float>(static_cast<short>(LOWORD(lParam))) / s;
        self->mouseY = static_cast<float>(static_cast<short>(HIWORD(lParam))) / s;
        return 0;
    }

    case WM_LBUTTONDBLCLK: {
        SetFocus(hwnd);
        SetCapture(hwnd);
        self->mouseDown = true;
        const float s = self->Scale();
        const float x = static_cast<float>(static_cast<short>(LOWORD(lParam))) / s;
        const float y = static_cast<float>(static_cast<short>(HIWORD(lParam))) / s;
        self->mouseX = x;
        self->mouseY = y;
        if (self->content) {
            const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
            const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
            self->content->OnDoubleClick(x, y, ctrl, shift);
        }
        return 0;
    }

    case WM_LBUTTONUP: {
        if (self->mouseDown) {
            if (GetCapture() == hwnd) ReleaseCapture();
            self->mouseDown = false;
            POINT pt{static_cast<short>(LOWORD(lParam)), static_cast<short>(HIWORD(lParam))};
            RECT rc{};
            GetClientRect(hwnd, &rc);
            if (PtInRect(&rc, pt) && self->content) {
                const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
                const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
                const float s = self->Scale();
                self->content->OnClick(static_cast<float>(pt.x) / s, static_cast<float>(pt.y) / s, ctrl, shift);
            }
        }
        return 0;
    }

    case WM_MOUSEMOVE: {
        const float s = self->Scale();
        self->mouseX = static_cast<float>(static_cast<short>(LOWORD(lParam))) / s;
        self->mouseY = static_cast<float>(static_cast<short>(HIWORD(lParam))) / s;
        if (!self->trackingMouse) {
            TRACKMOUSEEVENT tme{};
            tme.cbSize = sizeof(tme);
            tme.dwFlags = TME_LEAVE;
            tme.hwndTrack = hwnd;
            if (TrackMouseEvent(&tme)) self->trackingMouse = true;
        }
        if (self->content) self->content->OnMouseMove(self->mouseX, self->mouseY);
        return 0;
    }

    case WM_MOUSELEAVE:
        self->trackingMouse = false;
        self->mouseX = -1.0f;
        self->mouseY = -1.0f;
        if (self->content) self->content->OnMouseLeave();
        return 0;

    case WM_MOUSEWHEEL: {
        POINT pt{static_cast<short>(LOWORD(lParam)), static_cast<short>(HIWORD(lParam))};
        ScreenToClient(hwnd, &pt);
        const float s = self->Scale();
        const float delta = static_cast<float>(static_cast<short>(HIWORD(wParam))) / 120.0f;
        if (self->content) {
            self->content->OnWheel(delta, static_cast<float>(pt.x) / s, static_cast<float>(pt.y) / s);
        }
        return 0;
    }

    case WM_KEYDOWN: {
        if (self->content) {
            const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
            const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
            self->content->OnKeyDown(wParam, ctrl, shift);
        }
        return 0;
    }

    case WM_CHAR:
        if (self->content) self->content->OnChar(static_cast<wchar_t>(wParam));
        return 0;

    case WM_TIMER:
        if (self->content) self->content->OnTimer(wParam);
        return 0;

    case WM_CLOSE:
        if (!self->content || self->content->OnClose()) DestroyWindow(hwnd);
        return 0;

    case WM_DESTROY:
        if (self->content) {
            self->content->OnDestroy();
            self->content = nullptr;
        }
        self->ReleaseRenderTarget();
        if (self->icon && self->ownsIcon) DestroyIcon(self->icon);
        self->icon = nullptr;
        self->ownsIcon = false;
        self->hwnd = nullptr;
        self->trackingMouse = false;
        self->mouseDown = false;
        if (self->counted) {
            self->counted = false;
            --g_windowCount;
            if (g_windowCount <= 0) {
                g_windowCount = 0;
                PostQuitMessage(0);
            }
        }
        return 0;

    case WM_DROPFILES: {
        HDROP drop = reinterpret_cast<HDROP>(wParam);
        std::vector<std::wstring> files;
        const UINT count = DragQueryFileW(drop, 0xFFFFFFFFu, nullptr, 0);
        files.reserve(count);
        for (UINT i = 0; i < count; ++i) {
            const UINT len = DragQueryFileW(drop, i, nullptr, 0);
            if (len == 0) continue;
            std::wstring path(len + 1, L'\0');
            const UINT got = DragQueryFileW(drop, i, &path[0], len + 1);
            path.resize(got);
            if (!path.empty()) files.push_back(std::move(path));
        }
        DragFinish(drop);
        if (self->content && !files.empty()) self->content->OnDropFiles(files);
        return 0;
    }

    case WM_ACTIVATE:
        {
            const bool active = LOWORD(wParam) != WA_INACTIVE;
            if (active) {
                if (self->content) self->content->OnActivate();
            }
            if (self->content) self->content->OnWindowActive(active);
            self->ApplyTitleBar();
            // 激活/失活都会改变依赖焦点的绘制（焦点边框、标题栏状态等），主动重绘一帧。
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;

    case WM_SETFOCUS:
    case WM_KILLFOCUS:
        InvalidateRect(hwnd, nullptr, FALSE);
        break;

    case WM_NCACTIVATE:
        self->ApplyTitleBar();
        return DefWindowProcW(hwnd, msg, wParam, lParam);

    case WM_SETTINGCHANGE:
        if (self->content) self->content->OnThemeChanged();
        return DefWindowProcW(hwnd, msg, wParam, lParam);

    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORSTATIC: {
        HBRUSH brush = ui_internal::HandleEditColor(reinterpret_cast<HDC>(wParam), reinterpret_cast<HWND>(lParam));
        if (brush) return static_cast<LRESULT>(reinterpret_cast<LRESULT>(brush));
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }


    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

UiWindow::UiWindow() : impl_(new Impl()) {}

UiWindow::~UiWindow() {
    if (!impl_) return;
    if (impl_->hwnd) {
        HWND h = impl_->hwnd;
        impl_->hwnd = nullptr;
        impl_->content = nullptr;
        DestroyWindow(h);
    }
    impl_->ReleaseRenderTarget();
    if (impl_->factory) {
        impl_->factory->Release();
        impl_->factory = nullptr;
    }
    if (impl_->icon && impl_->ownsIcon) DestroyIcon(impl_->icon);
    impl_->icon = nullptr;
    impl_->ownsIcon = false;
}

bool UiWindow::Create(const std::wstring& title, int widthDip, int heightDip, UiContent* content, bool dark,
                      D2D1_COLOR_F accent, DWORD exStyle, DWORD style, int showCmd, const std::wstring& windowClass) {
    if (!impl_ || impl_->hwnd) return false;

    // 允许窗口销毁后重新 Create：复位上一次运行的状态。
    impl_->created = false;
    impl_->counted = false;
    impl_->mouseDown = false;
    impl_->trackingMouse = false;
    impl_->mouseX = -1.0f;
    impl_->mouseY = -1.0f;
    impl_->softwareRender = false;
    impl_->ReleaseRenderTarget();

    InitDpiAwarenessOnce();

    impl_->className = windowClass.empty() ? L"KrkrSuiteWindow" : windowClass;
    Impl::RegisterWindowClass(impl_->className);
    impl_->content = content;
    impl_->dark = dark;
    impl_->accent = accent;
    impl_->accent.a = 1.0f;
    impl_->colors = BuildTheme(dark, impl_->accent);
    impl_->dpi = SystemDpi();
    impl_->widthDip = static_cast<float>(widthDip);
    impl_->heightDip = static_cast<float>(heightDip);

    const float scale = impl_->Scale();
    int widthPx = static_cast<int>(lroundf(static_cast<float>(widthDip) * scale));
    int heightPx = static_cast<int>(lroundf(static_cast<float>(heightDip) * scale));
    if (impl_->minW > 0) widthPx = std::max(widthPx, static_cast<int>(lroundf(static_cast<float>(impl_->minW) * scale)));
    if (impl_->minH > 0) heightPx = std::max(heightPx, static_cast<int>(lroundf(static_cast<float>(impl_->minH) * scale)));
    widthPx = std::max(widthPx, 1);
    heightPx = std::max(heightPx, 1);

    HWND hwnd = CreateWindowExW(exStyle, impl_->className.c_str(), title.c_str(), style | WS_CLIPCHILDREN,
                                CW_USEDEFAULT, CW_USEDEFAULT, widthPx, heightPx, nullptr, nullptr,
                                GetModuleHandleW(nullptr), impl_.get());
    if (!hwnd) return false;
    impl_->hwnd = hwnd;
    impl_->dpi = QueryWindowDpiValue(hwnd, impl_->dpi);

    // 默认图标：资源 ID 1（应用自定义图标），不存在则跳过。
    const HINSTANCE hInst = GetModuleHandleW(nullptr);
    if (!impl_->icon) {
        HICON def = LoadIconW(hInst, MAKEINTRESOURCEW(1));
        if (def) {
            SendMessageW(hwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(def));
            SendMessageW(hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(def));
            impl_->icon = def;
            impl_->ownsIcon = false;
        }
    } else {
        SendMessageW(hwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(impl_->icon));
        SendMessageW(hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(impl_->icon));
    }

    DragAcceptFiles(hwnd, TRUE);
    impl_->ApplyTitleBar();
    impl_->UpdateFromClientSize();

    ShowWindow(hwnd, showCmd);
    UpdateWindow(hwnd);

    impl_->created = true;
    if (impl_->content) impl_->content->OnResize();
    InvalidateRect(hwnd, nullptr, FALSE);

    ++g_windowCount;
    impl_->counted = true;
    return true;
}

HWND UiWindow::Hwnd() const { return impl_ ? impl_->hwnd : nullptr; }
Canvas& UiWindow::GetCanvas() { return impl_->canvas; }
float UiWindow::Dpi() const { return impl_ ? impl_->dpi : 96.0f; }
float UiWindow::Scale() const { return impl_ ? impl_->dpi / 96.0f : 1.0f; }
float UiWindow::Width() const { return impl_ ? impl_->widthDip : 0.0f; }
float UiWindow::Height() const { return impl_ ? impl_->heightDip : 0.0f; }
float UiWindow::MouseX() const { return impl_ ? impl_->mouseX : -1.0f; }
float UiWindow::MouseY() const { return impl_ ? impl_->mouseY : -1.0f; }
bool UiWindow::MouseIn(const Rect& r) const { return impl_ && r.Contains(impl_->mouseX, impl_->mouseY); }
bool UiWindow::IsMouseDown() const { return impl_ && impl_->mouseDown; }
bool UiWindow::IsDark() const { return impl_ && impl_->dark; }
const ThemeColors& UiWindow::Colors() const { return impl_->colors; }

void UiWindow::SetTheme(bool dark, D2D1_COLOR_F accent) {
    if (!impl_) return;
    impl_->dark = dark;
    impl_->accent = accent;
    impl_->accent.a = 1.0f;
    impl_->colors = BuildTheme(dark, impl_->accent);
    impl_->ApplyTitleBar();
    Invalidate();
}

void UiWindow::SetTitle(const std::wstring& title) {
    if (impl_ && impl_->hwnd) SetWindowTextW(impl_->hwnd, title.c_str());
}

void UiWindow::SetIcon(HICON icon, bool ownsIcon) {
    if (!impl_) return;
    if (icon == impl_->icon) {
        impl_->ownsIcon = ownsIcon;
        return;
    }
    if (impl_->icon && impl_->ownsIcon) DestroyIcon(impl_->icon);
    impl_->icon = icon;
    impl_->ownsIcon = ownsIcon;
    if (impl_->hwnd) {
        SendMessageW(impl_->hwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(icon));
        SendMessageW(impl_->hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(icon));
    }
}

void UiWindow::Invalidate() {
    if (impl_ && impl_->hwnd) InvalidateRect(impl_->hwnd, nullptr, FALSE);
}

void UiWindow::Show(int cmd) {
    if (impl_ && impl_->hwnd) ShowWindow(impl_->hwnd, cmd);
}

void UiWindow::Hide() {
    if (impl_ && impl_->hwnd) ShowWindow(impl_->hwnd, SW_HIDE);
}

void UiWindow::Close() {
    if (impl_ && impl_->hwnd) PostMessageW(impl_->hwnd, WM_CLOSE, 0, 0);
}

void UiWindow::Focus() {
    if (!impl_ || !impl_->hwnd) return;
    HWND hwnd = impl_->hwnd;
    if (IsIconic(hwnd)) ShowWindow(hwnd, SW_RESTORE);
    ShowWindow(hwnd, SW_SHOW);
    SetForegroundWindow(hwnd);
    SetActiveWindow(hwnd);
}

void UiWindow::SetTimer(UINT_PTR id, UINT ms) {
    if (impl_ && impl_->hwnd) ::SetTimer(impl_->hwnd, id, ms, nullptr);
}

void UiWindow::KillTimer(UINT_PTR id) {
    if (impl_ && impl_->hwnd) ::KillTimer(impl_->hwnd, id);
}

void UiWindow::SetClipboardText(const std::wstring& text) {
    if (!impl_ || !impl_->hwnd) return;
    if (!OpenClipboard(impl_->hwnd)) return;
    EmptyClipboard();
    const size_t bytes = (text.size() + 1) * sizeof(wchar_t);
    HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (hMem) {
        void* p = GlobalLock(hMem);
        if (p) {
            std::memcpy(p, text.c_str(), bytes);
            GlobalUnlock(hMem);
            if (!SetClipboardData(CF_UNICODETEXT, hMem)) GlobalFree(hMem);
        } else {
            GlobalFree(hMem);
        }
    }
    CloseClipboard();
}

void UiWindow::SetMinimumSize(int widthDip, int heightDip) {
    if (!impl_) return;
    impl_->minW = widthDip;
    impl_->minH = heightDip;
}

void UiWindow::CenterOnScreen() {
    if (!impl_ || !impl_->hwnd) return;
    HMONITOR mon = MonitorFromWindow(impl_->hwnd, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(mon, &mi)) return;
    RECT wr{};
    if (!GetWindowRect(impl_->hwnd, &wr)) return;
    const int workW = static_cast<int>(mi.rcWork.right - mi.rcWork.left);
    const int workH = static_cast<int>(mi.rcWork.bottom - mi.rcWork.top);
    // 屏幕工作区比窗口小时把窗口缩到工作区内，避免标题栏或底部按钮跑到屏幕外。
    const int w = std::min(static_cast<int>(wr.right - wr.left), workW);
    const int h = std::min(static_cast<int>(wr.bottom - wr.top), workH);
    const int x = mi.rcWork.left + (workW - w) / 2;
    const int y = mi.rcWork.top + (workH - h) / 2;
    SetWindowPos(impl_->hwnd, nullptr, x, y, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
}

int UiWindow::RunMessageLoop() {
    MSG msg{};
    BOOL r;
    while ((r = GetMessageW(&msg, nullptr, 0, 0)) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return r == -1 ? 0 : static_cast<int>(msg.wParam);
}

void UiWindow::QuitMessageLoop(int exitCode) { PostQuitMessage(exitCode); }

void UiWindow::Alert(HWND owner, const std::wstring& title, const std::wstring& text) {
    MessageBoxW(owner, text.c_str(), title.c_str(), MB_OK | MB_ICONINFORMATION);
}

bool UiWindow::Confirm(HWND owner, const std::wstring& title, const std::wstring& text) {
    return MessageBoxW(owner, text.c_str(), title.c_str(), MB_YESNO | MB_ICONQUESTION) == IDYES;
}

} // namespace krkr
