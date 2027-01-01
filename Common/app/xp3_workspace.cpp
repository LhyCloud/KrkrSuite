// XP3 工具工作区组件：XP3Tool 窗口与 KrkrTool 的 XP3 工具页共用。
#include "xp3_workspace.h"
#include "association.h"
#include "settings.h"
#include "../core/log.h"
#include "../core/pathutil.h"
#include "../preview/preview.h"
#include "../ui/dialog.h"
#include "../ui/edit.h"
#include "../ui/widgets.h"
#include "../ui/window.h"
#include "../xp3/xp3.h"

#include <mmsystem.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <set>
#include <thread>
#include <unordered_map>

#pragma comment(lib, "winmm.lib")

namespace krkr {
namespace {

constexpr UINT_PTR kTaskTimerId = 0x4B01;
constexpr UINT_PTR kStatusTimerId = 0x4B02;
constexpr size_t kNoIndex = static_cast<size_t>(-1);
constexpr float kToolbarH = 48.0f;
constexpr float kStatusH = 26.0f;
constexpr float kRowH = 26.0f;
constexpr float kTreeRowH = 24.0f;
constexpr float kHexLineH = 18.0f;
constexpr float kEncRowH = 36.0f;
constexpr wchar_t kManualScheme[] = L"__manual__";

enum class TaskKind { None, Open, Create, Extract };
enum class ModalKind { None, NewArchive, Extract, Settings, Encryption };

struct DirNode {
    std::wstring path;
    std::wstring name;
    int parent = -1;
    std::vector<int> children;
    bool expanded = false;
    int depth = 0;
};

struct ListRow {
    bool isDir = false;
    size_t entryIndex = kNoIndex;
    std::wstring dirPath;
    std::wstring name;
    std::wstring display;
    std::wstring type;
    uint64_t size = 0;
    uint64_t packed = 0;
};

struct EditProcInfo {
    void* impl = nullptr;
    WNDPROC old = nullptr;
};

std::unordered_map<HWND, EditProcInfo>& EditProcMap() {
    static auto* map = new std::unordered_map<HWND, EditProcInfo>();
    return *map;
}

int CompareNoCase(const std::wstring& a, const std::wstring& b) {
    const int r = CompareStringOrdinal(a.c_str(), static_cast<int>(a.size()), b.c_str(),
                                       static_cast<int>(b.size()), TRUE);
    return r - CSTR_EQUAL;
}

float QueryWindowScale(HWND hwnd) {
    if (!hwnd) return 1.0f;
    typedef UINT(WINAPI * GetDpiForWindowFn)(HWND);
    static GetDpiForWindowFn fn = reinterpret_cast<GetDpiForWindowFn>(
        reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow")));
    if (fn) {
        const UINT dpi = fn(hwnd);
        if (dpi > 0) return static_cast<float>(dpi) / 96.0f;
    }
    HDC dc = GetDC(hwnd);
    if (dc) {
        const int dpi = GetDeviceCaps(dc, LOGPIXELSX);
        ReleaseDC(hwnd, dc);
        if (dpi > 0) return static_cast<float>(dpi) / 96.0f;
    }
    return 1.0f;
}

void RemoveEditBorder(HWND hwnd) {
    if (!hwnd) return;
    const LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
    if ((style & WS_BORDER) == 0) return;
    SetWindowLongPtrW(hwnd, GWL_STYLE, style & ~static_cast<LONG_PTR>(WS_BORDER));
    SetWindowPos(hwnd, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
}

bool IsImageExtension(const std::wstring& ext) {
    static const wchar_t* kExts[] = {L".png", L".jpg", L".jpeg", L".bmp", L".gif", L".tif",
                                     L".tiff", L".webp", L".ico", L".tlg"};
    for (const wchar_t* e : kExts) {
        if (ext == e) return true;
    }
    return false;
}

bool IsTextExtension(const std::wstring& ext) {
    static const wchar_t* kExts[] = {L".txt", L".ini", L".cfg", L".conf", L".csv", L".json", L".xml",
                                     L".html", L".htm", L".css", L".js", L".ts", L".md", L".log",
                                     L".ks", L".tjs", L".yaml", L".yml"};
    for (const wchar_t* e : kExts) {
        if (ext == e) return true;
    }
    return false;
}

uint64_t PreviewLimitForExtension(const std::wstring& ext) {
    if (IsImageExtension(ext)) return 32ull * 1024ull * 1024ull;
    if (IsTextExtension(ext)) return 16ull * 1024ull * 1024ull;
    return 8ull * 1024ull * 1024ull;
}

std::wstring TypeLabelFor(const std::wstring& path) {
    const std::wstring ext = PathExtension(path);
    if (ext.empty()) return L"文件";
    return ToUpper(ext.substr(1));
}

std::wstring DurationText(double seconds) {
    if (!(seconds > 0.0)) return L"未知";
    const int total = static_cast<int>(seconds);
    const int minutes = total / 60;
    const int sec = total % 60;
    const int tenth = static_cast<int>((seconds - static_cast<double>(total)) * 10.0);
    wchar_t buf[64] = {};
    swprintf_s(buf, L"%d:%02d.%d", minutes, sec, tenth);
    return std::wstring(buf);
}

bool WriteWavFile(const std::wstring& path, const std::vector<uint8_t>& pcm, int channels, int sampleRate) {
    if (path.empty() || channels <= 0 || sampleRate <= 0) return false;
    HANDLE handle = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) return false;
    const uint32_t dataSize = static_cast<uint32_t>(std::min<size_t>(pcm.size(), 0xFFFFFFF0u));
    const uint16_t blockAlign = static_cast<uint16_t>(channels * 2);
    const uint32_t byteRate = static_cast<uint32_t>(sampleRate) * blockAlign;
    uint8_t header[44] = {};
    auto put32 = [&](size_t off, uint32_t v) {
        header[off] = static_cast<uint8_t>(v & 0xFF);
        header[off + 1] = static_cast<uint8_t>((v >> 8) & 0xFF);
        header[off + 2] = static_cast<uint8_t>((v >> 16) & 0xFF);
        header[off + 3] = static_cast<uint8_t>((v >> 24) & 0xFF);
    };
    auto put16 = [&](size_t off, uint16_t v) {
        header[off] = static_cast<uint8_t>(v & 0xFF);
        header[off + 1] = static_cast<uint8_t>((v >> 8) & 0xFF);
    };
    memcpy(header, "RIFF", 4);
    put32(4, 36 + dataSize);
    memcpy(header + 8, "WAVE", 4);
    memcpy(header + 12, "fmt ", 4);
    put32(16, 16);
    put16(20, 1);
    put16(22, static_cast<uint16_t>(channels));
    put32(24, static_cast<uint32_t>(sampleRate));
    put32(28, byteRate);
    put16(32, blockAlign);
    put16(34, 16);
    memcpy(header + 36, "data", 4);
    put32(40, dataSize);
    DWORD written = 0;
    bool ok = WriteFile(handle, header, 44, &written, nullptr) != 0 && written == 44;
    if (ok && dataSize > 0) {
        ok = WriteFile(handle, pcm.data(), dataSize, &written, nullptr) != 0 && written == dataSize;
    }
    CloseHandle(handle);
    return ok;
}

} // namespace

// ---------------------------------------------------------------------------
// Impl
// ---------------------------------------------------------------------------

struct Xp3Workspace::Impl {
    // ---- 宿主与基础状态 ----
    HWND hwnd_ = nullptr;
    Xp3WorkspaceHost host_;
    Settings settings_;
    bool active_ = true;
    bool windowActive_ = true;
    float scale_ = 1.0f;
    Rect bounds_;
    bool boundsOk_ = false;
    bool editDark_ = false;

    // ---- 归档界面状态（不跨线程读取 archive_） ----
    bool haveArchive_ = false;
    std::wstring uiArchivePath_;
    std::wstring uiDetectionState_;
    std::wstring uiProfileName_;
    std::vector<Xp3Candidate> uiCandidates_;
    std::vector<std::wstring> uiWarnings_;
    uint64_t uiArchiveSize_ = 0;
    size_t entriesCount_ = 0;
    size_t totalFiles_ = 0;
    uint64_t totalBytes_ = 0;
    uint64_t openSerial_ = 0;
    Xp3Archive archive_;

    // ---- 目录模型 ----
    std::vector<DirNode> dirNodes_;
    std::unordered_map<std::wstring, int> dirIndex_;
    std::unordered_map<std::wstring, std::vector<size_t>> dirFiles_;
    std::vector<int> treeRows_;
    std::wstring currentDir_;
    std::vector<std::wstring> backStack_;
    std::vector<std::wstring> fwdStack_;
    float treeScroll_ = 0.0f;
    float treeScrollMax_ = 0.0f;

    // ---- 列表 ----
    std::vector<ListRow> rows_;
    std::set<size_t> sel_;
    size_t anchorRow_ = kNoIndex;
    int activeRow_ = -1;
    int sortColumn_ = 0;
    bool sortAsc_ = true;
    // 键盘/鼠标焦点当前所在的自绘区域：只有真正的活动区域才显示焦点框。
    enum class FocusPane { None, Tree, List };
    FocusPane focusPane_ = FocusPane::List;
    float listScroll_ = 0.0f;
    float listScrollMax_ = 0.0f;
    std::wstring search_;

    // ---- 预览 ----
    size_t previewEntry_ = kNoIndex;
    bool previewLoaded_ = false;
    bool previewPending_ = false;
    PreviewResult preview_;
    std::wstring previewName_;
    std::wstring previewRelPath_;
    uint64_t previewUnpacked_ = 0;
    uint64_t previewPacked_ = 0;
    float previewScroll_ = 0.0f;
    float previewScrollMax_ = 0.0f;
    uint64_t previewVersion_ = 0;
    ID2D1Bitmap* previewBitmap_ = nullptr;
    ID2D1RenderTarget* previewBitmapRt_ = nullptr;
    bool audioPlaying_ = false;
    uint64_t audioPlayedSerial_ = 0;
    size_t audioPlayedEntry_ = kNoIndex;
    std::wstring audioTempFile_;
    bool textCacheValid_ = false;
    uint64_t textCacheVersion_ = 0;
    bool textCacheWrap_ = false;
    float textCacheWidth_ = 0.0f;
    std::wstring textCacheText_;
    std::vector<std::wstring> textCacheLines_;
    bool textCacheTruncated_ = false;
    float textCacheLineH_ = 18.0f;
    bool hexCacheValid_ = false;
    uint64_t hexCacheVersion_ = 0;
    int hexCacheBpl_ = 0;
    int hexCacheWidth_ = -1;
    bool hexCacheSplit_ = false;
    std::vector<std::wstring> hexLines_;
    float previewScrollContentH_ = 0.0f;

    // ---- 后台任务 ----
    TaskKind taskKind_ = TaskKind::None;
    std::thread worker_;
    std::atomic<bool> cancel_{false};
    std::atomic<bool> taskFinished_{false};
    std::atomic<int> taskDone_{0};
    std::atomic<int> taskTotal_{0};
    std::mutex taskMutex_;
    bool taskOk_ = false;
    std::wstring taskError_;
    Xp3ExtractSummary taskSummary_;
    Xp3CreateResult taskCreate_;
    std::wstring taskPath_;
    std::wstring taskSource_;
    std::wstring taskOutput_;
    Xp3CreateOptions taskOptions_;
    std::wstring taskExtractDest_;
    Xp3ConflictPolicy taskExtractPolicy_ = Xp3ConflictPolicy::Skip;
    std::vector<const Xp3Entry*> taskExtractEntries_;

    // ---- 状态栏 ----
    std::wstring statusMessage_ = L"就绪";
    bool statusIsError_ = false;
    uint64_t statusErrorUntil_ = 0;

    // ---- 模态 ----
    ModalKind modal_ = ModalKind::None;
    bool modalBusy_ = false;
    std::wstring modalError_;

    // 新建归档
    std::vector<std::wstring> newArchSchemes_;
    std::vector<std::wstring> newArchLabels_;
    int newArchSchemeIdx_ = 0;
    int newArchLevel_ = 6;
    bool newArchCompress_ = true;

    // 解压
    std::vector<size_t> extractIndices_;
    Xp3ConflictPolicy extractPolicy_ = Xp3ConflictPolicy::Skip;
    std::wstring extractRangeText_;

    // 设置
    float settingsScroll_ = 0.0f;
    float settingsContentH_ = 0.0f;
    AssociationStatus assoc_;
    std::wstring settingsMessage_;
    bool settingsMessageIsError_ = false;

    // 加密
    std::wstring encSelectedProfile_;
    std::wstring encProfileCopy_;
    std::wstring encDetectionCopy_;
    std::vector<Xp3Candidate> encCandidatesCopy_;
    bool encShowCandidates_ = false;
    float encScroll_ = 0.0f;

    // ---- 原生控件 ----
    NativeEdit searchEdit_;
    NativeEdit naSourceEditCtl_;
    NativeEdit naOutputEditCtl_;
    NativeEdit naKeyEditCtl_;
    NativeEdit exDestEditCtl_;
    NativeEdit enKeyEditCtl_;

    // ---- 布局矩形 ----
    Rect toolbar_;
    Rect status_;
    Rect body_;
    Rect openBtn_, newBtn_, extractBtn_, encryptBtn_, settingsBtn_;
    Rect treePanel_, centerPanel_, previewPanel_;
    Rect treeHeaderRect_, treeRect_;
    Rect searchRect_, searchEditRect_;
    Rect crumbRowRect_, backBtn_, fwdBtn_, crumbArea_;
    Rect listHeaderRect_, colName_, colSize_, colPacked_, colType_, listRect_;
    Rect previewHeader_, previewContent_;
    Rect statusCancelBtn_;
    Rect emptyOpenBtn_, emptyNewBtn_;
    std::vector<Rect> recentRects_;
    float emptyTitleY_ = 0.0f;
    float emptyRecentLabelY_ = 0.0f;
    float emptyDragY_ = 0.0f;

    Rect modalCard_;
    // 新建归档
    Rect naSourceEdit_, naSourceBrowse_, naOutputEdit_, naOutputBrowse_, naCompressHit_;
    Rect naLevelMinus_, naLevelValue_, naLevelPlus_, naSchemeBtn_, naKeyEdit_, naStart_, naCancel_;
    float naTitleY_ = 0.0f, naSourceLabelY_ = 0.0f, naOutputLabelY_ = 0.0f, naOptionsLabelY_ = 0.0f;
    float naSchemeLabelY_ = 0.0f, naKeyLabelY_ = 0.0f, naErrorY_ = 0.0f;
    // 解压
    Rect exDestEdit_, exDestBrowse_, exSkip_, exOverwrite_, exRename_, exStart_, exCancel_;
    float exTitleY_ = 0.0f, exDestLabelY_ = 0.0f, exRangeY_ = 0.0f, exPolicyLabelY_ = 0.0f;
    float exPolicyDescY_ = 0.0f, exErrorY_ = 0.0f;
    // 设置
    Rect stBody_, stThemeBtn_, stSwatch_[5], stAutoPlayHit_, stWrapHit_, stHexBtn_;
    Rect stAssocRegister_, stAssocDefault_, stAssocRestore_, stAssocRefresh_, stRecentClear_;
    Rect stOpenDir_, stCleanCache_, stDone_;
    std::vector<Rect> stRecentRects_;
    float stAppearanceTitleY_ = 0.0f, stThemeLabelY_ = 0.0f, stAccentLabelY_ = 0.0f, stAccentHexY_ = 0.0f;
    float stPreviewTitleY_ = 0.0f, stAutoPlayY_ = 0.0f, stWrapY_ = 0.0f, stHexLabelY_ = 0.0f;
    float stAssocTitleY_ = 0.0f, stAssocLine1Y_ = 0.0f, stAssocLine2Y_ = 0.0f, stAssocLine3Y_ = 0.0f;
    float stRecentTitleY_ = 0.0f, stRecentEmptyY_ = 0.0f;
    float stOtherTitleY_ = 0.0f, stDataDirY_ = 0.0f, stAboutY_ = 0.0f;
    // 加密
    Rect enBody_, enKeyEdit_, enApply_, enClose_;
    std::vector<Rect> enRowRects_;
    float enTitleY_ = 0.0f, enCurProfileY_ = 0.0f, enCurDetectY_ = 0.0f, enCandLabelY_ = 0.0f;
    float enKeyLabelY_ = 0.0f, enErrorY_ = 0.0f;

    // 面包屑（Paint 中测量后填充，供点击使用）
    std::vector<Rect> crumbRects_;
    std::vector<std::wstring> crumbPaths_;

    // ---- 生命周期 ----
    ~Impl() {
        cancel_.store(true);
        if (worker_.joinable()) worker_.join();
        taskKind_ = TaskKind::None;
        StopAudio();
        DestroyAllEdits();
        ReleasePreviewBitmap();
        if (hwnd_) KillTimer(hwnd_, kTaskTimerId);
        if (hwnd_) KillTimer(hwnd_, kStatusTimerId);
    }

    bool TaskRunning() const { return taskKind_ != TaskKind::None; }

    void Invalidate() {
        if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
    }

    void SetStatus(const std::wstring& message, bool error) {
        statusMessage_ = message;
        statusIsError_ = error;
        statusErrorUntil_ = 0;
        if (hwnd_) KillTimer(hwnd_, kStatusTimerId);
        if (error && !message.empty()) {
            LogWarn(message);
            statusErrorUntil_ = GetTickCount64() + 5000;
            if (hwnd_) SetTimer(hwnd_, kStatusTimerId, 500, nullptr);
        }
        Invalidate();
    }

    // ---- 基本命中/文本工具 ----
    bool CursorIn(Canvas& canvas, const Rect& r) const {
        if (!windowActive_) return false;
        POINT pt{};
        if (!GetCursorPos(&pt)) return false;
        ScreenToClient(hwnd_, &pt);
        const float s = canvas.Scale() > 0.0f ? canvas.Scale() : 1.0f;
        return r.Contains(static_cast<float>(pt.x) / s, static_cast<float>(pt.y) / s);
    }

    std::wstring Elide(Canvas& canvas, const std::wstring& s, float maxWidth, float font, bool bold = false) const {
        if (s.empty()) return s;
        if (maxWidth <= 1.0f) return std::wstring();
        if (canvas.MeasureTextWidth(s, font, bold) <= maxWidth) return s;
        const std::wstring dots = L"…";
        const float dotsW = canvas.MeasureTextWidth(dots, font, bold);
        if (dotsW > maxWidth) return std::wstring();
        size_t lo = 0;
        size_t hi = s.size();
        while (lo < hi) {
            const size_t mid = (lo + hi + 1) / 2;
            const std::wstring candidate = s.substr(0, mid) + dots;
            if (canvas.MeasureTextWidth(candidate, font, bold) <= maxWidth) {
                lo = mid;
            } else {
                hi = mid - 1;
            }
        }
        return s.substr(0, lo) + dots;
    }

    void DrawScrollbar(Canvas& canvas, const Rect& area, float contentH, float viewH, float scroll) {
        if (viewH <= 1.0f || contentH <= viewH + 1.0f) return;
        const float thumbH = std::max(24.0f, viewH * viewH / contentH);
        const float maxScroll = contentH - viewH;
        float t = maxScroll > 0.0f ? scroll / maxScroll : 0.0f;
        if (t < 0.0f) t = 0.0f;
        if (t > 1.0f) t = 1.0f;
        const float y = area.top + (viewH - thumbH) * t;
        const float x = area.right - 5.0f;
        canvas.FillRoundRect(Rect(x, y, x + 4.0f, y + thumbH), 2.0f, canvas.Colors().border);
    }

    // ---- 设置持久化 ----
    void NotifySettingsChanged(bool save) {
        if (save) settings_.Save(nullptr);
        if (host_.onSettingsChanged) host_.onSettingsChanged();
        Invalidate();
    }

    // ---- 最近归档 ----
    void UpdateRecent(const std::wstring& path) {
        const std::wstring norm = NormalizePath(path);
        const std::wstring key = ToLower(norm);
        auto& list = settings_.recentArchives;
        list.erase(std::remove_if(list.begin(), list.end(), [&](const std::wstring& p) {
                       return ToLower(NormalizePath(p)) == key;
                   }),
                   list.end());
        list.insert(list.begin(), norm);
        if (list.size() > 10) list.resize(10);
        settings_.Save(nullptr);
    }

    // ---- 原生控件 ----
    static LRESULT CALLBACK EditSubclassProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    void InstallEditSubclass(HWND hwnd) {
        if (!hwnd) return;
        auto& map = EditProcMap();
        if (map.find(hwnd) != map.end()) return;
        EditProcInfo info;
        info.impl = this;
        info.old = reinterpret_cast<WNDPROC>(GetWindowLongPtrW(hwnd, GWLP_WNDPROC));
        map[hwnd] = info;
        SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&Impl::EditSubclassProc));
    }

    void SyncEditDark(bool dark) {
        if (dark == editDark_) return;
        editDark_ = dark;
        if (searchEdit_.Hwnd()) searchEdit_.SetDark(dark);
        if (naSourceEditCtl_.Hwnd()) naSourceEditCtl_.SetDark(dark);
        if (naOutputEditCtl_.Hwnd()) naOutputEditCtl_.SetDark(dark);
        if (naKeyEditCtl_.Hwnd()) naKeyEditCtl_.SetDark(dark);
        if (exDestEditCtl_.Hwnd()) exDestEditCtl_.SetDark(dark);
        if (enKeyEditCtl_.Hwnd()) enKeyEditCtl_.SetDark(dark);
    }

