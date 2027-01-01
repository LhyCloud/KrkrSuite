// KrkrSuite 核心基础实现：Unicode 转换与通用字符串工具。
#include "core.h"
#include <objbase.h>
#include <cstdarg>
#include <cstdio>
#include <cwchar>
#include <cwctype>

#pragma comment(lib, "ole32.lib")

namespace krkr {

std::wstring Utf8ToWide(std::string_view s) {
    std::wstring result;
    if (s.empty()) return result;

    const size_t len = s.size();
    const size_t kMaxChunk = 1u << 26;
    size_t offset = 0;
    while (offset < len) {
        size_t chunk = (std::min)(len - offset, kMaxChunk);
        if (offset + chunk < len) {
            // 不在 UTF-8 多字节序列中间切断。
            while (chunk > 1 && (static_cast<unsigned char>(s[offset + chunk]) & 0xC0) == 0x80) {
                --chunk;
            }
        }
        const int srcLen = static_cast<int>(chunk);
        const int needed = MultiByteToWideChar(CP_UTF8, 0, s.data() + offset, srcLen, nullptr, 0);
        if (needed <= 0) break;
        const size_t oldSize = result.size();
        result.resize(oldSize + static_cast<size_t>(needed));
        const int written = MultiByteToWideChar(CP_UTF8, 0, s.data() + offset, srcLen, &result[oldSize], needed);
        if (written <= 0) {
            result.resize(oldSize);
            break;
        }
        result.resize(oldSize + static_cast<size_t>(written));
        offset += chunk;
    }
    return result;
}

std::string WideToUtf8(std::wstring_view s) {
    std::string result;
    if (s.empty()) return result;

    const size_t len = s.size();
    const size_t kMaxChunk = 1u << 26;
    size_t offset = 0;
    while (offset < len) {
        size_t chunk = (std::min)(len - offset, kMaxChunk);
        if (offset + chunk < len) {
            // 不在代理对中间切断。
            while (chunk > 1) {
                const wchar_t next = s[offset + chunk];
                if (next >= 0xDC00 && next <= 0xDFFF) {
                    --chunk;
                } else {
                    break;
                }
            }
        }
        const int srcLen = static_cast<int>(chunk);
        const int needed = WideCharToMultiByte(CP_UTF8, 0, s.data() + offset, srcLen, nullptr, 0, nullptr, nullptr);
        if (needed <= 0) break;
        const size_t oldSize = result.size();
        result.resize(oldSize + static_cast<size_t>(needed));
        const int written = WideCharToMultiByte(CP_UTF8, 0, s.data() + offset, srcLen, &result[oldSize], needed, nullptr, nullptr);
        if (written <= 0) {
            result.resize(oldSize);
            break;
        }
        result.resize(oldSize + static_cast<size_t>(written));
        offset += chunk;
    }
    return result;
}

std::wstring Format(const wchar_t* fmt, ...) {
    if (!fmt) return std::wstring();

    va_list args;
    va_start(args, fmt);
    std::wstring result;
    size_t capacity = 256;
    const size_t kMaxCapacity = 1u << 26;
    for (;;) {
        std::vector<wchar_t> buffer(capacity, L'\0');
        va_list copy;
        va_copy(copy, args);
        const int written = _vsnwprintf_s(buffer.data(), buffer.size(), _TRUNCATE, fmt, copy);
        va_end(copy);
        if (written >= 0) {
            result.assign(buffer.data(), static_cast<size_t>(written));
            break;
        }
        if (capacity >= kMaxCapacity) break;
        capacity *= 2;
    }
    va_end(args);
    return result;
}

std::wstring Trim(const std::wstring& s) {
    size_t begin = 0;
    size_t end = s.size();
    while (begin < end && (std::iswspace)(static_cast<wint_t>(s[begin])) != 0) ++begin;
    while (end > begin && (std::iswspace)(static_cast<wint_t>(s[end - 1])) != 0) --end;
    return s.substr(begin, end - begin);
}

std::wstring ToLower(const std::wstring& s) {
    std::wstring out = s;
    for (wchar_t& c : out) {
        c = static_cast<wchar_t>((std::towlower)(static_cast<wint_t>(c)));
    }
    return out;
}

std::wstring ToUpper(const std::wstring& s) {
    std::wstring out = s;
    for (wchar_t& c : out) {
        c = static_cast<wchar_t>((std::towupper)(static_cast<wint_t>(c)));
    }
    return out;
}

bool StartsWith(const std::wstring& s, const std::wstring& prefix) {
    if (s.size() < prefix.size()) return false;
    return s.compare(0, prefix.size(), prefix) == 0;
}

bool EndsWith(const std::wstring& s, const std::wstring& suffix) {
    if (s.size() < suffix.size()) return false;
    return s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

bool ContainsCaseInsensitive(const std::wstring& haystack, const std::wstring& needle) {
    if (needle.empty()) return true;
    const std::wstring lowerHaystack = ToLower(haystack);
    const std::wstring lowerNeedle = ToLower(needle);
    return lowerHaystack.find(lowerNeedle) != std::wstring::npos;
}

std::wstring ReplaceAll(std::wstring s, const std::wstring& from, const std::wstring& to) {
    if (from.empty()) return s;
    size_t pos = 0;
    for (;;) {
        pos = s.find(from, pos);
        if (pos == std::wstring::npos) break;
        s.replace(pos, from.size(), to);
        pos += to.size();
    }
    return s;
}

std::vector<std::wstring> Split(const std::wstring& s, wchar_t delim) {
    std::vector<std::wstring> parts;
    size_t start = 0;
    for (;;) {
        const size_t pos = s.find(delim, start);
        if (pos == std::wstring::npos) {
            parts.push_back(s.substr(start));
            break;
        }
        parts.push_back(s.substr(start, pos - start));
        start = pos + 1;
    }
    return parts;
}

std::wstring NewGuidString() {
    GUID guid{};
    if (FAILED(CoCreateGuid(&guid))) return std::wstring();

    wchar_t buffer[64] = {};
    const int length = StringFromGUID2(guid, buffer, static_cast<int>(_countof(buffer)));
    if (length <= 1) return std::wstring();

    std::wstring text(buffer, static_cast<size_t>(length - 1));
    if (text.size() >= 2 && text.front() == L'{' && text.back() == L'}') {
        text = text.substr(1, text.size() - 2);
    }
    return ToLower(text);
}

std::wstring NowIso8601Local() {
    SYSTEMTIME st{};
    GetLocalTime(&st);
    return Format(L"%04u-%02u-%02uT%02u:%02u:%02u",
                  static_cast<unsigned>(st.wYear),
                  static_cast<unsigned>(st.wMonth),
                  static_cast<unsigned>(st.wDay),
                  static_cast<unsigned>(st.wHour),
                  static_cast<unsigned>(st.wMinute),
                  static_cast<unsigned>(st.wSecond));
}

} // namespace krkr
