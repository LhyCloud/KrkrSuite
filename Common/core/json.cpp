// KrkrSuite 核心实现：轻量 JSON 值模型、序列化与解析。
#include "json.h"
#include "core.h"
#include <cerrno>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <functional>
#include <limits>
#include <string>
#include <utility>

namespace krkr {

namespace {

void AppendJsonString(const std::wstring& s, std::wstring& out) {
    out.push_back(L'"');
    const size_t n = s.size();
    for (size_t i = 0; i < n; ++i) {
        const wchar_t c = s[i];
        switch (c) {
        case L'"': out += L"\\\""; break;
        case L'\\': out += L"\\\\"; break;
        case L'\b': out += L"\\b"; break;
        case L'\f': out += L"\\f"; break;
        case L'\n': out += L"\\n"; break;
        case L'\r': out += L"\\r"; break;
        case L'\t': out += L"\\t"; break;
        default:
            if (c < 0x20) {
                wchar_t buf[8] = {};
                swprintf_s(buf, _countof(buf), L"\\u%04x", static_cast<unsigned>(c));
                out += buf;
            } else if (c >= 0xD800 && c <= 0xDBFF) {
                if (i + 1 < n && s[i + 1] >= 0xDC00 && s[i + 1] <= 0xDFFF) {
                    out.push_back(c);
                    out.push_back(s[i + 1]);
                    ++i;
                } else {
                    wchar_t buf[8] = {};
                    swprintf_s(buf, _countof(buf), L"\\u%04x", static_cast<unsigned>(c));
                    out += buf;
                }
            } else if (c >= 0xDC00 && c <= 0xDFFF) {
                wchar_t buf[8] = {};
                swprintf_s(buf, _countof(buf), L"\\u%04x", static_cast<unsigned>(c));
                out += buf;
            } else {
                out.push_back(c);
            }
            break;
        }
    }
    out.push_back(L'"');
}

void AppendJsonNumber(double n, std::wstring& out) {
    if (!std::isfinite(n)) {
        out += L"null";
        return;
    }
    wchar_t buffer[64] = {};
    const double intMin = -9223372036854775808.0;
    const double intLimit = 9223372036854775808.0;
    if (std::floor(n) == n && n >= intMin && n < intLimit) {
        const int64_t iv = static_cast<int64_t>(n);
        swprintf_s(buffer, _countof(buffer), L"%lld", static_cast<long long>(iv));
        out += buffer;
    } else {
        swprintf_s(buffer, _countof(buffer), L"%.17g", n);
        out += buffer;
    }
}

} // namespace

// ---------------------------------------------------------------------------
// JsonValue
// ---------------------------------------------------------------------------

JsonValue::JsonValue() = default;

JsonValue JsonValue::Null() { return JsonValue(); }

JsonValue JsonValue::Bool(bool v) {
    JsonValue value;
    value.type_ = Type::Bool;
    value.bool_ = v;
    return value;
}

JsonValue JsonValue::Number(double v) {
    JsonValue value;
    value.type_ = Type::Number;
    value.number_ = v;
    return value;
}

JsonValue JsonValue::Int(int64_t v) {
    return Number(static_cast<double>(v));
}

JsonValue JsonValue::Str(const std::wstring& v) {
    JsonValue value;
    value.type_ = Type::String;
    value.string_ = v;
    return value;
}

JsonValue JsonValue::Array() {
    JsonValue value;
    value.type_ = Type::Array;
    return value;
}

JsonValue JsonValue::Object() {
    JsonValue value;
    value.type_ = Type::Object;
    return value;
}

bool JsonValue::AsBool(bool def) const {
    return type_ == Type::Bool ? bool_ : def;
}

double JsonValue::AsNumber(double def) const {
    return type_ == Type::Number ? number_ : def;
}

int64_t JsonValue::AsInt(int64_t def) const {
    if (type_ != Type::Number || !std::isfinite(number_)) return def;
    const double intMin = -9223372036854775808.0;
    const double intLimit = 9223372036854775808.0;
    if (number_ < intMin || number_ >= intLimit) return def;
    return static_cast<int64_t>(number_);
}

std::wstring JsonValue::AsString(const std::wstring& def) const {
    return type_ == Type::String ? string_ : def;
}

bool JsonValue::Has(const std::wstring& key) const {
    return Find(key) != nullptr;
}

const JsonValue* JsonValue::Find(const std::wstring& key) const {
    if (type_ != Type::Object) return nullptr;
    for (const auto& entry : object_) {
        if (entry.first == key) return &entry.second;
    }
    return nullptr;
}

JsonValue* JsonValue::Find(const std::wstring& key) {
    if (type_ != Type::Object) return nullptr;
    for (auto& entry : object_) {
        if (entry.first == key) return &entry.second;
    }
    return nullptr;
}

bool JsonValue::GetBool(const std::wstring& key, bool def) const {
    const JsonValue* v = Find(key);
    return v ? v->AsBool(def) : def;
}

double JsonValue::GetNumber(const std::wstring& key, double def) const {
    const JsonValue* v = Find(key);
    return v ? v->AsNumber(def) : def;
}

int64_t JsonValue::GetInt(const std::wstring& key, int64_t def) const {
    const JsonValue* v = Find(key);
    return v ? v->AsInt(def) : def;
}

std::wstring JsonValue::GetString(const std::wstring& key, const std::wstring& def) const {
    const JsonValue* v = Find(key);
    return v ? v->AsString(def) : def;
}

size_t JsonValue::Size() const {
    if (type_ == Type::Array) return array_.size();
    if (type_ == Type::Object) return object_.size();
    return 0;
}

const JsonValue& JsonValue::At(size_t index) const {
    if (type_ == Type::Array && index < array_.size()) return array_[index];
    static const JsonValue kNull;
    return kNull;
}

void JsonValue::Push(JsonValue value) {
    if (type_ != Type::Array) {
        array_.clear();
        type_ = Type::Array;
    }
    array_.push_back(std::move(value));
}

JsonValue& JsonValue::Set(const std::wstring& key, JsonValue value) {
    if (type_ != Type::Object) {
        object_.clear();
        type_ = Type::Object;
    }
    for (auto& entry : object_) {
        if (entry.first == key) {
            entry.second = std::move(value);
            return *this;
        }
    }
    object_.emplace_back(key, std::move(value));
    return *this;
}

std::wstring JsonValue::Dump(int indent) const {
    if (indent < 0) indent = 0;
    std::wstring out;
    std::function<void(const JsonValue&, int)> write = [&](const JsonValue& v, int depth) {
        switch (v.type_) {
        case Type::Null:
            out += L"null";
            break;
        case Type::Bool:
            out += v.bool_ ? L"true" : L"false";
            break;
        case Type::Number:
            AppendJsonNumber(v.number_, out);
            break;
        case Type::String:
            AppendJsonString(v.string_, out);
            break;
        case Type::Array: {
            if (v.array_.empty()) {
                out += L"[]";
                break;
            }
            out.push_back(L'[');
            for (size_t i = 0; i < v.array_.size(); ++i) {
                if (i != 0) out.push_back(L',');
                if (indent > 0) {
                    out.push_back(L'\n');
                    out.append(static_cast<size_t>(depth + 1) * static_cast<size_t>(indent), L' ');
                }
                write(v.array_[i], depth + 1);
            }
            if (indent > 0) {
                out.push_back(L'\n');
                out.append(static_cast<size_t>(depth) * static_cast<size_t>(indent), L' ');
            }
            out.push_back(L']');
            break;
        }
        case Type::Object: {
            if (v.object_.empty()) {
                out += L"{}";
                break;
            }
            out.push_back(L'{');
            for (size_t i = 0; i < v.object_.size(); ++i) {
                if (i != 0) out.push_back(L',');
                if (indent > 0) {
                    out.push_back(L'\n');
                    out.append(static_cast<size_t>(depth + 1) * static_cast<size_t>(indent), L' ');
                }
                AppendJsonString(v.object_[i].first, out);
                out.push_back(L':');
                if (indent > 0) out.push_back(L' ');
                write(v.object_[i].second, depth + 1);
            }
            if (indent > 0) {
                out.push_back(L'\n');
                out.append(static_cast<size_t>(depth) * static_cast<size_t>(indent), L' ');
            }
            out.push_back(L'}');
            break;
        }
        }
    };
    write(*this, 0);
    return out;
}

std::string JsonValue::DumpUtf8(int indent) const {
    return WideToUtf8(Dump(indent));
}

// ---------------------------------------------------------------------------
// Parser
// ---------------------------------------------------------------------------

namespace {

constexpr int kMaxNestingDepth = 512;

class JsonParser {
public:
    explicit JsonParser(std::wstring text) : text_(std::move(text)) {}

