// KrkrSuite 原生文件对话框与文本格式化工具实现。
#include "dialog.h"
#include <objbase.h>
#include <shobjidl.h>
#include <shlwapi.h>
#include <shlobj.h>
#include <cwctype>
#include <cstdio>
#include <string>
#include <vector>

#pragma comment(lib, "uuid.lib")

namespace krkr {
namespace {

// COM 初始化守卫：进入时未初始化则自行初始化并在析构时反初始化。
class ComScope {
public:
    ComScope() {
        const HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        owned_ = SUCCEEDED(hr);
    }
    ~ComScope() {
        if (owned_) CoUninitialize();
    }
    ComScope(const ComScope&) = delete;
    ComScope& operator=(const ComScope&) = delete;

private:
    bool owned_ = false;
};

// 把 "名称|模式|名称|模式" 拆成 COMDLG_FILTERSPEC；字符串由 parts 持有。
struct FilterHolder {
    std::vector<std::wstring> parts;
    std::vector<COMDLG_FILTERSPEC> specs;

    explicit FilterHolder(const std::wstring& filter) {
        if (filter.empty()) return;
        size_t start = 0;
        while (start <= filter.size()) {
            const size_t pos = filter.find(L'|', start);
            if (pos == std::wstring::npos) {
                parts.push_back(filter.substr(start));
                break;
            }
            parts.push_back(filter.substr(start, pos - start));
            start = pos + 1;
            if (start == filter.size()) break; // 忽略末尾竖线产生的空项
        }
        while (!parts.empty() && parts.back().empty()) parts.pop_back();
        while (parts.size() % 2 != 0) parts.push_back(L"*.*");
        specs.reserve(parts.size() / 2);
        for (size_t i = 0; i + 1 < parts.size(); i += 2) {
            COMDLG_FILTERSPEC spec{};
            spec.pszName = parts[i].c_str();
            spec.pszSpec = parts[i + 1].c_str();
            specs.push_back(spec);
        }
    }

    const COMDLG_FILTERSPEC* data() const { return specs.empty() ? nullptr : specs.data(); }
    UINT count() const { return static_cast<UINT>(specs.size()); }
};

void ApplyFilter(IFileDialog* dlg, const FilterHolder& holder) {
    if (holder.count() > 0) dlg->SetFileTypes(holder.count(), holder.data());
}

void SetInitialFolder(IFileDialog* dlg, const std::wstring& dir) {
    if (dir.empty()) return;
    IShellItem* item = nullptr;
    if (SUCCEEDED(SHCreateItemFromParsingName(dir.c_str(), nullptr, IID_PPV_ARGS(&item))) && item) {
        dlg->SetFolder(item);
        item->Release();
    }
}

bool GetResultPath(IFileDialog* dlg, std::wstring* out) {
    if (!out) return false;
    out->clear();
    IShellItem* item = nullptr;
    if (FAILED(dlg->GetResult(&item)) || !item) return false;
    bool ok = false;
    PWSTR path = nullptr;
    if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path) {
        *out = path;
        CoTaskMemFree(path);
        ok = !out->empty();
    }
    item->Release();
    return ok;
}

std::wstring TrimCopy(const std::wstring& s) {
    size_t b = 0;
    size_t e = s.size();
    while (b < e && iswspace(s[b])) ++b;
    while (e > b && iswspace(s[e - 1])) --e;
    return s.substr(b, e - b);
}

} // namespace

bool PickOpenFile(HWND owner, const std::wstring& title, const std::wstring& filter,
                  const std::wstring& initialDir, std::wstring* out) {
    if (!out) return false;
    ComScope com;
    IFileOpenDialog* dlg = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg))) || !dlg) {
        return false;
    }
    DWORD options = 0;
    if (SUCCEEDED(dlg->GetOptions(&options))) {
        dlg->SetOptions(options | FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST | FOS_PATHMUSTEXIST);
    }
    if (!title.empty()) dlg->SetTitle(title.c_str());
    FilterHolder holder(filter);
    ApplyFilter(dlg, holder);
    SetInitialFolder(dlg, initialDir);
    bool ok = false;
    if (SUCCEEDED(dlg->Show(owner))) ok = GetResultPath(dlg, out);
    dlg->Release();
    return ok;
}