    void DestroyAllEdits() {
        searchEdit_.Destroy();
        naSourceEditCtl_.Destroy();
        naOutputEditCtl_.Destroy();
        naKeyEditCtl_.Destroy();
        exDestEditCtl_.Destroy();
        enKeyEditCtl_.Destroy();
    }

    void CreateEdit(NativeEdit& edit, const Rect& rect, const std::wstring& text, const std::wstring& placeholder) {
        if (edit.Hwnd()) return;
        if (!hwnd_ || rect.Width() <= 2.0f || rect.Height() <= 2.0f) return;
        edit.Create(hwnd_, rect, scale_, text, false, editDark_, 0);
        if (edit.Hwnd()) {
            RemoveEditBorder(edit.Hwnd());
            if (!placeholder.empty()) edit.SetPlaceholder(placeholder);
            InstallEditSubclass(edit.Hwnd());
            edit.SetDark(editDark_);
        }
    }

    void SyncSearchEdit() {
        const bool show = active_ && boundsOk_ && modal_ == ModalKind::None && haveArchive_ &&
                          taskKind_ != TaskKind::Open;
        if (show) {
            if (!searchEdit_.Hwnd()) {
                CreateEdit(searchEdit_, searchEditRect_, search_, L"搜索文件名…");
            } else {
                searchEdit_.SetRectDip(searchEditRect_, scale_);
                searchEdit_.SetDark(editDark_);
            }
            if (searchEdit_.Hwnd()) searchEdit_.SetVisible(true);
        } else if (searchEdit_.Hwnd()) {
            searchEdit_.Destroy();
        }
    }

    void SyncModalEdits() {
        if (!active_ || !boundsOk_ || modal_ == ModalKind::None) return;
        auto place = [&](NativeEdit& edit, const Rect& rect, const std::wstring& placeholder) {
            if (rect.Width() <= 2.0f || rect.Height() <= 2.0f) {
                if (edit.Hwnd()) edit.SetVisible(false);
                return;
            }
            // 原生编辑框嵌在父窗口绘制的圆角框内，留出 2 DIP 让圆角边框可见。
            const Rect inner = rect.Inset(2.0f);
            CreateEdit(edit, inner, L"", placeholder);
            if (edit.Hwnd()) {
                edit.SetRectDip(inner, scale_);
                edit.SetVisible(true);
                edit.SetDark(editDark_);
            }
        };
        if (modal_ == ModalKind::NewArchive) {
            place(naSourceEditCtl_, naSourceEdit_, L"源目录路径");
            place(naOutputEditCtl_, naOutputEdit_, L"输出 .xp3 文件路径");
            if (IsManualScheme()) {
                place(naKeyEditCtl_, naKeyEdit_, L"十六进制密钥，例如 0123ABCD");
            } else if (naKeyEditCtl_.Hwnd()) {
                naKeyEditCtl_.Destroy();
            }
        } else if (modal_ == ModalKind::Extract) {
            place(exDestEditCtl_, exDestEdit_, L"目标目录路径");
        } else if (modal_ == ModalKind::Encryption) {
            place(enKeyEditCtl_, enKeyEdit_, L"十六进制密钥");
        }
    }

    void ApplyNativeEdits() {
        SyncSearchEdit();
        SyncModalEdits();
    }

    // ---- 检索/筛选 ----
    bool IsManualScheme() const {
        return newArchSchemeIdx_ >= 0 && static_cast<size_t>(newArchSchemeIdx_) < newArchSchemes_.size() &&
               newArchSchemes_[newArchSchemeIdx_] == kManualScheme;
    }

    std::wstring RowKey(const ListRow& r) const {
        if (r.isDir) return L"D" + r.dirPath;
        return L"F" + std::to_wstring(r.entryIndex);
    }

    ListRow MakeFileRow(size_t idx) const {
        ListRow r;
        r.isDir = false;
        r.entryIndex = idx;
        if (idx < entriesCount_) {
            const Xp3Entry& e = archive_.Entries()[idx];
            r.name = PathFileName(e.path);
            r.display = search_.empty() ? r.name : e.path;
            r.size = e.unpackedSize;
            r.packed = e.packedSize;
            r.type = TypeLabelFor(e.path);
        }
        return r;
    }

    void RebuildTreeRows() {
        treeRows_.clear();
        if (dirNodes_.empty()) return;
        treeRows_.push_back(0);
        std::vector<std::pair<int, size_t>> stack;
        stack.push_back({0, 0});
        while (!stack.empty()) {
            auto& top = stack.back();
            const int id = top.first;
            if (!dirNodes_[id].expanded || top.second >= dirNodes_[id].children.size()) {
                stack.pop_back();
                continue;
            }
            const int child = dirNodes_[id].children[top.second++];
            treeRows_.push_back(child);
            stack.push_back({child, 0});
        }
    }

    void BuildArchiveIndex() {
        entriesCount_ = archive_.Entries().size();
        dirNodes_.clear();
        dirIndex_.clear();
        dirFiles_.clear();
        totalFiles_ = 0;
        totalBytes_ = 0;
        DirNode root;
        root.path.clear();
        root.name = L"归档根";
        root.parent = -1;
        root.depth = 0;
        root.expanded = true;
        dirNodes_.push_back(root);
        dirIndex_[L""] = 0;

        auto ensureDirPath = [&](const std::wstring& dirPath) {
            if (dirPath.empty()) return 0;
            std::wstring pref;
            int parent = 0;
            size_t pos = 0;
            while (pos <= dirPath.size()) {
                const size_t slash = dirPath.find(L'/', pos);
                const size_t end = (slash == std::wstring::npos) ? dirPath.size() : slash;
                const std::wstring seg = dirPath.substr(pos, end - pos);
                pos = (slash == std::wstring::npos) ? dirPath.size() + 1 : slash + 1;
                if (seg.empty()) continue;
                pref += seg;
                pref += L'/';
                auto it = dirIndex_.find(pref);
                if (it == dirIndex_.end()) {
                    DirNode node;
                    node.path = pref;
                    node.name = seg;
                    node.parent = parent;
                    node.depth = dirNodes_[parent].depth + 1;
                    const int id = static_cast<int>(dirNodes_.size());
                    dirNodes_.push_back(node);
                    dirIndex_[pref] = id;
                    dirNodes_[parent].children.push_back(id);
                    parent = id;
                } else {
                    parent = it->second;
                }
            }
            return parent;
        };

        const auto& entries = archive_.Entries();
        std::vector<std::wstring> normalizedPaths(entries.size());
        for (size_t i = 0; i < entries.size(); ++i) {
            std::wstring path = entries[i].path;
            for (wchar_t& ch : path) {
                if (ch == L'\\') ch = L'/';
            }
            while (!path.empty() && path.front() == L'/') path.erase(0, 1);
            normalizedPaths[i] = path;
            if (path.empty()) continue;
            if (path.back() == L'/') {
                ensureDirPath(path);
            } else {
                std::wstring dir;
                const size_t slash = path.rfind(L'/');
                if (slash != std::wstring::npos) dir = path.substr(0, slash + 1);
                ensureDirPath(dir);
                dirFiles_[dir].push_back(i);
                ++totalFiles_;
                totalBytes_ += entries[i].unpackedSize;
            }
        }
        for (DirNode& node : dirNodes_) {
            std::sort(node.children.begin(), node.children.end(), [&](int a, int b) {
                return CompareNoCase(dirNodes_[a].name, dirNodes_[b].name) < 0;
            });
        }
        RebuildTreeRows();
        (void)normalizedPaths;
    }

    void RebuildRows(bool preserveSelection) {
        std::vector<std::wstring> oldSelKeys;
        std::wstring oldAnchorKey;
        std::wstring oldActiveKey;
        if (preserveSelection) {
            oldSelKeys.reserve(sel_.size());
            for (size_t idx : sel_) {
                if (idx < rows_.size()) oldSelKeys.push_back(RowKey(rows_[idx]));
            }
            if (anchorRow_ < rows_.size()) oldAnchorKey = RowKey(rows_[anchorRow_]);
            if (activeRow_ >= 0 && static_cast<size_t>(activeRow_) < rows_.size()) {
                oldActiveKey = RowKey(rows_[static_cast<size_t>(activeRow_)]);
            }
        }

        std::vector<ListRow> newRows;
        std::unordered_map<std::wstring, size_t> keyMap;
        auto append = [&](ListRow row) {
            const size_t idx = newRows.size();
            keyMap.emplace(RowKey(row), idx);
            newRows.push_back(std::move(row));
        };
        auto fileLess = [&](const ListRow& a, const ListRow& b) {
            int c = 0;
            switch (sortColumn_) {
            case 1: c = (a.size < b.size) ? -1 : (a.size > b.size ? 1 : 0); break;
            case 2: c = (a.packed < b.packed) ? -1 : (a.packed > b.packed ? 1 : 0); break;
            case 3: c = CompareNoCase(a.type, b.type); break;
            default: c = CompareNoCase(a.name, b.name); break;
            }
            if (c == 0) c = CompareNoCase(a.name, b.name);
            if (c == 0) c = (a.entryIndex < b.entryIndex) ? -1 : (a.entryIndex > b.entryIndex ? 1 : 0);
            return sortAsc_ ? (c < 0) : (c > 0);
        };

        if (!search_.empty()) {
            std::vector<ListRow> files;
            const auto& entries = archive_.Entries();
            for (size_t i = 0; i < entries.size() && i < entriesCount_; ++i) {
                std::wstring path = entries[i].path;
                if (!path.empty() && path.back() == L'/') continue;
                if (ContainsCaseInsensitive(path, search_)) files.push_back(MakeFileRow(i));
            }
            std::stable_sort(files.begin(), files.end(), fileLess);
            for (ListRow& r : files) append(std::move(r));
        } else {
            auto dit = dirIndex_.find(currentDir_);
            if (dit == dirIndex_.end()) {
                currentDir_.clear();
                dit = dirIndex_.find(L"");
            }
            if (dit != dirIndex_.end() && dit->second >= 0 && static_cast<size_t>(dit->second) < dirNodes_.size()) {
                const int nodeId = dit->second;
                std::vector<ListRow> dirs;
                for (int cid : dirNodes_[nodeId].children) {
                    if (cid < 0 || static_cast<size_t>(cid) >= dirNodes_.size()) continue;
                    ListRow r;
                    r.isDir = true;
                    r.entryIndex = kNoIndex;
                    r.dirPath = dirNodes_[cid].path;
                    r.name = dirNodes_[cid].name;
                    r.display = r.name;
                    r.type = L"文件夹";
                    dirs.push_back(std::move(r));
                }
                std::sort(dirs.begin(), dirs.end(), [](const ListRow& a, const ListRow& b) {
                    return CompareNoCase(a.name, b.name) < 0;
                });
                for (ListRow& r : dirs) append(std::move(r));
                auto fit = dirFiles_.find(currentDir_);
                if (fit != dirFiles_.end()) {
                    std::vector<ListRow> files;
                    for (size_t idx : fit->second) {
                        if (idx < entriesCount_) files.push_back(MakeFileRow(idx));
                    }
                    std::stable_sort(files.begin(), files.end(), fileLess);
                    for (ListRow& r : files) append(std::move(r));
                }
            }
        }

        rows_ = std::move(newRows);
        sel_.clear();
        anchorRow_ = kNoIndex;
        activeRow_ = -1;
        if (preserveSelection) {
            for (const std::wstring& key : oldSelKeys) {
                auto it = keyMap.find(key);
                if (it != keyMap.end()) sel_.insert(it->second);
            }
            if (!oldAnchorKey.empty()) {
                auto it = keyMap.find(oldAnchorKey);
                if (it != keyMap.end()) anchorRow_ = it->second;
            }
            if (!oldActiveKey.empty()) {
                auto it = keyMap.find(oldActiveKey);
                if (it != keyMap.end()) activeRow_ = static_cast<int>(it->second);
            }
        }
    }

    // ---- 预览 ----
    void ReleasePreviewBitmap() {
        if (previewBitmap_) {
            previewBitmap_->Release();
            previewBitmap_ = nullptr;
        }
        previewBitmapRt_ = nullptr;
    }

    void StopAudio() {
        if (audioPlaying_ || !audioTempFile_.empty()) {
            PlaySoundW(nullptr, nullptr, 0);
        }
        audioPlaying_ = false;
        audioPlayedSerial_ = 0;
        audioPlayedEntry_ = kNoIndex;
        if (!audioTempFile_.empty()) {
            DeleteFileW(audioTempFile_.c_str());
            audioTempFile_.clear();
        }
    }

    void ResetPreviewData() {
        ReleasePreviewBitmap();
        preview_ = PreviewResult();
        previewLoaded_ = false;
        previewScroll_ = 0.0f;
        previewScrollMax_ = 0.0f;
        ++previewVersion_;
        textCacheValid_ = false;
        hexCacheValid_ = false;
        textCacheLines_.clear();
        textCacheText_.clear();
        hexLines_.clear();
    }

    void ClearPreview() {
        StopAudio();
        ResetPreviewData();
        previewEntry_ = kNoIndex;
        previewName_.clear();
        previewRelPath_.clear();
        previewUnpacked_ = 0;
        previewPacked_ = 0;
        previewPending_ = false;
    }

    void ClearSelectionAndPreview() {
        sel_.clear();
        anchorRow_ = kNoIndex;
        activeRow_ = -1;
        ClearPreview();
    }

    void TryAutoPlayAudio() {
        if (!settings_.autoPlayAudio) return;
        if (preview_.kind != PreviewKind::Audio) return;
        const PreviewAudioInfo& a = preview_.audio;
        if (!a.wavPcm || a.pcm.empty() || a.channels <= 0 || a.sampleRate <= 0) return;
        if (audioPlaying_ && audioPlayedSerial_ == openSerial_ && audioPlayedEntry_ == previewEntry_) return;
        StopAudio();
        if (previewEntry_ == kNoIndex) return;
        const std::wstring dir = PreviewTempDir();
        if (dir.empty() || !EnsureDirectory(dir)) return;
        const std::wstring file =
            JoinPath(dir, L"preview-" + std::to_wstring(GetCurrentProcessId()) + L".wav");
        if (!WriteWavFile(file, a.pcm, a.channels, a.sampleRate)) return;
        audioTempFile_ = file;
        if (PlaySoundW(file.c_str(), nullptr, SND_FILENAME | SND_ASYNC | SND_NODEFAULT)) {
            audioPlaying_ = true;
            audioPlayedSerial_ = openSerial_;
            audioPlayedEntry_ = previewEntry_;
        } else {
            DeleteFileW(file.c_str());
            audioTempFile_.clear();
        }
    }

    void LoadPreview() {
        previewPending_ = false;
        ResetPreviewData();
        if (previewEntry_ == kNoIndex) return;
        if (!active_ || TaskRunning() || !haveArchive_ || !archive_.IsOpen()) {
            if (active_) previewPending_ = true;
            return;
        }
        const auto& entries = archive_.Entries();
        if (previewEntry_ >= entries.size()) {
            previewEntry_ = kNoIndex;
            return;
        }
        const Xp3Entry& e = entries[previewEntry_];
        if (e.path.empty() || e.path.back() == L'/') {
            previewEntry_ = kNoIndex;
            return;
        }
        previewName_ = PathFileName(e.path);
        previewRelPath_ = e.path;
        previewUnpacked_ = e.unpackedSize;
        previewPacked_ = e.packedSize;
        const std::wstring ext = PathExtension(e.path);
        const uint64_t limit = PreviewLimitForExtension(ext);
        if (e.unpackedSize > limit) {
            preview_.kind = PreviewKind::Unsupported;
            preview_.info = L"文件过大，无法预览（" + FormatSize(e.unpackedSize) + L"，预览上限 " +
                            FormatSize(limit) + L"）";
            preview_.fullSize = e.unpackedSize;
            previewLoaded_ = true;
            ++previewVersion_;
        } else {
            std::vector<uint8_t> data;
            std::wstring err;
            if (!archive_.ReadEntry(e, data, limit, &err)) {
                preview_.kind = PreviewKind::Unsupported;
                preview_.error = err.empty() ? L"读取失败" : err;
                preview_.fullSize = e.unpackedSize;
            } else {
                preview_ = DecodePreview(data, previewName_, e.unpackedSize);
                if (preview_.fullSize == 0) preview_.fullSize = e.unpackedSize;
            }
            previewLoaded_ = true;
            ++previewVersion_;
        }
        TryAutoPlayAudio();
    }

    void SetPreviewEntry(size_t idx, bool force = false) {
        if (idx == previewEntry_ && previewLoaded_ && !force) return;
        if (idx == previewEntry_ && idx == kNoIndex) return;
        ClearPreview();
        previewEntry_ = idx;
        if (idx == kNoIndex) return;
        if (TaskRunning() || !active_) {
            previewPending_ = true;
            return;
        }
        LoadPreview();
    }

    void RefreshPendingPreview() {
        if (previewPending_ && !TaskRunning() && active_ && previewEntry_ != kNoIndex) {
            previewPending_ = false;
            LoadPreview();
        }
    }

    // ---- 导航 ----
    void NavigateTo(const std::wstring& dir, bool pushHistory) {
        if (taskKind_ == TaskKind::Open) return;
        if (!haveArchive_) return;
        if (dirIndex_.find(dir) == dirIndex_.end()) return;
        if (pushHistory && dir != currentDir_) {
            if (backStack_.size() >= 50) backStack_.erase(backStack_.begin());
            backStack_.push_back(currentDir_);
            fwdStack_.clear();
        }
        currentDir_ = dir;
        listScroll_ = 0.0f;
        ClearSelectionAndPreview();
        RebuildRows(false);
        Layout();
        ApplyNativeEdits();
        Invalidate();
    }

    void GoBack() {
        if (backStack_.empty() || taskKind_ == TaskKind::Open) return;
        if (fwdStack_.size() >= 50) fwdStack_.erase(fwdStack_.begin());
        fwdStack_.push_back(currentDir_);
        currentDir_ = backStack_.back();
        backStack_.pop_back();
        if (dirIndex_.find(currentDir_) == dirIndex_.end()) currentDir_.clear();
        listScroll_ = 0.0f;
        ClearSelectionAndPreview();
        RebuildRows(false);
        Layout();
        ApplyNativeEdits();
        Invalidate();
    }

    void GoForward() {
        if (fwdStack_.empty() || taskKind_ == TaskKind::Open) return;
        if (backStack_.size() >= 50) backStack_.erase(backStack_.begin());
        backStack_.push_back(currentDir_);
        currentDir_ = fwdStack_.back();
        fwdStack_.pop_back();
        if (dirIndex_.find(currentDir_) == dirIndex_.end()) currentDir_.clear();
        listScroll_ = 0.0f;
        ClearSelectionAndPreview();
        RebuildRows(false);
        Layout();
        ApplyNativeEdits();
        Invalidate();
    }

    // ---- 搜索 ----
    void OnSearchChanged(const std::wstring& text) {
        if (text == search_) return;
        search_ = text;
        listScroll_ = 0.0f;
        ClearSelectionAndPreview();
        RebuildRows(false);
        Layout();
        ApplyNativeEdits();
        Invalidate();
    }

    void SyncSearchFromEdit() {
        if (!searchEdit_.Hwnd()) return;
        const std::wstring text = searchEdit_.GetText();
        if (text != search_) OnSearchChanged(text);
    }

    void HandleSearchEscape() {
        if (!search_.empty()) {
            search_.clear();
            if (searchEdit_.Hwnd()) searchEdit_.SetText(L"");
            ClearSelectionAndPreview();
            RebuildRows(false);
            Layout();
            ApplyNativeEdits();
            Invalidate();
        } else if (!sel_.empty()) {
            ClearSelectionAndPreview();
            Invalidate();
        }
    }

    // ---- 布局 ----
    void LayoutEmptyState() {
        recentRects_.clear();
        const float cx = body_.left + body_.Width() * 0.5f;
        size_t count = std::min<size_t>(settings_.recentArchives.size(), 10);
        const float totalH = 50.0f + 36.0f + 26.0f + 22.0f + static_cast<float>(count) * 34.0f + 40.0f;
        float y = body_.top + std::max(12.0f, (body_.Height() - totalH) * 0.5f - 10.0f);
        emptyTitleY_ = y;
        y += 50.0f;
        emptyOpenBtn_ = Rect(cx - 150.0f, y, cx - 10.0f, y + 36.0f);
        emptyNewBtn_ = Rect(cx + 10.0f, y, cx + 150.0f, y + 36.0f);
        y += 36.0f + 26.0f;
        emptyRecentLabelY_ = y;
        y += 22.0f;
        for (size_t i = 0; i < count; ++i) {
            recentRects_.push_back(Rect(cx - 240.0f, y, cx + 240.0f, y + 30.0f));
            y += 34.0f;
        }
        emptyDragY_ = y + 10.0f;
    }