    bool Parse(JsonValue* out, std::wstring* error) {
        if (text_.size() >= 1 && text_[0] == 0xFEFF) pos_ = 1;
        SkipWs();
        if (pos_ >= text_.size()) {
            Fail(L"输入为空或缺少 JSON 值");
            if (error) *error = error_;
            return false;
        }
        JsonValue value;
        if (!ParseValue(&value, 0)) {
            if (error) *error = error_;
            return false;
        }
        SkipWs();
        if (pos_ != text_.size()) {
            Fail(L"JSON 值之后存在多余的字符");
            if (error) *error = error_;
            return false;
        }
        *out = std::move(value);
        if (error) error->clear();
        return true;
    }

private:
    void SkipWs() {
        while (pos_ < text_.size()) {
            const wchar_t c = text_[pos_];
            if (c == L' ' || c == L'\t' || c == L'\r' || c == L'\n') {
                ++pos_;
            } else {
                break;
            }
        }
    }

    std::wstring MakeError(size_t pos, const std::wstring& message) const {
        size_t line = 1;
        size_t column = 1;
        const size_t limit = (std::min)(pos, text_.size());
        for (size_t i = 0; i < limit; ++i) {
            if (text_[i] == L'\n') {
                ++line;
                column = 1;
            } else {
                ++column;
            }
        }
        return Format(L"JSON 解析失败：第 %llu 行第 %llu 列（偏移 %llu）：%s",
                      static_cast<unsigned long long>(line),
                      static_cast<unsigned long long>(column),
                      static_cast<unsigned long long>(pos),
                      message.c_str());
    }

