// KrkrTool.exe 入口：KrkrSuite 主程序（游戏库 / 生成启动器 / XP3 工具 / 设置 / 关于）。
// 所有页面、后台任务与原生 EDIT 控件管理都集中在本文件内。
#include "../../Common/app/association.h"
#include "../../Common/app/library.h"
#include "../../Common/app/settings.h"
#include "../../Common/app/single_instance.h"
#include "../../Common/app/update.h"
#include "../../Common/app/xp3_workspace.h"
#include "../../Common/core/core.h"
#include "../../Common/core/json.h"
#include "../../Common/core/log.h"
#include "../../Common/core/pathutil.h"
#include "../../Common/krkr/scanner.h"
#include "../../Common/launcher/engine.h"
#include "../../Common/launcher/launch.h"
#include "../../Common/launcher/launcher_builder.h"
#include "../../Common/launcher/launcher_config.h"
#include "../../Common/launcher/process.h"
#include "../../Common/ui/canvas.h"
#include "../../Common/ui/dialog.h"
#include "../../Common/ui/edit.h"
#include "../../Common/ui/image.h"
#include "../../Common/ui/game_icon.h"
#include "../../Common/ui/theme.h"
#include "../../Common/ui/widgets.h"
#include "../../Common/ui/window.h"

#include <objbase.h>
#include <shellapi.h>

#include <algorithm>
#include <atomic>
#include <exception>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace krkr;

namespace {

constexpr float kSidebarWidth = 208.0f;
constexpr float kContentMargin = 28.0f;
constexpr float kCardRadius = 8.0f;
constexpr float kCardPad = 18.0f;
constexpr float kListHeaderH = 42.0f;
constexpr float kRowH = 58.0f;
// 不能与 Xp3Workspace 的 kTaskTimerId(0x4B01)/kStatusTimerId(0x4B02) 重名：
// 同一个 HWND 的定时器 ID 会互相覆盖，导致内嵌 XP3 页任务永远无人轮询。
constexpr UINT_PTR kMainTimerId = 0x4B03;
constexpr UINT kTimerIntervalMs = 100;
constexpr wchar_t kWindowTitle[] = L"KrkrSuite";

const wchar_t* const kAccentPalette[6] = {
    L"#0078D4", L"#107C10", L"#8764B8", L"#D83B01", L"#C239B3", L"#008272",
};

bool ComputeDark(const Settings& settings) {
    if (settings.theme == static_cast<int>(ThemeMode::Dark)) return true;
    if (settings.theme == static_cast<int>(ThemeMode::System)) return SystemPrefersDark();
    return false;
}

// 图标非透明像素在当前背景上的可见度（0~1，越大越显眼）。
// 用于在同一次扫描得到的多个 XP3 候选（如黑/白两套 logo）中挑选对比度更好的一个。
float IconVisibilityOnBackground(const SimpleImage& img, bool dark) {
    const size_t pixels = static_cast<size_t>(img.width) * static_cast<size_t>(img.height);
    if (pixels == 0 || img.bgra.size() < pixels * 4) return -1.0f;
    double sum = 0.0;
    double weight = 0.0;
    for (size_t i = 0; i < pixels; ++i) {
        const uint8_t a = img.bgra[i * 4 + 3];
        if (a == 0) continue;
        const double b = img.bgra[i * 4 + 0] / 255.0;
        const double g = img.bgra[i * 4 + 1] / 255.0;
        const double r = img.bgra[i * 4 + 2] / 255.0;
        const double lum = 0.2126 * r + 0.7152 * g + 0.0722 * b;
        const double alpha = a / 255.0;
        sum += (dark ? lum : 1.0 - lum) * alpha;
        weight += alpha;
    }
    return weight <= 0.0 ? -1.0f : static_cast<float>(sum / weight);
}

D2D1_COLOR_F ComputeAccent(const Settings& settings) {
    return ColorFromHex(settings.accentHex, ColorFromHex(L"#0078D4"));
}

bool IsAbsPath(const std::wstring& p) {
    if (p.empty()) return false;
    if (p[0] == L'\\' || p[0] == L'/') return true;
    return p.size() >= 2 && p[1] == L':';
}

std::wstring ResolvePathUnder(const std::wstring& root, const std::wstring& p) {
    if (p.empty()) return std::wstring();
    if (IsAbsPath(p)) return NormalizePath(p);
    return NormalizePath(JoinPath(root, ReplaceAll(p, L"/", L"\\")));
}

std::wstring Win32ErrorText(DWORD e) {
    if (e == 0) return std::wstring();
    LPWSTR buffer = nullptr;
    const DWORD n = FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
                                       FORMAT_MESSAGE_IGNORE_INSERTS,
                                   nullptr, e, MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
                                   reinterpret_cast<LPWSTR>(&buffer), 0, nullptr);
    std::wstring text;
    if (n > 0 && buffer) {
        text.assign(buffer, n);
        LocalFree(buffer);
        text = Trim(text);
    }
    if (text.empty()) text = Format(L"Win32 错误 %lu", static_cast<unsigned long>(e));
    return text;
}

bool IsGameScanResult(const GameScanResult& r) {
    return !r.exe.empty() || !r.mainXp3.empty() || !r.generatedLauncher.empty() || !r.tjsCandidates.empty();
}

LoaderTjsEntry TjsEntryFromScan(const GameScanResult& r) {
    LoaderTjsEntry e;
    if (r.tjsCandidates.empty()) return e;
    const TjsCandidate& c = r.tjsCandidates.front();
    e.kind = c.kind;
    if (c.kind == L"file") {
        e.path = c.path;
    } else {
        e.archive = c.path;
        e.entry = c.entry;
    }
    return e;
}

std::wstring TjsEntryText(const LoaderTjsEntry& e) {
    if (e.kind == L"file") return L"文件：" + e.path;
    if (e.kind == L"xp3") {
        std::wstring s = L"XP3：";
        s += e.archive.empty() ? std::wstring(L"（主 XP3）") : e.archive;
        s += L" / " + e.entry;
        return s;
    }
    return L"（未使用）";
}

// COM 生命周期：CoInitializeEx 失败不致命，只有成功才配对 CoUninitialize。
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
    MainContent();
    ~MainContent() override;

    MainContent(const MainContent&) = delete;
    MainContent& operator=(const MainContent&) = delete;

    void SetWindow(UiWindow* window) { window_ = window; }
    void Attach(HWND hwnd, UiWindow* window, const std::wstring& startupDir, const std::wstring& startupXp3);
    void Detach();

    void Paint(Canvas& canvas) override;
    void OnClick(float x, float y, bool ctrl, bool shift) override;
    void OnDoubleClick(float x, float y, bool ctrl, bool shift) override;
    void OnMouseMove(float x, float y) override;
    void OnMouseLeave() override;
    void OnWheel(float delta, float x, float y) override;
    void OnKeyDown(WPARAM vk, bool ctrl, bool shift) override;
    void OnResize() override;
    bool OnClose() override;
    void OnDropFiles(const std::vector<std::wstring>& files) override;
    void OnTimer(UINT_PTR id) override;
    void OnWindowActive(bool active) override;
    void OnThemeChanged() override;

private:
    enum class Page { Library = 0, Launcher = 1, Xp3 = 2, Settings = 3, About = 4 };
    enum ScanKind { ScanAddGame = 0, ScanLibraryFolder = 1, ScanRefreshAll = 2 };
    enum LaunchMode { ModeAuto = 0, ModeOriginal = 1, ModeDirect = 2, ModeGenerated = 3 };

    struct GamePrefs {
        int mode = 0;
        std::wstring arguments;
        std::wstring workDir;
    };

    struct GameIconImage {
        bool loaded = false;
        bool ok = false;
        SimpleImage image;
    };

    struct RunningGame {
        std::wstring gameId;
        DWORD processId = 0;
        HANDLE process = nullptr;
    };

    struct LibraryPage {
        NativeEdit search, titleEdit, argsEdit, workDirEdit;
        Rect searchRect, btnAddGame, btnAddFolder, btnRefresh;
        Rect listRect, detailRect;
        Rect titleEditRect, btnSaveTitle;
        Rect btnOpenFolder, btnOpenSaveDir, btnOpenGenerate, btnLaunch, btnCloseGame, btnRemove;
        Rect modeBtn[3];
        Rect argsEditRect, workDirEditRect;
        Rect emptyAddGame, emptyAddFolder;
        float workLabelX = 0.0f;
        float scroll = 0.0f;
        std::wstring status;
        std::wstring filterText;
        bool filterDirty = true;
        std::vector<size_t> filtered;
    };

    struct BuilderOutcome {
        bool has = false;
        bool success = false;
        bool cancelled = false;
        std::wstring error;
        LauncherBuildResult result;
        std::wstring gameId;
    };

    struct BuilderPage {
        NativeEdit outName, outDir, iconPath, mainXp3, tjsArchive, tjsEntry, tjsFile, engineId, workDir, args;
        Rect outNameRect, outDirRect, outDirBrowse, iconRect, iconPick, iconDefault, mainXp3Rect;
        Rect tjsToggle[2];
        Rect tjsArchiveRect, tjsEntryRect, tjsFileRect;
        Rect engineRect, permBtn[2], workDirRect, argsRect, splashChkRect;
        Rect depHeaderPreflight, depListRect;
        Rect btnBuild, btnCancel, btnOutcomeOpen, btnOutcomeSelect, btnGoLibrary;
        Rect progressRect;
        Rect outcomeRegion;
        Rect formCardRect, depCardRect;
        float formTop = 74.0f;
        float controlX = 0.0f;
        float controlW = 0.0f;
        float permLabelX = 0.0f;
        float depHeaderY = 0.0f;
        int tjsMode = 0;
        std::wstring elevate = L"auto";
        bool showSplash = true;
        bool hasGame = false;
        bool building = false;
        bool cancelRequested = false;
        bool depsLoaded = false;
        std::vector<DependencyItem> deps;
        std::wstring depError;
        float depScroll = 0.0f;
        BuilderOutcome outcome;
    };

    struct SettingsPage {
        NativeEdit krkrLoad;
        Rect themeBtn[3];
        Rect swatch[6];
        Rect chkDeps, chkEngine, chkSplash, chkAutoUpdate;
        Rect krkrLoadEditRect, btnBrowse, btnClear, btnApply;
        Rect btnRegister, btnSetDefault, btnRefreshAssoc, btnOpenDefaultApps;
        Rect btnOpenConfig, btnOpenLogs;
        float hdrLookY = 76.0f;
        float yAccent = 134.0f;
        float hdrStartY = 172.0f;
        float hdrKrkrY = 278.0f;
        float krHintsTop = 332.0f;
        float hdrUpdateY = 354.0f;
        float hdrAssocY = 412.0f;
        float assocTextTop = 435.0f;
        float hdrDataY = 521.0f;
        Rect viewport;
        Rect card[6];
        bool krkrLoadEditVisible = false;
        float scroll = 0.0f;
        float contentH = 0.0f;
        AssociationStatus assoc;
    };

    struct AboutPage {
        Rect btnOpenProject, btnOpenData, btnCheckUpdate, btnOpenDownload;
        UpdateInfo update;
        bool checking = false;
        bool hasDownload = false;
    };

    struct PendingScan {
        int kind = ScanAddGame;
        std::wstring folder;
        bool selectFirst = false;
        bool quiet = false;
        bool switchPage = true;
    };

    struct ScanJob {
        std::thread thread;
        std::atomic<bool> cancel{false};
        std::atomic<bool> done{false};
        int kind = ScanAddGame;
        std::wstring folder;
        bool selectFirst = false;
        bool quiet = false;
        bool switchPage = true;
        std::vector<GameScanResult> results;
        std::mutex mutex;
        std::wstring status;
    };

    struct BuildJob {
        std::thread thread;
        std::atomic<bool> cancel{false};
        std::atomic<bool> done{false};
        bool success = false;
        std::wstring error;
        LauncherBuildResult result;
        std::wstring gameId;
        std::mutex mutex;
        int percent = 0;
        std::wstring progressText;
    };

    struct UpdateJob {
        std::thread thread;
        std::atomic<bool> cancel{false};
        std::atomic<bool> done{false};
        UpdateInfo info;
    };

    // ---- 基础 ----
    GameEntry* SelectedGame() { return library_.FindById(selectedGameId_); }
    Rect Xp3Bounds() const;
    void DrawButton(Canvas& c, const Rect& r, const std::wstring& label, ButtonStyle style = ButtonStyle::Normal,
                    bool active = false, bool disabled = false);
    void PaintCard(Canvas& c, const Rect& r, const std::wstring& title = std::wstring());
    void PaintInputBox(Canvas& c, const Rect& r, HWND edit);
    void DrawScrollbar(Canvas& c, const Rect& area, float contentH, float viewH, float scroll);
    std::wstring ElideToWidth(Canvas& c, const std::wstring& s, float maxWidth, float fontSize);
    void PlaceEdit(NativeEdit& edit, const Rect& r, bool visible);
    void CreateEdits();
    void DestroyEdits();
    void HideAllEdits();
    void SetAllEditsDark(bool dark);
    void CreateWorkspace();
    void ApplyTheme();
    void ReloadSettingsAndApply();
    void RefreshKrkrLoadState();
    std::wstring DefaultEngineId() const;
    std::wstring PickEngineId(const std::wstring& requested) const;
    void RefreshAssociation();
    bool SaveLibrary(bool alertOnFailure = true);
    bool SaveSettings(bool alertOnFailure = true);
    bool SaveAppState();
    void LoadAppState();
    GamePrefs& PrefsFor(const std::wstring& id);
    int EffectiveMode(const GameEntry& g);

    // ---- 布局与绘制 ----
    void LayoutBase();
    void LayoutCurrent();
    void LayoutLibrary();
    void LayoutLauncher();
    void LayoutSettings();
    void LayoutAbout();
    void PaintSidebar(Canvas& c);
    void PaintLibrary(Canvas& c);
    void PaintGameList(Canvas& c);
    void PaintDetail(Canvas& c, GameEntry& g);
    void PaintLauncher(Canvas& c);
    void PaintDepList(Canvas& c);
    void PaintBuildOutcome(Canvas& c);
    void PaintSettings(Canvas& c);
    void PaintAbout(Canvas& c);
    void DrawGameIcon(Canvas& c, const GameEntry& g, const Rect& r);

    // ---- 页面切换与游戏库 ----
    void SwitchPage(Page p);
    void EnsureFilterFresh();
    void RebuildFilter(const std::wstring& raw);
    void ClampLibraryScroll();
    void EnsureSelectedVisible();
    int HitListRow(float x, float y);
    void SelectGame(const std::wstring& id);
    void ApplyGameToDetailEdits();
    void CommitDetailEdits(bool includeTitle);
    void CommitSettingsEdits();
    void HandleLibraryClick(float x, float y);
    void AddGameClicked();
    void AddFolderClicked();
    void RefreshClicked();
    void RemoveSelectedGame();
    void LaunchSelectedGame();
    bool IsGameRunning(const std::wstring& id) const;
    void TrackRunningGame(const std::wstring& id, DWORD processId);
    void PollRunningGames();
    void CloseSelectedGame();
    void ReleaseRunningGameHandles();
    void OpenXp3File(const std::wstring& path);
    void HandleLauncherClick(float x, float y);
    void HandleSettingsClick(float x, float y);
    void HandleAboutClick(float x, float y);
    void RegisterAssociation();

    // ---- 扫描 ----
    void EnqueueScan(int kind, const std::wstring& folder, bool selectFirst, bool quiet, bool switchPage);
    void MaybeStartNextScan();
    void StartScanNow(const PendingScan& ps);
    void PollScanJob();
    void ApplyScanResults(ScanJob& job);
    void AddLibraryFolder(const std::wstring& folder, bool quiet, bool switchPage);
    void StartAddGame(const std::wstring& folder);
    GameEntry EntryFromScan(const GameScanResult& r);
    void UpdateGameFromScan(GameEntry& g, const GameScanResult& r);
    void UpdateIconCache(GameEntry& g, const std::wstring& iconSource,
                         const std::vector<IconCandidate>& xp3Candidates = {});

    // ---- 生成启动器 ----
    void SyncBuilderForm();
    void ResetBuilderNativeVisibility();
    bool BuildConfigFromForm(const GameEntry& g, LoaderConfig* out, std::wstring* error);
    bool PreflightDeps(bool showAlert);
    void StartBuild();
    void PollBuildJob();
    void JoinBuildThread();
    void StopScanAndUpdate();

    // ---- 更新 ----
    void StartUpdateCheck();
    void PollUpdateJob();

    UiWindow* window_ = nullptr;
    HWND hwnd_ = nullptr;
    bool attached_ = false;
    bool editsCreated_ = false;
    Page page_ = Page::Library;

    Settings settings_;
    GameLibrary library_;
    std::map<std::wstring, GamePrefs> prefs_;
    std::vector<std::wstring> libraryFolders_;
    std::wstring selectedGameId_;
    std::wstring builderFormGameId_;
    std::wstring krkrLoadPath_;
    std::wstring releaseDir_;
    std::wstring krkrLoadError_;
    bool krkrLoadOk_ = false;

    Rect navRects_[5];
    LibraryPage lib_;
    BuilderPage builder_;
    SettingsPage settingsPage_;
    AboutPage about_;
    std::unique_ptr<Xp3Workspace> workspace_;
    std::map<std::wstring, GameIconImage> iconImages_;
    float lastMouseX_ = -1.0f;
    float lastMouseY_ = -1.0f;

    std::unique_ptr<ScanJob> scanJob_;
    std::vector<PendingScan> pendingScans_;
    std::unique_ptr<BuildJob> buildJob_;
    std::unique_ptr<UpdateJob> updateJob_;
    std::vector<RunningGame> runningGames_;
};

// ============================================================================
// 基础辅助
// ============================================================================

Rect MainContent::Xp3Bounds() const {
    if (!window_) return Rect(0, 0, 0, 0);
    return Rect(kSidebarWidth, 0.0f, window_->Width(), window_->Height());
}

void MainContent::DrawButton(Canvas& c, const Rect& r, const std::wstring& label, ButtonStyle style,
                             bool active, bool disabled) {
    if (!window_) return;
    const bool hovered = !disabled && window_->MouseIn(r);
    const bool pressed = hovered && window_->IsMouseDown();
    WidgetButton(c, r, label, style, hovered, pressed, disabled, active);
}

void MainContent::PaintCard(Canvas& c, const Rect& r, const std::wstring& title) {
    const ThemeColors& col = c.Colors();
    c.FillRoundRect(r, kCardRadius, col.bg);
    c.StrokeRoundRect(r, kCardRadius, col.border, 1.0f);
    if (!title.empty()) {
        c.DrawText(title, r.left + kCardPad, r.top + 13.0f, 15.0f, col.text, true);
        c.DrawLine(r.left + kCardPad, r.top + 40.0f, r.right - kCardPad, r.top + 40.0f, col.border, 1.0f);
    }
}

void MainContent::PaintInputBox(Canvas& c, const Rect& r, HWND edit) {
    if (r.Width() <= 2.0f || r.Height() <= 2.0f) return;
    const ThemeColors& col = c.Colors();
    const D2D1_COLOR_F bg = c.IsDark() ? D2D1::ColorF(0x1E1E1E, 1.0f) : D2D1::ColorF(0xFFFFFF, 1.0f);
    c.FillRoundRect(r, 6.0f, bg);
    const bool focused = edit && GetFocus() == edit;
    c.StrokeRoundRect(r, 6.0f, focused ? col.accent : col.border, focused ? 1.5f : 1.0f);
}

void MainContent::DrawScrollbar(Canvas& c, const Rect& area, float contentH, float viewH, float scroll) {
    if (contentH <= viewH + 0.5f || viewH <= 0.0f) return;
    const float maxScroll = std::max(0.0f, contentH - viewH);
    if (maxScroll <= 0.0f) return;
    const float thumbH = std::max(28.0f, viewH * viewH / contentH);
    const float thumbY = area.top + (area.Height() - thumbH) * (std::min(std::max(scroll, 0.0f), maxScroll) / maxScroll);
    const D2D1_COLOR_F track = c.Colors().hover;
    const D2D1_COLOR_F thumb = ColorFromHex(c.IsDark() ? L"#6E6E6E" : L"#B8B8B8");
    c.FillRoundRect(Rect(area.right - 8.0f, area.top, area.right - 2.0f, area.bottom), 3.0f, track);
    c.FillRoundRect(Rect(area.right - 8.0f, thumbY, area.right - 2.0f, thumbY + thumbH), 3.0f, thumb);
}