    void LayoutNewArchive() {
        const float cx = bounds_.left + bounds_.Width() * 0.5f;
        const float cardW = std::min(600.0f, bounds_.Width() - 24.0f);
        const float x = cx - cardW * 0.5f;
        const float lw = cardW - 48.0f;
        const float lx = x + 24.0f;
        auto pass = [&](float top) {
            float y = top + 18.0f;
            naTitleY_ = y;
            y += 38.0f;
            naSourceLabelY_ = y;
            y += 22.0f;
            naSourceEdit_ = Rect(lx, y, lx + lw - 88.0f, y + 30.0f);
            naSourceBrowse_ = Rect(lx + lw - 80.0f, y, lx + lw, y + 30.0f);
            y += 44.0f;
            naOutputLabelY_ = y;
            y += 22.0f;
            naOutputEdit_ = Rect(lx, y, lx + lw - 88.0f, y + 30.0f);
            naOutputBrowse_ = Rect(lx + lw - 80.0f, y, lx + lw, y + 30.0f);
            y += 44.0f;
            naOptionsLabelY_ = y;
            y += 22.0f;
            naCompressHit_ = Rect(lx - 4.0f, y, lx + 200.0f, y + 26.0f);
            naLevelMinus_ = Rect(lx + lw - 100.0f, y, lx + lw - 72.0f, y + 28.0f);
            naLevelValue_ = Rect(lx + lw - 68.0f, y, lx + lw - 34.0f, y + 28.0f);
            naLevelPlus_ = Rect(lx + lw - 30.0f, y, lx + lw, y + 28.0f);
            y += 40.0f;
            naSchemeLabelY_ = y;
            y += 22.0f;
            naSchemeBtn_ = Rect(lx, y, lx + lw, y + 30.0f);
            y += 42.0f;
            if (IsManualScheme()) {
                naKeyLabelY_ = y;
                y += 22.0f;
                naKeyEdit_ = Rect(lx, y, lx + lw, y + 30.0f);
                y += 42.0f;
            } else {
                naKeyLabelY_ = 0.0f;
                naKeyEdit_ = Rect();
            }
            naErrorY_ = y;
            y += 26.0f;
            naCancel_ = Rect(lx + lw - 190.0f, y, lx + lw - 100.0f, y + 32.0f);
            naStart_ = Rect(lx + lw - 90.0f, y, lx + lw, y + 32.0f);
            y += 32.0f + 18.0f;
            return y;
        };
        const float need = pass(0.0f);
        float top = bounds_.top + std::max(8.0f, (bounds_.Height() - need) * 0.5f);
        if (need > bounds_.Height() - 16.0f) top = bounds_.top + 8.0f;
        pass(top);
        modalCard_ = Rect(x, top, x + cardW, top + need);
    }

    void LayoutExtract() {
        const float cx = bounds_.left + bounds_.Width() * 0.5f;
        const float cardW = std::min(560.0f, bounds_.Width() - 24.0f);
        const float x = cx - cardW * 0.5f;
        const float lw = cardW - 48.0f;
        const float lx = x + 24.0f;
        auto pass = [&](float top) {
            float y = top + 18.0f;
            exTitleY_ = y;
            y += 38.0f;
            exDestLabelY_ = y;
            y += 22.0f;
            exDestEdit_ = Rect(lx, y, lx + lw - 88.0f, y + 30.0f);
            exDestBrowse_ = Rect(lx + lw - 80.0f, y, lx + lw, y + 30.0f);
            y += 44.0f;
            exRangeY_ = y;
            y += 26.0f;
            exPolicyLabelY_ = y;
            y += 22.0f;
            exSkip_ = Rect(lx, y, lx + 112.0f, y + 30.0f);
            exOverwrite_ = Rect(lx + 120.0f, y, lx + 232.0f, y + 30.0f);
            exRename_ = Rect(lx + 240.0f, y, lx + 352.0f, y + 30.0f);
            y += 40.0f;
            exPolicyDescY_ = y;
            y += 44.0f;
            exErrorY_ = y;
            y += 24.0f;
            exCancel_ = Rect(lx + lw - 190.0f, y, lx + lw - 100.0f, y + 32.0f);
            exStart_ = Rect(lx + lw - 90.0f, y, lx + lw, y + 32.0f);
            y += 32.0f + 18.0f;
            return y;
        };
        const float need = pass(0.0f);
        float top = bounds_.top + std::max(8.0f, (bounds_.Height() - need) * 0.5f);
        if (need > bounds_.Height() - 16.0f) top = bounds_.top + 8.0f;
        pass(top);
        modalCard_ = Rect(x, top, x + cardW, top + need);
    }

    void LayoutSettings() {
        const float cx = bounds_.left + bounds_.Width() * 0.5f;
        const float cardW = std::min(640.0f, bounds_.Width() - 24.0f);
        float cardH = std::min(680.0f, bounds_.Height() - 24.0f);
        if (cardH < 280.0f) cardH = std::max(220.0f, bounds_.Height() - 16.0f);
        const float x = cx - cardW * 0.5f;
        float top = bounds_.top + (bounds_.Height() - cardH) * 0.5f;
        if (top < bounds_.top) top = bounds_.top;
        modalCard_ = Rect(x, top, x + cardW, top + cardH);
        stBody_ = Rect(x + 20.0f, top + 56.0f, x + cardW - 20.0f, top + cardH - 56.0f);
        stDone_ = Rect(x + cardW - 20.0f - 84.0f, top + cardH - 20.0f - 32.0f, x + cardW - 20.0f,
                       top + cardH - 20.0f);
        const float bx = x + 24.0f;
        const float bw = cardW - 48.0f;

        auto pass = [&](float scroll) {
            float y = stBody_.top - scroll;
            stAppearanceTitleY_ = y;
            y += 30.0f;
            stThemeLabelY_ = y + 6.0f;
            stThemeBtn_ = Rect(bx + 140.0f, y, bx + 140.0f + 170.0f, y + 30.0f);
            y += 40.0f;
            stAccentLabelY_ = y + 6.0f;
            for (int i = 0; i < 5; ++i) {
                stSwatch_[i] = Rect(bx + 140.0f + static_cast<float>(i) * 36.0f, y,
                                    bx + 140.0f + static_cast<float>(i) * 36.0f + 28.0f, y + 28.0f);
            }
            stAccentHexY_ = y + 6.0f;
            y += 40.0f;
            y += 8.0f;
            stPreviewTitleY_ = y;
            y += 30.0f;
            stAutoPlayHit_ = Rect(bx - 4.0f, y, bx + 240.0f, y + 24.0f);
            stAutoPlayY_ = y + 2.0f;
            y += 30.0f;
            stWrapHit_ = Rect(bx - 4.0f, y, bx + 240.0f, y + 24.0f);
            stWrapY_ = y + 2.0f;
            y += 30.0f;
            stHexLabelY_ = y + 4.0f;
            stHexBtn_ = Rect(bx + 170.0f, y, bx + 170.0f + 110.0f, y + 28.0f);
            y += 36.0f;
            y += 8.0f;
            stAssocTitleY_ = y;
            y += 30.0f;
            stAssocLine1Y_ = y;
            y += 20.0f;
            stAssocLine2Y_ = y;
            y += 20.0f;
            stAssocLine3Y_ = y;
            y += 26.0f;
            stAssocRegister_ = Rect(bx, y, bx + 196.0f, y + 30.0f);
            stAssocDefault_ = Rect(bx + 204.0f, y, bx + 204.0f + 180.0f, y + 30.0f);
            stAssocRefresh_ = Rect(bx + 392.0f, y, bx + 392.0f + 76.0f, y + 30.0f);
            y += 36.0f;
            stAssocRestore_ = Rect(bx, y, bx + 196.0f, y + 30.0f);
            y += 36.0f + 10.0f;
            stRecentTitleY_ = y;
            y += 30.0f;
            stRecentRects_.clear();
            const size_t count = std::min<size_t>(settings_.recentArchives.size(), 10);
            if (count == 0) {
                stRecentEmptyY_ = y;
                y += 24.0f;
            } else {
                stRecentEmptyY_ = 0.0f;
                for (size_t i = 0; i < count; ++i) {
                    stRecentRects_.push_back(Rect(bx, y, bx + bw, y + 22.0f));
                    y += 24.0f;
                }
            }
            stRecentClear_ = Rect(bx, y, bx + 120.0f, y + 28.0f);
            y += 34.0f + 8.0f;
            stOtherTitleY_ = y;
            y += 30.0f;
            stDataDirY_ = y;
            y += 24.0f;
            stOpenDir_ = Rect(bx, y, bx + 126.0f, y + 30.0f);
            stCleanCache_ = Rect(bx + 134.0f, y, bx + 134.0f + 126.0f, y + 30.0f);
            y += 36.0f;
            stAboutY_ = y;
            y += 24.0f;
            y += 8.0f;
            return y - (stBody_.top - scroll);
        };
        settingsContentH_ = pass(settingsScroll_);
        const float maxScroll = std::max(0.0f, settingsContentH_ - stBody_.Height());
        if (settingsScroll_ > maxScroll) {
            settingsScroll_ = maxScroll;
            settingsContentH_ = pass(settingsScroll_);
        } else if (settingsScroll_ < 0.0f) {
            settingsScroll_ = 0.0f;
            settingsContentH_ = pass(0.0f);
        }
    }

    void LayoutEncryption() {
        const float cx = bounds_.left + bounds_.Width() * 0.5f;
        const float cardW = std::min(600.0f, bounds_.Width() - 24.0f);
        float cardH = std::min(540.0f, bounds_.Height() - 24.0f);
        if (cardH < 280.0f) cardH = std::max(220.0f, bounds_.Height() - 16.0f);
        const float x = cx - cardW * 0.5f;
        float top = bounds_.top + (bounds_.Height() - cardH) * 0.5f;
        if (top < bounds_.top) top = bounds_.top;
        modalCard_ = Rect(x, top, x + cardW, top + cardH);
        const float bx = x + 24.0f;
        const float bw = cardW - 48.0f;
        enTitleY_ = top + 18.0f;
        enCurProfileY_ = top + 64.0f;
        enCurDetectY_ = enCurProfileY_ + 20.0f;
        enCandLabelY_ = enCurDetectY_ + 24.0f;
        const float closeY = top + cardH - 20.0f - 32.0f;
        enClose_ = Rect(x + cardW - 24.0f - 90.0f, closeY, x + cardW - 24.0f, closeY + 32.0f);
        const float keyY = closeY - 14.0f - 30.0f;
        enKeyEdit_ = Rect(bx, keyY, bx + bw - 100.0f, keyY + 30.0f);
        enApply_ = Rect(bx + bw - 92.0f, keyY, bx + bw, keyY + 30.0f);
        enKeyLabelY_ = keyY - 22.0f;
        enErrorY_ = enKeyLabelY_ - 24.0f;
        enBody_ = Rect(bx, enCandLabelY_ + 22.0f, bx + bw, enErrorY_ - 6.0f);
        if (enBody_.bottom < enBody_.top + 40.0f) enBody_.bottom = enBody_.top + 40.0f;

        enRowRects_.clear();
        if (encShowCandidates_) {
            for (size_t i = 0; i < encCandidatesCopy_.size(); ++i) {
                const float ry = enBody_.top + static_cast<float>(i) * kEncRowH - encScroll_;
                enRowRects_.push_back(Rect(enBody_.left, ry, enBody_.right, ry + kEncRowH));
            }
            const float contentH = static_cast<float>(encCandidatesCopy_.size()) * kEncRowH;
            const float maxScroll = std::max(0.0f, contentH - enBody_.Height());
            if (encScroll_ > maxScroll) encScroll_ = maxScroll;
            if (encScroll_ < 0.0f) encScroll_ = 0.0f;
        } else {
            encScroll_ = 0.0f;
        }
    }

    void LayoutModal() {
        modalCard_ = Rect();
        if (modal_ == ModalKind::NewArchive) {
            LayoutNewArchive();
        } else if (modal_ == ModalKind::Extract) {
            LayoutExtract();
        } else if (modal_ == ModalKind::Settings) {
            LayoutSettings();
        } else if (modal_ == ModalKind::Encryption) {
            LayoutEncryption();
        }
    }

    void Layout() {
        boundsOk_ = bounds_.Width() >= 200.0f && bounds_.Height() >= 150.0f;
        if (!boundsOk_) return;
        modalCard_ = Rect();
        toolbar_ = Rect(bounds_.left, bounds_.top, bounds_.right, bounds_.top + kToolbarH);
        status_ = Rect(bounds_.left, bounds_.bottom - kStatusH, bounds_.right, bounds_.bottom);
        body_ = Rect(bounds_.left, toolbar_.bottom, bounds_.right, status_.top);
        const float by = toolbar_.top + (kToolbarH - 30.0f) * 0.5f;
        float bx = toolbar_.left + 12.0f;
        openBtn_ = Rect(bx, by, bx + 92.0f, by + 30.0f);
        bx += 100.0f;
        newBtn_ = Rect(bx, by, bx + 92.0f, by + 30.0f);
        bx += 100.0f;
        extractBtn_ = Rect(bx, by, bx + 92.0f, by + 30.0f);
        bx += 100.0f;
        encryptBtn_ = Rect(bx, by, bx + 84.0f, by + 30.0f);
        settingsBtn_ = Rect(toolbar_.right - 12.0f - 72.0f, by, toolbar_.right - 12.0f, by + 30.0f);

        if (body_.Height() <= 0.0f || body_.Width() <= 0.0f) {
            LayoutEmptyState();
            LayoutModal();
            return;
        }
        const float W = body_.Width();
        float leftW = 240.0f;
        float prevW = 340.0f;
        if (W < 1100.0f) {
            leftW = 220.0f;
            prevW = std::max(260.0f, W * 0.34f);
        }
        if (W < 900.0f) {
            leftW = 190.0f;
            prevW = std::max(250.0f, W * 0.34f);
        }
        if (W < 760.0f) {
            leftW = 160.0f;
            prevW = std::max(210.0f, W * 0.32f);
        }
        const float sepW = 1.0f;
        if (leftW + prevW + 180.0f + 2.0f * sepW > W) {
            const float avail = std::max(0.0f, W - 2.0f * sepW - 180.0f);
            const float total = leftW + prevW;
            if (total > 0.0f) {
                prevW = std::max(120.0f, avail * (prevW / total));
                leftW = std::max(100.0f, avail - prevW);
            }
        }
        float centerW = W - leftW - prevW - 2.0f * sepW;
        if (centerW < 120.0f) {
            centerW = std::max(80.0f, W - leftW - prevW - 2.0f * sepW);
        }
        treePanel_ = Rect(body_.left, body_.top, body_.left + leftW, body_.bottom);
        centerPanel_ = Rect(treePanel_.right + sepW, body_.top, treePanel_.right + sepW + centerW, body_.bottom);
        previewPanel_ = Rect(centerPanel_.right + sepW, body_.top, body_.right, body_.bottom);

        treeHeaderRect_ = Rect(treePanel_.left + 8.0f, treePanel_.top + 8.0f, treePanel_.right - 8.0f,
                               treePanel_.top + 32.0f);
        treeRect_ = Rect(treePanel_.left, treeHeaderRect_.bottom + 2.0f, treePanel_.right,
                         treePanel_.bottom - 6.0f);
        treeScrollMax_ = std::max(0.0f, static_cast<float>(treeRows_.size()) * kTreeRowH - treeRect_.Height());
        if (treeScroll_ > treeScrollMax_) treeScroll_ = treeScrollMax_;
        if (treeScroll_ < 0.0f) treeScroll_ = 0.0f;

        const float sTop = centerPanel_.top + 8.0f;
        searchRect_ = Rect(centerPanel_.left + 12.0f, sTop, centerPanel_.right - 12.0f, sTop + 32.0f);
        searchEditRect_ = searchRect_.Inset(2.0f);
        crumbRowRect_ = Rect(centerPanel_.left + 8.0f, searchRect_.bottom + 6.0f,
                             centerPanel_.right - 8.0f, searchRect_.bottom + 6.0f + 30.0f);
        float crx = crumbRowRect_.left + 2.0f;
        backBtn_ = Rect(crx, crumbRowRect_.top + 2.0f, crx + 26.0f, crumbRowRect_.top + 28.0f);
        crx += 30.0f;
        fwdBtn_ = Rect(crx, crumbRowRect_.top + 2.0f, crx + 26.0f, crumbRowRect_.top + 28.0f);
        crx += 34.0f;
        crumbArea_ = Rect(crx, crumbRowRect_.top, crumbRowRect_.right, crumbRowRect_.bottom);
        listHeaderRect_ = Rect(centerPanel_.left + 8.0f, crumbRowRect_.bottom + 4.0f,
                               centerPanel_.right - 8.0f, crumbRowRect_.bottom + 4.0f + 28.0f);
        const float hw = listHeaderRect_.Width();
        const float typeW = (hw >= 420.0f) ? 64.0f : 0.0f;
        const float sizeW = (hw >= 360.0f) ? 78.0f : 60.0f;
        colType_ = Rect(listHeaderRect_.right - typeW, listHeaderRect_.top, listHeaderRect_.right,
                        listHeaderRect_.bottom);
        colPacked_ = Rect(colType_.left - sizeW, listHeaderRect_.top, colType_.left, listHeaderRect_.bottom);
        colSize_ = Rect(colPacked_.left - sizeW, listHeaderRect_.top, colPacked_.left, listHeaderRect_.bottom);
        colName_ = Rect(listHeaderRect_.left, listHeaderRect_.top, colSize_.left, listHeaderRect_.bottom);
        listRect_ = Rect(centerPanel_.left + 8.0f, listHeaderRect_.bottom + 2.0f,
                         centerPanel_.right - 8.0f, centerPanel_.bottom - 6.0f);
        listScrollMax_ = std::max(0.0f, static_cast<float>(rows_.size()) * kRowH - listRect_.Height());
        if (listScroll_ > listScrollMax_) listScroll_ = listScrollMax_;
        if (listScroll_ < 0.0f) listScroll_ = 0.0f;

        previewHeader_ = Rect(previewPanel_.left + 12.0f, previewPanel_.top + 6.0f,
                              previewPanel_.right - 12.0f, previewPanel_.top + 64.0f);
        previewContent_ = Rect(previewPanel_.left + 12.0f, previewPanel_.top + 64.0f,
                               previewPanel_.right - 12.0f, previewPanel_.bottom - 8.0f);

        statusCancelBtn_ = Rect(status_.right - 12.0f - 60.0f, status_.top + 2.0f, status_.right - 12.0f,
                                status_.bottom - 2.0f);
        LayoutEmptyState();
        LayoutModal();
    }

    // ---- 输入事件 ----
    void SetFocusPane(FocusPane pane) {
        if (focusPane_ == pane) return;
        focusPane_ = pane;
        Invalidate();
    }

    void HandleTreeClick(float x, float y) {
        if (!treeRect_.Contains(x, y)) return;
        const int idx = static_cast<int>(std::floor((y - treeRect_.top + treeScroll_) / kTreeRowH));
        if (idx < 0 || static_cast<size_t>(idx) >= treeRows_.size()) return;
        const int nodeId = treeRows_[static_cast<size_t>(idx)];
        if (nodeId < 0 || static_cast<size_t>(nodeId) >= dirNodes_.size()) return;
        DirNode& node = dirNodes_[nodeId];
        const float indent = 8.0f + static_cast<float>(node.depth) * 14.0f;
        const float ax = treeRect_.left + 4.0f + indent;
        SetFocusPane(FocusPane::Tree);
        SetFocus(hwnd_);
        if (x >= ax - 4.0f && x <= ax + 16.0f && !node.children.empty()) {
            node.expanded = !node.expanded;
            RebuildTreeRows();
            Layout();
            ApplyNativeEdits();
            Invalidate();
        } else {
            NavigateTo(node.path, true);
        }
    }

    void HandleListClick(float x, float y, bool ctrl, bool shift) {
        (void)x;
        if (!listRect_.Contains(x, y)) return;
        SetFocusPane(FocusPane::List);
        SetFocus(hwnd_);
        const int idx = static_cast<int>(std::floor((y - listRect_.top + listScroll_) / kRowH));
        if (idx < 0 || static_cast<size_t>(idx) >= rows_.size()) {
            ClearSelectionAndPreview();
            Invalidate();
            return;
        }
        const size_t rowIdx = static_cast<size_t>(idx);
        if (shift && anchorRow_ != kNoIndex && anchorRow_ < rows_.size()) {
            sel_.clear();
            const size_t a = std::min(anchorRow_, rowIdx);
            const size_t b = std::max(anchorRow_, rowIdx);
            for (size_t i = a; i <= b; ++i) sel_.insert(i);
            activeRow_ = idx;
        } else if (ctrl) {
            if (sel_.count(rowIdx)) {
                sel_.erase(rowIdx);
            } else {
                sel_.insert(rowIdx);
            }
            anchorRow_ = rowIdx;
            activeRow_ = idx;
        } else {
            sel_.clear();
            sel_.insert(rowIdx);
            anchorRow_ = rowIdx;
            activeRow_ = idx;
        }
        const ListRow& row = rows_[rowIdx];
        if (row.isDir) {
            SetPreviewEntry(kNoIndex);
        } else if (sel_.count(rowIdx) == 0) {
            bool anyFileSelected = false;
            for (size_t selectedIdx : sel_) {
                if (selectedIdx < rows_.size() && !rows_[selectedIdx].isDir) {
                    anyFileSelected = true;
                    break;
                }
            }
            if (!anyFileSelected) SetPreviewEntry(kNoIndex);
        } else {
            SetPreviewEntry(row.entryIndex);
        }
        Invalidate();
    }

    void HandleToolbarClick(float x, float y) {
        if (TaskRunning()) return;
        if (openBtn_.Contains(x, y)) {
            DoOpenDialog();
        } else if (newBtn_.Contains(x, y)) {
            OpenModal(ModalKind::NewArchive);
        } else if (extractBtn_.Contains(x, y)) {
            if (!haveArchive_) {
                SetStatus(L"请先打开归档", true);
                return;
            }
            OpenModal(ModalKind::Extract);
        } else if (encryptBtn_.Contains(x, y)) {
            if (!haveArchive_) {
                SetStatus(L"请先打开归档", true);
                return;
            }
            OpenModal(ModalKind::Encryption);
        } else if (settingsBtn_.Contains(x, y)) {
            OpenModal(ModalKind::Settings);
        }
    }