bool PickSaveFile(HWND owner, const std::wstring& title, const std::wstring& filter,
                  const std::wstring& defaultExt, const std::wstring& defaultName, std::wstring* out) {
    if (!out) return false;
    ComScope com;
    IFileSaveDialog* dlg = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg))) || !dlg) {
        return false;
    }
    DWORD options = 0;
    if (SUCCEEDED(dlg->GetOptions(&options))) {
        dlg->SetOptions(options | FOS_FORCEFILESYSTEM | FOS_OVERWRITEPROMPT | FOS_PATHMUSTEXIST | FOS_NOREADONLYRETURN);
    }
    if (!title.empty()) dlg->SetTitle(title.c_str());
    FilterHolder holder(filter);
    ApplyFilter(dlg, holder);
    if (!defaultExt.empty()) {
        std::wstring ext = defaultExt;
        if (!ext.empty() && ext[0] == L'.') ext.erase(0, 1);
        if (!ext.empty()) dlg->SetDefaultExtension(ext.c_str());
    }
    if (!defaultName.empty()) dlg->SetFileName(defaultName.c_str());
    bool ok = false;
    if (SUCCEEDED(dlg->Show(owner))) ok = GetResultPath(dlg, out);
    dlg->Release();
    return ok;
}

bool PickFolder(HWND owner, const std::wstring& title, const std::wstring& initialDir, std::wstring* out) {
    if (!out) return false;
    ComScope com;
    IFileOpenDialog* dlg = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg))) || !dlg) {
        return false;
    }
    DWORD options = 0;
    if (SUCCEEDED(dlg->GetOptions(&options))) {
        dlg->SetOptions(options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
    }
    if (!title.empty()) dlg->SetTitle(title.c_str());
    SetInitialFolder(dlg, initialDir);
    bool ok = false;
    if (SUCCEEDED(dlg->Show(owner))) ok = GetResultPath(dlg, out);
    dlg->Release();
    return ok;
}

std::wstring FormatSize(uint64_t bytes) {
    wchar_t buf[64];
    if (bytes < 1024) {
        swprintf_s(buf, L"%llu B", static_cast<unsigned long long>(bytes));
        return std::wstring(buf);
    }
    static const wchar_t* const units[] = {L"KB", L"MB", L"GB", L"TB"};
    double value = static_cast<double>(bytes) / 1024.0;
    int unit = 0;
    while (value >= 1024.0 && unit < 3) {
        value /= 1024.0;
        ++unit;
    }
    swprintf_s(buf, L"%.1f %s", value, units[unit]);
    return std::wstring(buf);
}

std::wstring ElideMiddle(const std::wstring& s, size_t maxChars) {
    if (maxChars == 0) return std::wstring();
    if (s.size() <= maxChars) return s;
    if (maxChars == 1) return std::wstring(L"…");
    const size_t keep = maxChars - 1;
    const size_t head = (keep + 1) / 2;
    const size_t tail = keep - head;
    std::wstring result;
    result.reserve(maxChars);
    result.append(s, 0, head);
    result.push_back(L'…');
    if (tail > 0) result.append(s, s.size() - tail, tail);
    return result;
}

std::wstring ElideEnd(const std::wstring& s, size_t maxChars) {
    if (maxChars == 0) return std::wstring();
    if (s.size() <= maxChars) return s;
    if (maxChars == 1) return std::wstring(L"…");
    std::wstring result = s.substr(0, maxChars - 1);
    result.push_back(L'…');
    return result;
}