std::wstring MainContent::ElideToWidth(Canvas& c, const std::wstring& s, float maxWidth, float fontSize) {
    if (s.empty() || maxWidth <= 0.0f) return std::wstring();
    if (c.MeasureTextWidth(s, fontSize) <= maxWidth) return s;
    size_t chars = static_cast<size_t>(std::max(4.0f, maxWidth / std::max(6.0f, fontSize)));
    if (chars >= s.size()) chars = s.size() > 1 ? s.size() - 1 : 1;
    for (int guard = 0; guard < 80 && chars > 3; ++guard) {
        const std::wstring t = ElideMiddle(s, chars);
        if (c.MeasureTextWidth(t, fontSize) <= maxWidth) return t;
        --chars;
    }
    return ElideMiddle(s, 4);
}

void MainContent::PlaceEdit(NativeEdit& edit, const Rect& r, bool visible) {
    if (!editsCreated_) return;
    // 父窗口绘制的圆角输入框比原生编辑框大 2 DIP，留出边框与圆角空间。
    edit.SetRectDip(r.Inset(2.0f), window_ ? window_->Scale() : 1.0f);
    edit.SetVisible(visible);
}

// ============================================================================
// 构造 / 生命周期
// ============================================================================

MainContent::MainContent() {
    std::wstring err;
    settings_ = Settings::Load(&err);
    if (!err.empty()) LogWarn(L"加载设置失败：" + err);
    library_ = GameLibrary::Load(&err);
    if (!err.empty()) LogWarn(L"加载游戏库失败：" + err);
    LoadAppState();
    RefreshKrkrLoadState();
}

MainContent::~MainContent() { Detach(); }

void MainContent::Attach(HWND hwnd, UiWindow* window, const std::wstring& startupDir,
                         const std::wstring& startupXp3) {
    hwnd_ = hwnd;
    window_ = window;
    if (!window_) return;

    CreateEdits();
    if (!selectedGameId_.empty() && !library_.FindById(selectedGameId_)) selectedGameId_.clear();
    if (selectedGameId_.empty() && !library_.games.empty()) selectedGameId_ = library_.games.front().id;
    ApplyGameToDetailEdits();
    RefreshKrkrLoadState();
    RefreshAssociation();

    CreateWorkspace();
    window_->SetTimer(kMainTimerId, kTimerIntervalMs);
    attached_ = true;

    LayoutBase();
    LayoutCurrent();

    if (!startupDir.empty()) AddLibraryFolder(startupDir, true, false);
    if (!startupXp3.empty()) OpenXp3File(startupXp3);
    if (settings_.autoCheckUpdates) StartUpdateCheck();
    window_->Invalidate();
}

void MainContent::Detach() {
    if (window_ && attached_) window_->KillTimer(kMainTimerId);
    attached_ = false;
    pendingScans_.clear();
    JoinBuildThread();
    StopScanAndUpdate();
    ReleaseRunningGameHandles();
    if (workspace_) {
        workspace_->SetActive(false);
        workspace_.reset();
    }
    DestroyEdits();
    iconImages_.clear();
    window_ = nullptr;
    hwnd_ = nullptr;
}

void MainContent::CreateEdits() {
    if (editsCreated_ || !hwnd_ || !window_) return;
    const HWND h = hwnd_;
    const float s = window_->Scale();
    const bool dark = window_->IsDark();
    const Rect dummy(0, 0, 10, 10);
    auto make = [&](NativeEdit& e, const wchar_t* placeholder) {
        e.Create(h, dummy, s, L"", false, dark);
        if (placeholder && placeholder[0]) e.SetPlaceholder(placeholder);
        e.SetVisible(false);
    };
    make(lib_.search, L"搜索游戏…");
    make(lib_.titleEdit, L"游戏标题");
    make(lib_.argsEdit, L"可空，空格分隔，支持引号");
    make(lib_.workDirEdit, L"可空，相对游戏根目录");

    make(builder_.outName, L"启动器文件名，例如 游戏名.exe");
    make(builder_.outDir, L"默认游戏根目录");
    make(builder_.iconPath, L"可空：.ico 或 .png");
    make(builder_.mainXp3, L"相对游戏根目录，例如 data.xp3");
    make(builder_.tjsArchive, L"可空 = 主 XP3");
    make(builder_.tjsEntry, L"归档内条目路径");
    make(builder_.tjsFile, L"相对游戏根目录的文件路径");
    make(builder_.engineId, L"引擎 ID");
    make(builder_.workDir, L"可空，相对游戏根目录");
    make(builder_.args, L"可空，空格分隔，支持引号");

    make(settingsPage_.krkrLoad, L"留空表示使用程序所在目录下的 KrkrLoad.exe");

    editsCreated_ = true;
}

void MainContent::DestroyEdits() {
    if (!editsCreated_) return;
    NativeEdit* edits[] = {
        &lib_.search, &lib_.titleEdit, &lib_.argsEdit, &lib_.workDirEdit,
        &builder_.outName, &builder_.outDir, &builder_.iconPath, &builder_.mainXp3,
        &builder_.tjsArchive, &builder_.tjsEntry, &builder_.tjsFile, &builder_.engineId,
        &builder_.workDir, &builder_.args,
        &settingsPage_.krkrLoad,
    };
    for (NativeEdit* e : edits) e->Destroy();
    editsCreated_ = false;
}

void MainContent::HideAllEdits() {
    if (!editsCreated_) return;
    NativeEdit* edits[] = {
        &lib_.search, &lib_.titleEdit, &lib_.argsEdit, &lib_.workDirEdit,
        &builder_.outName, &builder_.outDir, &builder_.iconPath, &builder_.mainXp3,
        &builder_.tjsArchive, &builder_.tjsEntry, &builder_.tjsFile, &builder_.engineId,
        &builder_.workDir, &builder_.args,
        &settingsPage_.krkrLoad,
    };
    for (NativeEdit* e : edits) e->SetVisible(false);
}

void MainContent::SetAllEditsDark(bool dark) {
    if (!editsCreated_) return;
    NativeEdit* edits[] = {
        &lib_.search, &lib_.titleEdit, &lib_.argsEdit, &lib_.workDirEdit,
        &builder_.outName, &builder_.outDir, &builder_.iconPath, &builder_.mainXp3,
        &builder_.tjsArchive, &builder_.tjsEntry, &builder_.tjsFile, &builder_.engineId,
        &builder_.workDir, &builder_.args,
        &settingsPage_.krkrLoad,
    };
    for (NativeEdit* e : edits) e->SetDark(dark);
}

void MainContent::CreateWorkspace() {
    if (workspace_ || !hwnd_ || !window_) return;
    Xp3WorkspaceHost host;
    host.embedded = true;
    host.onSettingsChanged = [this]() {
        ReloadSettingsAndApply();
        RefreshKrkrLoadState();
        if (page_ == Page::Settings) {
            RefreshAssociation();
            if (editsCreated_) settingsPage_.krkrLoad.SetText(settings_.krkrLoadPath);
        }
        if (window_) window_->Invalidate();
    };
    host.onTitleChanged = [](const std::wstring&) {};
    host.getXp3ToolPath = []() -> std::wstring { return JoinPath(GetExeDir(), L"XP3Tool.exe"); };
    host.requestRepaint = [this]() {
        if (window_) window_->Invalidate();
    };
    workspace_ = std::make_unique<Xp3Workspace>(hwnd_, std::move(host));
    workspace_->SetBounds(Xp3Bounds());
    workspace_->SetActive(page_ == Page::Xp3);
}

void MainContent::ApplyTheme() {
    if (!window_) return;
    const bool dark = ComputeDark(settings_);
    const D2D1_COLOR_F accent = ComputeAccent(settings_);
    window_->SetTheme(dark, accent);
    SetAllEditsDark(dark);
    window_->Invalidate();
}

void MainContent::ReloadSettingsAndApply() {
    settings_ = Settings::Load(nullptr);
    ApplyTheme();
}

void MainContent::RefreshKrkrLoadState() {
    const std::wstring configured = Trim(settings_.krkrLoadPath);
    const std::wstring fallback = JoinPath(GetExeDir(), L"KrkrLoad.exe");
    std::wstring chosen;
    if (!configured.empty() && FileExists(configured)) {
        chosen = NormalizePath(configured);
    } else {
        chosen = NormalizePath(fallback);
    }
    krkrLoadPath_ = chosen;
    releaseDir_ = PathDirName(chosen);
    krkrLoadOk_ = FileExists(chosen);
    if (krkrLoadOk_) {
        krkrLoadError_.clear();
    } else {
        std::wstring display = chosen;
        if (!configured.empty() && !FileExists(configured)) display = configured;
        krkrLoadError_ = L"未找到 KrkrLoad.exe（" + display +
                         L"），请先构建 Release 版本或正确设置 KrkrLoad 路径（设置 → KrkrLoad 路径）。";
    }
}

std::wstring MainContent::DefaultEngineId() const {
    if (releaseDir_.empty()) return std::wstring();
    const std::vector<EngineManifest> manifests = ListEngineManifests(JoinPath(releaseDir_, L"engines"));
    for (const EngineManifest& m : manifests) {
        if (m.kind == L"dll") return m.id;
    }
    if (!manifests.empty()) return manifests.front().id;
    return std::wstring();
}

std::wstring MainContent::PickEngineId(const std::wstring& requested) const {
    if (!requested.empty() && !releaseDir_.empty()) {
        std::wstring dir;
        std::wstring error;
        if (ResolveEngineDirectory(releaseDir_, requested, &dir, &error)) return requested;
    }
    const std::wstring fallback = DefaultEngineId();
    if (!fallback.empty()) return fallback;
    return requested.empty() ? std::wstring(L"krkr2") : requested;
}

// 32 位 DLL 引擎必须由 32 位 KrkrLoad32.exe 加载；其余情形沿用 KrkrLoad.exe（64 位）。
static bool SelectLoaderForEngine(const LoaderConfig& cfg, const std::wstring& releaseDir,
                                  const std::wstring& preferredLoader, std::wstring* loaderPath,
                                  bool* loaderIs64, std::wstring* error) {
    if (error) error->clear();
    std::wstring chosen = preferredLoader;
    bool is64 = true;
    std::wstring engineDir;
    std::wstring engineErr;
    EngineManifest manifest;
    if (ResolveEngineDirectory(releaseDir, cfg.engineId, &engineDir, &engineErr) &&
        LoadEngineManifest(JoinPath(engineDir, L"engine.json"), &manifest, &engineErr) &&
        manifest.kind == L"dll" && manifest.bits == 32) {
        const std::wstring sibling = JoinPath(PathDirName(chosen), L"KrkrLoad32.exe");
        const std::wstring releaseAlt = JoinPath(releaseDir, L"KrkrLoad32.exe");
        if (FileExists(sibling)) {
            chosen = sibling;
        } else if (FileExists(releaseAlt)) {
            chosen = releaseAlt;
        } else {
            if (error) {
                *error = L"该引擎是 32 位 DLL，需要同目录的 KrkrLoad32.exe，但未找到。\n"
                         L"请重新构建 Release 版本（build.ps1）。";
            }
            return false;
        }
        is64 = false;
    }
    if (loaderPath) *loaderPath = chosen;
    if (loaderIs64) *loaderIs64 = is64;
    return true;
}

void MainContent::RefreshAssociation() {
    settingsPage_.assoc = QueryXp3Association();
}

bool MainContent::SaveLibrary(bool alertOnFailure) {
    std::wstring err;
    if (library_.Save(&err)) return true;
    LogError(L"保存游戏库失败：" + err);
    if (alertOnFailure && window_) {
        UiWindow::Alert(hwnd_, L"保存失败", L"无法保存游戏库：\n" + err);
    }
    return false;
}

bool MainContent::SaveSettings(bool alertOnFailure) {
    std::wstring err;
    if (settings_.Save(&err)) return true;
    LogError(L"保存设置失败：" + err);
    if (alertOnFailure && window_) {
        UiWindow::Alert(hwnd_, L"保存失败", L"无法保存设置：\n" + err);
    }
    return false;
}

bool MainContent::SaveAppState() {
    JsonValue root = JsonValue::Object();
    root.Set(L"schema", JsonValue::Int(1));
    JsonValue folders = JsonValue::Array();
    for (const auto& f : libraryFolders_) folders.Push(JsonValue::Str(f));
    root.Set(L"folders", folders);
    JsonValue prefs = JsonValue::Object();
    for (const auto& g : library_.games) {
        auto it = prefs_.find(g.id);
        if (it == prefs_.end()) continue;
        JsonValue o = JsonValue::Object();
        o.Set(L"mode", JsonValue::Int(it->second.mode));
        o.Set(L"arguments", JsonValue::Str(it->second.arguments));
        o.Set(L"workDir", JsonValue::Str(it->second.workDir));
        prefs.Set(g.id, o);
    }
    root.Set(L"prefs", prefs);
    EnsureDirectory(SettingsDir());
    const std::wstring path = JoinPath(SettingsDir(), L"tool_state.json");
    std::wstring err;
    const std::string data = root.DumpUtf8(2);
    const bool ok = WriteFileAtomic(
        path, data, true,
        [](const std::string& text) {
            JsonValue v;
            return ParseJson(text, &v, nullptr) && v.IsObject();
        },
        &err);
    if (!ok) LogError(L"保存工具状态失败：" + err);
    return ok;
}

void MainContent::LoadAppState() {
    const std::wstring path = JoinPath(SettingsDir(), L"tool_state.json");
    std::string text;
    std::wstring err;
    if (!ReadTextFile(path, text, 4u * 1024u * 1024u, &err)) return;
    JsonValue root;
    if (!ParseJson(text, &root, &err) || !root.IsObject()) {
        LogWarn(L"解析工具状态失败：" + err);
        return;
    }
    libraryFolders_.clear();
    if (const JsonValue* f = root.Find(L"folders"); f && f->IsArray()) {
        for (const JsonValue& item : f->Items()) {
            if (!item.IsString()) continue;
            const std::wstring p = NormalizePath(item.AsString());
            if (!p.empty()) libraryFolders_.push_back(p);
        }
    }
    prefs_.clear();
    const JsonValue* pf = root.Find(L"prefs");
    if (pf && pf->IsObject()) {
        for (const auto& g : library_.games) {
            const JsonValue* gv = pf->Find(g.id);
            if (!gv || !gv->IsObject()) continue;
            GamePrefs p;
            p.mode = static_cast<int>(gv->GetInt(L"mode", 0));
            if (p.mode < 0 || p.mode > 3) p.mode = 0;
            p.arguments = gv->GetString(L"arguments", L"");
            p.workDir = gv->GetString(L"workDir", L"");
            prefs_[g.id] = p;
        }
    }
}

MainContent::GamePrefs& MainContent::PrefsFor(const std::wstring& id) { return prefs_[id]; }

int MainContent::EffectiveMode(const GameEntry& g) {
    auto it = prefs_.find(g.id);
    const int m = (it == prefs_.end()) ? 0 : it->second.mode;
    if (m >= ModeOriginal && m <= ModeGenerated) return m;
    if (g.hasOriginalExe()) return ModeOriginal;
    if (!g.generatedLauncher.empty()) return ModeGenerated;
    return ModeDirect;
}

// ============================================================================
// 页面切换
// ============================================================================

void MainContent::SwitchPage(Page p) {
    if (!window_) return;
    if (p == page_) {
        window_->Invalidate();
        return;
    }
    if (page_ == Page::Library) CommitDetailEdits(true);
    if (page_ == Page::Settings) CommitSettingsEdits();
    HideAllEdits();
    page_ = p;
    if (workspace_) {
        if (p == Page::Xp3) {
            workspace_->SetBounds(Xp3Bounds());
            workspace_->SetActive(true);
            workspace_->OnResize();
        } else {
            workspace_->SetActive(false);
        }
    }
    if (p == Page::Settings) RefreshAssociation();
    if (p == Page::Library) EnsureFilterFresh();
    LayoutBase();
    LayoutCurrent();
    window_->Invalidate();
}

// ============================================================================
// 布局
// ============================================================================

void MainContent::LayoutBase() {
    if (!window_) return;
    for (int i = 0; i < 5; ++i) {
        const float y = 100.0f + static_cast<float>(i) * 42.0f;
        navRects_[i] = Rect(12.0f, y, kSidebarWidth - 12.0f, y + 36.0f);
    }
}

void MainContent::LayoutCurrent() {
    if (!window_ || !editsCreated_) return;
    switch (page_) {
        case Page::Library: LayoutLibrary(); break;
        case Page::Launcher: LayoutLauncher(); break;
        case Page::Settings: LayoutSettings(); break;
        case Page::About: LayoutAbout(); break;
        default: break;
    }
}

void MainContent::LayoutLibrary() {
    LibraryPage& lp = lib_;
    const float x0 = kSidebarWidth + kContentMargin;
    const float x1 = window_->Width() - kContentMargin;
    const float y = 84.0f;
    lp.btnAddGame = Rect(x0, y, x0 + 108.0f, y + 34.0f);
    lp.btnAddFolder = Rect(x0 + 116.0f, y, x0 + 248.0f, y + 34.0f);
    lp.btnRefresh = Rect(x0 + 256.0f, y, x0 + 336.0f, y + 34.0f);
    const float searchW = std::min(230.0f, std::max(140.0f, x1 - (x0 + 336.0f) - 72.0f));
    lp.searchRect = Rect(x1 - searchW, y, x1, y + 34.0f);

    const float pageBottom = window_->Height() - 16.0f;
    const float listTop = 130.0f;
    GameEntry* g = SelectedGame();
    if (g) {
        const float contentW = std::max(400.0f, x1 - x0);
        float listW = std::min(std::max(contentW * 0.36f, 280.0f), 400.0f);
        if (contentW - listW - 14.0f < 380.0f) listW = std::max(260.0f, contentW * 0.38f);
        lp.listRect = Rect(x0, listTop, x0 + listW, pageBottom);
        lp.detailRect = Rect(lp.listRect.right + 14.0f, listTop, x1, pageBottom);
    } else {
        lp.detailRect = Rect(x0, pageBottom, x1, pageBottom);
        lp.listRect = Rect(x0, listTop, x1, pageBottom);
    }
    if (lp.listRect.bottom < lp.listRect.top + 120.0f) lp.listRect.bottom = lp.listRect.top + 120.0f;

    // 空状态大按钮位置。
    {
        const float cx = lp.listRect.left + lp.listRect.Width() * 0.5f;
        const float rowsH = std::max(0.0f, lp.listRect.Height() - kListHeaderH);
        const float by = lp.listRect.top + kListHeaderH + std::max(36.0f, rowsH * 0.22f) + 58.0f;
        lp.emptyAddGame = Rect(cx - 150.0f, by, cx - 8.0f, by + 40.0f);
        lp.emptyAddFolder = Rect(cx + 8.0f, by, cx + 150.0f, by + 40.0f);
    }

    PlaceEdit(lp.search, lp.searchRect, true);

    if (g) {
        const Rect& d = lp.detailRect;
        const float innerX = d.left + kCardPad;
        const float innerW = std::max(120.0f, d.Width() - kCardPad * 2.0f);
        const float innerRight = innerX + innerW;
        const float tx = innerX + 60.0f;
        const float ty = d.top + 18.0f;
        const float titleW = std::min(240.0f, std::max(100.0f, innerW - 60.0f - 64.0f - 110.0f));
        lp.titleEditRect = Rect(tx, ty, tx + titleW, ty + 30.0f);
        lp.btnSaveTitle = Rect(lp.titleEditRect.right + 8.0f, ty, lp.titleEditRect.right + 8.0f + 56.0f, ty + 30.0f);
        PlaceEdit(lp.titleEdit, lp.titleEditRect, true);

        lp.btnOpenFolder = Rect(innerRight - 78.0f, d.top + 88.0f, innerRight, d.top + 114.0f);
        lp.btnOpenSaveDir = Rect(innerRight - 88.0f, d.top + 150.0f, innerRight, d.top + 176.0f);

        const float fy = d.top + 222.0f;
        const float mx = innerX + 62.0f;
        const float modeAvail = std::max(120.0f, innerRight - mx);
        const float modeGap = 6.0f;
        const float total = std::max(60.0f, modeAvail - modeGap * 2.0f);
        const float w0 = total * 88.0f / 320.0f;
        const float w1 = total * 124.0f / 320.0f;
        lp.modeBtn[0] = Rect(mx, fy, mx + w0, fy + 28.0f);
        lp.modeBtn[1] = Rect(lp.modeBtn[0].right + modeGap, fy, lp.modeBtn[0].right + modeGap + w1, fy + 28.0f);
        lp.modeBtn[2] = Rect(lp.modeBtn[1].right + modeGap, fy, innerRight, fy + 28.0f);

        const float gy = d.top + 264.0f;
        const float labelW = 56.0f;
        const float gapP = 6.0f;
        const float pairAvail = std::max(120.0f, innerW - labelW * 2.0f - gapP * 3.0f);
        const float argsW = pairAvail * 0.5f;
        lp.argsEditRect = Rect(innerX + labelW, gy, innerX + labelW + argsW, gy + 28.0f);
        lp.workLabelX = lp.argsEditRect.right + gapP;
        lp.workDirEditRect = Rect(lp.workLabelX + labelW, gy, innerRight, gy + 28.0f);
        PlaceEdit(lp.argsEdit, lp.argsEditRect, true);
        PlaceEdit(lp.workDirEdit, lp.workDirEditRect, true);

        const float hy = d.top + 314.0f;
        const bool running = IsGameRunning(g->id);
        float bx = innerX;
        lp.btnLaunch = Rect(bx, hy, bx + 88.0f, hy + 32.0f);
        bx += 96.0f;
        lp.btnCloseGame = Rect(0, 0, 0, 0);
        if (running) {
            lp.btnCloseGame = Rect(bx, hy, bx + 88.0f, hy + 32.0f);
            bx += 96.0f;
        }
        lp.btnOpenGenerate = Rect(bx, hy, bx + 112.0f, hy + 32.0f);
        bx += 120.0f;
        lp.btnRemove = Rect(bx, hy, bx + 72.0f, hy + 32.0f);
    } else {
        const Rect dummy(0, 0, 10, 10);
        PlaceEdit(lp.titleEdit, dummy, false);
        PlaceEdit(lp.argsEdit, dummy, false);
        PlaceEdit(lp.workDirEdit, dummy, false);
    }
    ClampLibraryScroll();
}