    bool Fail(const std::wstring& message) {
        error_ = MakeError(pos_, message);
        return false;
    }

    bool FailAt(size_t pos, const std::wstring& message) {
        error_ = MakeError(pos, message);
        return false;
    }

    bool ParseValue(JsonValue* value, int depth) {
        if (depth > kMaxNestingDepth) return Fail(L"嵌套层级过深");
        SkipWs();
        if (pos_ >= text_.size()) return Fail(L"JSON 值不完整，意外的输入结束");
        const wchar_t c = text_[pos_];
        if (c == L'{') return ParseObject(value, depth);
        if (c == L'[') return ParseArray(value, depth);
        if (c == L'"') {
            std::wstring s;
            if (!ParseString(&s)) return false;
            *value = JsonValue::Str(s);
            return true;
        }
        if (c == L't') return ParseLiteral(L"true", value);
        if (c == L'f') return ParseLiteral(L"false", value);
        if (c == L'n') return ParseLiteral(L"null", value);
        if (c == L'-' || (c >= L'0' && c <= L'9')) return ParseNumber(value);
        if (c >= 0x20 && c < 0x7F) {
            return Fail(Format(L"意外的字符 '%c'", static_cast<wchar_t>(c)));
        }
        return Fail(L"意外的字符");
    }

    bool ParseLiteral(const wchar_t* literal, JsonValue* value) {
        const size_t length = std::wcslen(literal);
        if (text_.compare(pos_, length, literal) != 0) {
            return Fail(L"无效的字面量，应为 true、false 或 null");
        }
        pos_ += length;
        if (literal[0] == L't') {
            *value = JsonValue::Bool(true);
        } else if (literal[0] == L'f') {
            *value = JsonValue::Bool(false);
        } else {
            *value = JsonValue::Null();
        }
        return true;
    }

