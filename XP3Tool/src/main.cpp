// XP3Tool.exe 入口：独立 XP3 归档工具的窗口外壳。
// 界面内容全部由 Xp3Workspace（Common/app/xp3_workspace.h）提供；本文件只负责命令行解析、
// 共享设置与主题、窗口生命周期（创建/关闭/销毁顺序）以及把窗口输入转发给工作区。
#include "../../Common/app/settings.h"
#include "../../Common/app/xp3_workspace.h"
#include "../../Common/core/core.h"
#include "../../Common/core/log.h"
#include "../../Common/core/pathutil.h"
#include "../../Common/ui/canvas.h"
#include "../../Common/ui/theme.h"
#include "../../Common/ui/window.h"

#include <objbase.h>
#include <shellapi.h>

#include <exception>
#include <string>
#include <utility>

using namespace krkr;

namespace {

constexpr wchar_t kWindowTitle[] = L"XP3Tool";
constexpr wchar_t kWindowClass[] = L"XP3ToolMainWindow";
constexpr wchar_t kUsageText[] = L"用法：XP3Tool [归档.xp3]";

// 设置里的 theme 与 ThemeMode 一致：0 跟随系统，1 浅色，2 深色。
bool ComputeDark(const Settings& settings) {
    if (settings.theme == static_cast<int>(ThemeMode::Dark)) return true;
    if (settings.theme == static_cast<int>(ThemeMode::System)) return SystemPrefersDark();
    return false;
}

D2D1_COLOR_F ComputeAccent(const Settings& settings) {
    const D2D1_COLOR_F fallback = ColorFromHex(L"#0078D4");
    return ColorFromHex(settings.accentHex, fallback);
}

// onSettingsChanged 回调：重新读取共享设置并应用到窗口主题。
void ApplySettingsToWindow(UiWindow* window) {
    if (!window) return;
    const Settings settings = Settings::Load(nullptr);
    window->SetTheme(ComputeDark(settings), ComputeAccent(settings));
    window->Invalidate();
}

bool SameRect(const Rect& a, const Rect& b) {
    return a.left == b.left && a.top == b.top && a.right == b.right && a.bottom == b.bottom;
}

// COM 生命周期：CoInitializeEx 失败不致命，且只有成功时才配对调用 CoUninitialize。
struct ComScope {
    bool initialized = false;
    ComScope() { initialized = SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)); }
    ~ComScope() {
        if (initialized) CoUninitialize();
    }
    ComScope(const ComScope&) = delete;
    ComScope& operator=(const ComScope&) = delete;
};

class MainContent final : public UiContent {
public:
    MainContent() = default;
    ~MainContent() override { Detach(); }

    MainContent(const MainContent&) = delete;
    MainContent& operator=(const MainContent&) = delete;

    void SetWindow(UiWindow* window) { window_ = window; }

    // 窗口创建成功后调用：建立工作区并打开命令行传入的归档（若有）。
    void Attach(HWND hwnd, UiWindow* window, const std::wstring& initialArchive);
    // 消息循环结束后、UiWindow 析构前调用：释放工作区，确保此后不再有任何工作区回调。
    void Detach();

    void Paint(Canvas& canvas) override;
    void OnClick(float x, float y, bool ctrl, bool shift) override;
    void OnDoubleClick(float x, float y, bool ctrl, bool shift) override;
    void OnMouseMove(float x, float y) override;
    void OnMouseLeave() override;
    void OnKeyDown(WPARAM vk, bool ctrl, bool shift) override;
    void OnWheel(float delta, float x, float y) override;
    void OnResize() override;
    void OnDropFiles(const std::vector<std::wstring>& files) override;
    void OnTimer(UINT_PTR) override;
    void OnWindowActive(bool active) override;
    bool OnClose() override;

private:
    UiWindow* window_ = nullptr;
    std::unique_ptr<Xp3Workspace> workspace_;
    Rect bounds_{};
    bool hasBounds_ = false;
    float lastMouseX_ = -1.0f;
    float lastMouseY_ = -1.0f;
};