void MainContent::LayoutLauncher() {
    BuilderPage& bp = builder_;
    if (!editsCreated_) return;
    const float x0 = kSidebarWidth + kContentMargin;
    const float x1 = window_->Width() - kContentMargin;
    const float pageBottom = window_->Height() - 12.0f;

    // 隐藏所有生成器原生 EDIT，再按当前状态显示。
    NativeEdit* all[] = {
        &bp.outName, &bp.outDir, &bp.iconPath, &bp.mainXp3, &bp.tjsArchive,
        &bp.tjsEntry, &bp.tjsFile, &bp.engineId, &bp.workDir, &bp.args,
    };
    for (NativeEdit* e : all) PlaceEdit(*e, Rect(0, 0, 10, 10), false);

    GameEntry* g = SelectedGame();
    bp.hasGame = (g != nullptr);
    if (!g) {
        builderFormGameId_.clear();
        bp.btnGoLibrary = Rect(x0, 138.0f, x0 + 148.0f, 172.0f);
        bp.formCardRect = Rect(0, 0, 0, 0);
        bp.depCardRect = Rect(0, 0, 0, 0);
        return;
    }
    if (builderFormGameId_ != g->id) SyncBuilderForm();

    bp.formTop = krkrLoadOk_ ? 80.0f : 112.0f;
    const float pad = kCardPad;
    const float insideX = x0 + pad;
    const float insideRight = x1 - pad;
    const float insideW = std::max(200.0f, insideRight - insideX);
    const float colGap = 24.0f;
    const float colW = (insideW - colGap) * 0.5f;
    const float col1ValX = insideX + 88.0f;
    const float col2LabelX = insideX + colW + colGap;
    const float col2ValX = col2LabelX + 88.0f;
    const float rowH = 28.0f;
    const float rowStep = 36.0f;

    bp.controlX = col1ValX;
    bp.controlW = std::max(120.0f, colW - 88.0f);
    const float r1 = bp.formTop + 36.0f + 14.0f;
    const float r2 = r1 + rowStep;
    const float r3 = r2 + rowStep;
    const float r4 = r3 + rowStep;
    const float r5 = r4 + rowStep;
    bp.formCardRect = Rect(x0, bp.formTop, x1, r5 + rowH + 16.0f);

    bp.outNameRect = Rect(col1ValX, r1, col1ValX + std::min(300.0f, bp.controlW), r1 + rowH);
    bp.outDirBrowse = Rect(insideRight - 64.0f, r1, insideRight, r1 + rowH);
    bp.outDirRect = Rect(col2ValX, r1, bp.outDirBrowse.left - 8.0f, r1 + rowH);

    bp.iconDefault = Rect(insideX + colW - 48.0f, r2, insideX + colW, r2 + rowH);
    bp.iconPick = Rect(bp.iconDefault.left - 8.0f - 48.0f, r2, bp.iconDefault.left - 8.0f, r2 + rowH);
    bp.iconRect = Rect(col1ValX, r2, bp.iconPick.left - 8.0f, r2 + rowH);
    bp.mainXp3Rect = Rect(col2ValX, r2, insideRight, r2 + rowH);

    bp.tjsToggle[0] = Rect(col1ValX, r3, col1ValX + 92.0f, r3 + rowH);
    bp.tjsToggle[1] = Rect(bp.tjsToggle[0].right + 6.0f, r3, bp.tjsToggle[0].right + 6.0f + 78.0f, r3 + rowH);
    const float tjsStart = bp.tjsToggle[1].right + 14.0f;
    if (bp.tjsMode == 0) {
        const float remain = std::max(80.0f, insideRight - tjsStart);
        const float editW = std::max(40.0f, (remain - 32.0f * 2.0f - 8.0f * 3.0f) * 0.5f);
        bp.tjsArchiveRect = Rect(tjsStart + 40.0f, r3, tjsStart + 40.0f + editW, r3 + rowH);
        bp.tjsEntryRect = Rect(bp.tjsArchiveRect.right + 48.0f, r3, insideRight, r3 + rowH);
    } else {
        bp.tjsFileRect = Rect(tjsStart + 64.0f, r3, insideRight, r3 + rowH);
    }

    bp.engineRect = Rect(col1ValX, r4, col1ValX + std::min(96.0f, bp.controlW * 0.5f), r4 + rowH);
    bp.permLabelX = bp.engineRect.right + 14.0f;
    bp.permBtn[0] = Rect(bp.permLabelX + 36.0f, r4, bp.permLabelX + 36.0f + 48.0f, r4 + rowH);
    bp.permBtn[1] = Rect(bp.permBtn[0].right + 6.0f, r4, bp.permBtn[0].right + 6.0f + 48.0f, r4 + rowH);
    bp.workDirRect = Rect(col2ValX, r4, insideRight, r4 + rowH);

    bp.argsRect = Rect(col1ValX, r5, insideX + colW, r5 + rowH);
    bp.splashChkRect = Rect(col2ValX, r5 + 2.0f, col2ValX + 220.0f, r5 + 26.0f);

    bp.depCardRect = Rect(x0, bp.formCardRect.bottom + 12.0f, x1, pageBottom - 100.0f);
    if (bp.depCardRect.bottom < bp.depCardRect.top + 96.0f) bp.depCardRect.bottom = bp.depCardRect.top + 96.0f;
    bp.depHeaderY = bp.depCardRect.top;
    bp.depHeaderPreflight = Rect(insideRight - 84.0f, bp.depHeaderY + 9.0f, insideRight, bp.depHeaderY + 33.0f);
    bp.depListRect = Rect(bp.depCardRect.left + 1.0f, bp.depCardRect.top + 56.0f, bp.depCardRect.right - 1.0f,
                          bp.depCardRect.bottom - 8.0f);
    if (bp.depListRect.bottom < bp.depListRect.top + 24.0f) bp.depListRect.bottom = bp.depListRect.top + 24.0f;

    bp.progressRect = Rect(x0, pageBottom - 98.0f, x1, pageBottom - 92.0f);
    bp.btnBuild = Rect(x0, pageBottom - 84.0f, x0 + 120.0f, pageBottom - 56.0f);
    bp.btnCancel = Rect(x0 + 128.0f, pageBottom - 84.0f, x0 + 128.0f + 72.0f, pageBottom - 56.0f);
    bp.btnOutcomeOpen = Rect(x0, pageBottom - 30.0f, x0 + 116.0f, pageBottom - 4.0f);
    bp.btnOutcomeSelect = Rect(x0 + 124.0f, pageBottom - 30.0f, x0 + 124.0f + 116.0f, pageBottom - 4.0f);
    bp.outcomeRegion = Rect(x0, pageBottom - 50.0f, x1, pageBottom - 4.0f);

    PlaceEdit(bp.outName, bp.outNameRect, true);
    PlaceEdit(bp.outDir, bp.outDirRect, true);
    PlaceEdit(bp.iconPath, bp.iconRect, true);
    PlaceEdit(bp.mainXp3, bp.mainXp3Rect, true);
    if (bp.tjsMode == 0) {
        PlaceEdit(bp.tjsArchive, bp.tjsArchiveRect, true);
        PlaceEdit(bp.tjsEntry, bp.tjsEntryRect, true);
    } else {
        PlaceEdit(bp.tjsFile, bp.tjsFileRect, true);
    }
    PlaceEdit(bp.engineId, bp.engineRect, true);
    PlaceEdit(bp.workDir, bp.workDirRect, true);
    PlaceEdit(bp.args, bp.argsRect, true);
}

void MainContent::LayoutSettings() {
    SettingsPage& sp = settingsPage_;
    const float x0 = kSidebarWidth + kContentMargin;
    const float cardRight = window_->Width() - kContentMargin - 14.0f;
    const float baseY = 78.0f;
    sp.viewport = Rect(kSidebarWidth + 4.0f, baseY - 4.0f, window_->Width() - 4.0f, window_->Height() - 8.0f);
    sp.contentH = 786.0f;
    const float viewH = std::max(80.0f, sp.viewport.Height());
    const float maxScroll = std::max(0.0f, sp.contentH - viewH);
    sp.scroll = std::min(std::max(sp.scroll, 0.0f), maxScroll);

    auto cardAt = [&](float localTop, float h) {
        const float top = baseY + localTop - sp.scroll;
        return Rect(x0, top, cardRight, top + h);
    };
    sp.card[0] = cardAt(0.0f, 128.0f);
    sp.card[1] = cardAt(142.0f, 128.0f);
    sp.card[2] = cardAt(284.0f, 124.0f);
    sp.card[3] = cardAt(422.0f, 76.0f);
    sp.card[4] = cardAt(512.0f, 156.0f);
    sp.card[5] = cardAt(682.0f, 94.0f);

    const float innerX = x0 + kCardPad;
    const float innerRight = cardRight - kCardPad;

    // 外观
    sp.hdrLookY = sp.card[0].top + 13.0f;
    const float themeY = sp.card[0].top + 46.0f;
    sp.themeBtn[0] = Rect(innerX, themeY, innerX + 96.0f, themeY + 30.0f);
    sp.themeBtn[1] = Rect(innerX + 104.0f, themeY, innerX + 200.0f, themeY + 30.0f);
    sp.themeBtn[2] = Rect(innerX + 208.0f, themeY, innerX + 304.0f, themeY + 30.0f);
    sp.yAccent = sp.card[0].top + 88.0f;
    for (int i = 0; i < 6; ++i) {
        const float sx = innerX + 84.0f + static_cast<float>(i) * 34.0f;
        sp.swatch[i] = Rect(sx, sp.yAccent, sx + 24.0f, sp.yAccent + 24.0f);
    }

    // 启动
    sp.hdrStartY = sp.card[1].top + 13.0f;
    sp.chkDeps = Rect(innerX, sp.card[1].top + 44.0f, innerX + 380.0f, sp.card[1].top + 66.0f);
    sp.chkEngine = Rect(innerX, sp.card[1].top + 68.0f, innerX + 380.0f, sp.card[1].top + 90.0f);
    sp.chkSplash = Rect(innerX, sp.card[1].top + 92.0f, innerX + 380.0f, sp.card[1].top + 114.0f);

    // KrkrLoad 路径
    sp.hdrKrkrY = sp.card[2].top + 13.0f;
    const float krY = sp.card[2].top + 44.0f;
    sp.btnApply = Rect(innerRight - 60.0f, krY, innerRight, krY + 30.0f);
    sp.btnClear = Rect(sp.btnApply.left - 8.0f - 60.0f, krY, sp.btnApply.left - 8.0f, krY + 30.0f);
    sp.btnBrowse = Rect(sp.btnClear.left - 8.0f - 72.0f, krY, sp.btnClear.left - 8.0f, krY + 30.0f);
    sp.krkrLoadEditRect = Rect(innerX, krY + 1.0f, sp.btnBrowse.left - 8.0f, krY + 29.0f);
    sp.krHintsTop = sp.card[2].top + 84.0f;

    // 更新
    sp.hdrUpdateY = sp.card[3].top + 13.0f;
    sp.chkAutoUpdate = Rect(innerX, sp.card[3].top + 44.0f, innerX + 380.0f, sp.card[3].top + 66.0f);

    // 文件关联
    sp.hdrAssocY = sp.card[4].top + 13.0f;
    sp.assocTextTop = sp.card[4].top + 48.0f;
    const float assocBtnY = sp.card[4].top + 110.0f;
    sp.btnRegister = Rect(innerX, assocBtnY, innerX + 88.0f, assocBtnY + 28.0f);
    sp.btnSetDefault = Rect(sp.btnRegister.right + 8.0f, assocBtnY, sp.btnRegister.right + 8.0f + 88.0f, assocBtnY + 28.0f);
    sp.btnRefreshAssoc = Rect(sp.btnSetDefault.right + 8.0f, assocBtnY, sp.btnSetDefault.right + 8.0f + 88.0f, assocBtnY + 28.0f);
    sp.btnOpenDefaultApps =
        Rect(sp.btnRefreshAssoc.right + 8.0f, assocBtnY, sp.btnRefreshAssoc.right + 8.0f + 132.0f, assocBtnY + 28.0f);

    // 数据目录
    sp.hdrDataY = sp.card[5].top + 13.0f;
    const float dataBtnY = sp.card[5].top + 44.0f;
    sp.btnOpenConfig = Rect(innerX, dataBtnY, innerX + 120.0f, dataBtnY + 28.0f);
    sp.btnOpenLogs = Rect(sp.btnOpenConfig.right + 8.0f, dataBtnY, sp.btnOpenConfig.right + 8.0f + 120.0f, dataBtnY + 28.0f);

    const bool editVisible = sp.krkrLoadEditRect.top >= baseY - 0.5f &&
                             sp.krkrLoadEditRect.bottom <= baseY + viewH + 0.5f;
    sp.krkrLoadEditVisible = editVisible;
    PlaceEdit(sp.krkrLoad, sp.krkrLoadEditRect, editVisible);
}

void MainContent::LayoutAbout() {
    AboutPage& ap = about_;
    const float x0 = kSidebarWidth + kContentMargin;
    const float top = 78.0f;
    const float card3Top = top + 202.0f + 176.0f + 14.0f;
    ap.btnOpenProject = Rect(x0 + kCardPad, card3Top + 44.0f, x0 + kCardPad + 140.0f, card3Top + 70.0f);
    ap.btnOpenData = Rect(ap.btnOpenProject.right + 8.0f, card3Top + 44.0f, ap.btnOpenProject.right + 8.0f + 132.0f, card3Top + 70.0f);
    ap.btnCheckUpdate = Rect(x0 + kCardPad, top + 202.0f + 48.0f, x0 + kCardPad + 110.0f, top + 202.0f + 76.0f);
    ap.btnOpenDownload = Rect(x0 + kCardPad, top + 202.0f + 136.0f, x0 + kCardPad + 120.0f, top + 202.0f + 162.0f);
    ap.hasDownload = (ap.update.state == UpdateState::Available && IsAllowedReleaseUrl(ap.update.htmlUrl));
}

// ============================================================================
// 绘制
// ============================================================================

void MainContent::Paint(Canvas& canvas) {
    if (!window_) return;
    const ThemeColors& col = canvas.Colors();
    canvas.FillRect(Rect(0, 0, canvas.Width(), canvas.Height()), col.bg);
    PaintSidebar(canvas);
    if (!attached_) return;
    switch (page_) {
        case Page::Library: PaintLibrary(canvas); break;
        case Page::Launcher: PaintLauncher(canvas); break;
        case Page::Xp3:
            if (workspace_) {
                workspace_->Paint(canvas);
            }
            break;
        case Page::Settings: PaintSettings(canvas); break;
        case Page::About: PaintAbout(canvas); break;
    }
}

void MainContent::PaintSidebar(Canvas& c) {
    const ThemeColors& col = c.Colors();
    const float h = window_->Height();
    const D2D1_COLOR_F sideBg = ColorFromHex(c.IsDark() ? L"#111111" : L"#F7F8FA");
    c.FillRect(Rect(0, 0, kSidebarWidth, h), sideBg);
    c.DrawLine(kSidebarWidth, 0.0f, kSidebarWidth, h, col.border, 1.0f);

    // 品牌标识
    c.FillRoundRect(Rect(18.0f, 18.0f, 48.0f, 48.0f), 8.0f, col.accent);
    c.DrawText(L"K", 18.0f, 24.0f, 16.0f, col.accentText, true, 30.0f, false, 1);
    c.DrawText(L"KrkrSuite", 58.0f, 18.0f, 17.0f, col.text, true);
    c.DrawText(L"v" + std::wstring(kAppVersion), 58.0f, 42.0f, 11.0f, col.subtext);
    c.DrawText(L"游戏库与启动器工具集", 20.0f, 66.0f, 10.5f, col.subtext);

    static const wchar_t* const kNavLabels[5] = {L"游戏库", L"生成启动器", L"XP3 工具", L"设置", L"关于"};
    for (int i = 0; i < 5; ++i) {
        const Rect& r = navRects_[i];
        const bool active = (static_cast<int>(page_) == i);
        const bool hover = window_->MouseIn(r);
        if (active) c.FillRoundRect(r, 8.0f, col.selectedBg);
        else if (hover) c.FillRoundRect(r, 8.0f, col.hover);
        const D2D1_COLOR_F iconColor = active ? col.accent : col.subtext;
        const float cx = r.left + 20.0f;
        const float cy = r.top + r.Height() * 0.5f;
        switch (i) {
            case 0: // 游戏库：2x2 网格
                c.FillRoundRect(Rect(cx - 8, cy - 8, cx - 2, cy - 2), 1.5f, iconColor);
                c.FillRoundRect(Rect(cx + 2, cy - 8, cx + 8, cy - 2), 1.5f, iconColor);
                c.FillRoundRect(Rect(cx - 8, cy + 2, cx - 2, cy + 8), 1.5f, iconColor);
                c.FillRoundRect(Rect(cx + 2, cy + 2, cx + 8, cy + 8), 1.5f, iconColor);
                break;
            case 1: // 启动器：播放三角形
                c.DrawLine(cx - 4, cy - 6, cx + 6, cy, iconColor, 1.6f);
                c.DrawLine(cx + 6, cy, cx - 4, cy + 6, iconColor, 1.6f);
                c.DrawLine(cx - 4, cy + 6, cx - 4, cy - 6, iconColor, 1.6f);
                break;
            case 2: // XP3：归档盒
                c.StrokeRoundRect(Rect(cx - 8, cy - 6, cx + 8, cy + 7), 2.0f, iconColor, 1.4f);
                c.DrawLine(cx - 8, cy - 1, cx + 8, cy - 1, iconColor, 1.2f);
                c.DrawLine(cx - 2, cy - 4, cx + 2, cy - 4, iconColor, 1.2f);
                break;
            case 3: // 设置：圆环
                c.DrawCircle(cx, cy, 6.0f, iconColor, 1.4f);
                c.FillCircle(cx, cy, 2.0f, iconColor);
                c.DrawLine(cx, cy - 9, cx, cy - 6.5f, iconColor, 1.4f);
                c.DrawLine(cx, cy + 6.5f, cx, cy + 9, iconColor, 1.4f);
                c.DrawLine(cx - 9, cy, cx - 6.5f, cy, iconColor, 1.4f);
                c.DrawLine(cx + 6.5f, cy, cx + 9, cy, iconColor, 1.4f);
                break;
            default: // 关于：信息
                c.DrawCircle(cx, cy, 7.0f, iconColor, 1.4f);
                c.DrawText(L"i", cx - 7.0f, cy - 8.0f, 11.0f, iconColor, true, 14.0f, false, 1);
                break;
        }
        c.DrawText(kNavLabels[i], r.left + 40.0f, r.top + 9.0f, 14.0f, active ? col.accent : col.text, active);
    }

    const float lineY = h - 92.0f;
    c.DrawLine(20.0f, lineY, kSidebarWidth - 20.0f, lineY, col.border, 1.0f);
    std::wstring scanText;
    if (scanJob_) {
        std::lock_guard<std::mutex> lock(scanJob_->mutex);
        scanText = scanJob_->status;
    }
    if (!scanText.empty()) {
        c.DrawText(ElideToWidth(c, scanText, kSidebarWidth - 40.0f, 10.5f), 20.0f, lineY + 8.0f, 10.5f, col.accent);
    }
    const float krRowY = lineY + 26.0f;
    c.FillCircle(24.0f, krRowY + 8.0f, 4.0f, krkrLoadOk_ ? ColorFromHex(L"#107C10") : col.danger);
    c.DrawText(krkrLoadOk_ ? L"KrkrLoad 已就绪" : L"KrkrLoad 未找到", 36.0f, krRowY, 11.0f, col.text, true);
    if (!krkrLoadPath_.empty()) {
        c.DrawText(ElideToWidth(c, krkrLoadPath_, kSidebarWidth - 56.0f, 10.0f), 36.0f, krRowY + 18.0f, 10.0f,
                   col.subtext);
    }
}