    bool ParseHex4(size_t* pos, unsigned* out) const {
        if (*pos + 4 > text_.size()) return false;
        unsigned value = 0;
        for (size_t i = 0; i < 4; ++i) {
            const wchar_t c = text_[*pos + i];
            unsigned digit = 0;
            if (c >= L'0' && c <= L'9') {
                digit = static_cast<unsigned>(c - L'0');
            } else if (c >= L'a' && c <= L'f') {
                digit = static_cast<unsigned>(c - L'a') + 10;
            } else if (c >= L'A' && c <= L'F') {
                digit = static_cast<unsigned>(c - L'A') + 10;
            } else {
                return false;
            }
            value = (value << 4) | digit;
        }
        *pos += 4;
        *out = value;
        return true;
    }

    bool ParseString(std::wstring* out) {
        const size_t start = pos_;
        ++pos_; // 跳过起始引号
        out->clear();
        for (;;) {
            if (pos_ >= text_.size()) {
                return FailAt(start, L"字符串未闭合");
            }
            const wchar_t c = text_[pos_];
            if (c == L'"') {
                ++pos_;
                return true;
            }
            if (c == L'\\') {
                const size_t escapeStart = pos_;
                ++pos_;
                if (pos_ >= text_.size()) {
                    return FailAt(start, L"字符串未闭合");
                }
                const wchar_t e = text_[pos_++];
                switch (e) {
                case L'"': out->push_back(L'"'); break;
                case L'\\': out->push_back(L'\\'); break;
                case L'/': out->push_back(L'/'); break;
                case L'b': out->push_back(L'\b'); break;
                case L'f': out->push_back(L'\f'); break;
                case L'n': out->push_back(L'\n'); break;
                case L'r': out->push_back(L'\r'); break;
                case L't': out->push_back(L'\t'); break;
                case L'u': {
                    size_t p = pos_;
                    unsigned code = 0;
                    if (!ParseHex4(&p, &code)) {
                        return FailAt(escapeStart, L"无效的 \\u 转义序列");
                    }
                    pos_ = p;
                    if (code >= 0xD800 && code <= 0xDBFF) {
                        if (pos_ + 6 <= text_.size() && text_[pos_] == L'\\' && text_[pos_ + 1] == L'u') {
                            size_t p2 = pos_ + 2;
                            unsigned low = 0;
                            if (ParseHex4(&p2, &low) && low >= 0xDC00 && low <= 0xDFFF) {
                                pos_ = p2;
                                const unsigned combined = 0x10000u + ((code - 0xD800u) << 10) + (low - 0xDC00u);
                                out->push_back(static_cast<wchar_t>(0xD800u + ((combined - 0x10000u) >> 10)));
                                out->push_back(static_cast<wchar_t>(0xDC00u + ((combined - 0x10000u) & 0x3FFu)));
                            } else {
                                return FailAt(escapeStart, L"无效的 Unicode 代理对");
                            }
                        } else {
                            return FailAt(escapeStart, L"无效的 Unicode 代理对");
                        }
                    } else if (code >= 0xDC00 && code <= 0xDFFF) {
                        return FailAt(escapeStart, L"无效的 Unicode 代理对");
                    } else {
                        out->push_back(static_cast<wchar_t>(code));
                    }
                    break;
                }
                default:
                    return FailAt(escapeStart, L"无效的字符串转义序列");
                }
                continue;
            }
            if (c < 0x20) {
                return FailAt(pos_, L"字符串中包含未转义的控制字符");
            }
            out->push_back(c);
            ++pos_;
        }
    }

