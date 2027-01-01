// XP3 工具工作区组件：XP3Tool 窗口与 KrkrTool 的 XP3 工具页共用。
#pragma once
#include "../core/core.h"
#include "../ui/canvas.h"

namespace krkr {

struct Xp3WorkspaceHost {
    bool embedded = false;                                   // true = 嵌入 KrkrTool 页面
    std::function<void()> onSettingsChanged;                 // 工作区设置变更后通知宿主（应用主题等）
    std::function<void(const std::wstring&)> onTitleChanged; // 归档名变化，用于设置窗口标题
    std::function<std::wstring()> getXp3ToolPath;            // 文件关联注册用的 XP3Tool.exe 路径
    std::function<void()> requestRepaint;                    // 后台线程完成后请求重绘
};

class Xp3Workspace {
public:
    Xp3Workspace(HWND hwnd, Xp3WorkspaceHost host);
    ~Xp3Workspace();
    Xp3Workspace(const Xp3Workspace&) = delete;
    Xp3Workspace& operator=(const Xp3Workspace&) = delete;

    void SetBounds(const Rect& bounds); // 客户区 DIP 坐标内的工作区矩形
    void Paint(Canvas& canvas);
    void OnClick(float x, float y, bool ctrl, bool shift);
    void OnDoubleClick(float x, float y, bool ctrl, bool shift);
    void OnKeyDown(WPARAM vk, bool ctrl, bool shift);
    void OnWheel(float delta, float x, float y);
    void OnResize();
    void OnTimer();
    void OnDropFiles(const std::vector<std::wstring>& files);
    bool OnClose();
    // 宿主切换页面时调用：false 隐藏工作区的原生控件并停止输入处理，true 恢复。
    void SetActive(bool active);
    // 窗口激活状态：失活时不显示悬停高亮和输入框焦点边框。
    void SetWindowActive(bool active);

    // 打开归档（已打开时切换，后台执行）；也接受命令行/拖放入口。
    void OpenArchive(const std::wstring& path);
    bool HasActiveTask() const;
    std::wstring Title() const; // 未打开归档时返回空

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace krkr
