// KrkrLoad 最小启动器入口：配置解析、GDI 启动画面、错误框。
#include "loader.h"
#include "../core/pathutil.h"
#include "../launcher/launcher_config.h"
#include "../launcher/launch.h"
#include "../launcher/resources.h"

#include <shellapi.h>
#include <windows.h>

namespace krkr {
namespace {

const wchar_t* kSplashClass = L"KrkrLoadSplashWindow";

struct SplashState {
    std::wstring title;
    HICON icon = nullptr;
    bool dark = false;
    UINT dpi = 96;
};

HFONT CreateUiFont(int pixelSize, bool bold) {
    return CreateFontW(-pixelSize, 0, 0, 0, bold ? FW_SEMIBOLD : FW_NORMAL, FALSE, FALSE, FALSE,
                       DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                       DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");
}

void SplashPaint(HWND hwnd, HDC hdc, SplashState* state) {
    RECT rc;
    GetClientRect(hwnd, &rc);
    int w = rc.right - rc.left;
    int h = rc.bottom - rc.top;
    HDC mem = CreateCompatibleDC(hdc);
    HBITMAP bmp = CreateCompatibleBitmap(hdc, w, h);
    HGDIOBJ oldBmp = SelectObject(mem, bmp);

    COLORREF bg = state->dark ? RGB(24, 24, 24) : RGB(255, 255, 255);
    COLORREF fg = state->dark ? RGB(240, 240, 240) : RGB(24, 24, 24);
    COLORREF sub = state->dark ? RGB(170, 170, 170) : RGB(110, 110, 110);
    HBRUSH brush = CreateSolidBrush(bg);
    FillRect(mem, &rc, brush);
    DeleteObject(brush);

    int iconSize = MulDiv(72, (int)state->dpi, 96);
    int pad = MulDiv(24, (int)state->dpi, 96);
    int textX = pad;
    if (state->icon) {
        DrawIconEx(mem, pad, (h - iconSize) / 2, state->icon, iconSize, iconSize, 0, nullptr, DI_NORMAL);
        textX = pad + iconSize + MulDiv(20, (int)state->dpi, 96);
    }

    int titlePx = MulDiv(20, (int)state->dpi, 96);
    int subPx = MulDiv(12, (int)state->dpi, 96);
    HFONT titleFont = CreateUiFont(titlePx, true);
    HFONT subFont = CreateUiFont(subPx, false);
    RECT tr = rc;
    tr.left = textX;
    tr.right = rc.right - pad;
    tr.top = h / 2 - MulDiv(28, (int)state->dpi, 96);
    tr.bottom = tr.top + titlePx + MulDiv(8, (int)state->dpi, 96);
    HGDIOBJ oldFont = SelectObject(mem, titleFont);
    SetBkMode(mem, TRANSPARENT);
    SetTextColor(mem, fg);
    std::wstring title = state->title.empty() ? L"KrkrSuite" : state->title;
    DrawTextW(mem, title.c_str(), -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
    tr.top = tr.bottom;
    RECT sr = rc;
    sr.left = textX;
    sr.right = rc.right - pad;
    sr.top = h / 2 + MulDiv(8, (int)state->dpi, 96);
    sr.bottom = sr.top + subPx + MulDiv(6, (int)state->dpi, 96);
    SelectObject(mem, subFont);
    SetTextColor(mem, sub);
    DrawTextW(mem, L"正在启动…", -1, &sr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    SelectObject(mem, oldFont);
    DeleteObject(titleFont);
    DeleteObject(subFont);

    BitBlt(hdc, 0, 0, w, h, mem, 0, 0, SRCCOPY);
    SelectObject(mem, oldBmp);
    DeleteObject(bmp);
    DeleteDC(mem);
}

LRESULT CALLBACK SplashProc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    auto* state = reinterpret_cast<SplashState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
    case WM_NCCREATE: {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lparam);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
        return TRUE;
    }
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        if (state) SplashPaint(hwnd, hdc, state);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_LBUTTONDOWN:
    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;
    case WM_TIMER:
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        KillTimer(hwnd, 1);
        PostQuitMessage(0);
        return 0;
    default:
        return DefWindowProcW(hwnd, msg, wparam, lparam);
    }
}

bool IsAbsolutePathW(const std::wstring& path) {
    if (path.size() >= 2 && (path[0] == L'\\' || path[0] == L'/') && (path[1] == L'\\' || path[1] == L'/')) return true;
    return path.size() >= 3 && path[1] == L':' && (path[2] == L'\\' || path[2] == L'/');
}

HICON LoadSplashIcon(HINSTANCE instance, const std::wstring& iconPath, int size) {
    if (!iconPath.empty() && FileExists(iconPath)) {
        HICON icon = static_cast<HICON>(LoadImageW(nullptr, iconPath.c_str(), IMAGE_ICON, size, size, LR_LOADFROMFILE));
        if (icon) return icon;
        // 非 ico 图片：KrkrLoad 不链接 WIC，退回可执行文件自身图标。
    }
    HICON icon = static_cast<HICON>(LoadImageW(instance, MAKEINTRESOURCEW(1), IMAGE_ICON, size, size, LR_DEFAULTCOLOR));
    if (!icon) icon = LoadIconW(nullptr, IDI_APPLICATION);
    return icon;
}

UINT GetSystemDpi() {
    HDC hdc = GetDC(nullptr);
    UINT dpi = hdc ? (UINT)GetDeviceCaps(hdc, LOGPIXELSX) : 96;
    if (hdc) ReleaseDC(nullptr, hdc);
    return dpi > 0 ? dpi : 96;
}

} // namespace

void ShowSplashWindow(HINSTANCE instance, const std::wstring& title, const std::wstring& iconPath, bool dark, UINT durationMs) {
    if (durationMs == 0) return;
    WNDCLASSEXW wc = {sizeof(wc)};
    wc.lpfnWndProc = SplashProc;
    wc.hInstance = instance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kSplashClass;
    RegisterClassExW(&wc); // 重复注册返回失败，忽略。

    SplashState state;
    state.title = title.empty() ? L"KrkrSuite" : title;
    state.dark = dark;
    state.dpi = GetSystemDpi();
    state.icon = LoadSplashIcon(instance, iconPath, MulDiv(72, (int)state.dpi, 96));

    const int wDip = 440;
    const int hDip = 132;
    int w = MulDiv(wDip, (int)state.dpi, 96);
    int h = MulDiv(hDip, (int)state.dpi, 96);
    RECT work;
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    int x = (work.left + work.right - w) / 2;
    int y = (work.top + work.bottom - h) / 2;

    HWND hwnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, kSplashClass, L"", WS_POPUP,
                                x, y, w, h, nullptr, nullptr, instance, &state);
    if (!hwnd) {
        if (state.icon) DestroyIcon(state.icon);
        return;
    }
    ShowWindow(hwnd, SW_SHOWNOACTIVATE);
    UpdateWindow(hwnd);
    SetTimer(hwnd, 1, durationMs, nullptr);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (state.icon) DestroyIcon(state.icon);
}