void MainContent::PaintLibrary(Canvas& c) {
    LibraryPage& lp = lib_;
    const ThemeColors& col = c.Colors();
    const float x0 = kSidebarWidth + kContentMargin;
    EnsureFilterFresh();
    c.DrawText(L"游戏库", x0, 14.0f, 22.0f, col.text, true);
    c.DrawText(L"管理游戏目录与启动方式；双击列表中的游戏即可启动", x0, 47.0f, 12.0f, col.subtext);

    DrawButton(c, lp.btnAddGame, L"添加游戏…", ButtonStyle::Primary);
    DrawButton(c, lp.btnAddFolder, L"添加库文件夹…");
    DrawButton(c, lp.btnRefresh, L"刷新全部");
    PaintInputBox(c, lp.searchRect, lp.search.Hwnd());

    if (scanJob_ && lp.searchRect.left - lp.btnRefresh.right > 60.0f) {
        std::wstring st;
        {
            std::lock_guard<std::mutex> lock(scanJob_->mutex);
            st = scanJob_->status;
        }
        const float sx = lp.btnRefresh.right + 16.0f;
        const float sw = lp.searchRect.left - 12.0f - sx;
        c.DrawText(ElideToWidth(c, st.empty() ? std::wstring(L"正在扫描…") : st, sw, 11.5f), sx, 94.0f, 11.5f,
                   col.accent);
    }

    PaintGameList(c);
    if (GameEntry* g = SelectedGame()) PaintDetail(c, *g);
}

void MainContent::PaintGameList(Canvas& c) {
    LibraryPage& lp = lib_;
    const ThemeColors& col = c.Colors();
    const Rect& lr = lp.listRect;
    if (lr.Width() <= 2.0f || lr.Height() <= 2.0f) return;
    PaintCard(c, lr);
    c.DrawText(L"游戏", lr.left + kCardPad, lr.top + 12.0f, 14.0f, col.text, true);
    {
        std::wstring count = Format(L"%d 个", static_cast<int>(lp.filtered.size()));
        c.DrawText(count, lr.left, lr.top + 14.0f, 11.5f, col.subtext, false, lr.Width() - kCardPad * 2.0f, false, 2);
    }
    c.DrawLine(lr.left + kCardPad, lr.top + 40.0f, lr.right - kCardPad, lr.top + 40.0f, col.border, 1.0f);

    const Rect rowsArea(lr.left + 1.0f, lr.top + kListHeaderH, lr.right - 1.0f, lr.bottom - 1.0f);
    const float rowH = kRowH;
    if (library_.games.empty()) {
        const float ty = rowsArea.top + std::max(36.0f, rowsArea.Height() * 0.22f);
        c.DrawText(L"还没有添加游戏", rowsArea.left, ty, 17.0f, col.text, true, rowsArea.Width(), false, 1);
        c.DrawText(L"选择游戏根目录，或添加一个存放多个游戏的库文件夹", rowsArea.left, ty + 30.0f, 12.5f, col.subtext,
                   false, rowsArea.Width(), false, 1);
        DrawButton(c, lp.emptyAddGame, L"添加游戏…", ButtonStyle::Primary);
        DrawButton(c, lp.emptyAddFolder, L"添加库文件夹…");
        return;
    }
    if (lp.filtered.empty()) {
        c.DrawText(L"没有匹配的游戏", rowsArea.left, rowsArea.top + std::max(24.0f, rowsArea.Height() * 0.3f), 14.0f,
                   col.subtext, false, rowsArea.Width(), false, 1);
        return;
    }
    c.PushClip(rowsArea);
    const float contentH = static_cast<float>(lp.filtered.size()) * rowH + 8.0f;
    const float maxScroll = std::max(0.0f, contentH - rowsArea.Height());
    if (lp.scroll > maxScroll) lp.scroll = maxScroll;
    if (lp.scroll < 0.0f) lp.scroll = 0.0f;
    const float mx = window_->MouseX();
    const float my = window_->MouseY();
    for (size_t i = 0; i < lp.filtered.size(); ++i) {
        const float ry = rowsArea.top + 2.0f + static_cast<float>(i) * rowH - lp.scroll;
        if (ry + rowH < rowsArea.top || ry > rowsArea.bottom) continue;
        GameEntry& g = library_.games[lp.filtered[i]];
        const Rect row(rowsArea.left + 6.0f, ry + 2.0f, rowsArea.right - 12.0f, ry + rowH - 2.0f);
        const bool selected = (g.id == selectedGameId_);
        const bool hover = (mx >= row.left && mx < row.right && my >= row.top && my < row.bottom);
        if (selected) c.FillRoundRect(row, 7.0f, col.selectedBg);
        else if (hover) c.FillRoundRect(row, 7.0f, col.hover);
        if (selected) c.StrokeRoundRect(row, 7.0f, col.accent, 1.0f);
        const float iconTop = row.top + (row.Height() - 38.0f) * 0.5f;
        const Rect iconR(row.left + 10.0f, iconTop, row.left + 48.0f, iconTop + 38.0f);
        DrawGameIcon(c, g, iconR);

        const float textX = row.left + 60.0f;
        const std::wstring engine = g.engineId.empty() ? std::wstring(L"未知引擎") : g.engineId;
        const float badgeW = c.MeasureTextWidth(engine, 12.0f) + 16.0f;
        const float bx = row.right - 10.0f - badgeW;
        WidgetBadge(c, bx, row.top + 9.0f, engine, selected ? col.accent : col.hover,
                    selected ? col.accentText : col.subtext);
        std::wstring title = g.title.empty() ? PathFileName(g.root) : g.title;
        title = ElideToWidth(c, title, bx - textX - 8.0f, 14.0f);
        c.DrawText(title, textX, row.top + 9.0f, 14.0f, col.text, true);
        std::wstring line2 = g.mainXp3.empty() ? g.root : (L"主 XP3：" + g.mainXp3 + L"    " + g.root);
        line2 = ElideToWidth(c, line2, bx - textX - 8.0f, 11.5f);
        c.DrawText(line2, textX, row.top + 31.0f, 11.5f, col.subtext);
    }
    c.PopClip();
    DrawScrollbar(c, rowsArea, contentH, rowsArea.Height(), lp.scroll);
}

void MainContent::DrawGameIcon(Canvas& c, const GameEntry& g, const Rect& r) {
    const ThemeColors& col = c.Colors();
    if (!g.iconCache.empty() && FileExists(g.iconCache)) {
        auto it = iconImages_.find(g.iconCache);
        if (it == iconImages_.end()) {
            GameIconImage entry;
            entry.loaded = true;
            entry.ok = DecodeImageFileToBgra(g.iconCache, &entry.image) && entry.image.width > 0 &&
                       entry.image.height > 0;
            it = iconImages_.emplace(g.iconCache, std::move(entry)).first;
        }
        if (it->second.ok) {
            ID2D1Bitmap* bmp = c.CreateBgraBitmap(it->second.image.width, it->second.image.height, it->second.image.bgra);
            if (bmp) {
                const float side = std::min(r.Width(), r.Height());
                const Rect dest(r.left + (r.Width() - side) * 0.5f, r.top + (r.Height() - side) * 0.5f,
                                r.left + (r.Width() - side) * 0.5f + side, r.top + (r.Height() - side) * 0.5f + side);
                c.DrawBitmap(bmp, dest, 1.0f);
                bmp->Release();
                return;
            }
        }
    }
    c.FillRoundRect(r, 6.0f, col.selectedBg);
    std::wstring ch = g.title.empty() ? std::wstring(L"?") : g.title.substr(0, 1);
    const float tw = c.MeasureTextWidth(ch, 15.0f, true);
    c.DrawText(ch, r.left + (r.Width() - tw) * 0.5f, r.top + 8.0f, 15.0f, col.accent, true);
}

void MainContent::PaintDetail(Canvas& c, GameEntry& g) {
    LibraryPage& lp = lib_;
    const ThemeColors& col = c.Colors();
    const Rect& d = lp.detailRect;
    if (d.Width() <= 2.0f || d.Height() <= 2.0f) return;
    PaintCard(c, d);
    PaintInputBox(c, lp.titleEditRect, lp.titleEdit.Hwnd());
    PaintInputBox(c, lp.argsEditRect, lp.argsEdit.Hwnd());
    PaintInputBox(c, lp.workDirEditRect, lp.workDirEdit.Hwnd());
    const float innerX = d.left + kCardPad;
    const float innerW = d.Width() - kCardPad * 2.0f;
    const float innerRight = innerX + innerW;
    const float col2X = innerX + innerW * 0.52f + 12.0f;
    const float top = d.top;

    const Rect iconR(innerX, top + 18.0f, innerX + 56.0f, top + 74.0f);
    DrawGameIcon(c, g, iconR);
    DrawButton(c, lp.btnSaveTitle, L"保存");
    if (g.launchCount > 0) {
        std::wstring meta = Format(L"已启动 %d 次", g.launchCount);
        if (!g.lastLaunch.empty()) meta += L" · 最近：" + FormatIsoLocal(g.lastLaunch);
        const float mx = d.left + 80.0f;
        const float mw = lp.btnRemove.right - mx;
        if (mw > 80.0f) c.DrawText(ElideToWidth(c, meta, mw, 11.5f), mx, top + 54.0f, 11.5f, col.subtext);
    }

    c.DrawText(L"根目录", innerX, top + 90.0f, 12.5f, col.subtext);
    {
        const float vx = innerX + 64.0f;
        const float vw = lp.btnOpenFolder.left - 8.0f - vx;
        if (vw > 20.0f) c.DrawText(ElideToWidth(c, g.root, vw, 12.5f), vx, top + 91.0f, 12.5f, col.text);
    }
    DrawButton(c, lp.btnOpenFolder, L"打开文件夹");

    c.DrawText(L"原启动器", innerX, top + 120.0f, 12.5f, col.subtext);
    {
        const float vx = innerX + 64.0f;
        const float vw = col2X - 8.0f - vx;
        const std::wstring exeText = g.exe.empty() ? std::wstring(L"（无，可生成启动器）") : g.exe;
        if (vw > 20.0f) {
            c.DrawText(ElideToWidth(c, exeText, vw, 12.5f), vx, top + 121.0f, 12.5f,
                       g.exe.empty() ? col.subtext : col.text);
        }
    }
    c.DrawText(L"主 XP3", col2X, top + 120.0f, 12.5f, col.subtext);
    {
        const float vx = col2X + 54.0f;
        const float vw = innerRight - vx;
        const std::wstring mx = g.mainXp3.empty() ? std::wstring(L"（未识别）") : g.mainXp3;
        if (vw > 20.0f) {
            c.DrawText(ElideToWidth(c, mx, vw, 12.5f), vx, top + 121.0f, 12.5f,
                       g.mainXp3.empty() ? col.subtext : col.text);
        }
    }

    c.DrawText(L"TJS 入口", innerX, top + 152.0f, 12.5f, col.subtext);
    {
        const float vx = innerX + 64.0f;
        const float vw = col2X - 8.0f - vx;
        if (vw > 20.0f) {
            c.DrawText(ElideToWidth(c, TjsEntryText(g.tjsEntry), vw, 12.5f), vx, top + 153.0f, 12.5f,
                       g.tjsEntry.kind.empty() ? col.subtext : col.text);
        }
    }
    c.DrawText(L"存档目录", col2X, top + 152.0f, 12.5f, col.subtext);
    {
        const float vx = col2X + 64.0f;
        const float vw = lp.btnOpenSaveDir.left - 8.0f - vx;
        const std::wstring sd =
            g.saveDir.empty() ? std::wstring(L"（未识别）") : ResolveSaveDirectory(g.root, g.saveDir);
        if (vw > 20.0f) {
            c.DrawText(ElideToWidth(c, sd, vw, 12.5f), vx, top + 153.0f, 12.5f,
                       g.saveDir.empty() ? col.subtext : col.text);
        }
    }
    DrawButton(c, lp.btnOpenSaveDir, L"打开存档目录");

    c.DrawText(L"已生成启动器", innerX, top + 184.0f, 12.5f, col.subtext);
    {
        const float vx = innerX + 92.0f;
        const std::wstring gl = g.generatedLauncher.empty() ? std::wstring(L"（无）") : g.generatedLauncher;
        if (innerRight - vx > 20.0f) {
            c.DrawText(ElideToWidth(c, gl, innerRight - vx, 12.5f), vx, top + 185.0f, 12.5f,
                       g.generatedLauncher.empty() ? col.subtext : col.text);
        }
    }

    c.DrawLine(innerX, top + 212.0f, innerRight, top + 212.0f, col.border, 1.0f);
    c.DrawText(L"启动方式", innerX, top + 229.0f, 12.5f, col.subtext, true);
    const int eff = EffectiveMode(g);
    static const wchar_t* const kModeLabels[3] = {L"原启动器", L"KrkrLoad 直接启动", L"已生成启动器"};
    for (int i = 0; i < 3; ++i) {
        DrawButton(c, lp.modeBtn[i], kModeLabels[i], ButtonStyle::Normal, eff == i + 1);
    }

    c.DrawText(L"启动参数", innerX, top + 271.0f, 12.5f, col.subtext);
    c.DrawText(L"工作目录", lp.workLabelX, top + 271.0f, 12.5f, col.subtext);

    const bool running = IsGameRunning(g.id);
    DrawButton(c, lp.btnLaunch, running ? L"正在游玩" : L"启动", ButtonStyle::Primary, false, running);
    if (running) DrawButton(c, lp.btnCloseGame, L"关闭游戏", ButtonStyle::Primary, true);
    DrawButton(c, lp.btnOpenGenerate, L"生成启动器");
    DrawButton(c, lp.btnRemove, L"移除", ButtonStyle::Danger);
    if (!lp.status.empty()) {
        const float sx = lp.btnRemove.right + 12.0f;
        if (sx < innerRight - 20.0f) {
            c.DrawText(ElideToWidth(c, lp.status, innerRight - sx, 11.5f), sx, top + 323.0f, 11.5f, col.subtext);
        }
    }
}

void MainContent::PaintLauncher(Canvas& c) {
    BuilderPage& bp = builder_;
    const ThemeColors& col = c.Colors();
    const float x0 = kSidebarWidth + kContentMargin;
    const float x1 = window_->Width() - kContentMargin;
    const float pageBottom = window_->Height() - 12.0f;
    c.DrawText(L"生成启动器", x0, 14.0f, 22.0f, col.text, true);
    if (!bp.hasGame) {
        c.DrawText(L"当前没有选中的游戏", x0, 72.0f, 16.0f, col.text, true);
        c.DrawText(L"请先到「游戏库」选择一个游戏，再生成启动器。", x0, 102.0f, 13.0f, col.subtext, false,
                   x1 - x0, true);
        DrawButton(c, bp.btnGoLibrary, L"去游戏库选择", ButtonStyle::Primary);
        return;
    }
    GameEntry* g = SelectedGame();
    if (!g) return;
    c.DrawText(L"为「" + ElideToWidth(c, g->title, std::max(80.0f, x1 - x0 - 180.0f), 12.5f) + L"」生成独立启动器",
               x0, 47.0f, 12.5f, col.subtext);
    if (!krkrLoadOk_) {
        const Rect banner(x0, 62.0f, x1, 100.0f);
        c.FillRoundRect(banner, 6.0f, col.hover);
        c.StrokeRoundRect(banner, 6.0f, col.danger, 1.0f);
        c.PushClip(Rect(banner.left + 8.0f, banner.top + 4.0f, banner.right - 8.0f, banner.bottom - 4.0f));
        c.DrawText(krkrLoadError_, banner.left + 12.0f, banner.top + 9.0f, 11.5f, col.danger, false,
                   banner.Width() - 20.0f, true);
        c.PopClip();
    }

    const Rect& fc = bp.formCardRect;
    PaintCard(c, fc, L"启动器内容");
    PaintInputBox(c, bp.outNameRect, bp.outName.Hwnd());
    PaintInputBox(c, bp.outDirRect, bp.outDir.Hwnd());
    PaintInputBox(c, bp.iconRect, bp.iconPath.Hwnd());
    PaintInputBox(c, bp.mainXp3Rect, bp.mainXp3.Hwnd());
    if (bp.tjsMode == 0) {
        PaintInputBox(c, bp.tjsArchiveRect, bp.tjsArchive.Hwnd());
        PaintInputBox(c, bp.tjsEntryRect, bp.tjsEntry.Hwnd());
    } else {
        PaintInputBox(c, bp.tjsFileRect, bp.tjsFile.Hwnd());
    }
    PaintInputBox(c, bp.engineRect, bp.engineId.Hwnd());
    PaintInputBox(c, bp.workDirRect, bp.workDir.Hwnd());
    PaintInputBox(c, bp.argsRect, bp.args.Hwnd());
    const float lx = fc.left + kCardPad;
    const float col2LabelX = bp.outDirRect.left - 88.0f;
    auto rowLabel = [&](float x, const Rect& r, const wchar_t* text) {
        c.DrawText(text, x, r.top + 5.0f, 12.5f, col.subtext);
    };
    rowLabel(lx, bp.outNameRect, L"输出文件名");
    rowLabel(col2LabelX, bp.outDirRect, L"输出目录");
    rowLabel(lx, bp.iconRect, L"图标");
    rowLabel(col2LabelX, bp.mainXp3Rect, L"主 XP3");

    rowLabel(lx, bp.tjsToggle[0], L"TJS 入口");
    DrawButton(c, bp.tjsToggle[0], L"归档内 XP3", ButtonStyle::Normal, bp.tjsMode == 0);
    DrawButton(c, bp.tjsToggle[1], L"本地文件", ButtonStyle::Normal, bp.tjsMode == 1);
    if (bp.tjsMode == 0) {
        c.DrawText(L"归档", bp.tjsArchiveRect.left - 34.0f, bp.tjsArchiveRect.top + 5.0f, 11.5f, col.subtext);
        c.DrawText(L"条目", bp.tjsEntryRect.left - 34.0f, bp.tjsEntryRect.top + 5.0f, 11.5f, col.subtext);
    } else {
        c.DrawText(L"文件路径", bp.tjsFileRect.left - 58.0f, bp.tjsFileRect.top + 5.0f, 11.5f, col.subtext);
    }

    rowLabel(lx, bp.engineRect, L"引擎");
    c.DrawText(L"权限", bp.permLabelX, bp.engineRect.top + 5.0f, 12.5f, col.subtext);
    DrawButton(c, bp.permBtn[0], L"自动", ButtonStyle::Normal, ToLower(bp.elevate) == L"auto");
    DrawButton(c, bp.permBtn[1], L"从不", ButtonStyle::Normal, ToLower(bp.elevate) == L"never");
    rowLabel(bp.workDirRect.left - 88.0f, bp.workDirRect, L"工作目录");
    rowLabel(lx, bp.argsRect, L"启动参数");
    WidgetCheckbox(c, bp.splashChkRect.left, bp.splashChkRect.top + 4.0f, L"显示启动画面", bp.showSplash,
                   window_->MouseIn(bp.splashChkRect));

    const Rect& dc = bp.depCardRect;
    if (dc.Height() > 0.0f) {
        PaintCard(c, dc, L"依赖项");
        DrawButton(c, bp.depHeaderPreflight, L"预检依赖");
        std::wstring depSummary;
        if (bp.depsLoaded) {
            int total = 0, copyCount = 0;
            for (const auto& d : bp.deps) {
                ++total;
                if (d.copy) ++copyCount;
            }
            depSummary = Format(L"共 %d 项，将复制 %d 项", total, copyCount);
        }
        if (!depSummary.empty()) {
            const float sx = dc.left + kCardPad + 56.0f;
            const float sw = bp.depHeaderPreflight.left - 10.0f - sx;
            if (sw > 40.0f) {
                c.DrawText(ElideToWidth(c, depSummary, sw, 11.5f), sx, dc.top + 15.0f, 11.5f, col.subtext);
            }
        }
        PaintDepList(c);
        c.DrawLine(x0, pageBottom - 100.0f, x1, pageBottom - 100.0f, col.border, 1.0f);
    }

    DrawButton(c, bp.btnBuild, bp.building ? L"正在生成…" : L"生成启动器", ButtonStyle::Primary, false,
                bp.building || !krkrLoadOk_);
    if (bp.building) {
        DrawButton(c, bp.btnCancel, bp.cancelRequested ? L"取消中…" : L"取消", ButtonStyle::Normal, false,
                   bp.cancelRequested);
        int percent = 0;
        std::wstring ptext;
        if (buildJob_) {
            std::lock_guard<std::mutex> lock(buildJob_->mutex);
            percent = buildJob_->percent;
            ptext = buildJob_->progressText;
        }
        c.FillRoundRect(bp.progressRect, 4.0f, col.hover);
        const float p = static_cast<float>(std::min(100, std::max(0, percent))) / 100.0f;
        if (p > 0.0f) {
            c.FillRoundRect(Rect(bp.progressRect.left, bp.progressRect.top,
                                 bp.progressRect.left + bp.progressRect.Width() * p, bp.progressRect.bottom),
                            4.0f, col.accent);
        }
        if (!ptext.empty()) {
            const float sx = bp.btnCancel.right + 16.0f;
            const float sw = x1 - sx;
            if (sw > 40.0f) {
                c.DrawText(ElideToWidth(c, ptext, sw, 12.0f), sx, bp.btnBuild.top + 6.0f, 12.0f, col.subtext);
            }
        }
    } else if (bp.outcome.has) {
        PaintBuildOutcome(c);
    }
}