void MainContent::Attach(HWND hwnd, UiWindow* window, const std::wstring& initialArchive) {
    Detach();
    window_ = window;

    Xp3WorkspaceHost host;
    host.embedded = false;
    host.onSettingsChanged = [this]() { ApplySettingsToWindow(window_); };
    host.onTitleChanged = [this](const std::wstring& title) {
        if (!window_) return;
        window_->SetTitle(title.empty() ? std::wstring(kWindowTitle) : title + L" - " + kWindowTitle);
    };
    host.getXp3ToolPath = []() -> std::wstring { return GetExePath(); };
    host.requestRepaint = [this]() {
        if (window_) window_->Invalidate();
    };

    workspace_ = std::make_unique<Xp3Workspace>(hwnd, std::move(host));

    // 立即同步一次工作区矩形，避免 Attach 到首次绘制之间工作区拿到的是 0 尺寸。
    if (window_) {
        const float width = window->Width();
        const float height = window->Height();
        if (width > 0.0f && height > 0.0f) {
            bounds_ = Rect(0.0f, 0.0f, width, height);
            hasBounds_ = true;
            workspace_->SetBounds(bounds_);
        }
    }

    if (!initialArchive.empty()) workspace_->OpenArchive(initialArchive);
}

void MainContent::Detach() {
    workspace_.reset();
    bounds_ = Rect{};
    hasBounds_ = false;
}

void MainContent::Paint(Canvas& canvas) {
    const Rect bounds(0.0f, 0.0f, canvas.Width(), canvas.Height());
    canvas.FillRect(bounds, canvas.Colors().bg);
    if (!workspace_) return;
    if (!hasBounds_ || !SameRect(bounds, bounds_)) {
        bounds_ = bounds;
        hasBounds_ = true;
        workspace_->SetBounds(bounds);
    }
    workspace_->Paint(canvas);
}

void MainContent::OnClick(float x, float y, bool ctrl, bool shift) {
    if (workspace_) workspace_->OnClick(x, y, ctrl, shift);
}

void MainContent::OnDoubleClick(float x, float y, bool ctrl, bool shift) {
    if (workspace_) workspace_->OnDoubleClick(x, y, ctrl, shift);
}

void MainContent::OnKeyDown(WPARAM vk, bool ctrl, bool shift) {
    if (workspace_) workspace_->OnKeyDown(vk, ctrl, shift);
}

void MainContent::OnMouseMove(float x, float y) {
    if (x == lastMouseX_ && y == lastMouseY_) return;
    lastMouseX_ = x;
    lastMouseY_ = y;
    if (window_) window_->Invalidate();
}

void MainContent::OnMouseLeave() {
    lastMouseX_ = -1.0f;
    lastMouseY_ = -1.0f;
    if (window_) window_->Invalidate();
}

void MainContent::OnWheel(float delta, float x, float y) {
    if (workspace_) workspace_->OnWheel(delta, x, y);
}

void MainContent::OnResize() {
    if (!workspace_ || !window_) return;
    const float width = window_->Width();
    const float height = window_->Height();
    if (width <= 0.0f || height <= 0.0f) return;
    bounds_ = Rect(0.0f, 0.0f, width, height);
    hasBounds_ = true;
    workspace_->SetBounds(bounds_);
    workspace_->OnResize();
}

void MainContent::OnDropFiles(const std::vector<std::wstring>& files) {
    if (workspace_) workspace_->OnDropFiles(files);
}

void MainContent::OnTimer(UINT_PTR) {
    // 工作区自己建立/销毁计时器轮询后台任务，这里无条件转发（不按 id 过滤）。
    if (workspace_) workspace_->OnTimer();
}

void MainContent::OnWindowActive(bool active) {
    if (workspace_) workspace_->SetWindowActive(active);
}