    void DoOpenDialog() {
        if (TaskRunning()) return;
        std::wstring initial;
        if (haveArchive_) {
            initial = PathDirName(uiArchivePath_);
        } else if (!settings_.recentArchives.empty()) {
            initial = PathDirName(settings_.recentArchives.front());
        }
        std::wstring path;
        if (PickOpenFile(hwnd_, L"打开 XP3 归档", L"XP3 归档 (*.xp3)|*.xp3|所有文件 (*.*)|*.*", initial, &path)) {
            if (!path.empty()) OpenArchive(path);
        }
    }

    void OnClick(float x, float y, bool ctrl, bool shift) {
        if (!active_ || !boundsOk_) return;
        SetFocusPane(FocusPane::None);
        if (modal_ != ModalKind::None) {
            ModalClick(x, y, ctrl, shift);
            return;
        }
        if (toolbar_.Contains(x, y)) {
            HandleToolbarClick(x, y);
            return;
        }
        if (status_.Contains(x, y)) {
            if (TaskRunning() && taskKind_ != TaskKind::Open && statusCancelBtn_.Contains(x, y)) RequestCancel();
            return;
        }
        if (taskKind_ == TaskKind::Open) return;
        if (body_.Contains(x, y)) {
            if (!haveArchive_) {
                if (TaskRunning()) return;
                if (emptyOpenBtn_.Contains(x, y)) {
                    DoOpenDialog();
                    return;
                }
                if (emptyNewBtn_.Contains(x, y)) {
                    OpenModal(ModalKind::NewArchive);
                    return;
                }
                for (size_t i = 0; i < recentRects_.size() && i < settings_.recentArchives.size(); ++i) {
                    if (recentRects_[i].Contains(x, y)) {
                        OpenArchive(settings_.recentArchives[i]);
                        return;
                    }
                }
                return;
            }
            if (treePanel_.Contains(x, y)) {
                HandleTreeClick(x, y);
                return;
            }
            if (centerPanel_.Contains(x, y)) {
                if (backBtn_.Contains(x, y)) {
                    GoBack();
                    return;
                }
                if (fwdBtn_.Contains(x, y)) {
                    GoForward();
                    return;
                }
                for (size_t i = 0; i < crumbRects_.size() && i < crumbPaths_.size(); ++i) {
                    if (crumbRects_[i].Contains(x, y)) {
                        NavigateTo(crumbPaths_[i], true);
                        return;
                    }
                }
                if (listHeaderRect_.Contains(x, y)) {
                    int col = -1;
                    if (colName_.Contains(x, y)) col = 0;
                    else if (colSize_.Contains(x, y)) col = 1;
                    else if (colPacked_.Contains(x, y)) col = 2;
                    else if (colType_.Contains(x, y)) col = 3;
                    if (col >= 0) {
                        if (sortColumn_ == col) {
                            sortAsc_ = !sortAsc_;
                        } else {
                            sortColumn_ = col;
                            sortAsc_ = true;
                        }
                        RebuildRows(true);
                        Layout();
                        Invalidate();
                    }
                    return;
                }
                if (listRect_.Contains(x, y)) {
                    HandleListClick(x, y, ctrl, shift);
                    return;
                }
            }
            if (previewPanel_.Contains(x, y)) {
                SetFocus(hwnd_);
                return;
            }
        }
    }

    void OnDoubleClick(float x, float y) {
        if (!active_ || !boundsOk_) return;
        if (modal_ != ModalKind::None) return;
        if (taskKind_ == TaskKind::Open) return;
        if (!haveArchive_) return;
        if (listRect_.Contains(x, y)) {
            SetFocusPane(FocusPane::List);
            const int idx = static_cast<int>(std::floor((y - listRect_.top + listScroll_) / kRowH));
            if (idx < 0 || static_cast<size_t>(idx) >= rows_.size()) return;
            const ListRow& row = rows_[static_cast<size_t>(idx)];
            if (row.isDir) {
                NavigateTo(row.dirPath, true);
            } else {
                SetPreviewEntry(row.entryIndex, false);
            }
        } else if (treeRect_.Contains(x, y)) {
            const int idx = static_cast<int>(std::floor((y - treeRect_.top + treeScroll_) / kTreeRowH));
            if (idx < 0 || static_cast<size_t>(idx) >= treeRows_.size()) return;
            const int nodeId = treeRows_[static_cast<size_t>(idx)];
            if (nodeId >= 0 && static_cast<size_t>(nodeId) < dirNodes_.size()) {
                if (dirNodes_[static_cast<size_t>(nodeId)].children.empty()) {
                    NavigateTo(dirNodes_[static_cast<size_t>(nodeId)].path, true);
                } else {
                    NavigateTo(dirNodes_[static_cast<size_t>(nodeId)].path, true);
                }
            }
        }
    }

    void OnKeyDown(WPARAM vk, bool ctrl, bool shift) {
        if (!active_) return;
        if (modal_ != ModalKind::None) {
            if (vk == VK_ESCAPE) {
                CloseModal();
            } else if (vk == VK_RETURN) {
                ConfirmModal();
            }
            return;
        }
        if (vk == VK_ESCAPE) {
            if (!sel_.empty()) {
                ClearSelectionAndPreview();
                Invalidate();
                return;
            }
            if (!search_.empty()) {
                search_.clear();
                if (searchEdit_.Hwnd()) searchEdit_.SetText(L"");
                ClearSelectionAndPreview();
                RebuildRows(false);
                Layout();
                ApplyNativeEdits();
                Invalidate();
            }
            return;
        }
        if (vk == 'A' && ctrl) {
            if (haveArchive_ && taskKind_ != TaskKind::Open) {
                SetFocusPane(FocusPane::List);
                sel_.clear();
                for (size_t i = 0; i < rows_.size(); ++i) sel_.insert(i);
                anchorRow_ = rows_.empty() ? kNoIndex : 0;
                activeRow_ = rows_.empty() ? -1 : 0;
                Invalidate();
            }
            return;
        }
        if (!haveArchive_ || taskKind_ == TaskKind::Open) return;
        if (vk == VK_UP || vk == VK_DOWN || vk == VK_HOME || vk == VK_END) {
            if (rows_.empty()) return;
                SetFocusPane(FocusPane::List);
            size_t newRow = 0;
            if (vk == VK_HOME) {
                newRow = 0;
            } else if (vk == VK_END) {
                newRow = rows_.size() - 1;
            } else {
                int cur = activeRow_;
                if (cur < 0) cur = (vk == VK_DOWN) ? -1 : static_cast<int>(rows_.size());
                int nxt = cur + (vk == VK_DOWN ? 1 : -1);
                if (nxt < 0) nxt = 0;
                if (nxt >= static_cast<int>(rows_.size())) nxt = static_cast<int>(rows_.size()) - 1;
                newRow = static_cast<size_t>(nxt);
            }
            if (shift && anchorRow_ != kNoIndex) {
                sel_.clear();
                const size_t a = std::min(anchorRow_, newRow);
                const size_t b = std::max(anchorRow_, newRow);
                for (size_t i = a; i <= b; ++i) sel_.insert(i);
            } else {
                sel_.clear();
                sel_.insert(newRow);
                anchorRow_ = newRow;
            }
            activeRow_ = static_cast<int>(newRow);
            const ListRow& row = rows_[newRow];
            if (row.isDir) {
                SetPreviewEntry(kNoIndex);
            } else {
                SetPreviewEntry(row.entryIndex);
            }
            const float rowTop = static_cast<float>(newRow) * kRowH;
            const float rowBottom = rowTop + kRowH;
            if (rowTop < listScroll_) listScroll_ = rowTop;
            if (rowBottom > listScroll_ + listRect_.Height()) listScroll_ = rowBottom - listRect_.Height();
            listScrollMax_ = std::max(0.0f, static_cast<float>(rows_.size()) * kRowH - listRect_.Height());
            if (listScroll_ > listScrollMax_) listScroll_ = listScrollMax_;
            if (listScroll_ < 0.0f) listScroll_ = 0.0f;
            Invalidate();
            return;
        }
        if (vk == VK_RETURN) {
            if (activeRow_ >= 0 && static_cast<size_t>(activeRow_) < rows_.size()) {
                const ListRow& row = rows_[static_cast<size_t>(activeRow_)];
                if (row.isDir) {
                    NavigateTo(row.dirPath, true);
                } else {
                    SetPreviewEntry(row.entryIndex, true);
                }
            }
        }
    }

    void OnWheel(float delta, float x, float y) {
        if (!active_ || !boundsOk_) return;
        if (modal_ != ModalKind::None) {
            if (modal_ == ModalKind::Settings) {
                settingsScroll_ = std::max(0.0f, settingsScroll_ - delta * 60.0f);
                Layout();
                Invalidate();
            } else if (modal_ == ModalKind::Encryption) {
                encScroll_ = std::max(0.0f, encScroll_ - delta * 60.0f);
                Layout();
                Invalidate();
            }
            return;
        }
        if (!haveArchive_ || taskKind_ == TaskKind::Open) return;
        if (treeRect_.Contains(x, y)) {
            treeScroll_ = std::max(0.0f, treeScroll_ - delta * kTreeRowH * 2.5f);
            treeScrollMax_ = std::max(0.0f, static_cast<float>(treeRows_.size()) * kTreeRowH - treeRect_.Height());
            if (treeScroll_ > treeScrollMax_) treeScroll_ = treeScrollMax_;
            Invalidate();
        } else if (listRect_.Contains(x, y) || listHeaderRect_.Contains(x, y) ||
                   crumbRowRect_.Contains(x, y) || searchRect_.Contains(x, y)) {
            listScroll_ = std::max(0.0f, listScroll_ - delta * kRowH * 3.0f);
            listScrollMax_ = std::max(0.0f, static_cast<float>(rows_.size()) * kRowH - listRect_.Height());
            if (listScroll_ > listScrollMax_) listScroll_ = listScrollMax_;
            Invalidate();
        } else if (previewPanel_.Contains(x, y)) {
            previewScroll_ = std::max(0.0f, previewScroll_ - delta * 54.0f);
            if (previewScroll_ > previewScrollMax_) previewScroll_ = previewScrollMax_;
            Invalidate();
        }
    }

    void OnResize() {
        if (hwnd_) {
            const float q = QueryWindowScale(hwnd_);
            if (q > 0.0f) scale_ = q;
        }
        Layout();
        ApplyNativeEdits();
    }

    void SetActive(bool active) {
        if (active_ == active) return;
        active_ = active;
        if (!active) {
            StopAudio();
            modal_ = ModalKind::None;
            modalBusy_ = false;
            modalError_.clear();
            DestroyAllEdits();
            Layout();
        } else {
            Layout();
            ApplyNativeEdits();
            RefreshPendingPreview();
            Invalidate();
        }
    }

    void SetWindowActive(bool active) {
        if (windowActive_ == active) return;
        windowActive_ = active;
        Invalidate();
    }

    // ---- 任务 ----
    void RequestCancel() {
        if (taskKind_ == TaskKind::Create || taskKind_ == TaskKind::Extract) {
            cancel_.store(true);
            SetStatus(L"正在取消…", false);
        }
    }

    void RunWorker() {
        const TaskKind kind = taskKind_;
        bool ok = false;
        std::wstring err;
        Xp3ExtractSummary summary;
        Xp3CreateResult create;
        auto progress = [this](size_t done, size_t total, const std::wstring&) {
            const int d = done > 2000000000u ? 2000000000 : static_cast<int>(done);
            const int t = total > 2000000000u ? 2000000000 : static_cast<int>(total);
            taskDone_.store(d);
            taskTotal_.store(t);
            if (host_.requestRepaint) host_.requestRepaint();
        };
        if (kind == TaskKind::Open) {
            // 空方案名表示自动识别（"auto" 不是注册表里的方案名）。
            ok = archive_.Open(taskPath_, L"", &err);
        } else if (kind == TaskKind::Create) {
            ok = CreateXp3FromDirectory(taskSource_, taskOutput_, taskOptions_, &create, progress, &cancel_, &err);
        } else if (kind == TaskKind::Extract) {
            if (!archive_.IsOpen()) {
                err = L"归档未打开";
            } else {
                ok = ExtractEntries(archive_, taskExtractEntries_, taskExtractDest_, taskExtractPolicy_, &summary,
                                    progress, &cancel_, &err);
            }
        }
        {
            std::lock_guard<std::mutex> lock(taskMutex_);
            taskOk_ = ok;
            taskError_ = err;
            taskSummary_ = summary;
            taskCreate_ = create;
        }
        taskFinished_.store(true);
        if (host_.requestRepaint) host_.requestRepaint();
    }

    void StartTask(TaskKind kind) {
        taskKind_ = kind;
        cancel_.store(false);
        taskFinished_.store(false);
        taskDone_.store(0);
        taskTotal_.store(0);
        {
            std::lock_guard<std::mutex> lock(taskMutex_);
            taskOk_ = false;
            taskError_.clear();
            taskSummary_ = Xp3ExtractSummary();
            taskCreate_ = Xp3CreateResult();
        }
        worker_ = std::thread([this]() { RunWorker(); });
        if (hwnd_) SetTimer(hwnd_, kTaskTimerId, 100, nullptr);
        Layout();
        ApplyNativeEdits();
        Invalidate();
    }

    void ResetArchiveUI(bool clearTitle) {
        archive_.Close();
        haveArchive_ = false;
        uiArchivePath_.clear();
        uiDetectionState_.clear();
        uiProfileName_.clear();
        uiCandidates_.clear();
        uiWarnings_.clear();
        uiArchiveSize_ = 0;
        entriesCount_ = 0;
        totalFiles_ = 0;
        totalBytes_ = 0;
        dirNodes_.clear();
        dirIndex_.clear();
        dirFiles_.clear();
        treeRows_.clear();
        rows_.clear();
        sel_.clear();
        anchorRow_ = kNoIndex;
        activeRow_ = -1;
        currentDir_.clear();
        backStack_.clear();
        fwdStack_.clear();
        search_.clear();
        if (searchEdit_.Hwnd()) searchEdit_.SetText(L"");
        listScroll_ = 0.0f;
        treeScroll_ = 0.0f;
        previewPending_ = false;
        ClearPreview();
        if (clearTitle && host_.onTitleChanged) host_.onTitleChanged(L"");
    }

    void FinishOpen(bool ok, const std::wstring& error) {
        StopAudio();
        ClearPreview();
        ++openSerial_;
        if (ok) {
            haveArchive_ = true;
            uiArchivePath_ = taskPath_;
            uiProfileName_ = archive_.ProfileName();
            uiDetectionState_ = archive_.DetectionState();
            uiCandidates_ = archive_.Candidates();
            uiWarnings_ = archive_.Warnings();
            uiArchiveSize_ = archive_.ArchiveFileSize();
            currentDir_.clear();
            backStack_.clear();
            fwdStack_.clear();
            listScroll_ = 0.0f;
            treeScroll_ = 0.0f;
            search_.clear();
            if (searchEdit_.Hwnd()) searchEdit_.SetText(L"");
            sel_.clear();
            anchorRow_ = kNoIndex;
            activeRow_ = -1;
            BuildArchiveIndex();
            RebuildRows(false);
            UpdateRecent(uiArchivePath_);
            if (host_.onTitleChanged) host_.onTitleChanged(PathFileName(uiArchivePath_));
            std::wstring msg = L"已打开：" + PathFileName(uiArchivePath_) + L"（" +
                               std::to_wstring(totalFiles_) + L" 个文件）";
            const bool ambiguous = uiDetectionState_.find(L"未知") != std::wstring::npos;
            if (uiCandidates_.size() > 1 || ambiguous) {
                msg += L" · 检测到可能的加密方案：";
                for (size_t i = 0; i < uiCandidates_.size() && i < 3; ++i) {
                    if (i > 0) msg += L"、";
                    msg += uiCandidates_[i].profile + L"(" + std::to_wstring(uiCandidates_[i].score) + L")";
                }
            }
            if (!uiWarnings_.empty()) {
                msg += L" · 警告 " + std::to_wstring(uiWarnings_.size()) + L" 条";
            }
            SetStatus(msg, false);
        } else {
            ResetArchiveUI(true);
            const std::wstring msg = L"打开失败：" + (error.empty() ? L"未知错误" : error);
            SetStatus(msg, true);
            if (active_) UiWindow::Alert(hwnd_, L"KrkrSuite", msg);
        }
        previewPending_ = false;
        Layout();
        ApplyNativeEdits();
        Invalidate();
    }

    void FinishCreate(bool ok, const std::wstring& error, const Xp3CreateResult& create) {
        const bool cancelled = cancel_.load() && !ok;
        if (ok) {
            std::wstring msg = L"已创建：" + taskOutput_ + L"（" + std::to_wstring(create.files) + L" 个文件，" +
                               FormatSize(create.archiveBytes) + L"）";
            if (!create.skipped.empty()) msg += L" · 跳过 " + std::to_wstring(create.skipped.size()) + L" 项";
            SetStatus(msg, false);
        } else if (cancelled) {
            SetStatus(L"已取消创建", false);
        } else {
            const std::wstring msg = L"创建失败：" + (error.empty() ? L"未知错误" : error);
            SetStatus(msg, true);
            if (active_) UiWindow::Alert(hwnd_, L"KrkrSuite", msg);
        }
    }

    void FinishExtract(bool ok, const std::wstring& error, const Xp3ExtractSummary& summary) {
        const bool cancelled = cancel_.load() && !ok;
        std::wstring base = L"成功 " + std::to_wstring(summary.ok) + L" 个，跳过 " +
                            std::to_wstring(summary.skipped) + L" 个，失败 " +
                            std::to_wstring(summary.failed) + L" 个";
        if (summary.renamed > 0) base += L"（重命名 " + std::to_wstring(summary.renamed) + L"）";
        if (ok) {
            if (summary.failed > 0) {
                const std::wstring msg = L"解压部分失败：" + base;
                SetStatus(msg, true);
                if (active_) {
                    std::wstring detail = msg;
                    for (size_t i = 0; i < summary.errors.size() && i < 5; ++i) detail += L"\n" + summary.errors[i];
                    UiWindow::Alert(hwnd_, L"KrkrSuite", detail);
                }
            } else {
                SetStatus(L"解压完成：" + base, false);
            }
        } else if (cancelled) {
            SetStatus(L"已取消解压：" + base, false);
        } else {
            const std::wstring msg = L"解压失败：" + (error.empty() ? L"未知错误" : error);
            SetStatus(msg, true);
            if (active_) UiWindow::Alert(hwnd_, L"KrkrSuite", msg);
        }
    }

    void PollTask() {
        if (taskKind_ == TaskKind::None) return;
        if (!taskFinished_.load()) return;
        if (worker_.joinable()) worker_.join();
        const TaskKind kind = taskKind_;
        bool ok = false;
        std::wstring err;
        Xp3ExtractSummary summary;
        Xp3CreateResult create;
        {
            std::lock_guard<std::mutex> lock(taskMutex_);
            ok = taskOk_;
            err = taskError_;
            summary = taskSummary_;
            create = taskCreate_;
        }
        taskKind_ = TaskKind::None;
        if (hwnd_) KillTimer(hwnd_, kTaskTimerId);
        if (kind == TaskKind::Open) {
            FinishOpen(ok, err);
        } else if (kind == TaskKind::Create) {
            FinishCreate(ok, err, create);
        } else if (kind == TaskKind::Extract) {
            FinishExtract(ok, err, summary);
        }
        RefreshPendingPreview();
        Layout();
        ApplyNativeEdits();
        Invalidate();
    }

    void OnTimer() {
        if (taskKind_ != TaskKind::None) {
            if (taskFinished_.load()) {
                PollTask();
            } else if (active_) {
                Invalidate();
            }
        }
        if (statusIsError_ && statusErrorUntil_ != 0 && GetTickCount64() >= statusErrorUntil_) {
            statusIsError_ = false;
            statusErrorUntil_ = 0;
            if (hwnd_) KillTimer(hwnd_, kStatusTimerId);
            statusMessage_ = TaskRunning() ? std::wstring() : std::wstring(L"就绪");
            Invalidate();
        }
    }

    void OpenArchive(std::wstring path) {
        if (path.empty()) return;
        if (TaskRunning()) {
            SetStatus(L"有任务正在执行，请稍候", true);
            return;
        }
        path = NormalizePath(path);
        if (!FileExists(path)) {
            const std::wstring msg = L"文件不存在：" + path;
            SetStatus(msg, true);
            if (active_) UiWindow::Alert(hwnd_, L"KrkrSuite", L"无法打开归档：\n" + msg);
            return;
        }
        StopAudio();
        taskPath_ = path;
        StartTask(TaskKind::Open);
    }

    void OnDropFiles(const std::vector<std::wstring>& files) {
        if (!active_) return;
        if (TaskRunning()) {
            SetStatus(L"有任务正在执行，请稍候", true);
            return;
        }
        for (const std::wstring& f : files) {
            if (PathExtension(f) == L".xp3") {
                OpenArchive(f);
                return;
            }
        }
        SetStatus(L"请拖入 XP3 归档文件", true);
    }