void MainContent::PaintDepList(Canvas& c) {
    BuilderPage& bp = builder_;
    const ThemeColors& col = c.Colors();
    const Rect& r = bp.depListRect;
    if (r.Height() <= 0.0f || r.Width() <= 0.0f) return;
    c.PushClip(r);
    if (bp.deps.empty()) {
        std::wstring msg;
        D2D1_COLOR_F mc = col.subtext;
        if (!bp.depError.empty()) {
            msg = L"预检失败：" + bp.depError;
            mc = col.danger;
        } else if (bp.depsLoaded) {
            msg = L"没有需要复制的依赖。";
        } else {
            msg = L"尚未预检依赖。点击「预检依赖」查看引擎运行时与外部依赖。";
        }
        c.DrawText(msg, r.left + 10.0f, r.top + 6.0f, 12.0f, mc, false, r.Width() - 20.0f, true);
        c.PopClip();
        return;
    }
    const float rowH = 26.0f;
    const float contentH = static_cast<float>(bp.deps.size()) * rowH + 4.0f;
    const float viewH = r.Height();
    const float maxScroll = std::max(0.0f, contentH - viewH);
    if (bp.depScroll > maxScroll) bp.depScroll = maxScroll;
    if (bp.depScroll < 0.0f) bp.depScroll = 0.0f;
    const float mx = window_->MouseX();
    const float my = window_->MouseY();
    for (size_t i = 0; i < bp.deps.size(); ++i) {
        DependencyItem& d = bp.deps[i];
        const float ry = r.top + 2.0f + static_cast<float>(i) * rowH - bp.depScroll;
        if (ry + rowH < r.top || ry > r.bottom) continue;
        const Rect row(r.left + 4.0f, ry, r.right - 14.0f, ry + rowH);
        if (mx >= row.left && mx < row.right && my >= row.top && my < row.bottom) {
            c.FillRoundRect(row, 5.0f, col.hover);
        }
        const bool forced = (d.category == L"引擎运行时");
        const bool missing = d.sourcePath.empty();
        const bool enabled = !forced && !missing;
        const bool checked = forced ? true : d.copy;
        const Rect box(row.left + 6.0f, ry + 6.0f, row.left + 22.0f, ry + 22.0f);
        if (checked) {
            c.FillRoundRect(box, 4.0f, (enabled || forced) ? col.accent : col.subtext);
        } else {
            c.FillRoundRect(box, 4.0f, col.bg);
            c.StrokeRoundRect(box, 4.0f, col.border, 1.0f);
        }
        if (checked) {
            c.DrawLine(box.left + 4.0f, box.top + 8.0f, box.left + 7.0f, box.top + 11.0f, col.accentText, 1.6f);
            c.DrawLine(box.left + 7.0f, box.top + 11.0f, box.left + 12.0f, box.top + 5.0f, col.accentText, 1.6f);
        }
        const float nameX = row.left + 30.0f;
        const float nameW = std::max(40.0f, row.Width() * 0.46f - 30.0f);
        c.DrawText(ElideToWidth(c, d.name, nameW, 12.0f), nameX, ry + 6.0f, 12.0f,
                   (enabled || forced) ? col.text : col.subtext);
        const float catX = row.left + row.Width() * 0.50f;
        const float sizeW = 66.0f;
        const float catW = std::max(40.0f, row.right - sizeW - 8.0f - catX);
        std::wstring cat = d.category;
        if (forced) cat += L"（必须）";
        c.DrawText(ElideToWidth(c, cat, catW, 11.5f), catX, ry + 6.0f, 11.5f, missing ? col.danger : col.subtext);
        if (d.size > 0) {
            c.DrawText(FormatSize(d.size), row.right - sizeW, ry + 6.0f, 11.5f, col.subtext, false,
                       sizeW - 6.0f, false, 2);
        }
    }
    DrawScrollbar(c, r, contentH, viewH, bp.depScroll);
    c.PopClip();
}

void MainContent::PaintBuildOutcome(Canvas& c) {
    BuilderPage& bp = builder_;
    const ThemeColors& col = c.Colors();
    const Rect& orc = bp.outcomeRegion;
    c.PushClip(orc);
    if (bp.outcome.success) {
        const std::wstring line =
            Format(L"生成成功（复制 %d 个文件，%s）：",
                   static_cast<int>(bp.outcome.result.copiedFiles),
                   FormatSize(bp.outcome.result.copiedBytes).c_str()) +
            bp.outcome.result.launcherPath;
        c.DrawText(ElideToWidth(c, line, orc.Width(), 12.5f), orc.left, orc.top + 2.0f, 12.5f, col.text);
        DrawButton(c, bp.btnOutcomeOpen, L"打开所在文件夹");
        DrawButton(c, bp.btnOutcomeSelect, L"在游戏库中选中");
    } else if (bp.outcome.cancelled) {
        c.DrawText(L"已取消生成。", orc.left, orc.top + 2.0f, 12.5f, col.subtext);
    } else {
        c.DrawText(L"生成失败：" + bp.outcome.error, orc.left, orc.top + 2.0f, 12.5f, col.danger, false,
                   orc.Width(), true);
    }
    c.PopClip();
}

void MainContent::PaintSettings(Canvas& c) {
    SettingsPage& sp = settingsPage_;
    const ThemeColors& col = c.Colors();
    const float x0 = kSidebarWidth + kContentMargin;
    const float innerRight = window_->Width() - kContentMargin - 14.0f - kCardPad;
    c.DrawText(L"设置", x0, 14.0f, 22.0f, col.text, true);
    c.DrawText(L"外观、启动行为、文件关联与更新；修改会立即保存", x0, 47.0f, 12.0f, col.subtext);
    const float viewH = sp.viewport.Height();
    c.PushClip(sp.viewport);
    static const wchar_t* const kCardTitles[6] = {L"外观",    L"启动行为", L"KrkrLoad 路径",
                                                 L"更新",    L"文件关联 .xp3", L"数据与日志"};
    for (int i = 0; i < 6; ++i) PaintCard(c, sp.card[i], kCardTitles[i]);

    // 外观
    const float innerX = sp.card[0].left + kCardPad;
    static const wchar_t* const kThemeLabels[3] = {L"跟随系统", L"浅色", L"深色"};
    for (int i = 0; i < 3; ++i) {
        DrawButton(c, sp.themeBtn[i], kThemeLabels[i], ButtonStyle::Normal, settings_.theme == i);
    }
    c.DrawText(L"强调色", innerX, sp.yAccent + 4.0f, 12.5f, col.subtext);
    for (int i = 0; i < 6; ++i) {
        const Rect& sw = sp.swatch[i];
        c.FillRoundRect(sw, 6.0f, ColorFromHex(kAccentPalette[i]));
        if (ToLower(settings_.accentHex) == ToLower(kAccentPalette[i])) {
            c.StrokeRoundRect(Rect(sw.left - 3.0f, sw.top - 3.0f, sw.right + 3.0f, sw.bottom + 3.0f), 8.0f, col.text,
                              2.0f);
        }
    }

    // 启动行为
    WidgetCheckbox(c, sp.chkDeps.left, sp.chkDeps.top + 3.0f, L"启动时检查依赖", settings_.checkDepsOnLaunch,
                   window_->MouseIn(sp.chkDeps));
    WidgetCheckbox(c, sp.chkEngine.left, sp.chkEngine.top + 3.0f, L"启动时检查引擎运行时",
                   settings_.checkEngineOnLaunch, window_->MouseIn(sp.chkEngine));
    WidgetCheckbox(c, sp.chkSplash.left, sp.chkSplash.top + 3.0f, L"启动器显示启动画面",
                   settings_.launcherShowSplash, window_->MouseIn(sp.chkSplash));

    // KrkrLoad 路径
    if (sp.krkrLoadEditVisible) PaintInputBox(c, sp.krkrLoadEditRect, sp.krkrLoad.Hwnd());
    DrawButton(c, sp.btnBrowse, L"浏览…");
    DrawButton(c, sp.btnClear, L"清除");
    DrawButton(c, sp.btnApply, L"应用");
    {
        const std::wstring hint = (krkrLoadOk_ ? L"当前使用：" : L"未找到：") + krkrLoadPath_;
        const float kw = sp.card[2].Width() - kCardPad * 2.0f;
        c.DrawText(ElideToWidth(c, hint, kw, 11.5f), sp.card[2].left + kCardPad, sp.krHintsTop, 11.5f,
                   krkrLoadOk_ ? col.subtext : col.danger);
    }

    // 更新
    WidgetCheckbox(c, sp.chkAutoUpdate.left, sp.chkAutoUpdate.top + 3.0f, L"自动检查更新",
                   settings_.autoCheckUpdates, window_->MouseIn(sp.chkAutoUpdate));

    // 文件关联
    {
        const AssociationStatus& a = sp.assoc;
        const std::wstring l1 =
            L"当前默认 ProgId：" + (a.currentDefaultProgId.empty() ? std::wstring(L"（未设置）") : a.currentDefaultProgId);
        const std::wstring l2 =
            L"当前默认程序：" + (a.currentDefaultName.empty() ? std::wstring(L"（无）") : a.currentDefaultName);
        std::wstring l3 = L"本程序关联：";
        if (!a.progIdRegistered) {
            l3 += L"未注册";
        } else {
            l3 += L"已注册";
            l3 += a.xp3OpenWith ? L"（已加入 .xp3 的“打开方式”）" : L"（未加入 .xp3 的“打开方式”）";
            if (a.isOurDefault) l3 += L" · 已是当前默认";
        }
        const float lw = sp.card[4].Width() - kCardPad * 2.0f;
        c.DrawText(ElideToWidth(c, l1, lw, 11.5f), sp.card[4].left + kCardPad, sp.assocTextTop, 11.5f, col.subtext);
        c.DrawText(ElideToWidth(c, l2, lw, 11.5f), sp.card[4].left + kCardPad, sp.assocTextTop + 16.0f, 11.5f, col.subtext);
        c.DrawText(ElideToWidth(c, l3, lw, 11.5f), sp.card[4].left + kCardPad, sp.assocTextTop + 32.0f, 11.5f,
                   a.progIdRegistered ? (a.isOurDefault ? col.accent : col.text) : col.subtext);
    }
    DrawButton(c, sp.btnRegister, L"注册关联");
    DrawButton(c, sp.btnSetDefault, L"设为默认");
    DrawButton(c, sp.btnRefreshAssoc, L"刷新状态");
    DrawButton(c, sp.btnOpenDefaultApps, L"打开系统默认应用");

    // 数据与日志
    DrawButton(c, sp.btnOpenConfig, L"打开配置目录");
    DrawButton(c, sp.btnOpenLogs, L"打开日志目录");
    c.PopClip();

    if (sp.contentH > viewH) {
        DrawScrollbar(c, sp.viewport, sp.contentH, viewH, sp.scroll);
    }
    (void)innerRight;
}

void MainContent::PaintAbout(Canvas& c) {
    AboutPage& ap = about_;
    const ThemeColors& col = c.Colors();
    const float x0 = kSidebarWidth + kContentMargin;
    const float x1 = window_->Width() - kContentMargin;
    c.DrawText(L"关于", x0, 14.0f, 22.0f, col.text, true);
    c.DrawText(L"版本信息与更新", x0, 47.0f, 12.0f, col.subtext);
    const float top = 78.0f;
    const Rect c1(x0, top, x1, top + 188.0f);
    const Rect c2(x0, top + 202.0f, x1, top + 202.0f + 176.0f);
    const Rect c3(x0, top + 392.0f, x1, top + 392.0f + 86.0f);

    PaintCard(c, c1);
    c.FillRoundRect(Rect(c1.left + 18.0f, c1.top + 24.0f, c1.left + 62.0f, c1.top + 68.0f), 10.0f, col.accent);
    c.DrawText(L"K", c1.left + 18.0f, c1.top + 30.0f, 24.0f, col.accentText, true, 44.0f, false, 1);
    c.DrawText(L"KrkrSuite", c1.left + 80.0f, c1.top + 20.0f, 26.0f, col.text, true);
    c.DrawText(L"版本 " + std::wstring(kAppVersion) + L" · KiriKiri 桌面工具集", c1.left + 80.0f, c1.top + 58.0f, 12.5f,
               col.subtext);
    c.DrawText(L"KrkrSuite 是一套面向 KiriKiri 引擎的桌面工具集：管理游戏库、生成独立启动器、处理 XP3 归档，并内置引擎运行时加载。",
               c1.left + 80.0f, c1.top + 84.0f, 13.0f, col.text, false, c1.Width() - 98.0f, true);
    c.DrawLine(c1.left + 18.0f, c1.top + 140.0f, c1.right - 18.0f, c1.top + 140.0f, col.border, 1.0f);
    {
        static const wchar_t* const kNames[3] = {L"KrkrTool", L"KrkrLoad", L"XP3Tool"};
        static const wchar_t* const kDescs[3] = {L"游戏库 · 启动器 · 设置", L"启动器与引擎运行时加载", L"XP3 归档工具"};
        const float colW = (c1.Width() - 36.0f) / 3.0f;
        for (int i = 0; i < 3; ++i) {
            const float cx = c1.left + 18.0f + static_cast<float>(i) * colW;
            c.DrawText(kNames[i], cx, c1.top + 152.0f, 12.5f, col.text, true);
            c.DrawText(kDescs[i], cx, c1.top + 172.0f, 11.0f, col.subtext);
        }
    }

    PaintCard(c, c2, L"更新");
    DrawButton(c, ap.btnCheckUpdate, ap.checking ? L"正在检查…" : L"检查更新", ButtonStyle::Normal, false,
               ap.checking);
    std::wstring status;
    D2D1_COLOR_F sc = col.text;
    switch (ap.update.state) {
        case UpdateState::Checking:
            status = L"正在检查更新…";
            sc = col.subtext;
            break;
        case UpdateState::Unconfigured:
            status = L"未配置更新源（KRKR_UPDATE_REPO）";
            sc = col.subtext;
            break;
        case UpdateState::UpToDate:
            status = L"当前已是最新版本（v" + std::wstring(kAppVersion) + L"）。";
            break;
        case UpdateState::Available: {
            status = L"发现新版本 v" + ap.update.version + L"（当前 v" + std::wstring(kAppVersion) + L"）。";
            sc = col.accent;
            if (!ap.update.notes.empty()) {
                std::wstring notes = ReplaceAll(ap.update.notes, L"\r", L"");
                if (notes.size() > 220) notes = notes.substr(0, 220) + L"…";
                status += L"\n" + notes;
            }
            break;
        }
        case UpdateState::Failed:
            status = L"检查更新失败：" + ap.update.error;
            sc = col.danger;
            break;
        default:
            status = L"尚未检查更新。";
            sc = col.subtext;
            break;
    }
    {
        const float sx = ap.btnCheckUpdate.right + 16.0f;
        const Rect statusClip(sx, c2.top + 44.0f, c2.right - 18.0f, c2.bottom - 10.0f);
        c.PushClip(statusClip);
        c.DrawText(status, sx, c2.top + 50.0f, 12.5f, sc, false, statusClip.Width(), true);
        c.PopClip();
    }
    if (ap.hasDownload) {
        c.DrawText(ElideToWidth(c, L"下载地址：" + ap.update.htmlUrl, c2.Width() - 36.0f, 11.5f), c2.left + 18.0f,
                   c2.top + 104.0f, 11.5f, col.subtext);
        DrawButton(c, ap.btnOpenDownload, L"打开下载页", ButtonStyle::Primary);
    }

    PaintCard(c, c3, L"数据与项目");
    DrawButton(c, ap.btnOpenProject, L"打开项目文件夹");
    DrawButton(c, ap.btnOpenData, L"打开数据目录");
}

// ============================================================================
// 筛选、选中与详情编辑
// ============================================================================

void MainContent::EnsureFilterFresh() {
    if (!editsCreated_) {
        if (lib_.filterDirty) {
            lib_.filterText.clear();
            RebuildFilter(L"");
            lib_.filterDirty = false;
        }
        return;
    }
    const std::wstring text = Trim(lib_.search.GetText());
    if (lib_.filterDirty || text != lib_.filterText) {
        lib_.filterText = text;
        RebuildFilter(text);
        lib_.filterDirty = false;
    }
}

void MainContent::RebuildFilter(const std::wstring& raw) {
    const std::wstring q = ToLower(Trim(raw));
    lib_.filtered.clear();
    for (size_t i = 0; i < library_.games.size(); ++i) {
        const GameEntry& g = library_.games[i];
        if (q.empty() || ContainsCaseInsensitive(g.title, q) || ContainsCaseInsensitive(g.root, q) ||
            ContainsCaseInsensitive(g.rawTitle, q) || ContainsCaseInsensitive(g.mainXp3, q)) {
            lib_.filtered.push_back(i);
        }
    }
}

void MainContent::ClampLibraryScroll() {
    EnsureFilterFresh();
    const float contentH = static_cast<float>(lib_.filtered.size()) * kRowH + 8.0f;
    const float viewH = std::max(0.0f, lib_.listRect.Height() - kListHeaderH);
    const float maxScroll = std::max(0.0f, contentH - viewH);
    lib_.scroll = std::min(std::max(lib_.scroll, 0.0f), maxScroll);
}