bool MainContent::OnClose() {
    return workspace_ ? workspace_->OnClose() : true;
}

} // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    try {
        ComScope com;
        LogInit(L"XP3Tool");
        LogInfo(std::wstring(L"XP3Tool 启动，版本 ") + kAppVersion);

        // 命令行：无参数打开空窗口；恰好一个参数且文件存在则作为初始归档；
        // 参数不存在或数量多于一个时显示用法并照常打开空窗口。
        std::wstring initialArchive;
        bool usageError = false;
        int argc = 0;
        LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
        if (argv) {
            if (argc == 2) {
                const std::wstring candidate =
                    (argv[1] && argv[1][0] != L'\0') ? std::wstring(argv[1]) : std::wstring();
                if (!candidate.empty() && FileExists(candidate)) {
                    initialArchive = NormalizePath(candidate);
                    if (initialArchive.empty()) LogWarn(L"命令行路径无法规范化，忽略：" + candidate);
                } else {
                    usageError = true;
                }
            } else if (argc >= 3) {
                usageError = true;
            }
            LocalFree(argv);
        }

        // 共享设置：读取失败时 Settings::Load 返回默认值并给出错误说明。
        std::wstring settingsError;
        const Settings settings = Settings::Load(&settingsError);
        if (!settingsError.empty()) LogWarn(L"读取设置失败，使用默认设置：" + settingsError);
        const bool dark = ComputeDark(settings);
        const D2D1_COLOR_F accent = ComputeAccent(settings);

        // 声明顺序：MainContent 在前、UiWindow 在后，使窗口先析构、内容后析构，
        // 窗口析构过程中的任何消息都还能看到仍然有效的内容对象。
        MainContent content;
        UiWindow window;
        content.SetWindow(&window);

        if (!window.Create(kWindowTitle, 1200, 780, &content, dark, accent, 0, WS_OVERLAPPEDWINDOW, SW_SHOW,
                           kWindowClass)) {
            MessageBoxW(nullptr, L"XP3Tool 窗口创建失败。", kWindowTitle, MB_OK | MB_ICONERROR);
            return 1;
        }

        // 窗口图标：资源 ID 1；加载成功才接管所有权（UiWindow 析构/替换时销毁）。
        const HINSTANCE instance = GetModuleHandleW(nullptr);
        HICON icon = static_cast<HICON>(LoadImageW(instance, MAKEINTRESOURCEW(1), IMAGE_ICON,
                                                  GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON),
                                                  LR_DEFAULTCOLOR));
        if (icon) window.SetIcon(icon, true);

        window.SetMinimumSize(860, 560);
        window.CenterOnScreen();
        // 屏幕工作区小于默认窗口时缩到工作区内。
        {
            RECT wr{};
            if (GetWindowRect(window.Hwnd(), &wr)) {
                HMONITOR mon = MonitorFromWindow(window.Hwnd(), MONITOR_DEFAULTTONEAREST);
                MONITORINFO mi{};
                mi.cbSize = sizeof(mi);
                if (mon && GetMonitorInfoW(mon, &mi)) {
                    const int workW = mi.rcWork.right - mi.rcWork.left;
                    const int workH = mi.rcWork.bottom - mi.rcWork.top;
                    const int curW = static_cast<int>(wr.right - wr.left);
                    const int curH = static_cast<int>(wr.bottom - wr.top);
                    const int ww = std::min(curW, workW);
                    const int wh = std::min(curH, workH);
                    if (ww != curW || wh != curH) {
                        const int x = mi.rcWork.left + (workW - ww) / 2;
                        const int y = mi.rcWork.top + (workH - wh) / 2;
                        SetWindowPos(window.Hwnd(), nullptr, x, y, ww, wh, SWP_NOZORDER | SWP_NOACTIVATE);
                    }
                }
            }
        }

        content.Attach(window.Hwnd(), &window, initialArchive);

        if (usageError) {
            LogWarn(L"命令行参数无效，显示用法。");
            MessageBoxW(window.Hwnd(), kUsageText, kWindowTitle, MB_OK | MB_ICONINFORMATION);
        }

        const int code = UiWindow::RunMessageLoop();
        // 消息循环结束表示窗口已销毁；在 UiWindow 对象析构前释放工作区（停止后台线程与计时器）。
        content.Detach();
        content.SetWindow(nullptr);
        return code;
    } catch (const std::exception& error) {
        const std::wstring detail = Utf8ToWide(error.what() ? error.what() : "");
        const std::wstring message = detail.empty()
                                         ? std::wstring(L"XP3Tool 启动失败：发生未预期的错误。")
                                         : (L"XP3Tool 启动失败：" + detail);
        MessageBoxW(nullptr, message.c_str(), kWindowTitle, MB_OK | MB_ICONERROR);
        return 1;
    } catch (...) {
        MessageBoxW(nullptr, L"XP3Tool 启动失败：发生未预期的错误。", kWindowTitle, MB_OK | MB_ICONERROR);
        return 1;
    }
}