std::wstring FormatIsoLocal(const std::wstring& isoUtc) {
    const std::wstring input = TrimCopy(isoUtc);
    if (input.size() < 19) return isoUtc;

    int year = 0, month = 0, day = 0, hour = 0, minute = 0, second = 0;
    if (swscanf_s(input.c_str(), L"%d-%d-%dT%d:%d:%d", &year, &month, &day, &hour, &minute, &second) != 6) {
        return isoUtc;
    }
    if (year < 1601 || year > 9999 || month < 1 || month > 12 || day < 1 || day > 31 ||
        hour < 0 || hour > 23 || minute < 0 || minute > 59 || second < 0 || second > 60) {
        return isoUtc;
    }

    size_t pos = 19;
    if (pos < input.size() && (input[pos] == L'.' || input[pos] == L',')) {
        ++pos;
        while (pos < input.size() && input[pos] >= L'0' && input[pos] <= L'9') ++pos;
    }

    bool hasZone = false;
    bool isUtc = false;
    int offsetMinutes = 0;
    if (pos < input.size()) {
        const wchar_t tail = input[pos];
        if (tail == L'Z' || tail == L'z') {
            hasZone = true;
            isUtc = true;
            ++pos;
        } else if (tail == L'+' || tail == L'-') {
            const int sign = (tail == L'+') ? 1 : -1;
            const wchar_t* rest = input.c_str() + pos + 1;
            int oh = 0, om = 0, n = 0;
            if (swscanf_s(rest, L"%2d:%2d%n", &oh, &om, &n) >= 2 && n > 0) {
                // ok
            } else if (swscanf_s(rest, L"%2d%2d%n", &oh, &om, &n) >= 2 && n > 0) {
                // ok
            } else if (swscanf_s(rest, L"%2d%n", &oh, &n) == 1 && n > 0) {
                om = 0;
            } else {
                return isoUtc;
            }
            if (oh < 0 || oh > 23 || om < 0 || om > 59) return isoUtc;
            offsetMinutes = sign * (oh * 60 + om);
            hasZone = true;
            isUtc = true;
            pos = input.size();
        } else {
            return isoUtc;
        }
    }
    if (pos < input.size()) return isoUtc;

    SYSTEMTIME st{};
    st.wYear = static_cast<WORD>(year);
    st.wMonth = static_cast<WORD>(month);
    st.wDay = static_cast<WORD>(day);
    st.wHour = static_cast<WORD>(hour);
    st.wMinute = static_cast<WORD>(minute);
    st.wSecond = static_cast<WORD>(second);
    st.wMilliseconds = 0;

    SYSTEMTIME local{};
    if (!hasZone) {
        // 无时区标记：按本地时间原样输出（仍校验日期合法性）。
        FILETIME ftCheck{};
        if (!SystemTimeToFileTime(&st, &ftCheck)) return isoUtc;
        local = st;
    } else {
        FILETIME ftBase{};
        if (!SystemTimeToFileTime(&st, &ftBase)) return isoUtc;
        ULARGE_INTEGER base{};
        base.LowPart = ftBase.dwLowDateTime;
        base.HighPart = ftBase.dwHighDateTime;
        const long long ticks = static_cast<long long>(base.QuadPart) -
                                static_cast<long long>(offsetMinutes) * 60LL * 10000000LL;
        if (ticks < 0) return isoUtc;
        ULARGE_INTEGER utcVal{};
        utcVal.QuadPart = static_cast<ULONGLONG>(ticks);
        FILETIME ftUtc{};
        ftUtc.dwLowDateTime = utcVal.LowPart;
        ftUtc.dwHighDateTime = utcVal.HighPart;
        FILETIME ftLocal{};
        if (!FileTimeToLocalFileTime(&ftUtc, &ftLocal)) return isoUtc;
        if (!FileTimeToSystemTime(&ftLocal, &local)) return isoUtc;
    }

    wchar_t buf[32];
    swprintf_s(buf, L"%04u-%02u-%02u %02u:%02u", local.wYear, local.wMonth, local.wDay, local.wHour,
               local.wMinute);
    return std::wstring(buf);
}

} // namespace krkr