void MainContent::EnsureSelectedVisible() {
    if (!editsCreated_ || selectedGameId_.empty()) return;
    EnsureFilterFresh();
    int idx = -1;
    for (size_t i = 0; i < lib_.filtered.size(); ++i) {
        if (library_.games[lib_.filtered[i]].id == selectedGameId_) {
            idx = static_cast<int>(i);
            break;
        }
    }
    if (idx < 0) return;
    const float top = static_cast<float>(idx) * kRowH + 2.0f;
    float viewH = lib_.listRect.Height() - kListHeaderH;
    if (viewH < kRowH) viewH = kRowH;
    if (top < lib_.scroll) lib_.scroll = top;
    if (top + kRowH > lib_.scroll + viewH) lib_.scroll = top + kRowH - viewH;
    if (lib_.scroll < 0.0f) lib_.scroll = 0.0f;
}

int MainContent::HitListRow(float x, float y) {
    const Rect& lr = lib_.listRect;
    if (!lr.Contains(x, y)) return -1;
    const float local = y - (lr.top + kListHeaderH) - 2.0f + lib_.scroll;
    if (local < 0.0f) return -1;
    const size_t i = static_cast<size_t>(local / kRowH);
    if (i >= lib_.filtered.size()) return -1;
    return static_cast<int>(i);
}

void MainContent::SelectGame(const std::wstring& id) {
    if (id == selectedGameId_) return;
    if (editsCreated_) CommitDetailEdits(true);
    selectedGameId_ = id;
    ApplyGameToDetailEdits();
    lib_.status.clear();
    if (attached_) {
        if (page_ == Page::Library) LayoutCurrent();
        EnsureSelectedVisible();
        if (window_) window_->Invalidate();
    }
}

void MainContent::ApplyGameToDetailEdits() {
    if (!editsCreated_) return;
    GameEntry* g = SelectedGame();
    if (!g) {
        lib_.titleEdit.SetText(L"");
        lib_.argsEdit.SetText(L"");
        lib_.workDirEdit.SetText(L"");
        return;
    }
    GamePrefs& p = PrefsFor(g->id);
    lib_.titleEdit.SetText(g->title);
    lib_.argsEdit.SetText(p.arguments);
    lib_.workDirEdit.SetText(p.workDir);
}

void MainContent::CommitDetailEdits(bool includeTitle) {
    if (!editsCreated_) return;
    GameEntry* g = SelectedGame();
    if (!g) return;
    bool libChanged = false;
    bool stateChanged = false;
    if (includeTitle) {
        const std::wstring t = Trim(lib_.titleEdit.GetText());
        if (!t.empty() && t != g->title) {
            g->title = t;
            g->titleEdited = true;
            libChanged = true;
        }
    }
    GamePrefs& p = PrefsFor(g->id);
    const std::wstring a = lib_.argsEdit.GetText();
    if (a != p.arguments) {
        p.arguments = a;
        stateChanged = true;
    }
    const std::wstring w = lib_.workDirEdit.GetText();
    if (w != p.workDir) {
        p.workDir = w;
        stateChanged = true;
    }
    if (libChanged) {
        SaveLibrary();
        lib_.filterDirty = true;
        EnsureFilterFresh();
    }
    if (stateChanged) SaveAppState();
}

void MainContent::CommitSettingsEdits() {
    if (!editsCreated_) return;
    const std::wstring p = Trim(settingsPage_.krkrLoad.GetText());
    if (p != settings_.krkrLoadPath) {
        settings_.krkrLoadPath = p;
        SaveSettings();
        RefreshKrkrLoadState();
    }
}

// ============================================================================
// 游戏库点击与启动
// ============================================================================

void MainContent::HandleLibraryClick(float x, float y) {
    LibraryPage& lp = lib_;
    EnsureFilterFresh();
    if (lp.btnAddGame.Contains(x, y)) {
        AddGameClicked();
        return;
    }
    if (lp.btnAddFolder.Contains(x, y)) {
        AddFolderClicked();
        return;
    }
    if (lp.btnRefresh.Contains(x, y)) {
        RefreshClicked();
        return;
    }
    if (library_.games.empty()) {
        if (lp.emptyAddGame.Contains(x, y)) AddGameClicked();
        else if (lp.emptyAddFolder.Contains(x, y)) AddFolderClicked();
        return;
    }
    const int row = HitListRow(x, y);
    if (row >= 0 && row < static_cast<int>(lp.filtered.size())) {
        SelectGame(library_.games[lp.filtered[row]].id);
        return;
    }
    GameEntry* g = SelectedGame();
    if (!g) return;

    if (lp.btnSaveTitle.Contains(x, y)) {
        CommitDetailEdits(true);
        lib_.filterDirty = true;
        EnsureFilterFresh();
        LayoutLibrary();
        if (window_) window_->Invalidate();
        return;
    }
    if (lp.btnOpenFolder.Contains(x, y)) {
        if (DirectoryExists(g->root)) OpenInExplorer(g->root, false);
        else if (window_) UiWindow::Alert(hwnd_, L"打开文件夹", L"游戏目录不存在：\n" + g->root);
        return;
    }
    if (lp.btnOpenSaveDir.Contains(x, y)) {
        const std::wstring sd = g->saveDir.empty() ? std::wstring() : ResolveSaveDirectory(g->root, g->saveDir);
        if (sd.empty()) {
            if (window_) UiWindow::Alert(hwnd_, L"打开存档目录", L"未识别到存档目录。");
        } else if (!DirectoryExists(sd)) {
            if (window_) {
                UiWindow::Alert(hwnd_, L"打开存档目录", L"存档目录尚不存在（可能尚未运行过游戏）：\n" + sd);
            }
        } else {
            OpenInExplorer(sd, false);
        }
        return;
    }
    for (int i = 0; i < 3; ++i) {
        if (lp.modeBtn[i].Contains(x, y)) {
            PrefsFor(g->id).mode = i + 1;
            SaveAppState();
            if (window_) window_->Invalidate();
            return;
        }
    }
    if (IsGameRunning(g->id) && lp.btnCloseGame.Contains(x, y)) {
        CloseSelectedGame();
        return;
    }
    if (lp.btnLaunch.Contains(x, y)) {
        LaunchSelectedGame();
        return;
    }
    if (lp.btnOpenGenerate.Contains(x, y)) {
        SwitchPage(Page::Launcher);
        return;
    }
    if (lp.btnRemove.Contains(x, y)) {
        RemoveSelectedGame();
        return;
    }
}

void MainContent::AddGameClicked() {
    if (scanJob_) {
        if (window_) UiWindow::Alert(hwnd_, L"添加游戏", L"正在扫描，请稍候…");
        return;
    }
    std::wstring folder;
    if (!PickFolder(hwnd_, L"选择游戏根目录", L"", &folder)) return;
    StartAddGame(folder);
}

void MainContent::AddFolderClicked() {
    if (scanJob_) {
        if (window_) UiWindow::Alert(hwnd_, L"添加库文件夹", L"正在扫描，请稍候…");
        return;
    }
    std::wstring folder;
    if (!PickFolder(hwnd_, L"选择库文件夹（其下每个子文件夹视为一个游戏）", L"", &folder)) return;
    AddLibraryFolder(folder, false, true);
}

void MainContent::RefreshClicked() {
    if (scanJob_) {
        if (window_) UiWindow::Alert(hwnd_, L"刷新全部", L"正在扫描，请稍候…");
        return;
    }
    if (libraryFolders_.empty() && library_.games.empty()) {
        if (window_) UiWindow::Alert(hwnd_, L"刷新全部", L"游戏库为空，请先添加游戏或库文件夹。");
        return;
    }
    EnqueueScan(ScanRefreshAll, L"", false, false, true);
}

void MainContent::RemoveSelectedGame() {
    GameEntry* g = SelectedGame();
    if (!g) return;
    const std::wstring id = g->id;
    const std::wstring title = g->title;
    if (IsGameRunning(id)) {
        if (window_) UiWindow::Alert(hwnd_, L"移除游戏", L"该游戏正在游玩，请先关闭游戏后再从库中移除。");
        return;
    }
    if (window_ && !UiWindow::Confirm(hwnd_, L"移除游戏",
                                      L"确定要从游戏库中移除「" + title + L"」吗？\n\n不会删除磁盘上的任何文件。")) {
        return;
    }
    library_.RemoveById(id);
    prefs_.erase(id);
    if (selectedGameId_ == id) {
        selectedGameId_.clear();
        if (!library_.games.empty()) selectedGameId_ = library_.games.front().id;
    }
    if (builderFormGameId_ == id) builderFormGameId_.clear();
    lib_.filterDirty = true;
    SaveLibrary();
    SaveAppState();
    ApplyGameToDetailEdits();
    EnsureFilterFresh();
    LayoutCurrent();
    if (window_) window_->Invalidate();
}

void MainContent::LaunchSelectedGame() {
    if (!window_) return;
    CommitDetailEdits(true);
    GameEntry* g = SelectedGame();
    if (!g) {
        UiWindow::Alert(hwnd_, L"启动游戏", L"请先在游戏库中选择一个游戏。");
        return;
    }
    if (IsGameRunning(g->id)) return;
    if (!DirectoryExists(g->root)) {
        UiWindow::Alert(hwnd_, L"启动游戏", L"游戏目录不存在：\n" + g->root);
        return;
    }
    const GamePrefs pref = PrefsFor(g->id);
    const int mode = EffectiveMode(*g);
    const std::vector<std::wstring> launchArgs = SplitArgumentString(pref.arguments);
    const std::wstring workText = Trim(pref.workDir);

    std::wstring exeFull;
    std::wstring workDir;
    std::vector<std::wstring> extraArgs;
    if (mode == ModeOriginal) {
        if (g->exe.empty()) {
            UiWindow::Alert(hwnd_, L"启动游戏",
                            L"该游戏没有可用的原启动器。\n请切换到「KrkrLoad 直接启动」或先生成启动器。");
            return;
        }
        exeFull = ResolvePathUnder(g->root, g->exe);
        if (!FileExists(exeFull)) {
            UiWindow::Alert(hwnd_, L"启动游戏", L"找不到原启动器：\n" + exeFull);
            return;
        }
        workDir = workText.empty() ? PathDirName(exeFull) : ResolvePathUnder(g->root, workText);
        if (!DirectoryExists(workDir)) {
            UiWindow::Alert(hwnd_, L"启动游戏", L"工作目录不存在：\n" + workDir);
            return;
        }
        extraArgs = launchArgs;
    } else if (mode == ModeGenerated) {
        if (g->generatedLauncher.empty()) {
            UiWindow::Alert(hwnd_, L"启动游戏",
                            L"尚未为该游戏生成启动器。\n请先在「生成启动器」页生成，或切换到其他启动方式。");
            return;
        }
        exeFull = ResolvePathUnder(g->root, g->generatedLauncher);
        if (!FileExists(exeFull)) {
            UiWindow::Alert(hwnd_, L"启动游戏",
                            L"找不到已生成的启动器：\n" + exeFull + L"\n\n可能已被移动或删除，请重新生成。");
            return;
        }
        workDir = workText.empty() ? PathDirName(exeFull) : ResolvePathUnder(g->root, workText);
        if (!DirectoryExists(workDir)) {
            UiWindow::Alert(hwnd_, L"启动游戏", L"工作目录不存在：\n" + workDir);
            return;
        }
        extraArgs = launchArgs;
    } else {
        RefreshKrkrLoadState();
        if (!krkrLoadOk_) {
            UiWindow::Alert(hwnd_, L"启动游戏", krkrLoadError_);
            return;
        }
        LoaderConfig cfg;
        cfg.schema = 1;
        cfg.title = g->title;
        cfg.gameRoot = NormalizePath(g->root);
        cfg.mainXp3 = g->mainXp3;
        cfg.tjsEntry = g->tjsEntry;
        cfg.engineId = PickEngineId(g->engineId);
        cfg.workDir = workText;
        cfg.arguments = launchArgs;
        cfg.elevate = L"auto";
        cfg.showSplash = settings_.launcherShowSplash;
        // 32 位 DLL 引擎需要 32 位 KrkrLoad32.exe；x64 进程内的 KrkrLoad 无法加载它。
        std::wstring chosenLoader;
        bool loaderIs64 = true;
        std::wstring loaderErr;
        if (!SelectLoaderForEngine(cfg, releaseDir_, krkrLoadPath_, &chosenLoader, &loaderIs64,
                                   &loaderErr)) {
            UiWindow::Alert(hwnd_, L"启动游戏", loaderErr);
            return;
        }
        std::wstring err;
        ResolvedLaunch resolved;
        if (!ResolveLoaderPaths(cfg, g->root, releaseDir_, &resolved, &err, loaderIs64)) {
            UiWindow::Alert(hwnd_, L"启动游戏", L"配置校验失败：\n" + err);
            LogError(L"直接启动配置校验失败：" + err);
            return;
        }
        if (!EnsureDirectory(RunDir())) {
            UiWindow::Alert(hwnd_, L"启动游戏", L"无法创建运行目录：\n" + RunDir());
            return;
        }
        const std::wstring cfgPath = JoinPath(RunDir(), L"direct_" + g->id + L".json");
        if (!WriteTextFile(cfgPath, SerializeLoaderConfig(cfg), &err)) {
            UiWindow::Alert(hwnd_, L"启动游戏", L"无法写入启动配置：\n" + err);
            return;
        }
        exeFull = chosenLoader;
        workDir = releaseDir_;
        extraArgs = {L"--config", cfgPath};
    }

    ProcessLaunchResult res = LaunchProcess(exeFull, workDir, extraArgs, {}, false, false, false);
    if (!res.ok) {
        if (res.elevationRequired) {
            if (!UiWindow::Confirm(hwnd_, L"需要管理员权限",
                                   L"启动该程序需要管理员权限，是否以管理员身份重试？")) {
                return;
            }
            res = LaunchElevated(exeFull, workDir, extraArgs);
        }
        if (!res.ok) {
            std::wstring msg = L"无法启动：\n" + exeFull + L"\n\n" +
                               (res.lastError != 0 ? Win32ErrorText(res.lastError) : std::wstring(L"未知错误"));
            LogError(L"启动失败：" + msg);
            UiWindow::Alert(hwnd_, L"启动失败", msg);
            return;
        }
    }
    g->lastLaunch = NowIso8601Local();
    g->launchCount += 1;
    TrackRunningGame(g->id, res.processId);
    SaveLibrary();
    lib_.status = res.processId != 0
                      ? (L"正在游玩（进程 ID " + std::to_wstring(res.processId) + L"）")
                      : std::wstring(L"正在游玩");
    LogInfo(Format(L"已启动游戏：%s（模式 %d）", g->title.c_str(), mode));
    if (page_ == Page::Library) LayoutCurrent();
    window_->Invalidate();
}

bool MainContent::IsGameRunning(const std::wstring& id) const {
    for (const auto& rg : runningGames_) {
        if (rg.gameId == id) return true;
    }
    return false;
}

void MainContent::TrackRunningGame(const std::wstring& id, DWORD processId) {
    if (id.empty() || processId == 0) return;
    for (auto& rg : runningGames_) {
        if (rg.gameId == id) {
            if (rg.process) CloseHandle(rg.process);
            rg.processId = processId;
            rg.process = OpenProcess(SYNCHRONIZE | PROCESS_TERMINATE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE,
                                     processId);
            return;
        }
    }
    RunningGame rg;
    rg.gameId = id;
    rg.processId = processId;
    rg.process = OpenProcess(SYNCHRONIZE | PROCESS_TERMINATE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, processId);
    runningGames_.push_back(rg);
}

void MainContent::PollRunningGames() {
    if (runningGames_.empty()) return;
    bool changed = false;
    for (size_t i = 0; i < runningGames_.size();) {
        RunningGame& rg = runningGames_[i];
        bool exited = false;
        if (rg.process) {
            exited = WaitForSingleObject(rg.process, 0) == WAIT_OBJECT_0;
        } else if (rg.processId != 0) {
            HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, rg.processId);
            if (h) {
                DWORD code = 0;
                if (GetExitCodeProcess(h, &code) && code != STILL_ACTIVE) exited = true;
                CloseHandle(h);
            }
        }
        if (exited) {
            if (rg.process) CloseHandle(rg.process);
            runningGames_.erase(runningGames_.begin() + static_cast<std::ptrdiff_t>(i));
            changed = true;
        } else {
            ++i;
        }
    }
    if (changed) {
        if (selectedGameId_.empty() || !IsGameRunning(selectedGameId_)) {
            if (lib_.status.rfind(L"正在游玩", 0) == 0 || lib_.status.rfind(L"已启动", 0) == 0) {
                lib_.status = L"游戏已退出";
            }
        }
        if (page_ == Page::Library) LayoutCurrent();
        if (window_) window_->Invalidate();
    }
}

void MainContent::CloseSelectedGame() {
    GameEntry* g = SelectedGame();
    if (!g || !window_) return;
    RunningGame* rg = nullptr;
    for (auto& item : runningGames_) {
        if (item.gameId == g->id) {
            rg = &item;
            break;
        }
    }
    if (!rg) return;
    if (!UiWindow::Confirm(hwnd_, L"关闭游戏",
                           L"确定要关闭「" + g->title +
                               L"」吗？\n\n当前未保存的游戏进度将会丢失。")) {
        return;
    }
    HANDLE h = rg->process;
    bool ownHandle = false;
    if (!h) {
        h = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, rg->processId);
        ownHandle = h != nullptr;
    }
    bool ok = false;
    if (h) {
        ok = TerminateProcess(h, 0) != 0;
        if (ownHandle) CloseHandle(h);
    }
    if (!ok) {
        const DWORD err = GetLastError();
        UiWindow::Alert(hwnd_, L"关闭游戏",
                        L"无法关闭游戏（进程 ID " + std::to_wstring(rg->processId) + L"）：\n" +
                            Win32ErrorText(err));
        return;
    }
    lib_.status = L"正在关闭游戏…";
    LogInfo(L"已请求关闭游戏：" + g->title);
    window_->Invalidate();
}

void MainContent::ReleaseRunningGameHandles() {
    for (auto& rg : runningGames_) {
        if (rg.process) CloseHandle(rg.process);
        rg.process = nullptr;
    }
    runningGames_.clear();
}

void MainContent::OpenXp3File(const std::wstring& path) {
    if (!workspace_ || !FileExists(path)) return;
    if (page_ != Page::Xp3) SwitchPage(Page::Xp3);
    workspace_->OpenArchive(path);
    LogInfo(L"打开 XP3 归档：" + path);
}

// ============================================================================
// 生成启动器页
// ============================================================================

void MainContent::SyncBuilderForm() {
    BuilderPage& bp = builder_;
    GameEntry* g = SelectedGame();
    if (!g) {
        builderFormGameId_.clear();
        return;
    }
    if (builderFormGameId_ == g->id) return;
    builderFormGameId_ = g->id;
    if (!editsCreated_) return;
    std::wstring base = SanitizeFileName(g->title.empty() ? PathFileName(g->root) : g->title);
    if (base.empty()) base = L"game";
    bp.outName.SetText(base + L".exe");
    bp.outDir.SetText(g->root);
    bp.iconPath.SetText(!g->iconCache.empty() && FileExists(g->iconCache) ? g->iconCache : L"");
    bp.mainXp3.SetText(g->mainXp3);
    bp.tjsMode = (g->tjsEntry.kind == L"file") ? 1 : 0;
    bp.tjsArchive.SetText(g->tjsEntry.archive);
    bp.tjsEntry.SetText(g->tjsEntry.entry);
    bp.tjsFile.SetText(g->tjsEntry.path);
    bp.engineId.SetText(PickEngineId(g->engineId));
    bp.workDir.SetText(L"");
    bp.args.SetText(L"");
    bp.elevate = L"auto";
    bp.showSplash = settings_.launcherShowSplash;
    bp.deps.clear();
    bp.depError.clear();
    bp.depsLoaded = false;
    bp.depScroll = 0.0f;
    if (!buildJob_) {
        bp.outcome = BuilderOutcome();
        bp.building = false;
        bp.cancelRequested = false;
    }
}