    bool OnClose() {
        const bool busy = TaskRunning() || worker_.joinable();
        if (busy) {
            const bool finished = taskFinished_.load();
            if (!finished) {
                if (!active_) {
                    cancel_.store(true);
                    if (worker_.joinable()) worker_.join();
                    taskKind_ = TaskKind::None;
                    if (hwnd_) KillTimer(hwnd_, kTaskTimerId);
                    StopAudio();
                    DestroyAllEdits();
                    return true;
                }
                if (!UiWindow::Confirm(hwnd_, L"KrkrSuite", L"有任务正在执行，是否取消并退出？")) return false;
            }
            cancel_.store(true);
            if (worker_.joinable()) worker_.join();
            taskKind_ = TaskKind::None;
            if (hwnd_) KillTimer(hwnd_, kTaskTimerId);
        }
        StopAudio();
        DestroyAllEdits();
        return true;
    }

    // ---- 模态：打开/关闭 ----
    void RefreshEncryptionCopies() {
        encProfileCopy_ = haveArchive_ ? uiProfileName_ : L"";
        encDetectionCopy_ = haveArchive_ ? uiDetectionState_ : L"";
        encCandidatesCopy_ = haveArchive_ ? uiCandidates_ : std::vector<Xp3Candidate>();
        encShowCandidates_ = haveArchive_ && ToLower(encProfileCopy_) != L"none" && !encCandidatesCopy_.empty();
    }

    void PrepareNewArchiveForm() {
        newArchLevel_ = 6;
        newArchCompress_ = true;
        newArchSchemes_.clear();
        newArchLabels_.clear();
        Xp3ProfileRegistry& reg = Xp3ProfileRegistry::Instance();
        const std::vector<Xp3Profile>& profiles = reg.Profiles();
        for (const Xp3Profile& p : profiles) {
            std::shared_ptr<IXp3Cipher> cipher = reg.Find(p.name);
            if (!cipher || !cipher->CanEncrypt()) continue;
            const bool isNone = ToLower(p.name) == L"none";
            newArchSchemes_.push_back(p.name);
            newArchLabels_.push_back(isNone ? L"无加密" : p.name);
        }
        if (std::find(newArchSchemes_.begin(), newArchSchemes_.end(), L"none") == newArchSchemes_.end()) {
            newArchSchemes_.insert(newArchSchemes_.begin(), L"none");
            newArchLabels_.insert(newArchLabels_.begin(), L"无加密");
        }
        newArchSchemes_.push_back(kManualScheme);
        newArchLabels_.push_back(L"手动输入密钥（十六进制）");
        newArchSchemeIdx_ = 0;
        for (size_t i = 0; i < newArchSchemes_.size(); ++i) {
            if (newArchSchemes_[i] == L"none") {
                newArchSchemeIdx_ = static_cast<int>(i);
                break;
            }
        }
    }

    void PrepareExtractForm() {
        extractPolicy_ = Xp3ConflictPolicy::Skip;
        extractIndices_.clear();
        std::vector<size_t> selectedFiles;
        size_t selectedCount = 0;
        if (haveArchive_) {
            for (size_t rowIdx : sel_) {
                if (rowIdx >= rows_.size()) continue;
                const ListRow& r = rows_[rowIdx];
                if (r.isDir) continue;
                selectedFiles.push_back(r.entryIndex);
                ++selectedCount;
            }
        }
        if (selectedCount > 0) {
            extractIndices_ = std::move(selectedFiles);
            extractRangeText_ = L"将解压选中的 " + std::to_wstring(selectedCount) + L" 个条目";
        } else {
            const auto& entries = archive_.Entries();
            for (size_t i = 0; i < entries.size(); ++i) {
                if (!entries[i].path.empty() && entries[i].path.back() == L'/') continue;
                extractIndices_.push_back(i);
            }
            extractRangeText_ = L"全部 " + std::to_wstring(extractIndices_.size()) + L" 个条目";
        }
        if (extractIndices_.empty()) {
            modalError_ = L"没有可解压的文件";
        }
    }

    void PrepareEncryptionForm() {
        encSelectedProfile_.clear();
        encScroll_ = 0.0f;
        RefreshEncryptionCopies();
    }

    void FocusModalFirstField() {
        if (modal_ == ModalKind::NewArchive) {
            if (naSourceEditCtl_.Hwnd()) naSourceEditCtl_.Focus();
            else SetFocus(hwnd_);
        } else if (modal_ == ModalKind::Extract) {
            if (exDestEditCtl_.Hwnd()) exDestEditCtl_.Focus();
            else SetFocus(hwnd_);
        } else if (modal_ == ModalKind::Encryption) {
            if (enKeyEditCtl_.Hwnd()) enKeyEditCtl_.Focus();
            else SetFocus(hwnd_);
        } else {
            SetFocus(hwnd_);
        }
    }

    void OpenModal(ModalKind kind) {
        if (!active_ || TaskRunning() || !boundsOk_) return;
        modal_ = kind;
        modalBusy_ = false;
        modalError_.clear();
        settingsMessage_.clear();
        settingsMessageIsError_ = false;
        if (kind == ModalKind::NewArchive) {
            PrepareNewArchiveForm();
        } else if (kind == ModalKind::Extract) {
            PrepareExtractForm();
        } else if (kind == ModalKind::Settings) {
            assoc_ = QueryXp3Association();
            settingsScroll_ = 0.0f;
        } else if (kind == ModalKind::Encryption) {
            PrepareEncryptionForm();
        }
        Layout();
        ApplyNativeEdits();
        FocusModalFirstField();
        Invalidate();
    }

    void CloseModal() {
        if (modal_ == ModalKind::None) return;
        modal_ = ModalKind::None;
        modalBusy_ = false;
        modalError_.clear();
        naSourceEditCtl_.Destroy();
        naOutputEditCtl_.Destroy();
        naKeyEditCtl_.Destroy();
        exDestEditCtl_.Destroy();
        enKeyEditCtl_.Destroy();
        Layout();
        ApplyNativeEdits();
        SetFocus(hwnd_);
        Invalidate();
    }

    void ConfirmModal() {
        if (modalBusy_) return;
        switch (modal_) {
        case ModalKind::NewArchive: StartNewArchive(); break;
        case ModalKind::Extract: StartExtract(); break;
        case ModalKind::Encryption: ApplyEncryption(); break;
        case ModalKind::Settings: CloseModal(); break;
        default: break;
        }
    }

    // ---- 模态：新建 ----
    void StartNewArchive() {
        if (modalBusy_) return;
        const std::wstring src = Trim(naSourceEditCtl_.GetText());
        const std::wstring out = Trim(naOutputEditCtl_.GetText());
        if (src.empty() || !DirectoryExists(src)) {
            modalError_ = L"请选择存在的源目录";
            Invalidate();
            return;
        }
        if (out.empty()) {
            modalError_ = L"请填写输出文件路径";
            Invalidate();
            return;
        }
        if (IsSubPath(src, out)) {
            modalError_ = L"输出文件不能位于源目录内";
            Invalidate();
            return;
        }
        const std::wstring outDir = PathDirName(out);
        if (!outDir.empty() && !DirectoryExists(outDir)) {
            modalError_ = L"输出目录不存在";
            Invalidate();
            return;
        }
        if (FileExists(out)) {
            if (!UiWindow::Confirm(hwnd_, L"新建 XP3 归档", L"输出文件已存在，是否覆盖？\n" + out)) return;
        }
        Xp3CreateOptions options;
        options.compress = newArchCompress_;
        options.compressLevel = std::max(0, std::min(9, newArchLevel_));
        if (newArchSchemeIdx_ < 0 || static_cast<size_t>(newArchSchemeIdx_) >= newArchSchemes_.size()) {
            modalError_ = L"请选择加密方案";
            Invalidate();
            return;
        }
        const std::wstring scheme = newArchSchemes_[static_cast<size_t>(newArchSchemeIdx_)];
        if (scheme == kManualScheme) {
            const std::wstring key = Trim(naKeyEditCtl_.GetText());
            if (key.empty()) {
                modalError_ = L"请输入十六进制密钥";
                Invalidate();
                return;
            }
            std::wstring err;
            std::shared_ptr<IXp3Cipher> cipher = Xp3ProfileRegistry::Instance().CreateXorKey(key, &err);
            if (!cipher) {
                modalError_ = err.empty() ? L"无效的十六进制密钥" : err;
                Invalidate();
                return;
            }
            options.keyHex = key;
            options.profile = L"none";
        } else {
            std::shared_ptr<IXp3Cipher> cipher = Xp3ProfileRegistry::Instance().Find(scheme);
            if (!cipher) {
                modalError_ = L"未找到加密方案：" + scheme;
                Invalidate();
                return;
            }
            if (!cipher->CanEncrypt()) {
                modalError_ = L"加密方案不支持创建：" + scheme;
                Invalidate();
                return;
            }
            options.profile = scheme;
            options.keyHex.clear();
        }
        taskSource_ = NormalizePath(src);
        taskOutput_ = NormalizePath(out);
        taskOptions_ = options;
        CloseModal();
        statusMessage_.clear();
        statusIsError_ = false;
        StartTask(TaskKind::Create);
    }

    // ---- 模态：解压 ----
    void StartExtract() {
        if (modalBusy_) return;
        if (!haveArchive_ || !archive_.IsOpen()) {
            modalError_ = L"归档未打开";
            Invalidate();
            return;
        }
        if (extractIndices_.empty()) {
            modalError_ = L"没有可解压的文件";
            Invalidate();
            return;
        }
        std::wstring dest = Trim(exDestEditCtl_.GetText());
        if (dest.empty()) {
            modalError_ = L"请选择目标目录";
            Invalidate();
            return;
        }
        dest = NormalizePath(dest);
        if (!DirectoryExists(dest)) {
            if (!EnsureDirectory(dest)) {
                modalError_ = L"目标目录不存在或无法创建";
                Invalidate();
                return;
            }
        }
        const auto& entries = archive_.Entries();
        std::vector<const Xp3Entry*> ptrs;
        ptrs.reserve(extractIndices_.size());
        for (size_t idx : extractIndices_) {
            if (idx >= entries.size()) continue;
            if (!entries[idx].path.empty() && entries[idx].path.back() == L'/') continue;
            ptrs.push_back(&entries[idx]);
        }
        if (ptrs.empty()) {
            modalError_ = L"没有可解压的文件";
            Invalidate();
            return;
        }
        taskExtractEntries_ = std::move(ptrs);
        taskExtractDest_ = dest;
        taskExtractPolicy_ = extractPolicy_;
        CloseModal();
        statusMessage_.clear();
        statusIsError_ = false;
        StartTask(TaskKind::Extract);
    }

    // ---- 模态：加密 ----
    void ApplyEncryption() {
        if (modalBusy_) return;
        if (!haveArchive_ || !archive_.IsOpen()) {
            modalError_ = L"归档未打开";
            Invalidate();
            return;
        }
        std::wstring target;
        std::wstring err;
        if (!encSelectedProfile_.empty()) {
            target = encSelectedProfile_;
        } else if (enKeyEditCtl_.Hwnd()) {
            const std::wstring key = Trim(enKeyEditCtl_.GetText());
            if (!key.empty()) {
                std::shared_ptr<IXp3Cipher> cipher = Xp3ProfileRegistry::Instance().CreateXorKey(key, &err);
                if (!cipher) {
                    modalError_ = err.empty() ? L"无效的十六进制密钥" : err;
                    Invalidate();
                    return;
                }
                target = cipher->Name();
            }
        }
        if (target.empty()) {
            modalError_ = L"请选择候选方案或输入十六进制密钥";
            Invalidate();
            return;
        }
        if (!Xp3ProfileRegistry::Instance().Find(target)) {
            modalError_ = L"未找到加密方案：" + target;
            Invalidate();
            return;
        }
        const std::wstring oldProfile = archive_.ProfileName().empty() ? L"none" : archive_.ProfileName();
        modalBusy_ = true;
        modalError_.clear();
        Invalidate();
        UpdateWindow(hwnd_);

        std::wstring openErr;
        const bool ok = archive_.Reopen(target, &openErr);
        if (!ok) {
            std::wstring restoreErr;
            const bool restored = archive_.Open(uiArchivePath_, oldProfile, &restoreErr);
            modalBusy_ = false;
            if (!restored) {
                ResetArchiveUI(true);
                modalError_.clear();
                CloseModal();
                std::wstring msg = L"应用方案失败：" + (openErr.empty() ? L"未知错误" : openErr);
                if (!restoreErr.empty()) msg += L"；恢复原方案失败：" + restoreErr;
                SetStatus(msg, true);
                if (active_) UiWindow::Alert(hwnd_, L"KrkrSuite", msg);
                return;
            }
            uiProfileName_ = archive_.ProfileName();
            uiDetectionState_ = archive_.DetectionState();
            uiCandidates_ = archive_.Candidates();
            uiWarnings_ = archive_.Warnings();
            uiArchiveSize_ = archive_.ArchiveFileSize();
            RefreshEncryptionCopies();
            encSelectedProfile_.clear();
            modalError_ = L"应用方案失败：" + (openErr.empty() ? L"未知错误" : openErr);
            Invalidate();
            return;
        }

        // 成功：重建界面数据
        StopAudio();
        ++openSerial_;
        uiProfileName_ = archive_.ProfileName();
        uiDetectionState_ = archive_.DetectionState();
        uiCandidates_ = archive_.Candidates();
        uiWarnings_ = archive_.Warnings();
        uiArchiveSize_ = archive_.ArchiveFileSize();
        BuildArchiveIndex();
        if (dirIndex_.find(currentDir_) == dirIndex_.end()) currentDir_.clear();
        {
            std::vector<std::wstring> keepBack;
            for (const std::wstring& d : backStack_) {
                if (dirIndex_.find(d) != dirIndex_.end()) keepBack.push_back(d);
            }
            backStack_ = std::move(keepBack);
            std::vector<std::wstring> keepFwd;
            for (const std::wstring& d : fwdStack_) {
                if (dirIndex_.find(d) != dirIndex_.end()) keepFwd.push_back(d);
            }
            fwdStack_ = std::move(keepFwd);
        }
        search_.clear();
        if (searchEdit_.Hwnd()) searchEdit_.SetText(L"");
        ClearSelectionAndPreview();
        RebuildRows(false);
        RefreshEncryptionCopies();
        encSelectedProfile_.clear();
        if (enKeyEditCtl_.Hwnd()) enKeyEditCtl_.SetText(L"");
        modalBusy_ = false;
        modalError_.clear();
        SetStatus(L"已应用方案：" + uiProfileName_, false);
        Layout();
        ApplyNativeEdits();
        Invalidate();
    }

    // ---- 模态：设置 ----
    void SettingsRegister() {
        std::wstring path = host_.getXp3ToolPath ? host_.getXp3ToolPath() : std::wstring();
        if (path.empty() || !FileExists(path)) {
            settingsMessage_ = L"请先生成或指定 XP3Tool.exe 路径";
            settingsMessageIsError_ = true;
            Invalidate();
            return;
        }
        std::wstring err;
        if (RegisterXp3Association(path, &err)) {
            settingsMessage_ = L"已注册为 .xp3 打开方式";
            settingsMessageIsError_ = false;
        } else {
            settingsMessage_ = L"注册失败：" + (err.empty() ? L"未知错误" : err);
            settingsMessageIsError_ = true;
        }
        assoc_ = QueryXp3Association();
        Invalidate();
    }

    void SettingsSetDefault() {
        std::wstring path = host_.getXp3ToolPath ? host_.getXp3ToolPath() : std::wstring();
        if (path.empty() || !FileExists(path)) {
            settingsMessage_ = L"请先生成或指定 XP3Tool.exe 路径";
            settingsMessageIsError_ = true;
            Invalidate();
            return;
        }
        std::wstring err;
        if (!RegisterXp3Association(path, &err)) {
            settingsMessage_ = L"注册失败：" + (err.empty() ? L"未知错误" : err);
            settingsMessageIsError_ = true;
            Invalidate();
            return;
        }
        OpenDefaultAppsSettings();
        settingsMessage_ = L"已打开系统默认应用设置，请选择 KrkrSuite XP3 工具";
        settingsMessageIsError_ = false;
        assoc_ = QueryXp3Association();
        Invalidate();
    }

    void SettingsRestore() {
        std::wstring err;
        if (RestoreXp3Association(&err)) {
            settingsMessage_ = L"已移除文件关联";
            settingsMessageIsError_ = false;
        } else {
            settingsMessage_ = L"移除失败：" + (err.empty() ? L"未知错误" : err);
            settingsMessageIsError_ = true;
        }
        assoc_ = QueryXp3Association();
        Invalidate();
    }

    void SettingsCleanCache() {
        StopAudio();
        const std::wstring dir = PreviewTempDir();
        int removed = 0;
        if (!dir.empty() && DirectoryExists(dir)) {
            const std::vector<std::wstring> files = ListDirectory(dir, false, 1);
            for (const std::wstring& file : files) {
                const std::wstring name = PathFileName(file);
                if (name.size() >= 8 && name.compare(0, 8, L"preview-") == 0) {
                    if (DeleteFileW(file.c_str())) ++removed;
                }
            }
        }
        settingsMessage_ = L"已清理 " + std::to_wstring(removed) + L" 个预览缓存文件";
        settingsMessageIsError_ = false;
        Invalidate();
    }

    void ModalClick(float x, float y, bool ctrl, bool shift) {
        (void)ctrl;
        (void)shift;
        if (!modalCard_.Contains(x, y)) return;
        if (modalBusy_) return;
        if (modal_ == ModalKind::NewArchive) {
            if (naSourceBrowse_.Contains(x, y)) {
                std::wstring initial = Trim(naSourceEditCtl_.GetText());
                if (!DirectoryExists(initial)) initial.clear();
                std::wstring path;
                if (PickFolder(hwnd_, L"选择源目录", initial, &path) && !path.empty()) {
                    naSourceEditCtl_.SetText(path);
                }
            } else if (naOutputBrowse_.Contains(x, y)) {
                std::wstring initial = Trim(naOutputEditCtl_.GetText());
                std::wstring initialDir = PathDirName(initial);
                std::wstring name = PathFileName(initial);
                std::wstring path;
                if (PickSaveFile(hwnd_, L"新建 XP3 归档", L"XP3 归档 (*.xp3)|*.xp3", L"xp3",
                                 name.empty() ? std::wstring(L"new.xp3") : name, &path) &&
                    !path.empty()) {
                    naOutputEditCtl_.SetText(path);
                }
                (void)initialDir;
            } else if (naCompressHit_.Contains(x, y)) {
                newArchCompress_ = !newArchCompress_;
                Invalidate();
            } else if (naLevelMinus_.Contains(x, y)) {
                newArchLevel_ = std::max(0, newArchLevel_ - 1);
                Invalidate();
            } else if (naLevelPlus_.Contains(x, y)) {
                newArchLevel_ = std::min(9, newArchLevel_ + 1);
                Invalidate();
            } else if (naSchemeBtn_.Contains(x, y)) {
                if (!newArchSchemes_.empty()) {
                    newArchSchemeIdx_ = (newArchSchemeIdx_ + 1) % static_cast<int>(newArchSchemes_.size());
                }
                Layout();
                ApplyNativeEdits();
                Invalidate();
            } else if (naStart_.Contains(x, y)) {
                StartNewArchive();
            } else if (naCancel_.Contains(x, y)) {
                CloseModal();
            }
            return;
        }
        if (modal_ == ModalKind::Extract) {
            if (exDestBrowse_.Contains(x, y)) {
                std::wstring initial = Trim(exDestEditCtl_.GetText());
                if (!DirectoryExists(initial)) initial.clear();
                std::wstring path;
                if (PickFolder(hwnd_, L"选择目标目录", initial, &path) && !path.empty()) {
                    exDestEditCtl_.SetText(path);
                }
            } else if (exSkip_.Contains(x, y)) {
                extractPolicy_ = Xp3ConflictPolicy::Skip;
                Invalidate();
            } else if (exOverwrite_.Contains(x, y)) {
                extractPolicy_ = Xp3ConflictPolicy::Overwrite;
                Invalidate();
            } else if (exRename_.Contains(x, y)) {
                extractPolicy_ = Xp3ConflictPolicy::Rename;
                Invalidate();
            } else if (exStart_.Contains(x, y)) {
                StartExtract();
            } else if (exCancel_.Contains(x, y)) {
                CloseModal();
            }
            return;
        }
        if (modal_ == ModalKind::Settings) {
            if (stDone_.Contains(x, y)) {
                CloseModal();
                return;
            }
            if (!stBody_.Contains(x, y)) return;
            if (stThemeBtn_.Contains(x, y)) {
                settings_.theme = (settings_.theme + 1) % 3;
                NotifySettingsChanged(true);
            } else if (stAutoPlayHit_.Contains(x, y)) {
                settings_.autoPlayAudio = !settings_.autoPlayAudio;
                if (!settings_.autoPlayAudio) StopAudio();
                NotifySettingsChanged(true);
            } else if (stWrapHit_.Contains(x, y)) {
                settings_.textWrap = !settings_.textWrap;
                NotifySettingsChanged(true);
            } else if (stHexBtn_.Contains(x, y)) {
                if (settings_.hexBytesPerLine == 8) settings_.hexBytesPerLine = 16;
                else if (settings_.hexBytesPerLine == 16) settings_.hexBytesPerLine = 32;
                else settings_.hexBytesPerLine = 8;
                NotifySettingsChanged(true);
            } else if (stAssocRegister_.Contains(x, y)) {
                SettingsRegister();
            } else if (stAssocDefault_.Contains(x, y)) {
                SettingsSetDefault();
            } else if (stAssocRestore_.Contains(x, y)) {
                SettingsRestore();
            } else if (stAssocRefresh_.Contains(x, y)) {
                assoc_ = QueryXp3Association();
                settingsMessage_ = L"已刷新关联状态";
                settingsMessageIsError_ = false;
                Invalidate();
            } else if (stRecentClear_.Contains(x, y)) {
                settings_.recentArchives.clear();
                settings_.Save(nullptr);
                Layout();
                if (host_.onSettingsChanged) host_.onSettingsChanged();
                Invalidate();
            } else if (stOpenDir_.Contains(x, y)) {
                const std::wstring dir = SettingsDir();
                if (!dir.empty()) {
                    EnsureDirectory(dir);
                    OpenInExplorer(dir, false);
                }
            } else if (stCleanCache_.Contains(x, y)) {
                SettingsCleanCache();
            } else if (stDone_.Contains(x, y)) {
                CloseModal();
            } else {
                size_t recentCount = 0;
                for (size_t i = 0; i < stRecentRects_.size() && i < settings_.recentArchives.size(); ++i) {
                    if (stRecentRects_[i].Contains(x, y)) {
                        const std::wstring path = settings_.recentArchives[i];
                        CloseModal();
                        OpenArchive(path);
                        return;
                    }
                    ++recentCount;
                }
                (void)recentCount;
                for (int i = 0; i < 5; ++i) {
                    if (stSwatch_[i].Contains(x, y)) {
                        static const wchar_t* kPresets[5] = {L"#0078D4", L"#8764B8", L"#107C10", L"#CA5010",
                                                             L"#C42B1C"};
                        settings_.accentHex = kPresets[i];
                        NotifySettingsChanged(true);
                        return;
                    }
                }
            }
            return;
        }
        if (modal_ == ModalKind::Encryption) {
            if (enClose_.Contains(x, y)) {
                CloseModal();
            } else if (enApply_.Contains(x, y)) {
                ApplyEncryption();
            } else if (enBody_.Contains(x, y) && encShowCandidates_) {
                for (size_t i = 0; i < enRowRects_.size() && i < encCandidatesCopy_.size(); ++i) {
                    if (enRowRects_[i].Contains(x, y)) {
                        encSelectedProfile_ = encCandidatesCopy_[i].profile;
                        if (enKeyEditCtl_.Hwnd()) enKeyEditCtl_.SetText(L"");
                        Invalidate();
                        return;
                    }
                }
            }
            return;
        }
    }