    bool ParseNumber(JsonValue* value) {
        const size_t start = pos_;
        if (text_[pos_] == L'-') ++pos_;
        if (pos_ >= text_.size()) return FailAt(start, L"数字格式无效");
        if (text_[pos_] == L'0') {
            ++pos_;
            if (pos_ < text_.size() && text_[pos_] >= L'0' && text_[pos_] <= L'9') {
                return FailAt(pos_, L"数字不能有前导零");
            }
        } else if (text_[pos_] >= L'1' && text_[pos_] <= L'9') {
            while (pos_ < text_.size() && text_[pos_] >= L'0' && text_[pos_] <= L'9') ++pos_;
        } else {
            return FailAt(pos_, L"数字格式无效");
        }
        if (pos_ < text_.size() && text_[pos_] == L'.') {
            ++pos_;
            if (pos_ >= text_.size() || text_[pos_] < L'0' || text_[pos_] > L'9') {
                return FailAt(pos_, L"小数点后缺少数字");
            }
            while (pos_ < text_.size() && text_[pos_] >= L'0' && text_[pos_] <= L'9') ++pos_;
        }
        if (pos_ < text_.size() && (text_[pos_] == L'e' || text_[pos_] == L'E')) {
            ++pos_;
            if (pos_ < text_.size() && (text_[pos_] == L'+' || text_[pos_] == L'-')) ++pos_;
            if (pos_ >= text_.size() || text_[pos_] < L'0' || text_[pos_] > L'9') {
                return FailAt(pos_, L"指数部分缺少数字");
            }
            while (pos_ < text_.size() && text_[pos_] >= L'0' && text_[pos_] <= L'9') ++pos_;
        }

        const std::wstring token = text_.substr(start, pos_ - start);
        wchar_t* end = nullptr;
        errno = 0;
        const double number = std::wcstod(token.c_str(), &end);
        if (end == token.c_str() || static_cast<size_t>(end - token.c_str()) != token.size() ||
            !std::isfinite(number)) {
            return FailAt(start, L"数字超出可表示范围或格式无效");
        }
        *value = JsonValue::Number(number);
        return true;
    }

    bool ParseObject(JsonValue* value, int depth) {
        ++pos_; // 跳过 '{'
        *value = JsonValue::Object();
        SkipWs();
        if (pos_ < text_.size() && text_[pos_] == L'}') {
            ++pos_;
            return true;
        }
        for (;;) {
            SkipWs();
            if (pos_ >= text_.size()) return Fail(L"对象未闭合，缺少 '}'");
            if (text_[pos_] != L'"') return Fail(L"对象的键必须是字符串");
            std::wstring key;
            if (!ParseString(&key)) return false;
            SkipWs();
            if (pos_ >= text_.size() || text_[pos_] != L':') {
                return Fail(L"对象的键后缺少 ':'");
            }
            ++pos_;
            JsonValue member;
            if (!ParseValue(&member, depth + 1)) return false;
            value->Set(key, std::move(member));
            SkipWs();
            if (pos_ >= text_.size()) return Fail(L"对象未闭合，缺少 '}'");
            if (text_[pos_] == L',') {
                ++pos_;
                continue;
            }
            if (text_[pos_] == L'}') {
                ++pos_;
                return true;
            }
            return Fail(L"对象成员之间缺少 ',' 或 '}'");
        }
    }

    bool ParseArray(JsonValue* value, int depth) {
        ++pos_; // 跳过 '['
        *value = JsonValue::Array();
        SkipWs();
        if (pos_ < text_.size() && text_[pos_] == L']') {
            ++pos_;
            return true;
        }
        for (;;) {
            JsonValue item;
            if (!ParseValue(&item, depth + 1)) return false;
            value->Push(std::move(item));
            SkipWs();
            if (pos_ >= text_.size()) return Fail(L"数组未闭合，缺少 ']'");
            if (text_[pos_] == L',') {
                ++pos_;
                continue;
            }
            if (text_[pos_] == L']') {
                ++pos_;
                return true;
            }
            return Fail(L"数组元素之间缺少 ',' 或 ']'");
        }
    }

    std::wstring text_;
    size_t pos_ = 0;
    std::wstring error_;
};

} // namespace

bool ParseJson(const std::string& utf8Text, JsonValue* out, std::wstring* error) {
    if (error) error->clear();
    if (!out) {
        if (error) *error = L"ParseJson：输出参数为空";
        return false;
    }
    JsonParser parser(Utf8ToWide(utf8Text));
    return parser.Parse(out, error);
}

} // namespace krkr
