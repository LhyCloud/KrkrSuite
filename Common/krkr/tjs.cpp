// KrkrSuite TJS 启动配置静态读取实现（不执行脚本）。
#include "tjs.h"

namespace krkr {
namespace {

bool IsTjsIdentStart(wchar_t c) {
    return (c >= L'A' && c <= L'Z') || (c >= L'a' && c <= L'z') || c == L'_' || c == L'$' || c >= 0x80;
}

bool IsTjsIdentChar(wchar_t c) {
    return IsTjsIdentStart(c) || (c >= L'0' && c <= L'9');
}

bool IsTjsSpace(wchar_t c) {
    return c == L' ' || c == L'\t' || c == L'\r' || c == L'\n' || c == L'\v' || c == L'\f' || c == 0x3000;
}

bool IsTjsBlankChar(wchar_t c) {
    return IsTjsSpace(c);
}

void SkipTjsSpace(const std::wstring& s, size_t& i) {
    while (i < s.size() && IsTjsSpace(s[i])) ++i;
}

int HexDigitValue(wchar_t c) {
    if (c >= L'0' && c <= L'9') return (int)(c - L'0');
    if (c >= L'a' && c <= L'f') return (int)(c - L'a') + 10;
    if (c >= L'A' && c <= L'F') return (int)(c - L'A') + 10;
    return -1;
}

void AppendUtf16CodePoint(std::wstring& out, uint32_t cp) {
    if (cp <= 0xFFFF) {
        out.push_back((wchar_t)cp);
    } else if (cp <= 0x10FFFF) {
        cp -= 0x10000;
        out.push_back((wchar_t)(0xD800 + (cp >> 10)));
        out.push_back((wchar_t)(0xDC00 + (cp & 0x3FF)));
    } else {
        out.push_back((wchar_t)0xFFFD);
    }
}

// 解析 TJS 字符串字面量，i 指向起始引号，成功后指向结束引号之后。
// 未知转义（如 \[）保留反斜杠，交给显示文本归一化处理；\xHH、\uHHHH、\UHHHHHHHH 与常见转义转为真实字符。
bool ParseTjsStringLiteral(const std::wstring& s, size_t& i, std::wstring& out) {
    if (i >= s.size()) return false;
    wchar_t quote = s[i];
    if (quote != L'"' && quote != L'\'') return false;
    ++i;
    while (i < s.size()) {
        wchar_t c = s[i++];
        if (c == quote) return true;
        if (c == L'\n' || c == L'\r') return false; // 未闭合字符串
        if (c != L'\\') {
            out.push_back(c);
            continue;
        }
        if (i >= s.size()) return false;
        wchar_t e = s[i++];
        switch (e) {
        case L'\\': out.push_back(L'\\'); break;
        case L'\'': out.push_back(L'\''); break;
        case L'"': out.push_back(L'"'); break;
        case L'n': out.push_back(L'\n'); break;
        case L'r': out.push_back(L'\r'); break;
        case L't': out.push_back(L'\t'); break;
        case L'b': out.push_back(L'\b'); break;
        case L'f': out.push_back(L'\f'); break;
        case L'v': out.push_back(L'\v'); break;
        case L'a': out.push_back(L'\a'); break;
        case L'x': {
            int v = 0;
            int digits = 0;
            while (digits < 2 && i < s.size()) {
                int h = HexDigitValue(s[i]);
                if (h < 0) break;
                v = v * 16 + h;
                ++i;
                ++digits;
            }
            if (digits == 0) {
                out.push_back(L'\\');
                out.push_back(L'x');
            } else {
                out.push_back((wchar_t)v);
            }
            break;
        }
        case L'u': {
            size_t save = i;
            uint32_t v = 0;
            bool ok = true;
            for (int k = 0; k < 4; ++k) {
                if (i >= s.size()) { ok = false; break; }
                int h = HexDigitValue(s[i]);
                if (h < 0) { ok = false; break; }
                v = v * 16 + (uint32_t)h;
                ++i;
            }
            if (ok) {
                AppendUtf16CodePoint(out, v);
            } else {
                i = save;
                out.push_back(L'\\');
                out.push_back(L'u');
            }
            break;
        }
        case L'U': {
            size_t save = i;
            uint32_t v = 0;
            bool ok = true;
            for (int k = 0; k < 8; ++k) {
                if (i >= s.size()) { ok = false; break; }
                int h = HexDigitValue(s[i]);
                if (h < 0) { ok = false; break; }
                v = v * 16 + (uint32_t)h;
                ++i;
            }
            if (ok) {
                AppendUtf16CodePoint(out, v);
            } else {
                i = save;
                out.push_back(L'\\');
                out.push_back(L'U');
            }
            break;
        }
        default:
            if (e >= L'0' && e <= L'7') {
                int v = (int)(e - L'0');
                int digits = 1;
                while (digits < 3 && i < s.size() && s[i] >= L'0' && s[i] <= L'7') {
                    v = v * 8 + (int)(s[i] - L'0');
                    ++i;
                    ++digits;
                }
                out.push_back((wchar_t)(v & 0xFFFF));
            } else {
                // 未知转义：保留反斜杠与字符（例如 \[ 由显示文本归一化处理为字面 '['）
                out.push_back(L'\\');
                out.push_back(e);
            }
            break;
        }
    }
    return false; // 未闭合字符串
}

// 去掉 // 与 /* */ 注释，保留字符串字面量；注释替换为空格避免拼接标识符。
std::wstring StripTjsComments(const std::wstring& text) {
    std::wstring out;
    out.reserve(text.size());
    size_t i = 0;
    size_t n = text.size();
    while (i < n) {
        wchar_t c = text[i];
        if (c == L'"' || c == L'\'') {
            size_t j = i;
            std::wstring tmp;
            if (ParseTjsStringLiteral(text, j, tmp)) {
                out.append(text, i, j - i);
                i = j;
            } else {
                out.append(text, i, n - i);
                i = n;
            }
            continue;
        }
        if (c == L'/' && i + 1 < n) {
            if (text[i + 1] == L'/') {
                i += 2;
                while (i < n && text[i] != L'\n' && text[i] != L'\r') ++i;
                out.push_back(L' ');
                continue;
            }
            if (text[i + 1] == L'*') {
                i += 2;
                while (i + 1 < n && !(text[i] == L'*' && text[i + 1] == L'/')) ++i;
                if (i + 1 < n) i += 2;
                else i = n;
                out.push_back(L' ');
                continue;
            }
        }
        out.push_back(c);
        ++i;
    }
    return out;
}

// 从 start 开始读取表达式直到顶层 ';'（或文本结束），跳过字符串与括号嵌套。
size_t FindTjsExpressionEnd(const std::wstring& s, size_t start) {
    int depth = 0;
    size_t i = start;
    while (i < s.size()) {
        wchar_t c = s[i];
        if (c == L'"' || c == L'\'') {
            size_t j = i;
            std::wstring tmp;
            if (ParseTjsStringLiteral(s, j, tmp)) {
                i = j;
                continue;
            }
            return s.size();
        }
        if (c == L'(' || c == L'[' || c == L'{') {
            ++depth;
        } else if (c == L')' || c == L']' || c == L'}') {
            if (depth > 0) --depth;
        } else if (c == L';' && depth == 0) {
            return i;
        }
        ++i;
    }
    return s.size();
}

bool ParseTjsExprPrimary(const std::wstring& s, size_t& i, std::wstring& out);
bool ParseTjsExprSum(const std::wstring& s, size_t& i, std::wstring& out);

bool ParseTjsExprPrimary(const std::wstring& s, size_t& i, std::wstring& out) {
    SkipTjsSpace(s, i);
    if (i >= s.size()) return false;
    wchar_t c = s[i];
    if (c == L'(') {
        ++i;
        std::wstring inner;
        if (!ParseTjsExprSum(s, i, inner)) return false;
        SkipTjsSpace(s, i);
        if (i >= s.size() || s[i] != L')') return false;
        ++i;
        out += inner;
        return true;
    }
    if (c == L'"' || c == L'\'') {
        std::wstring v;
        if (!ParseTjsStringLiteral(s, i, v)) return false;
        out += v;
        return true;
    }
    return false;
}

bool ParseTjsExprSum(const std::wstring& s, size_t& i, std::wstring& out) {
    std::wstring result;
    if (!ParseTjsExprPrimary(s, i, result)) return false;
    for (;;) {
        size_t save = i;
        SkipTjsSpace(s, i);
        if (i < s.size() && s[i] == L'+') {
            ++i;
            std::wstring rhs;
            if (!ParseTjsExprPrimary(s, i, rhs)) return false;
            result += rhs;
        } else {
            i = save;
            break;
        }
    }
    out += result;
    return true;
}

// 仅接受字符串字面量与 '+' 连接（可带括号），其余一律视为不可静态求值。
bool EvaluateTjsStringExpression(const std::wstring& expr, std::wstring& out) {
    size_t i = 0;
    std::wstring r;
    if (!ParseTjsExprSum(expr, i, r)) return false;
    SkipTjsSpace(expr, i);
    if (i != expr.size()) return false;
    out += r;
    return true;
}

std::wstring TrimTjsBlank(const std::wstring& s) {
    size_t a = 0;
    size_t b = s.size();
    while (a < b && IsTjsBlankChar(s[a])) ++a;
    while (b > a && IsTjsBlankChar(s[b - 1])) --b;
    return s.substr(a, b - a);
}

} // namespace

std::wstring TjsExtractStringAssignment(const std::wstring& text, const std::wstring& key, bool* found) {
    if (found) *found = false;
    if (key.empty()) return L"";
    std::wstring code = StripTjsComments(text);
    bool any = false;
    size_t i = 0;
    size_t n = code.size();
    while (i < n) {
        wchar_t c = code[i];
        if (c == L'"' || c == L'\'') {
            size_t j = i;
            std::wstring tmp;
            if (ParseTjsStringLiteral(code, j, tmp)) {
                i = j;
                continue;
            }
            ++i;
            continue;
        }
        if (IsTjsIdentStart(c) && (i == 0 || !IsTjsIdentChar(code[i - 1]))) {
            size_t start = i;
            while (i < n && IsTjsIdentChar(code[i])) ++i;
            if (i - start != 6 || code.compare(start, 6, L"System") != 0) continue;
            size_t p = i;
            SkipTjsSpace(code, p);
            if (p >= n || code[p] != L'.') continue;
            ++p;
            SkipTjsSpace(code, p);
            if (p >= n || !IsTjsIdentStart(code[p])) continue;
            size_t kstart = p;
            while (p < n && IsTjsIdentChar(code[p])) ++p;
            if (p - kstart != key.size() || code.compare(kstart, key.size(), key) != 0) continue;
            SkipTjsSpace(code, p);
            if (p >= n || code[p] != L'=') continue;
            if (p + 1 < n && code[p + 1] == L'=') continue; // == 比较
            size_t q = p + 1;
            SkipTjsSpace(code, q);
            if (q < n && code[q] == L'=') continue; // 避免 = = 之类
            size_t exprStart = p + 1;
            size_t exprEnd = FindTjsExpressionEnd(code, exprStart);
            any = true;
            std::wstring expr = code.substr(exprStart, exprEnd - exprStart);
            std::wstring value;
            if (EvaluateTjsStringExpression(expr, value)) {
                if (found) *found = true;
                return value;
            }
            // 不可静态求值：继续寻找后续赋值
            i = exprEnd;
            continue;
        }
        ++i;
    }
    if (found) *found = any;
    return L"";
}

std::wstring TjsNormalizeDisplayText(const std::wstring& raw) {
    std::wstring out;
    out.reserve(raw.size());
    size_t i = 0;
    size_t n = raw.size();
    while (i < n) {
        wchar_t c = raw[i];
        if (c == L'\\') {
            if (i + 1 < n) {
                wchar_t e = raw[i + 1];
                if (e == L'\\') {
                    out.push_back(L'\\');
                    i += 2;
                    continue;
                }
                if (e == L'[') {
                    out.push_back(L'[');
                    i += 2;
                    continue;
                }
                if (e == L']') {
                    out.push_back(L']');
                    i += 2;
                    continue;
                }
            }
            // 其它反斜杠序列保持原样（\n 等已由字符串解析处理）
            out.push_back(L'\\');
            ++i;
            continue;
        }
        if (c == L'[') {
            if (i > 0) {
                // 查找同一行内、不含 '[' 的匹配 ']'；找到则删除整个 ruby 标记段
                size_t j = i + 1;
                bool closed = false;
                while (j < n) {
                    wchar_t d = raw[j];
                    if (d == L'\n' || d == L'\r' || d == L'[') break;
                    if (d == L'\\' && j + 1 < n) {
                        j += 2;
                        continue;
                    }
                    if (d == L']') {
                        closed = true;
                        break;
                    }
                    ++j;
                }
                if (closed) {
                    i = j + 1;
                    continue;
                }
            }
            out.push_back(L'[');
            ++i;
            continue;
        }
        out.push_back(c);
        ++i;
    }
    return TrimTjsBlank(out);
}

bool ParseKrkrConfig(const std::wstring& text, KrkrConfigMeta* out) {
    if (!out) return false;
    *out = KrkrConfigMeta();
    bool any = false;

    bool found = false;
    out->rawTitle = TjsExtractStringAssignment(text, L"title", &found);
    out->hasTitle = found && !TrimTjsBlank(out->rawTitle).empty();
    if (out->hasTitle) any = true;

    found = false;
    out->exeName = TjsExtractStringAssignment(text, L"exeName", &found);
    out->hasExeName = found && !TrimTjsBlank(out->exeName).empty();
    if (out->hasExeName) any = true;

    found = false;
    out->saveDataLocation = TjsExtractStringAssignment(text, L"saveDataLocation", &found);
    out->hasSaveData = found && !TrimTjsBlank(out->saveDataLocation).empty();
    if (out->hasSaveData) any = true;

    if (out->hasTitle) out->title = TjsNormalizeDisplayText(out->rawTitle);
    return any;
}

} // namespace krkr