    // ---- 绘制 ----
    void DrawModalCard(Canvas& canvas, const std::wstring& title) {
        const ThemeColors& c = canvas.Colors();
        canvas.FillRoundRect(modalCard_, 8.0f, c.bg);
        canvas.StrokeRoundRect(modalCard_, 8.0f, c.border, 1.0f);
        canvas.DrawText(title, modalCard_.left + 24.0f, modalCard_.top + 16.0f, 18.0f, c.text, true,
                        modalCard_.Width() - 48.0f, false, 0);
    }

    void DrawInputBox(Canvas& canvas, const Rect& r, HWND edit) {
        if (r.Width() <= 2.0f || r.Height() <= 2.0f) return;
        const ThemeColors& c = canvas.Colors();
        const D2D1_COLOR_F bg = canvas.IsDark() ? D2D1::ColorF(0x1E1E1E, 1.0f) : D2D1::ColorF(0xFFFFFF, 1.0f);
        canvas.FillRoundRect(r, 6.0f, bg);
        const bool focused = windowActive_ && edit && GetFocus() == edit;
        canvas.StrokeRoundRect(r, 6.0f, focused ? c.accent : c.border, focused ? 1.5f : 1.0f);
    }

    void DrawToolbar(Canvas& canvas) {
        const ThemeColors& c = canvas.Colors();
        canvas.FillRect(toolbar_, c.bg);
        canvas.DrawLine(toolbar_.left, toolbar_.bottom - 0.5f, toolbar_.right, toolbar_.bottom - 0.5f, c.border,
                        1.0f);
        const bool busy = TaskRunning();
        const bool noModal = modal_ == ModalKind::None;
        auto hover = [&](const Rect& r) { return noModal && active_ && CursorIn(canvas, r); };
        WidgetButton(canvas, openBtn_, L"打开文件…", (!haveArchive_ && !busy) ? ButtonStyle::Primary : ButtonStyle::Normal,
                     hover(openBtn_), false, busy, false);
        WidgetButton(canvas, newBtn_, L"新建归档…", ButtonStyle::Normal, hover(newBtn_), false, busy, false);
        WidgetButton(canvas, extractBtn_, L"解压全部…", ButtonStyle::Normal, hover(extractBtn_), false, busy, false);
        WidgetButton(canvas, encryptBtn_, L"加密…", ButtonStyle::Normal, hover(encryptBtn_), false,
                     busy || !haveArchive_, false);
        WidgetButton(canvas, settingsBtn_, L"设置", ButtonStyle::Normal, hover(settingsBtn_), false, busy, false);

        if (haveArchive_) {
            float x = encryptBtn_.right + 18.0f;
            const float maxX = settingsBtn_.left - 16.0f;
            std::wstring name = PathFileName(uiArchivePath_);
            const float nameMax = std::max(20.0f, (maxX - x) * 0.55f);
            name = Elide(canvas, name, nameMax, 13.0f, true);
            const float nameW = canvas.MeasureTextWidth(name, 13.0f, true);
            canvas.DrawText(name, x, toolbar_.top + 13.0f, 13.0f, c.text, true, nameMax, false, 0);
            x += nameW + 10.0f;
            const float avail = maxX - x;
            if (avail > 40.0f) {
                std::wstring badge;
                const std::wstring prof = ToLower(uiProfileName_);
                if (prof.empty() || prof == L"none" || uiDetectionState_ == L"未加密") {
                    badge = L"无加密";
                } else if (uiDetectionState_.find(L"未知") != std::wstring::npos) {
                    badge = L"未知";
                } else {
                    badge = L"已加密 · " + uiProfileName_;
                }
                const float textW = canvas.MeasureTextWidth(badge, 12.0f, false);
                if (textW + 16.0f > avail) badge = Elide(canvas, badge, avail - 16.0f, 12.0f, false);
                if (!badge.empty()) {
                    D2D1_COLOR_F bg = c.hover;
                    D2D1_COLOR_F fg = c.subtext;
                    if (!uiDetectionState_.empty() && uiDetectionState_ != L"未加密") {
                        if (uiDetectionState_.find(L"未知") != std::wstring::npos) {
                            fg = c.danger;
                        } else {
                            bg = c.selectedBg;
                            fg = c.accent;
                        }
                    }
                    WidgetBadge(canvas, x, toolbar_.top + 14.0f, badge, bg, fg);
                }
            }
        } else {
            canvas.DrawText(L"未打开归档", encryptBtn_.right + 18.0f, toolbar_.top + 16.0f, 12.0f, c.subtext,
                            false, 200.0f, false, 0);
        }
    }

    void DrawEmpty(Canvas& canvas) {
        const ThemeColors& c = canvas.Colors();
        const float cx = body_.left + body_.Width() * 0.5f;
        canvas.DrawText(L"打开 XP3 归档 或 新建归档", cx - 300.0f, emptyTitleY_, 20.0f, c.text, true, 600.0f,
                        false, 1);
        const bool disabled = TaskRunning();
        WidgetButton(canvas, emptyOpenBtn_, L"打开 XP3 归档", ButtonStyle::Primary,
                     !disabled && CursorIn(canvas, emptyOpenBtn_), false, disabled, false);
        WidgetButton(canvas, emptyNewBtn_, L"新建归档…", ButtonStyle::Normal,
                     !disabled && CursorIn(canvas, emptyNewBtn_), false, disabled, false);
        canvas.DrawText(L"最近的归档", cx - 240.0f, emptyRecentLabelY_, 12.0f, c.subtext, false, 480.0f, false, 0);
        for (size_t i = 0; i < recentRects_.size() && i < settings_.recentArchives.size(); ++i) {
            const Rect& r = recentRects_[i];
            const bool hover = !disabled && CursorIn(canvas, r);
            if (hover) canvas.FillRoundRect(r, 6.0f, c.hover);
            const std::wstring& path = settings_.recentArchives[i];
            const std::wstring name = Elide(canvas, PathFileName(path), r.Width() * 0.4f, 13.0f);
            const std::wstring dir = Elide(canvas, PathDirName(path), r.Width() * 0.55f, 12.0f);
            canvas.DrawText(name, r.left + 10.0f, r.top + 6.0f, 13.0f, c.text, false, r.Width() * 0.4f, false, 0);
            canvas.DrawText(dir, r.right - 10.0f - r.Width() * 0.55f, r.top + 7.0f, 12.0f, c.subtext, false,
                            r.Width() * 0.55f, false, 0);
        }
        canvas.DrawText(L"将 .xp3 文件拖到此处", cx - 200.0f, emptyDragY_, 12.0f, c.subtext, false, 400.0f, false, 1);
    }

    void DrawTree(Canvas& canvas) {
        const ThemeColors& c = canvas.Colors();
        canvas.FillRect(treePanel_, c.bg);
        canvas.DrawText(L"目录", treeHeaderRect_.left + 4.0f, treeHeaderRect_.top + 2.0f, 12.0f, c.subtext, true,
                        treeHeaderRect_.Width(), false, 0);
        canvas.PushClip(treeRect_);
        const size_t first = static_cast<size_t>(std::max(0.0f, std::floor(treeScroll_ / kTreeRowH)));
        for (size_t i = first; i < treeRows_.size(); ++i) {
            const float y = treeRect_.top + static_cast<float>(i) * kTreeRowH - treeScroll_;
            if (y >= treeRect_.bottom) break;
            if (y + kTreeRowH <= treeRect_.top) continue;
            const int nodeId = treeRows_[i];
            if (nodeId < 0 || static_cast<size_t>(nodeId) >= dirNodes_.size()) continue;
            const DirNode& node = dirNodes_[static_cast<size_t>(nodeId)];
            const Rect row(treeRect_.left + 4.0f, y, treeRect_.right - 4.0f, y + kTreeRowH);
            const bool current = node.path == currentDir_;
            const bool hover = modal_ == ModalKind::None && active_ && CursorIn(canvas, row) && !current;
            if (current) canvas.FillRoundRect(row, 4.0f, c.selectedBg);
            else if (hover) canvas.FillRoundRect(row, 4.0f, c.hover);
            const float indent = 8.0f + static_cast<float>(node.depth) * 14.0f;
            const float ax = treeRect_.left + 4.0f + indent;
            const float cy = y + kTreeRowH * 0.5f;
            if (!node.children.empty()) {
                if (node.expanded) {
                    canvas.DrawLine(ax, cy - 2.0f, ax + 4.0f, cy + 2.0f, c.subtext, 1.5f);
                    canvas.DrawLine(ax + 4.0f, cy + 2.0f, ax + 8.0f, cy - 2.0f, c.subtext, 1.5f);
                } else {
                    canvas.DrawLine(ax + 2.0f, cy - 4.0f, ax + 6.0f, cy, c.subtext, 1.5f);
                    canvas.DrawLine(ax + 6.0f, cy, ax + 2.0f, cy + 4.0f, c.subtext, 1.5f);
                }
            }
            const Rect icon(ax + 15.0f, cy - 5.0f, ax + 25.0f, cy + 5.0f);
            canvas.FillRoundRect(icon, 2.0f, c.hover);
            canvas.StrokeRoundRect(icon, 2.0f, current ? c.accent : c.subtext, 1.0f);
            const float tx = ax + 32.0f;
            const float maxW = std::max(10.0f, treeRect_.right - tx - 8.0f);
            canvas.DrawText(Elide(canvas, node.name, maxW, 13.0f, current), tx, y + 3.0f, 13.0f, c.text, current,
                            maxW, false, 0);
        }
        canvas.PopClip();
        DrawScrollbar(canvas, treeRect_, static_cast<float>(treeRows_.size()) * kTreeRowH, treeRect_.Height(),
                      treeScroll_);
    }

    void DrawCrumbRow(Canvas& canvas) {
        const ThemeColors& c = canvas.Colors();
        auto hover = [&](const Rect& r) { return modal_ == ModalKind::None && CursorIn(canvas, r); };
        WidgetButton(canvas, backBtn_, L"←", ButtonStyle::Normal, hover(backBtn_), false, backStack_.empty(), false);
        WidgetButton(canvas, fwdBtn_, L"→", ButtonStyle::Normal, hover(fwdBtn_), false, fwdStack_.empty(), false);

        crumbRects_.clear();
        crumbPaths_.clear();
        std::vector<std::pair<std::wstring, std::wstring>> crumbs;
        crumbs.push_back({L"归档根", L""});
        if (!currentDir_.empty()) {
            std::wstring pref;
            std::wstring rest = currentDir_;
            if (!rest.empty() && rest.back() == L'/') rest.pop_back();
            size_t pos = 0;
            while (pos <= rest.size()) {
                const size_t slash = rest.find(L'/', pos);
                const size_t end = slash == std::wstring::npos ? rest.size() : slash;
                const std::wstring seg = rest.substr(pos, end - pos);
                if (!seg.empty()) {
                    pref += seg;
                    pref += L'/';
                    crumbs.push_back({seg, pref});
                }
                if (slash == std::wstring::npos) break;
                pos = slash + 1;
            }
        }
        float x = crumbArea_.left;
        for (size_t i = 0; i < crumbs.size(); ++i) {
            if (i > 0) {
                if (x + 14.0f > crumbArea_.right) break;
                canvas.DrawText(L"›", x, crumbRowRect_.top + 4.0f, 13.0f, c.subtext, false, 0.0f, false, 0);
                x += 14.0f;
            }
            const float w = canvas.MeasureTextWidth(crumbs[i].first, 13.0f, false) + 16.0f;
            if (x + w > crumbArea_.right + 0.5f) break;
            const Rect r(x, crumbRowRect_.top + 2.0f, x + w, crumbRowRect_.bottom - 2.0f);
            const bool last = (i + 1 == crumbs.size());
            const bool hovered = hover(r);
            if (hovered) canvas.FillRoundRect(r, 4.0f, c.hover);
            canvas.DrawText(crumbs[i].first, r.left + 8.0f, r.top + 4.0f, 13.0f, c.text, last, 0.0f, false, 0);
            crumbRects_.push_back(r);
            crumbPaths_.push_back(crumbs[i].second);
            x += w;
        }
    }

    void DrawListHeader(Canvas& canvas) {
        const ThemeColors& c = canvas.Colors();
        canvas.DrawLine(listHeaderRect_.left, listHeaderRect_.bottom - 0.5f, listHeaderRect_.right,
                        listHeaderRect_.bottom - 0.5f, c.border, 1.0f);
        struct Col {
            const Rect* rect;
            const wchar_t* label;
            int index;
        };
        const Col cols[] = {{&colName_, L"名称", 0}, {&colSize_, L"大小", 1}, {&colPacked_, L"压缩后", 2},
                            {&colType_, L"类型", 3}};
        for (const Col& col : cols) {
            if (col.rect->Width() <= 1.0f) continue;
            std::wstring text = col.label;
            if (sortColumn_ == col.index) text += sortAsc_ ? L" ▲" : L" ▼";
            const float tx = col.rect->left + 6.0f;
            const float maxW = std::max(4.0f, col.rect->Width() - 8.0f);
            canvas.DrawText(Elide(canvas, text, maxW, 12.0f), tx, col.rect->top + 5.0f, 12.0f,
                            sortColumn_ == col.index ? c.text : c.subtext, sortColumn_ == col.index, maxW, false, 0);
        }
    }

    void DrawList(Canvas& canvas) {
        const ThemeColors& c = canvas.Colors();
        const bool listFocused = windowActive_ && hwnd_ && GetFocus() == hwnd_ && modal_ == ModalKind::None &&
                                 focusPane_ == FocusPane::List;
        canvas.PushClip(listRect_);
        if (rows_.empty()) {
            const std::wstring msg = search_.empty() ? L"此目录为空" : L"没有匹配的文件";
            canvas.DrawText(msg, listRect_.left, listRect_.top + 24.0f, 13.0f, c.subtext, false, listRect_.Width(),
                            false, 1);
        }
        const size_t first = static_cast<size_t>(std::max(0.0f, std::floor(listScroll_ / kRowH)));
        for (size_t i = first; i < rows_.size(); ++i) {
            const float y = listRect_.top + static_cast<float>(i) * kRowH - listScroll_;
            if (y >= listRect_.bottom) break;
            if (y + kRowH <= listRect_.top) continue;
            const ListRow& row = rows_[i];
            const Rect rr(listRect_.left, y, listRect_.right, y + kRowH);
            const bool selected = sel_.count(i) > 0;
            const bool hover = !selected && modal_ == ModalKind::None && active_ && CursorIn(canvas, rr);
            if (selected) canvas.FillRoundRect(rr, 4.0f, c.selectedBg);
            else if (hover) canvas.FillRoundRect(rr, 4.0f, c.hover);
            if (selected && listFocused) canvas.StrokeRoundRect(rr, 4.0f, c.accent, 1.0f);
            const float iconX = listRect_.left + 8.0f;
            const float cy = y + kRowH * 0.5f;
            if (row.isDir) {
                canvas.FillRoundRect(Rect(iconX, cy - 5.0f, iconX + 11.0f, cy + 4.0f), 2.0f, c.accent);
            } else {
                canvas.StrokeRoundRect(Rect(iconX, cy - 5.0f, iconX + 10.0f, cy + 5.0f), 2.0f, c.subtext, 1.0f);
            }
            const float tx = iconX + 18.0f;
            const float nameW = std::max(10.0f, colName_.right - tx - 6.0f);
            canvas.DrawText(Elide(canvas, row.display.empty() ? row.name : row.display, nameW, 13.0f), tx, y + 4.0f,
                            13.0f, c.text, row.isDir, nameW, false, 0);
            if (!row.isDir) {
                const std::wstring size = FormatSize(row.size);
                const float sx = colSize_.left;
                canvas.DrawText(Elide(canvas, size, colSize_.Width() - 8.0f, 12.0f), sx, y + 5.0f, 12.0f,
                                c.subtext, false, colSize_.Width() - 8.0f, false, 2);
                const std::wstring packed = FormatSize(row.packed);
                canvas.DrawText(Elide(canvas, packed, colPacked_.Width() - 8.0f, 12.0f), colPacked_.left, y + 5.0f,
                                12.0f, c.subtext, false, colPacked_.Width() - 8.0f, false, 2);
                if (colType_.Width() > 1.0f) {
                    canvas.DrawText(Elide(canvas, row.type, colType_.Width() - 8.0f, 12.0f), colType_.left + 2.0f,
                                    y + 5.0f, 12.0f, c.subtext, false, colType_.Width() - 8.0f, false, 0);
                }
            } else if (colType_.Width() > 1.0f) {
                canvas.DrawText(L"文件夹", colType_.left + 2.0f, y + 5.0f, 12.0f, c.subtext, false,
                                colType_.Width() - 8.0f, false, 0);
            }
        }
        canvas.PopClip();
        if (listFocused) {
            canvas.StrokeRoundRect(Rect(listRect_.left - 0.5f, listRect_.top - 0.5f, listRect_.right + 0.5f,
                                        listRect_.bottom + 0.5f),
                                   3.0f, c.accent, 1.0f);
        }
        DrawScrollbar(canvas, listRect_, static_cast<float>(rows_.size()) * kRowH, listRect_.Height(), listScroll_);
    }

    void DrawCenter(Canvas& canvas) {
        const ThemeColors& c = canvas.Colors();
        const bool focused = windowActive_ && searchEdit_.Hwnd() && GetFocus() == searchEdit_.Hwnd();
        canvas.FillRoundRect(searchRect_, 6.0f, canvas.IsDark() ? D2D1::ColorF(0x1E1E1E, 1.0f) : c.bg);
        canvas.StrokeRoundRect(searchRect_, 6.0f, focused ? c.accent : c.border, focused ? 1.5f : 1.0f);
        DrawCrumbRow(canvas);
        DrawListHeader(canvas);
        DrawList(canvas);
    }