bool MainContent::BuildConfigFromForm(const GameEntry& g, LoaderConfig* out, std::wstring* error) {
    BuilderPage& bp = builder_;
    LoaderConfig c;
    c.schema = 1;
    c.title = g.title;
    c.gameRoot = NormalizePath(g.root);
    c.mainXp3 = Trim(bp.mainXp3.GetText());
    if (bp.tjsMode == 0) {
        const std::wstring archive = Trim(bp.tjsArchive.GetText());
        const std::wstring entry = Trim(bp.tjsEntry.GetText());
        if (!entry.empty()) {
            c.tjsEntry.kind = L"xp3";
            c.tjsEntry.archive = archive;
            c.tjsEntry.entry = entry;
        } else if (!archive.empty()) {
            if (error) *error = L"已填写 TJS 归档但归档内条目为空。";
            return false;
        }
    } else {
        const std::wstring path = Trim(bp.tjsFile.GetText());
        if (path.empty()) {
            if (error) *error = L"TJS 入口文件路径不能为空。";
            return false;
        }
        c.tjsEntry.kind = L"file";
        c.tjsEntry.path = path;
    }
    c.engineId = Trim(bp.engineId.GetText());
    if (c.engineId.empty() || c.engineId == L"krkr2") c.engineId = PickEngineId(c.engineId);
    c.workDir = Trim(bp.workDir.GetText());
    c.arguments = SplitArgumentString(bp.args.GetText());
    c.elevate = (ToLower(bp.elevate) == L"never") ? L"never" : L"auto";
    c.showSplash = bp.showSplash;
    c.iconPath = Trim(bp.iconPath.GetText());
    *out = c;
    return true;
}

bool MainContent::PreflightDeps(bool showAlert) {
    GameEntry* g = SelectedGame();
    if (!g) {
        if (showAlert && window_) UiWindow::Alert(hwnd_, L"预检依赖", L"请先在游戏库中选择游戏。");
        return false;
    }
    RefreshKrkrLoadState();
    if (!krkrLoadOk_) {
        if (showAlert && window_) UiWindow::Alert(hwnd_, L"预检依赖", krkrLoadError_);
        return false;
    }
    LoaderConfig cfg;
    std::wstring err;
    if (!BuildConfigFromForm(*g, &cfg, &err)) {
        if (showAlert && window_) UiWindow::Alert(hwnd_, L"预检依赖", err);
        return false;
    }
    std::wstring selectedLoader;
    bool loaderIs64 = true;
    std::wstring loaderErr;
    if (!SelectLoaderForEngine(cfg, releaseDir_, krkrLoadPath_, &selectedLoader, &loaderIs64,
                               &loaderErr)) {
        builder_.deps.clear();
        builder_.depError = loaderErr;
        builder_.depsLoaded = true;
        if (showAlert && window_) UiWindow::Alert(hwnd_, L"预检依赖", loaderErr);
        return false;
    }
    ResolvedLaunch resolved;
    if (!ResolveLoaderPaths(cfg, g->root, releaseDir_, &resolved, &err, loaderIs64)) {
        builder_.deps.clear();
        builder_.depError = err;
        builder_.depsLoaded = true;
        if (showAlert && window_) UiWindow::Alert(hwnd_, L"预检依赖", L"配置校验失败：\n" + err);
        return false;
    }
    std::vector<DependencyItem> deps = CollectLauncherDependencies(cfg, releaseDir_, &err);
    builder_.deps = std::move(deps);
    builder_.depError = err;
    builder_.depsLoaded = true;
    builder_.depScroll = 0.0f;
    for (auto& d : builder_.deps) {
        if (d.category == L"引擎运行时") d.copy = true;
    }
    if (!err.empty()) {
        if (showAlert && window_) UiWindow::Alert(hwnd_, L"预检依赖", err);
        return false;
    }
    return true;
}