void ShowLoaderError(HINSTANCE, const std::wstring& title, const std::wstring& message) {
    std::wstring t = title.empty() ? L"KrkrSuite" : title;
    MessageBoxW(nullptr, message.c_str(), t.c_str(), MB_OK | MB_ICONERROR | MB_SETFOREGROUND);
}

int LoaderMain(HINSTANCE instance, const std::wstring& commandLine) {
    std::vector<std::wstring> tokens = SplitArgumentString(commandLine);
    std::wstring configPath;
    std::vector<std::wstring> extraTokens;
    for (size_t i = 0; i < tokens.size(); ++i) {
        const std::wstring& t = tokens[i];
        if (t == L"--config") {
            if (i + 1 < tokens.size()) {
                configPath = tokens[++i];
            } else {
                ShowLoaderError(instance, L"KrkrSuite", L"启动参数错误：--config 后缺少配置路径。\n\n用法：KrkrLoad.exe [--config <配置文件>] [游戏参数...]");
                return 2;
            }
        } else if (StartsWith(t, L"--config=")) {
            configPath = t.substr(9);
        } else {
            extraTokens.push_back(t);
        }
    }

    const std::wstring launcherDir = GetExeDir();
    std::string json;
    std::wstring configBaseDir = launcherDir;
    std::wstring error;
    if (!configPath.empty()) {
        std::wstring full = NormalizePath(configPath);
        if (!ReadTextFile(full, json, 1024 * 1024, &error)) {
            ShowLoaderError(instance, L"KrkrSuite", L"无法读取启动器配置：\n" + full + (error.empty() ? L"" : L"\n" + error));
            return 2;
        }
        configBaseDir = PathDirName(full);
    } else {
        bool hasMarker = false;
        if (!ReadLauncherConfigResource(GetExePath(), &json, &hasMarker, &error)) {
            ShowLoaderError(instance, L"KrkrSuite", L"无法读取内嵌启动配置：\n" + (error.empty() ? L"未找到内嵌配置资源。" : error));
            return 2;
        }
    }

    LoaderConfig config;
    if (!ParseLoaderConfig(json, &config, &error)) {
        ShowLoaderError(instance, L"KrkrSuite", L"启动器配置无效：\n" + (error.empty() ? L"未知错误" : error));
        return 2;
    }

    if (config.showSplash) {
        bool dark = false;
        HKEY key = nullptr;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", 0, KEY_READ, &key) == ERROR_SUCCESS) {
            DWORD value = 1, size = sizeof(value), type = 0;
            if (RegQueryValueExW(key, L"AppsUseLightTheme", nullptr, &type, reinterpret_cast<LPBYTE>(&value), &size) == ERROR_SUCCESS && type == REG_DWORD) {
                dark = value == 0;
            }
            RegCloseKey(key);
        }
        std::wstring iconPath = config.iconPath;
        if (!iconPath.empty() && !IsAbsolutePathW(iconPath)) {
            iconPath = JoinPath(configBaseDir, iconPath);
        }
        ShowSplashWindow(instance, config.title.empty() ? L"KrkrSuite" : config.title, iconPath, dark, 300);
    }

    bool cancelledElevation = false;
    int code = RunEngine(config, configBaseDir, launcherDir, JoinArguments(extraTokens), &error, &cancelledElevation);
    if (code >= 0) return code;
    if (cancelledElevation) return 5;
    std::wstring title = config.title.empty() ? L"KrkrSuite" : config.title;
    ShowLoaderError(instance, title, error.empty() ? L"启动失败。" : error);
    if (error.find(L"引擎运行时加载失败") != std::wstring::npos) return 6;
    return 4;
}

} // namespace krkr