    void EnsureTextCache(Canvas& canvas, float width) {
        if (textCacheValid_ && textCacheVersion_ == previewVersion_ && textCacheWrap_ == settings_.textWrap &&
            std::fabs(textCacheWidth_ - width) < 0.5f) {
            return;
        }
        textCacheLines_.clear();
        textCacheText_.clear();
        textCacheTruncated_ = false;
        std::wstring t = preview_.text;
        const size_t kMaxChars = 16 * 1024;
        if (t.size() > kMaxChars) {
            t.resize(kMaxChars);
            textCacheTruncated_ = true;
        }
        textCacheText_ = std::move(t);
        textCacheVersion_ = previewVersion_;
        textCacheWrap_ = settings_.textWrap;
        textCacheWidth_ = width;
        textCacheLineH_ = canvas.MeasureTextHeight(L"Ag", 13.0f, 0.0f, false, false) + 2.0f;
        if (textCacheLineH_ < 16.0f) textCacheLineH_ = 18.0f;
        const size_t kMaxLines = 4000;
        const float wrapWidth = std::max(60.0f, width);
        size_t pos = 0;
        while (pos <= textCacheText_.size() && textCacheLines_.size() < kMaxLines) {
            const size_t nl = textCacheText_.find(L'\n', pos);
            std::wstring para = textCacheText_.substr(pos, nl == std::wstring::npos ? std::wstring::npos : nl - pos);
            if (!para.empty() && para.back() == L'\r') para.pop_back();
            if (!settings_.textWrap || para.empty()) {
                textCacheLines_.push_back(std::move(para));
            } else {
                size_t lineStart = 0;
                while (lineStart < para.size() && textCacheLines_.size() < kMaxLines) {
                    const size_t remaining = para.size() - lineStart;
                    size_t lo = 0;
                    size_t hi = 8;
                    bool allFit = false;
                    if (remaining <= 1024 &&
                        canvas.MeasureTextWidth(para.substr(lineStart), 13.0f, false) <= wrapWidth) {
                        allFit = true;
                    }
                    if (!allFit) {
                        while (hi < remaining &&
                               canvas.MeasureTextWidth(para.substr(lineStart, hi), 13.0f, false) <= wrapWidth) {
                            lo = hi;
                            hi *= 2;
                        }
                        if (hi > remaining) hi = remaining;
                        while (lo < hi) {
                            const size_t mid = lo + (hi - lo + 1) / 2;
                            if (canvas.MeasureTextWidth(para.substr(lineStart, mid), 13.0f, false) <= wrapWidth) {
                                lo = mid;
                            } else {
                                hi = mid - 1;
                            }
                        }
                    } else {
                        lo = remaining;
                    }
                    if (lo == 0) lo = 1;
                    textCacheLines_.push_back(para.substr(lineStart, lo));
                    lineStart += lo;
                }
                if (lineStart < para.size()) textCacheTruncated_ = true;
            }
            if (nl == std::wstring::npos) break;
            pos = nl + 1;
        }
        if (pos <= textCacheText_.size() && textCacheLines_.size() >= kMaxLines) textCacheTruncated_ = true;
        if (textCacheTruncated_) textCacheLines_.push_back(L"…（文本已截断，仅显示部分内容）");
        textCacheValid_ = true;
    }

    void EnsureHexCache(Canvas& canvas, float width) {
        int bpl = settings_.hexBytesPerLine;
        if (bpl < 1) bpl = 16;
        if (bpl > 64) bpl = 64;
        const int wq = static_cast<int>(width);
        if (hexCacheValid_ && hexCacheVersion_ == previewVersion_ && hexCacheBpl_ == bpl && hexCacheWidth_ == wq) return;
        hexLines_.clear();
        const std::vector<uint8_t>& data = preview_.rawHead;
        wchar_t buf[64] = {};
        bool splitMode = false;
        auto buildRow = [&](size_t off, size_t n, std::wstring& hexPart, std::wstring& asciiPart,
                            std::wstring& full) {
            swprintf_s(buf, L"%08X  ", static_cast<unsigned>(off));
            std::wstring prefix = buf;
            std::wstring hex;
            for (int i = 0; i < bpl; ++i) {
                if (i < static_cast<int>(n)) {
                    swprintf_s(buf, L"%02X ", static_cast<unsigned>(data[off + static_cast<size_t>(i)]));
                    hex += buf;
                } else {
                    hex += L"   ";
                }
            }
            std::wstring ascii = L"|";
            for (size_t i = 0; i < n; ++i) {
                const unsigned char ch = data[off + i];
                ascii += (ch >= 32 && ch < 127) ? static_cast<wchar_t>(ch) : L'.';
            }
            ascii += L"|";
            hexPart = prefix + hex;
            asciiPart = std::wstring(10, L' ') + ascii;
            full = hexPart + ascii;
        };
        if (!data.empty()) {
            std::wstring hp, ap, full;
            buildRow(0, std::min<size_t>(static_cast<size_t>(bpl), data.size()), hp, ap, full);
            splitMode = canvas.MeasureTextWidth(full, 12.0f, false) > width;
        }
        for (size_t off = 0; off < data.size(); off += static_cast<size_t>(bpl)) {
            const size_t n = std::min<size_t>(static_cast<size_t>(bpl), data.size() - off);
            std::wstring hp, ap, full;
            buildRow(off, n, hp, ap, full);
            if (splitMode) {
                hexLines_.push_back(std::move(hp));
                hexLines_.push_back(std::move(ap));
            } else {
                hexLines_.push_back(std::move(full));
            }
        }
        hexCacheValid_ = true;
        hexCacheVersion_ = previewVersion_;
        hexCacheBpl_ = bpl;
        hexCacheWidth_ = wq;
        hexCacheSplit_ = splitMode;
    }

    void DrawPreviewHeader(Canvas& canvas) {
        const ThemeColors& c = canvas.Colors();
        const float hx = previewHeader_.left;
        const float hw = previewHeader_.Width();
        if (previewEntry_ == kNoIndex) return;
        const std::wstring name = previewName_.empty() ? L"预览" : previewName_;
        canvas.DrawText(Elide(canvas, name, hw, 14.0f, true), hx, previewHeader_.top, 14.0f, c.text, true, hw, false,
                        0);
        std::wstring info = previewRelPath_;
        if (previewLoaded_ || previewUnpacked_ > 0) {
            if (!info.empty()) info += L"  ·  ";
            info += FormatSize(previewUnpacked_);
        }
        canvas.DrawText(Elide(canvas, info, hw, 12.0f), hx, previewHeader_.top + 22.0f, 12.0f, c.subtext, false, hw,
                        false, 0);
        std::wstring kindLine;
        if (previewLoaded_) {
            switch (preview_.kind) {
            case PreviewKind::Text:
                kindLine = L"文本";
                if (!preview_.encoding.empty()) kindLine += L" · 编码 " + preview_.encoding;
                if (preview_.truncated) kindLine += L" · 已截断";
                break;
            case PreviewKind::Image:
                kindLine = L"图片 · " + std::to_wstring(preview_.image.width) + L" × " +
                           std::to_wstring(preview_.image.height);
                if (!TypeLabelFor(previewRelPath_).empty() && TypeLabelFor(previewRelPath_) != L"文件") {
                    kindLine += L" · " + TypeLabelFor(previewRelPath_);
                }
                if (preview_.image.tlgVersion > 0) kindLine += L" · TLG" + std::to_wstring(preview_.image.tlgVersion);
                break;
            case PreviewKind::Audio:
                kindLine = L"音频";
                if (!preview_.audio.format.empty()) kindLine += L" · " + preview_.audio.format;
                if (audioPlaying_) kindLine += L" · 正在播放";
                break;
            case PreviewKind::Hex:
                kindLine = L"十六进制";
                break;
            default:
                kindLine = L"不支持预览";
                break;
            }
        } else if (TaskRunning()) {
            kindLine = L"任务进行中，预览暂不可用";
        } else {
            kindLine = L"正在加载…";
        }
        canvas.DrawText(Elide(canvas, kindLine, hw, 12.0f), hx, previewHeader_.top + 38.0f, 12.0f, c.subtext, false,
                        hw, false, 0);
    }

    void DrawPreview(Canvas& canvas) {
        const ThemeColors& c = canvas.Colors();
        DrawPreviewHeader(canvas);
        canvas.PushClip(previewContent_);
        if (previewEntry_ == kNoIndex) {
            canvas.DrawText(L"选择文件以预览", previewContent_.left,
                            previewContent_.top + previewContent_.Height() * 0.4f, 14.0f, c.subtext, false,
                            previewContent_.Width(), false, 1);
            canvas.PopClip();
            return;
        }
        if (!previewLoaded_) {
            const std::wstring msg = TaskRunning() ? L"任务进行中，预览暂不可用" : L"正在加载…";
            canvas.DrawText(msg, previewContent_.left, previewContent_.top + previewContent_.Height() * 0.4f, 14.0f,
                            c.subtext, false, previewContent_.Width(), false, 1);
            canvas.PopClip();
            return;
        }
        const float left = previewContent_.left;
        const float width = previewContent_.Width();
        const float top = previewContent_.top;
        const float bottom = previewContent_.bottom;
        previewScrollContentH_ = 0.0f;
        if (preview_.kind == PreviewKind::Text) {
            EnsureTextCache(canvas, width);
            const float contentH = static_cast<float>(textCacheLines_.size()) * textCacheLineH_;
            previewScrollContentH_ = contentH;
            const float maxScroll = std::max(0.0f, contentH - previewContent_.Height());
            previewScrollMax_ = maxScroll;
            if (previewScroll_ > maxScroll) previewScroll_ = maxScroll;
            if (previewScroll_ < 0.0f) previewScroll_ = 0.0f;
            int first = static_cast<int>(std::floor(previewScroll_ / textCacheLineH_));
            if (first < 0) first = 0;
            for (int i = first; i < static_cast<int>(textCacheLines_.size()); ++i) {
                const float y = top + static_cast<float>(i) * textCacheLineH_ - previewScroll_;
                if (y > bottom) break;
                if (y + textCacheLineH_ < top) continue;
                canvas.DrawText(textCacheLines_[static_cast<size_t>(i)], left, y, 13.0f, c.text, false, 0.0f, false, 0);
            }
        } else if (preview_.kind == PreviewKind::Image) {
            previewScroll_ = 0.0f;
            previewScrollMax_ = 0.0f;
            const PreviewImage& img = preview_.image;
            if (img.width <= 0 || img.height <= 0 || img.bgra.empty()) {
                canvas.DrawText(L"无法显示图片", left, top + 20.0f, 13.0f, c.subtext, false, width, false, 1);
            } else {
                if (previewBitmap_ && previewBitmapRt_ != canvas.RenderTarget()) ReleasePreviewBitmap();
                if (!previewBitmap_) {
                    previewBitmap_ = canvas.CreateBgraBitmap(img.width, img.height, img.bgra);
                    previewBitmapRt_ = canvas.RenderTarget();
                }
                if (!previewBitmap_) {
                    canvas.DrawText(L"无法显示图片（内存不足）", left, top + 20.0f, 13.0f, c.subtext, false, width,
                                    false, 1);
                } else {
                    const float availW = width - 4.0f;
                    const float availH = previewContent_.Height() - 4.0f;
                    if (availW > 10.0f && availH > 10.0f) {
                        float s = std::min(availW / static_cast<float>(img.width),
                                           availH / static_cast<float>(img.height));
                        if (s > 1.0f) s = 1.0f;
                        const float w = static_cast<float>(img.width) * s;
                        const float h = static_cast<float>(img.height) * s;
                        const float dx = left + (width - w) * 0.5f;
                        const float dy = top + (previewContent_.Height() - h) * 0.5f;
                        canvas.DrawBitmap(previewBitmap_, Rect(dx, dy, dx + w, dy + h), 1.0f);
                    }
                }
            }
        } else if (preview_.kind == PreviewKind::Audio) {
            previewScroll_ = 0.0f;
            previewScrollMax_ = 0.0f;
            const PreviewAudioInfo& a = preview_.audio;
            std::vector<std::wstring> lines;
            lines.push_back(L"格式：" + (a.format.empty() ? std::wstring(L"未知") : a.format));
            lines.push_back(L"声道：" + (a.channels > 0 ? std::to_wstring(a.channels) : std::wstring(L"未知")));
            lines.push_back(L"采样率：" +
                            (a.sampleRate > 0 ? std::to_wstring(a.sampleRate) + L" Hz" : std::wstring(L"未知")));
            lines.push_back(L"位深：" +
                            (a.bitsPerSample > 0 ? std::to_wstring(a.bitsPerSample) + L" 位" : std::wstring(L"未知")));
            lines.push_back(L"时长：" + DurationText(a.durationSeconds));
            if (a.wavPcm && !a.pcm.empty()) {
                lines.push_back(settings_.autoPlayAudio ? L"PCM 数据：可播放（自动播放）"
                                                       : L"PCM 数据：可播放（未自动播放）");
            } else {
                lines.push_back(L"PCM 数据：无（仅显示信息）");
            }
            float y = top + 6.0f;
            for (const std::wstring& line : lines) {
                canvas.DrawText(Elide(canvas, line, width, 13.0f), left, y, 13.0f, c.text, false, width, false, 0);
                y += 26.0f;
            }
        } else {
            // Hex / Unsupported
            float hexTop = top;
            if (preview_.kind == PreviewKind::Unsupported) {
                const std::wstring msg = !preview_.error.empty()
                                             ? preview_.error
                                             : (!preview_.info.empty() ? preview_.info : std::wstring(L"不支持预览此文件"));
                const D2D1_COLOR_F color = preview_.error.empty() ? c.text : c.danger;
                const float h = canvas.DrawText(msg, left, top, 13.0f, color, false, width, true, 0);
                hexTop = top + h + 10.0f;
                if (preview_.rawHead.empty()) {
                    previewScroll_ = 0.0f;
                    previewScrollMax_ = 0.0f;
                    canvas.PopClip();
                    return;
                }
                canvas.FillRect(Rect(left, hexTop - 4.0f, left + width, hexTop - 3.0f), c.border);
            }
            EnsureHexCache(canvas, width);
            const float availH = bottom - hexTop;
            const float contentH = static_cast<float>(hexLines_.size()) * kHexLineH;
            previewScrollContentH_ = (hexTop - top) + contentH;
            const float maxScroll = std::max(0.0f, contentH - std::max(0.0f, availH));
            previewScrollMax_ = maxScroll;
            if (previewScroll_ > maxScroll) previewScroll_ = maxScroll;
            if (previewScroll_ < 0.0f) previewScroll_ = 0.0f;
            if (hexLines_.empty()) {
                canvas.DrawText(L"（无数据）", left, hexTop, 12.0f, c.subtext, false, width, false, 0);
            } else {
                canvas.PushClip(Rect(left, hexTop, left + width, bottom));
                int first = static_cast<int>(std::floor(previewScroll_ / kHexLineH));
                if (first < 0) first = 0;
                const float hexFont = hexCacheSplit_ ? 11.0f : 12.0f;
                for (int i = first; i < static_cast<int>(hexLines_.size()); ++i) {
                    const float y = hexTop + static_cast<float>(i) * kHexLineH - previewScroll_;
                    if (y > bottom) break;
                    canvas.DrawText(hexLines_[static_cast<size_t>(i)], left, y, hexFont, c.text, false, 0.0f, false,
                                    0);
                }
                canvas.PopClip();
            }
        }
        canvas.PopClip();
        DrawScrollbar(canvas, previewContent_, previewScrollContentH_, previewContent_.Height(), previewScroll_);
    }

    std::wstring BusyText() const {
        if (taskKind_ == TaskKind::Open) return L"正在打开归档…";
        const int done = taskDone_.load();
        const int total = taskTotal_.load();
        std::wstring s = taskKind_ == TaskKind::Create ? L"正在创建归档" : L"正在解压";
        if (cancel_.load()) s = L"正在取消";
        if (total > 0) s += L" " + std::to_wstring(done) + L"/" + std::to_wstring(total);
        return s + L"…";
    }

    void DrawStatus(Canvas& canvas) {
        const ThemeColors& c = canvas.Colors();
        canvas.FillRect(status_, c.bg);
        canvas.DrawLine(status_.left, status_.top + 0.5f, status_.right, status_.top + 0.5f, c.border, 1.0f);
        const bool busy = TaskRunning();
        const float left = status_.left + 12.0f;
        if (busy) {
            const bool showCancel = taskKind_ == TaskKind::Create || taskKind_ == TaskKind::Extract;
            float msgMax = status_.Width() - 24.0f - (showCancel ? 78.0f : 12.0f);
            if (taskKind_ != TaskKind::Open) {
                const float barRight = showCancel ? statusCancelBtn_.left - 10.0f : status_.right - 12.0f;
                const float barW = 140.0f;
                const float barLeft = barRight - barW;
                const Rect bar(barLeft, status_.top + 10.0f, barRight, status_.top + 16.0f);
                canvas.FillRoundRect(bar, 3.0f, c.border);
                const int total = taskTotal_.load();
                const int done = taskDone_.load();
                float fraction = total > 0 ? static_cast<float>(done) / static_cast<float>(total) : 0.0f;
                if (fraction < 0.0f) fraction = 0.0f;
                if (fraction > 1.0f) fraction = 1.0f;
                if (fraction > 0.0f) {
                    canvas.FillRoundRect(Rect(bar.left, bar.top, bar.left + bar.Width() * fraction, bar.bottom), 3.0f,
                                         c.accent);
                }
                msgMax = barLeft - 12.0f - left;
            }
            const std::wstring msg = Elide(canvas, BusyText(), std::max(20.0f, msgMax), 12.0f);
            canvas.DrawText(msg, left, status_.top + 5.0f, 12.0f, c.text, false, std::max(20.0f, msgMax), false, 0);
            if (showCancel) {
                WidgetButton(canvas, statusCancelBtn_, L"取消", ButtonStyle::Normal,
                             CursorIn(canvas, statusCancelBtn_), false, cancel_.load(), false);
            }
            return;
        }
        const std::wstring msg = statusMessage_.empty() ? std::wstring(L"就绪") : statusMessage_;
        float rightW = 0.0f;
        std::wstring info;
        if (haveArchive_) {
            info = std::to_wstring(totalFiles_) + L" 个项目 · " + std::to_wstring(sel_.size()) + L" 个选中 · " +
                   FormatSize(totalBytes_);
            if (!uiProfileName_.empty() && ToLower(uiProfileName_) != L"none") info += L" · 方案 " + uiProfileName_;
            rightW = std::min(canvas.MeasureTextWidth(info, 12.0f, false), status_.Width() * 0.5f) + 12.0f;
        }
        const float msgMax = std::max(40.0f, status_.Width() - 24.0f - rightW);
        canvas.DrawText(Elide(canvas, msg, msgMax, 12.0f), left, status_.top + 5.0f, 12.0f,
                        statusIsError_ ? c.danger : c.text, false, msgMax, false, 0);
        if (!info.empty()) {
            const float infoMax = std::min(canvas.MeasureTextWidth(info, 12.0f, false), status_.Width() * 0.5f);
            canvas.DrawText(Elide(canvas, info, infoMax, 12.0f), status_.right - 12.0f - infoMax, status_.top + 5.0f,
                            12.0f, c.subtext, false, infoMax, false, 2);
        }
    }

    void DrawBusyOverlay(Canvas& canvas) {
        if (!body_.Width() || !body_.Height()) return;
        const ThemeColors& c = canvas.Colors();
        canvas.FillRect(body_, canvas.IsDark() ? D2D1::ColorF(0, 0, 0, 0.55f) : D2D1::ColorF(0, 0, 0, 0.30f));
        const float w = 260.0f;
        const float h = 76.0f;
        const float cx = body_.left + body_.Width() * 0.5f;
        const float cy = body_.top + body_.Height() * 0.5f;
        const Rect card(cx - w * 0.5f, cy - h * 0.5f, cx + w * 0.5f, cy + h * 0.5f);
        canvas.FillRoundRect(card, 8.0f, c.bg);
        canvas.StrokeRoundRect(card, 8.0f, c.border, 1.0f);
        canvas.DrawText(L"正在打开归档…", card.left, card.top + 26.0f, 14.0f, c.text, false, w, false, 1);
    }

    void DrawNewArchiveModal(Canvas& canvas) {
        const ThemeColors& c = canvas.Colors();
        DrawModalCard(canvas, L"新建归档");
        const float lx = modalCard_.left + 24.0f;
        const float lw = modalCard_.Width() - 48.0f;
        auto label = [&](const std::wstring& text, float y) {
            canvas.DrawText(text, lx, y, 12.0f, c.subtext, false, lw, false, 0);
        };
        label(L"源目录", naSourceLabelY_);
        DrawInputBox(canvas, naSourceEdit_, naSourceEditCtl_.Hwnd());
        WidgetButton(canvas, naSourceBrowse_, L"浏览…", ButtonStyle::Normal, CursorIn(canvas, naSourceBrowse_));
        label(L"输出文件", naOutputLabelY_);
        DrawInputBox(canvas, naOutputEdit_, naOutputEditCtl_.Hwnd());
        WidgetButton(canvas, naOutputBrowse_, L"浏览…", ButtonStyle::Normal, CursorIn(canvas, naOutputBrowse_));
        label(L"压缩选项", naOptionsLabelY_);
        WidgetCheckbox(canvas, lx, naCompressHit_.top + 4.0f, L"压缩文件", newArchCompress_,
                       CursorIn(canvas, naCompressHit_), false);
        canvas.DrawText(L"级别", naLevelMinus_.left - 46.0f, naLevelMinus_.top + 6.0f, 12.0f, c.subtext, false, 40.0f,
                        false, 0);
        const bool levelEnabled = newArchCompress_;
        WidgetButton(canvas, naLevelMinus_, L"-", ButtonStyle::Normal, levelEnabled && CursorIn(canvas, naLevelMinus_),
                     false, !levelEnabled);
        canvas.DrawText(std::to_wstring(newArchLevel_), naLevelValue_.left, naLevelValue_.top + 5.0f, 13.0f,
                        levelEnabled ? c.text : c.disabledText, true, naLevelValue_.Width(), false, 1);
        WidgetButton(canvas, naLevelPlus_, L"+", ButtonStyle::Normal, levelEnabled && CursorIn(canvas, naLevelPlus_),
                     false, !levelEnabled);
        label(L"加密方案", naSchemeLabelY_);
        std::wstring schemeLabel = L"无加密";
        if (newArchSchemeIdx_ >= 0 && static_cast<size_t>(newArchSchemeIdx_) < newArchLabels_.size()) {
            schemeLabel = newArchLabels_[static_cast<size_t>(newArchSchemeIdx_)];
        }
        WidgetButton(canvas, naSchemeBtn_, schemeLabel, ButtonStyle::Normal, CursorIn(canvas, naSchemeBtn_));
        if (IsManualScheme()) {
            label(L"手动密钥（十六进制）", naKeyLabelY_);
            DrawInputBox(canvas, naKeyEdit_, naKeyEditCtl_.Hwnd());
        }
        if (!modalError_.empty()) {
            canvas.DrawText(Elide(canvas, modalError_, lw, 12.0f), lx, naErrorY_, 12.0f, c.danger, false, lw, false, 0);
        }
        WidgetButton(canvas, naCancel_, L"取消", ButtonStyle::Normal, CursorIn(canvas, naCancel_));
        WidgetButton(canvas, naStart_, L"开始创建", ButtonStyle::Primary, CursorIn(canvas, naStart_));
    }