void MainContent::StartBuild() {
    BuilderPage& bp = builder_;
    if (bp.building || buildJob_) return;
    GameEntry* g = SelectedGame();
    if (!g) {
        if (window_) UiWindow::Alert(hwnd_, L"生成启动器", L"请先在游戏库中选择游戏。");
        return;
    }
    RefreshKrkrLoadState();
    if (!krkrLoadOk_) {
        if (window_) UiWindow::Alert(hwnd_, L"生成启动器", krkrLoadError_);
        return;
    }
    std::wstring outName, err;
    if (!ValidateLauncherFileName(Trim(bp.outName.GetText()), &outName, &err)) {
        if (window_) UiWindow::Alert(hwnd_, L"生成启动器", err);
        return;
    }
    bp.outName.SetText(outName);
    std::wstring outDir = Trim(bp.outDir.GetText());
    if (outDir.empty()) outDir = g->root;
    outDir = NormalizePath(outDir);
    const std::wstring gameRoot = NormalizePath(g->root);
    if (ToLower(outDir) != ToLower(gameRoot)) {
        if (window_) {
            UiWindow::Alert(hwnd_, L"生成启动器",
                            L"生成启动器只能输出到游戏根目录：\n" + gameRoot +
                                L"\n\n（启动器内嵌配置使用相对路径，启动器必须与游戏文件位于同一目录。）");
        }
        return;
    }
    {
        const std::wstring probe =
            JoinPath(gameRoot, L".krkr_write_test_" + std::to_wstring(GetCurrentProcessId()) + L".tmp");
        HANDLE h = CreateFileW(probe.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                               FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
        if (h == INVALID_HANDLE_VALUE) {
            if (window_) UiWindow::Alert(hwnd_, L"生成启动器", L"输出目录不可写：\n" + gameRoot);
            return;
        }
        CloseHandle(h);
    }
    LoaderConfig cfg;
    if (!BuildConfigFromForm(*g, &cfg, &err)) {
        if (window_) UiWindow::Alert(hwnd_, L"生成启动器", err);
        return;
    }
    std::wstring selectedLoader;
    bool loaderIs64 = true;
    if (!SelectLoaderForEngine(cfg, releaseDir_, krkrLoadPath_, &selectedLoader, &loaderIs64,
                               &err)) {
        if (window_) UiWindow::Alert(hwnd_, L"生成启动器", err);
        return;
    }
    ResolvedLaunch resolved;
    if (!ResolveLoaderPaths(cfg, gameRoot, releaseDir_, &resolved, &err, loaderIs64)) {
        if (window_) UiWindow::Alert(hwnd_, L"生成启动器", L"配置校验失败：\n" + err);
        return;
    }
    if (!bp.depsLoaded) {
        if (!PreflightDeps(false)) {
            if (window_) {
                UiWindow::Alert(hwnd_, L"生成启动器",
                                bp.depError.empty() ? std::wstring(L"依赖预检失败。") : bp.depError);
            }
            return;
        }
    }
    LoaderConfig reqCfg = cfg;
    reqCfg.gameRoot = L".";
    reqCfg.title = g->title;
    reqCfg.showSplash = bp.showSplash;
    LauncherBuildRequest req;
    req.gameRoot = gameRoot;
    req.title = g->title;
    req.outputFileName = outName;
    req.iconSource = Trim(bp.iconPath.GetText());
    req.config = reqCfg;
    req.releaseDir = releaseDir_;
    req.krkrLoadPath = krkrLoadPath_;
    req.showSplash = bp.showSplash;
    req.allowOverwriteGenerated = true;
    req.extraDependencies = bp.deps;

    bp.outcome = BuilderOutcome();
    bp.building = true;
    bp.cancelRequested = false;
    auto job = std::make_unique<BuildJob>();
    job->gameId = g->id;
    BuildJob* jp = job.get();
    jp->thread = std::thread([jp, req]() {
        auto progress = [jp](int percent, const std::wstring& text) {
            std::lock_guard<std::mutex> lock(jp->mutex);
            jp->percent = percent;
            jp->progressText = text;
        };
        LauncherBuildResult result;
        std::wstring error;
        const bool ok = BuildGeneratedLauncher(req, &result, progress, &jp->cancel, &error);
        jp->success = ok;
        jp->result = std::move(result);
        jp->error = error;
        jp->done.store(true);
    });
    buildJob_ = std::move(job);
    LogInfo(L"开始生成启动器：" + outName);
    if (window_) {
        LayoutLauncher();
        window_->Invalidate();
    }
}

void MainContent::PollBuildJob() {
    if (!buildJob_ || !buildJob_->done.load()) return;
    if (buildJob_->thread.joinable()) buildJob_->thread.join();
    std::unique_ptr<BuildJob> job = std::move(buildJob_);
    BuilderPage& bp = builder_;
    bp.building = false;
    bp.cancelRequested = false;
    bp.outcome.has = true;
    bp.outcome.success = job->success;
    bp.outcome.cancelled = !job->success && job->cancel.load();
    bp.outcome.error = job->error.empty() && !job->success ? std::wstring(L"未知错误") : job->error;
    bp.outcome.result = job->result;
    bp.outcome.gameId = job->gameId;
    if (job->success) {
        if (GameEntry* g = library_.FindById(job->gameId)) {
            std::wstring rel = RelativePath(g->root, job->result.launcherPath);
            if (rel.empty()) rel = NormalizePath(job->result.launcherPath);
            g->generatedLauncher = rel;
            SaveLibrary();
        }
        LogInfo(L"启动器生成成功：" + job->result.launcherPath);
    } else if (bp.outcome.cancelled) {
        LogInfo(L"启动器生成已取消");
    } else {
        LogError(L"启动器生成失败：" + bp.outcome.error);
    }
    if (page_ == Page::Launcher) LayoutLauncher();
    if (window_) window_->Invalidate();
}

void MainContent::JoinBuildThread() {
    if (!buildJob_) return;
    buildJob_->cancel.store(true);
    if (buildJob_->thread.joinable()) buildJob_->thread.join();
    buildJob_.reset();
    builder_.building = false;
    builder_.cancelRequested = false;
}

void MainContent::StopScanAndUpdate() {
    if (scanJob_) {
        scanJob_->cancel.store(true);
        if (scanJob_->thread.joinable()) scanJob_->thread.join();
        scanJob_.reset();
    }
    if (updateJob_) {
        updateJob_->cancel.store(true);
        if (updateJob_->thread.joinable()) updateJob_->thread.join();
        updateJob_.reset();
        about_.checking = false;
    }
}

void MainContent::HandleLauncherClick(float x, float y) {
    BuilderPage& bp = builder_;
    if (!bp.hasGame) {
        if (bp.btnGoLibrary.Contains(x, y)) SwitchPage(Page::Library);
        return;
    }
    GameEntry* g = SelectedGame();
    if (!g) return;
    if (bp.btnGoLibrary.Contains(x, y)) {
        SwitchPage(Page::Library);
        return;
    }
    if (bp.outDirBrowse.Contains(x, y)) {
        std::wstring initial = Trim(bp.outDir.GetText());
        if (initial.empty()) initial = g->root;
        std::wstring out;
        if (PickFolder(hwnd_, L"选择输出目录", initial, &out)) {
            bp.outDir.SetText(NormalizePath(out));
            if (window_) window_->Invalidate();
        }
        return;
    }
    if (bp.iconPick.Contains(x, y)) {
        std::wstring initial = PathDirName(Trim(bp.iconPath.GetText()));
        if (initial.empty() || !DirectoryExists(initial)) initial = g->root;
        std::wstring out;
        if (PickOpenFile(hwnd_, L"选择图标", L"图标文件 (ICO/PNG)|*.ico;*.png|所有文件|*.*", initial, &out)) {
            bp.iconPath.SetText(NormalizePath(out));
            if (window_) window_->Invalidate();
        }
        return;
    }
    if (bp.iconDefault.Contains(x, y)) {
        bp.iconPath.SetText(L"");
        if (window_) window_->Invalidate();
        return;
    }
    if (bp.tjsToggle[0].Contains(x, y)) {
        if (bp.tjsMode != 0) {
            bp.tjsMode = 0;
            if (window_) {
                LayoutLauncher();
                window_->Invalidate();
            }
        }
        return;
    }
    if (bp.tjsToggle[1].Contains(x, y)) {
        if (bp.tjsMode != 1) {
            bp.tjsMode = 1;
            if (window_) {
                LayoutLauncher();
                window_->Invalidate();
            }
        }
        return;
    }
    if (bp.permBtn[0].Contains(x, y)) {
        bp.elevate = L"auto";
        if (window_) window_->Invalidate();
        return;
    }
    if (bp.permBtn[1].Contains(x, y)) {
        bp.elevate = L"never";
        if (window_) window_->Invalidate();
        return;
    }
    if (bp.splashChkRect.Contains(x, y)) {
        bp.showSplash = !bp.showSplash;
        if (window_) window_->Invalidate();
        return;
    }
    if (bp.depHeaderPreflight.Contains(x, y)) {
        PreflightDeps(true);
        if (window_) {
            LayoutLauncher();
            window_->Invalidate();
        }
        return;
    }
    if (bp.depListRect.Contains(x, y) && bp.depsLoaded && !bp.deps.empty()) {
        const float local = y - (bp.depListRect.top + 1.0f) + bp.depScroll;
        if (local >= 0.0f) {
            const size_t idx = static_cast<size_t>(local / 24.0f);
            if (idx < bp.deps.size()) {
                DependencyItem& d = bp.deps[idx];
                if (d.category != L"引擎运行时" && !d.sourcePath.empty()) {
                    d.copy = !d.copy;
                    if (window_) window_->Invalidate();
                }
            }
        }
        return;
    }
    if (bp.btnBuild.Contains(x, y)) {
        if (!bp.building) StartBuild();
        return;
    }
    if (bp.btnCancel.Contains(x, y)) {
        if (bp.building && buildJob_) {
            buildJob_->cancel.store(true);
            bp.cancelRequested = true;
            if (window_) window_->Invalidate();
        }
        return;
    }
    if (bp.outcome.has && bp.outcome.success) {
        if (bp.btnOutcomeOpen.Contains(x, y)) {
            if (!bp.outcome.result.launcherPath.empty()) OpenInExplorer(bp.outcome.result.launcherPath, true);
            return;
        }
        if (bp.btnOutcomeSelect.Contains(x, y)) {
            SwitchPage(Page::Library);
            const std::wstring id = bp.outcome.gameId;
            if (library_.FindById(id)) {
                SelectGame(id);
                EnsureSelectedVisible();
                if (window_) window_->Invalidate();
            }
            return;
        }
    }
}

// ============================================================================
// 扫描（后台线程）
// ============================================================================

void MainContent::EnqueueScan(int kind, const std::wstring& folder, bool selectFirst, bool quiet, bool switchPage) {
    PendingScan ps;
    ps.kind = kind;
    ps.folder = folder;
    ps.selectFirst = selectFirst;
    ps.quiet = quiet;
    ps.switchPage = switchPage;
    pendingScans_.push_back(std::move(ps));
    MaybeStartNextScan();
    if (window_) window_->Invalidate();
}

void MainContent::MaybeStartNextScan() {
    if (scanJob_ || pendingScans_.empty()) return;
    PendingScan ps = pendingScans_.front();
    pendingScans_.erase(pendingScans_.begin());
    StartScanNow(ps);
}

void MainContent::StartScanNow(const PendingScan& ps) {
    std::vector<std::wstring> roots;
    auto addRoot = [&roots](const std::wstring& p) {
        std::wstring n = NormalizePath(p);
        if (n.empty()) return;
        const std::wstring key = ToLower(n);
        for (const auto& e : roots) {
            if (ToLower(e) == key) return;
        }
        roots.push_back(n);
    };
    if (ps.kind == ScanAddGame) {
        addRoot(ps.folder);
    } else if (ps.kind == ScanLibraryFolder) {
        addRoot(ps.folder);
        for (const auto& sub : ListSubDirectories(ps.folder)) addRoot(sub);
    } else {
        for (const auto& f : libraryFolders_) {
            addRoot(f);
            for (const auto& sub : ListSubDirectories(f)) addRoot(sub);
        }
        for (const auto& g : library_.games) addRoot(g.root);
    }

    auto job = std::make_unique<ScanJob>();
    job->kind = ps.kind;
    job->folder = ps.folder;
    job->selectFirst = ps.selectFirst;
    job->quiet = ps.quiet;
    job->switchPage = ps.switchPage;
    {
        std::lock_guard<std::mutex> lock(job->mutex);
        job->status = L"正在扫描…";
    }
    ScanJob* jp = job.get();
    jp->thread = std::thread([jp, roots]() {
        for (size_t i = 0; i < roots.size(); ++i) {
            if (jp->cancel.load()) break;
            {
                std::lock_guard<std::mutex> lock(jp->mutex);
                jp->status = L"正在扫描：" + PathFileName(roots[i]);
            }
            GameScanResult r = ScanGame(roots[i], &jp->cancel);
            if (r.cancelled) break;
            jp->results.push_back(std::move(r));
        }
        jp->done.store(true);
    });
    scanJob_ = std::move(job);
}

void MainContent::PollScanJob() {
    if (!scanJob_ || !scanJob_->done.load()) return;
    // 先摘下任务再应用结果：应用过程中可能出现模态框/重入 WM_TIMER，
    // 此时 scanJob_ 已为空，防止同一份扫描结果被反复应用并弹出成百上千个对话框。
    std::unique_ptr<ScanJob> job = std::move(scanJob_);
    if (job->thread.joinable()) job->thread.join();
    ApplyScanResults(*job);
    MaybeStartNextScan();
}

void MainContent::AddLibraryFolder(const std::wstring& folder, bool quiet, bool switchPage) {
    std::wstring n = NormalizePath(folder);
    if (!DirectoryExists(n)) {
        if (!quiet && window_) UiWindow::Alert(hwnd_, L"添加库文件夹", L"目录不存在：\n" + n);
        return;
    }
    bool exists = false;
    for (const auto& f : libraryFolders_) {
        if (ToLower(f) == ToLower(n)) {
            exists = true;
            break;
        }
    }
    if (!exists) {
        libraryFolders_.push_back(n);
        SaveAppState();
    }
    EnqueueScan(ScanLibraryFolder, n, true, quiet, switchPage);
}

void MainContent::StartAddGame(const std::wstring& folder) {
    std::wstring n = NormalizePath(folder);
    if (!DirectoryExists(n)) {
        if (window_) UiWindow::Alert(hwnd_, L"添加游戏", L"目录不存在：\n" + n);
        return;
    }
    if (GameEntry* existing = library_.FindByRoot(n)) {
        const std::wstring id = existing->id;
        SwitchPage(Page::Library);
        SelectGame(id);
        if (window_) window_->Invalidate();
        return;
    }
    EnqueueScan(ScanAddGame, n, true, false, true);
}

GameEntry MainContent::EntryFromScan(const GameScanResult& r) {
    GameEntry g;
    g.id = NewGameId();
    std::wstring title = r.title.empty() ? PathFileName(r.root) : r.title;
    g.title = title.empty() ? NormalizePath(r.root) : title;
    g.rawTitle = r.rawTitle;
    g.root = NormalizePath(r.root);
    g.exe = r.exe;
    g.generatedLauncher = r.generatedLauncher;
    g.mainXp3 = r.mainXp3;
    g.engineId = PickEngineId(L"");
    g.tjsEntry = TjsEntryFromScan(r);
    g.saveDir = r.saveDir;
    g.addedAt = NowIso8601Local();
    UpdateIconCache(g, r.iconPath, r.iconCandidates);
    return g;
}

void MainContent::UpdateGameFromScan(GameEntry& g, const GameScanResult& r) {
    if (!g.titleEdited && !r.title.empty()) {
        g.title = r.title;
        g.rawTitle = r.rawTitle;
    }
    g.exe = r.exe;
    g.generatedLauncher = r.generatedLauncher;
    g.mainXp3 = r.mainXp3;
    g.tjsEntry = TjsEntryFromScan(r);
    if (!g.saveDirEdited) g.saveDir = r.saveDir;
    if (g.engineId.empty() || g.engineId == L"krkr2") g.engineId = PickEngineId(g.engineId);
    UpdateIconCache(g, r.iconPath, r.iconCandidates);
}

void MainContent::UpdateIconCache(GameEntry& g, const std::wstring& iconSource,
                                  const std::vector<IconCandidate>& xp3Candidates) {
    if (g.id.empty() || (iconSource.empty() && xp3Candidates.empty())) return;
    EnsureDirectory(IconsDir());
    const std::wstring target = JoinPath(IconsDir(), g.id + L".png");
    if (g.iconCache == target && FileExists(target)) return;
    bool ok = false;
    if (!iconSource.empty()) {
        const std::wstring ext = PathExtension(iconSource);
        if (ext == L".exe") {
            ok = ExtractExeIconToPng(iconSource, target, 64);
        } else if (ext == L".ico" || ext == L".png") {
            SimpleImage img;
            if (DecodeImageFileToBgra(iconSource, &img) && img.width > 0 && img.height > 0) {
                ok = SaveBgraToPngFile(target, img.width, img.height, img.bgra);
            }
        }
    }
    if (!ok && !xp3Candidates.empty()) {
        const bool dark = ComputeDark(settings_);
        SimpleImage best;
        float bestScore = -1.0f;
        bool haveBest = false;
        for (const IconCandidate& candidate : xp3Candidates) {
            if (candidate.data.empty()) continue;
            SimpleImage img;
            if (!DecodeImageBytesToBgra(candidate.data.data(), candidate.data.size(), &img)) continue;
            if (img.width <= 0 || img.height <= 0 || img.bgra.empty()) continue;
            const float score = IconVisibilityOnBackground(img, dark);
            if (score < 0.0f) continue; // 全透明图片不是可用图标
            if (!haveBest || IsClearlyMoreVisibleGameIcon(score, bestScore)) {
                best = std::move(img);
                bestScore = score;
                haveBest = true;
            }
        }
        if (haveBest && NormalizeGameIcon(&best)) {
            ok = SaveBgraToPngFile(target, best.width, best.height, best.bgra);
        }
    }
    if (ok && FileExists(target)) {
        g.iconCache = target;
        iconImages_.erase(target);
    }
}

void MainContent::ApplyScanResults(ScanJob& job) {
    const int kind = job.kind;
    const std::wstring folder = job.folder;
    const bool selectFirst = job.selectFirst;
    const bool quiet = job.quiet;
    const bool switchPage = job.switchPage;
    std::vector<GameScanResult> results = std::move(job.results);

    bool libChanged = false;
    std::wstring firstId;
    int added = 0;
    int recognized = 0;
    for (auto& r : results) {
        if (!IsGameScanResult(r)) continue;
        ++recognized;
        GameEntry* existing = library_.FindByRoot(r.root);
        if (existing) {
            UpdateGameFromScan(*existing, r);
            if (firstId.empty()) firstId = existing->id;
            libChanged = true;
        } else {
            GameEntry g = EntryFromScan(r);
            if (firstId.empty()) firstId = g.id;
            library_.games.push_back(std::move(g));
            ++added;
            libChanged = true;
        }
    }
    bool saveOk = true;
    if (libChanged) {
        lib_.filterDirty = true;
        // 异步扫描完成后的保存失败只在状态栏提示，不弹模态框（否则会和定时器重入形成弹窗风暴）。
        saveOk = SaveLibrary(false);
        EnsureFilterFresh();
    }
    if (selectFirst && !firstId.empty()) {
        if (kind == ScanAddGame) {
            if (switchPage) SwitchPage(Page::Library);
            SelectGame(firstId);
        } else {
            if (switchPage) SwitchPage(Page::Library);
            SelectGame(firstId);
        }
        EnsureSelectedVisible();
    }
    if (recognized == 0 && !quiet && kind != ScanRefreshAll) {
        lib_.status = L"未找到可识别的游戏：" + (folder.empty() ? std::wstring(L"（未知目录）") : folder);
        LogError(lib_.status);
    } else {
        lib_.status = Format(L"已添加 %d 个游戏", added);
    }
    if (!saveOk) {
        lib_.status += L"（保存失败，详见日志）";
    }
    LogInfo(Format(L"扫描完成：%d 个目录，%d 个新游戏", static_cast<int>(results.size()), added));
    if (attached_) {
        LayoutCurrent();
        if (window_) window_->Invalidate();
    }
}

// ============================================================================
// 设置页 / 关于页点击
// ============================================================================

void MainContent::HandleSettingsClick(float x, float y) {
    SettingsPage& sp = settingsPage_;
    if (!sp.viewport.Contains(x, y)) return;
    for (int i = 0; i < 3; ++i) {
        if (sp.themeBtn[i].Contains(x, y)) {
            if (settings_.theme != i) {
                settings_.theme = i;
                SaveSettings();
                ApplyTheme();
            }
            return;
        }
    }
    for (int i = 0; i < 6; ++i) {
        if (sp.swatch[i].Contains(x, y)) {
            const std::wstring hex = kAccentPalette[i];
            if (ToLower(settings_.accentHex) != ToLower(hex)) {
                settings_.accentHex = hex;
                SaveSettings();
                ApplyTheme();
            }
            return;
        }
    }
    if (sp.chkDeps.Contains(x, y)) {
        settings_.checkDepsOnLaunch = !settings_.checkDepsOnLaunch;
        SaveSettings();
        if (window_) window_->Invalidate();
        return;
    }
    if (sp.chkEngine.Contains(x, y)) {
        settings_.checkEngineOnLaunch = !settings_.checkEngineOnLaunch;
        SaveSettings();
        if (window_) window_->Invalidate();
        return;
    }
    if (sp.chkSplash.Contains(x, y)) {
        settings_.launcherShowSplash = !settings_.launcherShowSplash;
        SaveSettings();
        if (window_) window_->Invalidate();
        return;
    }
    if (sp.chkAutoUpdate.Contains(x, y)) {
        settings_.autoCheckUpdates = !settings_.autoCheckUpdates;
        SaveSettings();
        if (window_) window_->Invalidate();
        return;
    }
    if (sp.btnBrowse.Contains(x, y)) {
        std::wstring initDir = PathDirName(Trim(sp.krkrLoad.GetText()));
        if (initDir.empty() || !DirectoryExists(initDir)) initDir = GetExeDir();
        std::wstring out;
        if (PickOpenFile(hwnd_, L"选择 KrkrLoad.exe", L"KrkrLoad.exe|KrkrLoad.exe|所有程序|*.exe", initDir, &out)) {
            const std::wstring n = NormalizePath(out);
            sp.krkrLoad.SetText(n);
            settings_.krkrLoadPath = n;
            SaveSettings();
            RefreshKrkrLoadState();
            if (window_) window_->Invalidate();
        }
        return;
    }
    if (sp.btnClear.Contains(x, y)) {
        sp.krkrLoad.SetText(L"");
        settings_.krkrLoadPath.clear();
        SaveSettings();
        RefreshKrkrLoadState();
        if (window_) window_->Invalidate();
        return;
    }
    if (sp.btnApply.Contains(x, y)) {
        CommitSettingsEdits();
        if (window_) window_->Invalidate();
        return;
    }
    if (sp.btnRegister.Contains(x, y)) {
        RegisterAssociation();
        return;
    }
    if (sp.btnSetDefault.Contains(x, y)) {
        OpenDefaultAppsSettings();
        LogInfo(L"打开系统默认应用设置");
        if (window_) {
            UiWindow::Alert(hwnd_, L"设为默认",
                            L"已打开 Windows 的默认应用设置页面。\n请在「按文件类型指定默认应用」中找到 .xp3 并选择 XP3Tool。");
        }
        return;
    }
    if (sp.btnRefreshAssoc.Contains(x, y)) {
        RefreshAssociation();
        if (window_) window_->Invalidate();
        return;
    }
    if (sp.btnOpenDefaultApps.Contains(x, y)) {
        OpenDefaultAppsSettings();
        return;
    }
    if (sp.btnOpenConfig.Contains(x, y)) {
        OpenInExplorer(SettingsDir(), false);
        return;
    }
    if (sp.btnOpenLogs.Contains(x, y)) {
        OpenInExplorer(LogDir(), false);
        return;
    }
}

void MainContent::RegisterAssociation() {
    const std::wstring xp3Tool = JoinPath(GetExeDir(), L"XP3Tool.exe");
    if (!FileExists(xp3Tool)) {
        if (window_) {
            UiWindow::Alert(hwnd_, L"注册关联",
                            L"未找到 XP3Tool.exe：\n" + xp3Tool + L"\n\n请先构建 Release 版本的 XP3Tool。");
        }
        return;
    }
    std::wstring err;
    const bool ok = RegisterXp3Association(xp3Tool, &err);
    RefreshAssociation();
    if (ok) {
        LogInfo(L"已注册 .xp3 文件关联");
        if (window_) {
            UiWindow::Alert(hwnd_, L"注册关联",
                            L"已注册 .xp3 文件关联。\n可在 Windows 默认应用设置中将其设为默认打开方式。");
        }
    } else {
        LogError(L"注册 .xp3 文件关联失败：" + err);
        if (window_) UiWindow::Alert(hwnd_, L"注册关联", L"注册 .xp3 文件关联失败：\n" + err);
    }
    if (window_) window_->Invalidate();
}

void MainContent::HandleAboutClick(float x, float y) {
    AboutPage& ap = about_;
    if (ap.btnOpenProject.Contains(x, y)) {
        OpenInExplorer(GetExeDir(), false);
        return;
    }
    if (ap.btnOpenData.Contains(x, y)) {
        OpenInExplorer(SettingsDir(), false);
        return;
    }
    if (ap.btnCheckUpdate.Contains(x, y)) {
        if (!ap.checking) StartUpdateCheck();
        return;
    }
    if (ap.hasDownload && ap.btnOpenDownload.Contains(x, y)) {
        if (ap.update.state == UpdateState::Available && IsAllowedReleaseUrl(ap.update.htmlUrl)) {
            if (window_ && UiWindow::Confirm(hwnd_, L"打开下载页",
                                             L"是否在浏览器中打开下载页面？\n\n" + ap.update.htmlUrl)) {
                OpenUrl(ap.update.htmlUrl);
            }
        }
        return;
    }
}

// ============================================================================
// 更新检查（后台线程）
// ============================================================================

void MainContent::StartUpdateCheck() {
    if (updateJob_) return;
    if (ConfiguredUpdateRepo().empty()) {
        about_.checking = false;
        about_.update = UpdateInfo();
        about_.update.state = UpdateState::Unconfigured;
        about_.update.currentVersion = kAppVersion;
        if (page_ == Page::About) LayoutAbout();
        if (window_) window_->Invalidate();
        return;
    }
    about_.checking = true;
    about_.update = UpdateInfo();
    about_.update.state = UpdateState::Checking;
    about_.update.currentVersion = kAppVersion;
    auto job = std::make_unique<UpdateJob>();
    UpdateJob* jp = job.get();
    jp->thread = std::thread([jp]() {
        jp->info = CheckForUpdates(kAppVersion, &jp->cancel);
        jp->done.store(true);
    });
    updateJob_ = std::move(job);
    if (page_ == Page::About) LayoutAbout();
    if (window_) window_->Invalidate();
}

void MainContent::PollUpdateJob() {
    if (!updateJob_ || !updateJob_->done.load()) return;
    if (updateJob_->thread.joinable()) updateJob_->thread.join();
    about_.update = updateJob_->info;
    about_.update.currentVersion = kAppVersion;
    about_.checking = false;
    updateJob_.reset();
    settings_.lastUpdateCheck = NowIso8601Local();
    SaveSettings();
    if (page_ == Page::About) LayoutAbout();
    if (window_) window_->Invalidate();
}

// ============================================================================
// 事件转发
// ============================================================================

void MainContent::OnClick(float x, float y, bool ctrl, bool shift) {
    if (!window_) return;
    for (int i = 0; i < 5; ++i) {
        if (navRects_[i].Contains(x, y)) {
            SwitchPage(static_cast<Page>(i));
            return;
        }
    }
    switch (page_) {
        case Page::Library: HandleLibraryClick(x, y); break;
        case Page::Launcher: HandleLauncherClick(x, y); break;
        case Page::Xp3:
            if (workspace_) workspace_->OnClick(x, y, ctrl, shift);
            break;
        case Page::Settings: HandleSettingsClick(x, y); break;
        case Page::About: HandleAboutClick(x, y); break;
    }
}

void MainContent::OnDoubleClick(float x, float y, bool ctrl, bool shift) {
    if (!window_) return;
    if (page_ == Page::Library) {
        EnsureFilterFresh();
        const int row = HitListRow(x, y);
        if (row >= 0 && row < static_cast<int>(lib_.filtered.size())) {
            const std::wstring id = library_.games[lib_.filtered[row]].id;
            SelectGame(id);
            LaunchSelectedGame();
        }
        return;
    }
    if (page_ == Page::Xp3 && workspace_) workspace_->OnDoubleClick(x, y, ctrl, shift);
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
    if (!window_) return;
    if (page_ == Page::Library) {
        if (lib_.listRect.Contains(x, y)) {
            lib_.scroll -= delta * kRowH * 2.0f;
            ClampLibraryScroll();
            window_->Invalidate();
        }
        return;
    }
    if (page_ == Page::Launcher) {
        BuilderPage& bp = builder_;
        if (bp.hasGame && bp.depListRect.Contains(x, y)) {
            const float contentH = static_cast<float>(bp.deps.size()) * 26.0f + 4.0f;
            const float maxScroll = std::max(0.0f, contentH - bp.depListRect.Height());
            bp.depScroll = std::min(std::max(0.0f, bp.depScroll - delta * 26.0f * 2.0f), maxScroll);
            window_->Invalidate();
        }
        return;
    }
    if (page_ == Page::Settings) {
        SettingsPage& sp = settingsPage_;
        if (sp.viewport.Contains(x, y)) {
            const float viewH = std::max(80.0f, sp.viewport.Height());
            const float maxScroll = std::max(0.0f, sp.contentH - viewH);
            sp.scroll = std::min(std::max(0.0f, sp.scroll - delta * 56.0f), maxScroll);
            LayoutSettings();
            if (window_) window_->Invalidate();
        }
        return;
    }
    if (page_ == Page::Xp3 && workspace_) workspace_->OnWheel(delta, x, y);
}

void MainContent::OnKeyDown(WPARAM vk, bool ctrl, bool shift) {
    if (!window_) return;
    if (ctrl) {
        if (vk >= '1' && vk <= '5') {
            SwitchPage(static_cast<Page>(vk - '1'));
            return;
        }
        if (vk == 'R') {
            RefreshClicked();
            return;
        }
    }
    if (vk == VK_F5) {
        RefreshClicked();
        return;
    }
    if (page_ == Page::Xp3) {
        if (workspace_) workspace_->OnKeyDown(vk, ctrl, shift);
        return;
    }
    if (page_ == Page::Settings &&
        (vk == VK_PRIOR || vk == VK_NEXT || vk == VK_HOME || vk == VK_END || vk == VK_UP || vk == VK_DOWN)) {
        SettingsPage& sp = settingsPage_;
        const float viewH = std::max(80.0f, sp.viewport.Height());
        const float maxScroll = std::max(0.0f, sp.contentH - viewH);
        if (vk == VK_HOME) sp.scroll = 0.0f;
        else if (vk == VK_END) sp.scroll = maxScroll;
        else if (vk == VK_PRIOR) sp.scroll -= viewH * 0.85f;
        else if (vk == VK_NEXT) sp.scroll += viewH * 0.85f;
        else if (vk == VK_UP) sp.scroll -= 48.0f;
        else sp.scroll += 48.0f;
        sp.scroll = std::min(std::max(0.0f, sp.scroll), maxScroll);
        LayoutSettings();
        window_->Invalidate();
    }
    if (page_ == Page::Library && (vk == VK_UP || vk == VK_DOWN)) {
        EnsureFilterFresh();
        if (lib_.filtered.empty()) return;
        int cur = -1;
        for (size_t i = 0; i < lib_.filtered.size(); ++i) {
            if (library_.games[lib_.filtered[i]].id == selectedGameId_) {
                cur = static_cast<int>(i);
                break;
            }
        }
        int next = 0;
        if (cur < 0) {
            next = (vk == VK_DOWN) ? 0 : static_cast<int>(lib_.filtered.size()) - 1;
        } else {
            next = cur + ((vk == VK_DOWN) ? 1 : -1);
            if (next < 0) next = 0;
            if (next >= static_cast<int>(lib_.filtered.size())) next = static_cast<int>(lib_.filtered.size()) - 1;
        }
        SelectGame(library_.games[lib_.filtered[next]].id);
        EnsureSelectedVisible();
        if (window_) window_->Invalidate();
    }
}

void MainContent::OnResize() {
    if (!window_) return;
    LayoutBase();
    if (editsCreated_) LayoutCurrent();
    if (page_ == Page::Xp3 && workspace_) {
        workspace_->SetBounds(Xp3Bounds());
        workspace_->OnResize();
    }
    window_->Invalidate();
}

void MainContent::OnDropFiles(const std::vector<std::wstring>& files) {
    std::wstring xp3;
    for (const auto& f : files) {
        if (DirectoryExists(f)) {
            StartAddGame(f);
        } else if (FileExists(f) && PathExtension(f) == L".xp3") {
            xp3 = f;
        }
    }
    if (!xp3.empty()) OpenXp3File(xp3);
}

void MainContent::OnTimer(UINT_PTR) {
    if (workspace_) workspace_->OnTimer();
    if (!attached_) return;
    PollRunningGames();
    PollScanJob();
    PollBuildJob();
    PollUpdateJob();
    if (page_ == Page::Library && editsCreated_) {
        const std::wstring text = Trim(lib_.search.GetText());
        if (text != lib_.filterText) {
            lib_.filterText = text;
            RebuildFilter(text);
            lib_.filterDirty = false;
            ClampLibraryScroll();
            if (window_) window_->Invalidate();
        }
    }
}

void MainContent::OnThemeChanged() {
    if (settings_.theme == static_cast<int>(ThemeMode::System)) ApplyTheme();
}

void MainContent::OnWindowActive(bool active) {
    if (workspace_) workspace_->SetWindowActive(active);
}

bool MainContent::OnClose() {
    if (buildJob_ && buildJob_->thread.joinable() && !buildJob_->done.load()) {
        const bool yes =
            window_ ? UiWindow::Confirm(hwnd_, L"正在生成启动器", L"启动器仍在生成中，确定要取消并退出吗？") : false;
        if (!yes) return false;
        buildJob_->cancel.store(true);
    }
    JoinBuildThread();
    pendingScans_.clear();
    StopScanAndUpdate();
    if (workspace_ && !workspace_->OnClose()) return false;
    CommitDetailEdits(true);
    CommitSettingsEdits();
    return true;
}

} // namespace

// ============================================================================
// 入口
// ============================================================================

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    try {
        ComScope com;
        LogInit(L"KrkrTool");
        LogInfo(std::wstring(L"KrkrTool 启动，版本 ") + kAppVersion);

        bool alreadyRunning = false;
        const bool singleInstance = AcquireSingleInstance(L"KrkrSuite.KrkrTool", &alreadyRunning);
        if (alreadyRunning) {
            ActivateExistingWindow(kKrkrToolWindowClass);
            if (singleInstance) ReleaseSingleInstance();
            return 0;
        }

        std::wstring startupDir;
        std::wstring startupXp3;
        int argc = 0;
        LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
        if (argv) {
            if (argc > 1 && argv[1] && argv[1][0]) {
                const std::wstring arg = argv[1];
                if (DirectoryExists(arg)) {
                    startupDir = NormalizePath(arg);
                } else if (FileExists(arg) && PathExtension(arg) == L".xp3") {
                    startupXp3 = NormalizePath(arg);
                }
            }
            LocalFree(argv);
        }

        const Settings settings = Settings::Load(nullptr);
        const bool dark = ComputeDark(settings);
        const D2D1_COLOR_F accent = ComputeAccent(settings);

        UiWindow window;
        MainContent content;
        content.SetWindow(&window);
        if (!window.Create(kWindowTitle, 1180, 760, &content, dark, accent, 0, WS_OVERLAPPEDWINDOW, SW_SHOW,
                           kKrkrToolWindowClass)) {
            MessageBoxW(nullptr, L"无法创建 KrkrTool 主窗口。", kWindowTitle, MB_ICONERROR | MB_OK);
            if (singleInstance) ReleaseSingleInstance();
            return 1;
        }
        HICON icon = static_cast<HICON>(LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1), IMAGE_ICON,
                                                   GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON),
                                                   LR_DEFAULTCOLOR));
        if (icon) window.SetIcon(icon, true);
        window.SetMinimumSize(980, 560);
        window.CenterOnScreen();
        // 屏幕工作区小于默认窗口时缩到工作区内，避免首次启动就超出屏幕。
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

        content.Attach(window.Hwnd(), &window, startupDir, startupXp3);

        const int code = UiWindow::RunMessageLoop();
        content.Detach();
        if (singleInstance) ReleaseSingleInstance();
        return code;
    } catch (const std::exception& e) {
        MessageBoxW(nullptr, (std::wstring(L"KrkrTool 发生未处理的错误：\n") + Utf8ToWide(e.what())).c_str(),
                    L"KrkrSuite", MB_ICONERROR | MB_OK);
        return 1;
    } catch (...) {
        MessageBoxW(nullptr, L"KrkrTool 发生未知错误。", L"KrkrSuite", MB_ICONERROR | MB_OK);
        return 1;
    }
}