    void DrawExtractModal(Canvas& canvas) {
        const ThemeColors& c = canvas.Colors();
        DrawModalCard(canvas, L"解压条目");
        const float lx = modalCard_.left + 24.0f;
        const float lw = modalCard_.Width() - 48.0f;
        canvas.DrawText(L"目标目录", lx, exDestLabelY_, 12.0f, c.subtext, false, lw, false, 0);
        DrawInputBox(canvas, exDestEdit_, exDestEditCtl_.Hwnd());
        WidgetButton(canvas, exDestBrowse_, L"浏览…", ButtonStyle::Normal, CursorIn(canvas, exDestBrowse_));
        canvas.DrawText(Elide(canvas, extractRangeText_, lw, 13.0f), lx, exRangeY_, 13.0f, c.text, false, lw, false, 0);
        canvas.DrawText(L"重名策略", lx, exPolicyLabelY_, 12.0f, c.subtext, false, lw, false, 0);
        WidgetButton(canvas, exSkip_, L"跳过", ButtonStyle::Normal, CursorIn(canvas, exSkip_), false, false,
                     extractPolicy_ == Xp3ConflictPolicy::Skip);
        WidgetButton(canvas, exOverwrite_, L"覆盖", ButtonStyle::Normal, CursorIn(canvas, exOverwrite_), false, false,
                     extractPolicy_ == Xp3ConflictPolicy::Overwrite);
        WidgetButton(canvas, exRename_, L"重命名", ButtonStyle::Normal, CursorIn(canvas, exRename_), false, false,
                     extractPolicy_ == Xp3ConflictPolicy::Rename);
        canvas.DrawText(L"跳过：保留已存在的文件；覆盖：替换已存在的文件；重命名：为已存在文件生成新名称", lx,
                        exPolicyDescY_, 12.0f, c.subtext, false, lw, true, 0);
        if (!modalError_.empty()) {
            canvas.DrawText(Elide(canvas, modalError_, lw, 12.0f), lx, exErrorY_, 12.0f, c.danger, false, lw, false, 0);
        }
        WidgetButton(canvas, exCancel_, L"取消", ButtonStyle::Normal, CursorIn(canvas, exCancel_));
        WidgetButton(canvas, exStart_, L"开始解压", ButtonStyle::Primary, CursorIn(canvas, exStart_));
    }

    std::wstring ThemeLabel() const {
        switch (settings_.theme) {
        case 1: return L"浅色";
        case 2: return L"深色";
        default: return L"跟随系统";
        }
    }

    void DrawSettingsModal(Canvas& canvas) {
        const ThemeColors& c = canvas.Colors();
        DrawModalCard(canvas, L"设置");
        const float bx = modalCard_.left + 24.0f;
        const float bw = modalCard_.Width() - 48.0f;
        auto hover = [&](const Rect& r) { return CursorIn(canvas, r); };
        canvas.PushClip(stBody_);

        WidgetSectionTitle(canvas, bx, stAppearanceTitleY_, bw, L"外观");
        canvas.DrawText(L"主题", bx, stThemeLabelY_, 13.0f, c.text, false, 120.0f, false, 0);
        WidgetButton(canvas, stThemeBtn_, ThemeLabel(), ButtonStyle::Normal, hover(stThemeBtn_));
        canvas.DrawText(L"强调色", bx, stAccentLabelY_, 13.0f, c.text, false, 120.0f, false, 0);
        static const wchar_t* kPresets[5] = {L"#0078D4", L"#8764B8", L"#107C10", L"#CA5010", L"#C42B1C"};
        static const uint32_t kPresetRgb[5] = {0x0078D4, 0x8764B8, 0x107C10, 0xCA5010, 0xC42B1C};
        for (int i = 0; i < 5; ++i) {
            canvas.FillRoundRect(stSwatch_[i], 6.0f, D2D1::ColorF(kPresetRgb[i], 1.0f));
            const bool selected = ToLower(settings_.accentHex) == ToLower(kPresets[i]);
            canvas.StrokeRoundRect(stSwatch_[i], 6.0f,
                                   selected ? c.text : (hover(stSwatch_[i]) ? c.accent : c.border),
                                   selected ? 2.0f : 1.0f);
        }
        canvas.DrawText(Elide(canvas, settings_.accentHex, std::max(40.0f, bw - 320.0f), 12.0f), bx + 322.0f,
                        stAccentHexY_, 12.0f, c.subtext, false, std::max(40.0f, bw - 320.0f), false, 0);

        WidgetSectionTitle(canvas, bx, stPreviewTitleY_, bw, L"预览");
        WidgetCheckbox(canvas, bx, stAutoPlayY_, L"自动播放音频", settings_.autoPlayAudio,
                       hover(stAutoPlayHit_), false);
        WidgetCheckbox(canvas, bx, stWrapY_, L"文本自动换行", settings_.textWrap, hover(stWrapHit_), false);
        canvas.DrawText(L"十六进制每行字节数", bx, stHexLabelY_, 13.0f, c.text, false, 170.0f, false, 0);
        WidgetButton(canvas, stHexBtn_, std::to_wstring(settings_.hexBytesPerLine) + L" 字节/行",
                     ButtonStyle::Normal, hover(stHexBtn_));

        WidgetSectionTitle(canvas, bx, stAssocTitleY_, bw, L"文件关联");
        auto line = [&](float y, const std::wstring& text) {
            canvas.DrawText(Elide(canvas, text, bw, 13.0f), bx, y, 13.0f, c.text, false, bw, false, 0);
        };
        line(stAssocLine1Y_, std::wstring(L"注册状态：") + (assoc_.progIdRegistered ? L"已注册" : L"未注册"));
        line(stAssocLine2Y_, std::wstring(L"是否默认打开方式：") + (assoc_.isOurDefault ? L"是" : L"否"));
        std::wstring current = assoc_.currentDefaultName;
        if (current.empty()) current = assoc_.currentDefaultProgId;
        if (current.empty()) current = L"未知";
        else if (!assoc_.currentDefaultName.empty() && !assoc_.currentDefaultProgId.empty()) {
            current += L"（" + assoc_.currentDefaultProgId + L"）";
        }
        line(stAssocLine3Y_, L"当前默认：" + current);
        WidgetButton(canvas, stAssocRegister_, L"注册为 .xp3 打开方式", ButtonStyle::Normal,
                     hover(stAssocRegister_));
        WidgetButton(canvas, stAssocDefault_, L"设为默认打开方式", ButtonStyle::Normal, hover(stAssocDefault_));
        WidgetButton(canvas, stAssocRefresh_, L"刷新", ButtonStyle::Normal, hover(stAssocRefresh_));
        WidgetButton(canvas, stAssocRestore_, L"恢复默认（移除关联）", ButtonStyle::Danger, hover(stAssocRestore_));

        WidgetSectionTitle(canvas, bx, stRecentTitleY_, bw, L"最近归档");
        if (settings_.recentArchives.empty()) {
            canvas.DrawText(L"（暂无最近归档）", bx + 4.0f, stRecentEmptyY_, 12.0f, c.subtext, false, bw, false, 0);
        } else {
            for (size_t i = 0; i < stRecentRects_.size() && i < settings_.recentArchives.size(); ++i) {
                const Rect& r = stRecentRects_[i];
                if (hover(r)) canvas.FillRoundRect(r, 4.0f, c.hover);
                const std::wstring& path = settings_.recentArchives[i];
                const float nameW = r.Width() * 0.4f;
                canvas.DrawText(Elide(canvas, PathFileName(path), nameW, 12.0f), r.left + 6.0f, r.top + 3.0f, 12.0f,
                                c.text, false, nameW, false, 0);
                const float dirX = r.left + nameW + 12.0f;
                canvas.DrawText(Elide(canvas, PathDirName(path), r.right - dirX - 4.0f, 12.0f), dirX, r.top + 3.0f,
                                12.0f, c.subtext, false, std::max(10.0f, r.right - dirX - 4.0f), false, 0);
            }
        }
        WidgetButton(canvas, stRecentClear_, L"清空最近归档", ButtonStyle::Normal, hover(stRecentClear_));

        WidgetSectionTitle(canvas, bx, stOtherTitleY_, bw, L"其他");
        canvas.DrawText(Elide(canvas, L"数据目录：" + SettingsDir(), bw, 12.0f), bx, stDataDirY_, 12.0f, c.subtext, false,
                        bw, false, 0);
        WidgetButton(canvas, stOpenDir_, L"打开数据目录", ButtonStyle::Normal, hover(stOpenDir_));
        WidgetButton(canvas, stCleanCache_, L"清理预览缓存", ButtonStyle::Normal, hover(stCleanCache_));
        canvas.DrawText(L"KrkrSuite 0.1.0 · XP3 工作区", bx, stAboutY_, 12.0f, c.subtext, false, bw, false, 0);
        canvas.PopClip();
        DrawScrollbar(canvas, stBody_, stBody_.Height() + settingsContentH_, stBody_.Height(), settingsScroll_);

        const float msgX = modalCard_.left + 24.0f;
        const float msgMax = std::max(20.0f, stDone_.left - 12.0f - msgX);
        if (!settingsMessage_.empty()) {
            canvas.DrawText(Elide(canvas, settingsMessage_, msgMax, 12.0f), msgX, stDone_.top + 8.0f, 12.0f,
                            settingsMessageIsError_ ? c.danger : c.subtext, false, msgMax, false, 0);
        }
        WidgetButton(canvas, stDone_, L"完成", ButtonStyle::Primary, hover(stDone_));
    }

    void DrawEncryptionModal(Canvas& canvas) {
        const ThemeColors& c = canvas.Colors();
        DrawModalCard(canvas, L"加密方案");
        const float bx = modalCard_.left + 24.0f;
        const float bw = modalCard_.Width() - 48.0f;
        const std::wstring profileText =
            encProfileCopy_.empty() ? std::wstring(L"未打开") : (ToLower(encProfileCopy_) == L"none" ? L"无加密" : encProfileCopy_);
        canvas.DrawText(Elide(canvas, L"当前方案：" + profileText, bw, 13.0f), bx, enCurProfileY_, 13.0f, c.text, false,
                        bw, false, 0);
        canvas.DrawText(Elide(canvas, L"检测状态：" + (encDetectionCopy_.empty() ? std::wstring(L"未知") : encDetectionCopy_),
                              bw, 13.0f),
                        bx, enCurDetectY_, 13.0f, c.text, false, bw, false, 0);
        canvas.DrawText(L"候选方案（点击选择，再点“应用”）", bx, enCandLabelY_ + 2.0f, 12.0f, c.subtext, false, bw,
                        false, 0);

        canvas.PushClip(enBody_);
        if (!encShowCandidates_) {
            canvas.DrawText(L"未检测到加密", enBody_.left, enBody_.top + 14.0f, 13.0f, c.subtext, false,
                            enBody_.Width(), false, 1);
        } else {
            for (size_t i = 0; i < enRowRects_.size() && i < encCandidatesCopy_.size(); ++i) {
                const Rect& row = enRowRects_[i];
                if (row.bottom <= enBody_.top || row.top >= enBody_.bottom) continue;
                const bool selected = encCandidatesCopy_[i].profile == encSelectedProfile_;
                const bool hover = !selected && CursorIn(canvas, row) && row.top >= enBody_.top &&
                                   row.bottom <= enBody_.bottom;
                if (selected) canvas.FillRoundRect(row, 4.0f, c.selectedBg);
                else if (hover) canvas.FillRoundRect(row, 4.0f, c.hover);
                const float tx = row.left + 10.0f;
                const float tw = row.Width() - 20.0f;
                const float scoreW = 54.0f;
                canvas.DrawText(Elide(canvas, encCandidatesCopy_[i].profile, tw - scoreW - 8.0f, 13.0f, selected), tx,
                                row.top + 3.0f, 13.0f, c.text, selected, tw - scoreW - 8.0f, false, 0);
                canvas.DrawText(std::to_wstring(encCandidatesCopy_[i].score), row.left + row.Width() - 10.0f - scoreW,
                                row.top + 4.0f, 12.0f, c.subtext, false, scoreW, false, 2);
                canvas.DrawText(Elide(canvas, encCandidatesCopy_[i].evidence, tw, 11.0f), tx, row.top + 20.0f, 11.0f,
                                c.subtext, false, tw, false, 0);
            }
        }
        canvas.PopClip();
        DrawScrollbar(canvas, enBody_, static_cast<float>(encCandidatesCopy_.size()) * kEncRowH, enBody_.Height(),
                      encScroll_);

        canvas.DrawText(L"手动密钥（十六进制）", bx, enKeyLabelY_, 12.0f, c.subtext, false, bw, false, 0);
        DrawInputBox(canvas, enKeyEdit_, enKeyEditCtl_.Hwnd());
        WidgetButton(canvas, enApply_, L"应用", ButtonStyle::Primary, CursorIn(canvas, enApply_), false, !haveArchive_);
        if (modalBusy_) {
            canvas.DrawText(L"正在应用加密方案…", bx, enErrorY_, 12.0f, c.accent, false, bw, false, 0);
        } else if (!modalError_.empty()) {
            canvas.DrawText(Elide(canvas, modalError_, bw, 12.0f), bx, enErrorY_, 12.0f, c.danger, false, bw, false, 0);
        }
        WidgetButton(canvas, enClose_, L"关闭", ButtonStyle::Normal, CursorIn(canvas, enClose_));
    }

    void DrawModal(Canvas& canvas) {
        const ThemeColors& c = canvas.Colors();
        const D2D1_COLOR_F overlay = canvas.IsDark() ? D2D1::ColorF(0, 0, 0, 0.55f) : D2D1::ColorF(0, 0, 0, 0.30f);
        canvas.FillRect(bounds_, overlay);
        (void)c;
        switch (modal_) {
        case ModalKind::NewArchive: DrawNewArchiveModal(canvas); break;
        case ModalKind::Extract: DrawExtractModal(canvas); break;
        case ModalKind::Settings: DrawSettingsModal(canvas); break;
        case ModalKind::Encryption: DrawEncryptionModal(canvas); break;
        default: break;
        }
    }

    void Paint(Canvas& canvas) {
        const float s = canvas.Scale() > 0.0f ? canvas.Scale() : 1.0f;
        if (std::fabs(s - scale_) > 0.001f) {
            scale_ = s;
            ApplyNativeEdits();
        }
        SyncEditDark(canvas.IsDark());
        if (!boundsOk_ || bounds_.Width() < 200.0f || bounds_.Height() < 150.0f) {
            return;
        }
        const ThemeColors& c = canvas.Colors();
        canvas.FillRect(bounds_, c.bg);
        DrawToolbar(canvas);
        if (!haveArchive_) {
            DrawEmpty(canvas);
        } else {
            DrawTree(canvas);
            DrawCenter(canvas);
            DrawPreview(canvas);
            canvas.DrawLine(treePanel_.right + 0.5f, body_.top, treePanel_.right + 0.5f, body_.bottom, c.border, 1.0f);
            canvas.DrawLine(previewPanel_.left + 0.5f, body_.top, previewPanel_.left + 0.5f, body_.bottom, c.border,
                            1.0f);
        }
        DrawStatus(canvas);
        if (taskKind_ == TaskKind::Open && modal_ == ModalKind::None) {
            DrawBusyOverlay(canvas);
        }
        if (modal_ != ModalKind::None && active_) {
            DrawModal(canvas);
        }
    }
};

LRESULT CALLBACK Xp3Workspace::Impl::EditSubclassProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto& map = EditProcMap();
    auto it = map.find(hwnd);
    if (it == map.end()) return DefWindowProcW(hwnd, msg, wParam, lParam);
    Impl* self = static_cast<Impl*>(it->second.impl);
    WNDPROC old = it->second.old;
    if (msg == WM_NCDESTROY) {
        map.erase(it);
        return old ? CallWindowProcW(old, hwnd, msg, wParam, lParam) : DefWindowProcW(hwnd, msg, wParam, lParam);
    }
    if (!self) {
        return old ? CallWindowProcW(old, hwnd, msg, wParam, lParam) : DefWindowProcW(hwnd, msg, wParam, lParam);
    }
    if (msg == WM_SETFOCUS || msg == WM_KILLFOCUS) {
        // 输入框焦点边框依赖 GetFocus()，焦点变化后需要重绘父窗口。
        self->Invalidate();
    }
    if (msg == WM_KEYDOWN) {
        if (wParam == VK_RETURN) {
            if (self->modal_ != ModalKind::None) self->ConfirmModal();
            return 0;
        }
        if (wParam == VK_ESCAPE) {
            if (self->modal_ != ModalKind::None) {
                self->CloseModal();
                return 0;
            }
            if (hwnd == self->searchEdit_.Hwnd()) {
                self->HandleSearchEscape();
                return 0;
            }
            return 0;
        }
    }
    const LRESULT result = old ? CallWindowProcW(old, hwnd, msg, wParam, lParam)
                               : DefWindowProcW(hwnd, msg, wParam, lParam);
    const bool textMaybeChanged =
        msg == WM_CHAR || msg == WM_IME_CHAR || msg == WM_PASTE || msg == WM_CUT || msg == WM_CLEAR ||
        msg == WM_UNDO || msg == WM_IME_COMPOSITION || msg == WM_IME_ENDCOMPOSITION ||
        (msg == WM_KEYDOWN && (wParam == VK_BACK || wParam == VK_DELETE));
    if (textMaybeChanged && self) {
        if (self->modal_ == ModalKind::None) {
            if (hwnd == self->searchEdit_.Hwnd()) self->SyncSearchFromEdit();
        } else if (self->modal_ == ModalKind::Encryption && hwnd == self->enKeyEditCtl_.Hwnd()) {
            const std::wstring text = Trim(self->enKeyEditCtl_.GetText());
            if (!text.empty() && !self->encSelectedProfile_.empty()) {
                self->encSelectedProfile_.clear();
                self->Invalidate();
            }
        }
    }
    return result;
}

// ---------------------------------------------------------------------------
// Xp3Workspace 公共接口
// ---------------------------------------------------------------------------

Xp3Workspace::Xp3Workspace(HWND hwnd, Xp3WorkspaceHost host) : impl_(new Impl()) {
    impl_->hwnd_ = hwnd;
    impl_->host_ = std::move(host);
    impl_->settings_ = Settings::Load(nullptr);
    impl_->scale_ = QueryWindowScale(hwnd);
    Xp3ProfileRegistry::Instance().LoadUserProfiles(ProfilesDir());
    impl_->Layout();
}

Xp3Workspace::~Xp3Workspace() = default;

void Xp3Workspace::SetBounds(const Rect& bounds) {
    float newScale = impl_->scale_;
    if (impl_->hwnd_) {
        const float q = QueryWindowScale(impl_->hwnd_);
        if (q > 0.0f) newScale = q;
    }
    // Paint 中会同步布局；若边界与缩放未变则不要重新布局并 Invalidate，
    // 否则 WM_PAINT 会不断把自己标脏，饿死任务定时器。
    if (impl_->bounds_.left == bounds.left && impl_->bounds_.top == bounds.top &&
        impl_->bounds_.right == bounds.right && impl_->bounds_.bottom == bounds.bottom &&
        std::fabs(newScale - impl_->scale_) < 1e-4f) {
        return;
    }
    impl_->bounds_ = bounds;
    impl_->scale_ = newScale;
    impl_->Layout();
    impl_->ApplyNativeEdits();
    impl_->Invalidate();
}

void Xp3Workspace::Paint(Canvas& canvas) { impl_->Paint(canvas); }

void Xp3Workspace::OnClick(float x, float y, bool ctrl, bool shift) { impl_->OnClick(x, y, ctrl, shift); }

void Xp3Workspace::OnDoubleClick(float x, float y, bool ctrl, bool shift) {
    (void)ctrl;
    (void)shift;
    impl_->OnDoubleClick(x, y);
}

void Xp3Workspace::OnKeyDown(WPARAM vk, bool ctrl, bool shift) { impl_->OnKeyDown(vk, ctrl, shift); }

void Xp3Workspace::OnWheel(float delta, float x, float y) { impl_->OnWheel(delta, x, y); }

void Xp3Workspace::OnResize() { impl_->OnResize(); }

void Xp3Workspace::OnTimer() { impl_->OnTimer(); }

void Xp3Workspace::OnDropFiles(const std::vector<std::wstring>& files) { impl_->OnDropFiles(files); }

bool Xp3Workspace::OnClose() { return impl_->OnClose(); }

void Xp3Workspace::SetActive(bool active) { impl_->SetActive(active); }

void Xp3Workspace::SetWindowActive(bool active) { impl_->SetWindowActive(active); }

void Xp3Workspace::OpenArchive(const std::wstring& path) { impl_->OpenArchive(path); }

bool Xp3Workspace::HasActiveTask() const { return impl_->TaskRunning() || impl_->worker_.joinable(); }

std::wstring Xp3Workspace::Title() const {
    return impl_->uiArchivePath_.empty() ? std::wstring() : PathFileName(impl_->uiArchivePath_);
}

} // namespace krkr
