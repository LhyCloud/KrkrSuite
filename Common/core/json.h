// KrkrSuite 最小 JSON 解析/序列化实现。字符串在内存中一律为 UTF-16。
#pragma once
#include "core.h"

namespace krkr {

class JsonValue {
public:
    enum class Type { Null, Bool, Number, String, Array, Object };

    JsonValue();
    static JsonValue Null();
    static JsonValue Bool(bool v);
    static JsonValue Number(double v);
    static JsonValue Int(int64_t v);
    static JsonValue Str(const std::wstring& v);
    static JsonValue Array();
    static JsonValue Object();

    Type type() const { return type_; }
    bool IsNull() const { return type_ == Type::Null; }
    bool IsBool() const { return type_ == Type::Bool; }
    bool IsNumber() const { return type_ == Type::Number; }
    bool IsString() const { return type_ == Type::String; }
    bool IsArray() const { return type_ == Type::Array; }
    bool IsObject() const { return type_ == Type::Object; }

    bool AsBool(bool def = false) const;
    double AsNumber(double def = 0.0) const;
    int64_t AsInt(int64_t def = 0) const;
    std::wstring AsString(const std::wstring& def = L"") const;

    bool Has(const std::wstring& key) const;
    const JsonValue* Find(const std::wstring& key) const;
    JsonValue* Find(const std::wstring& key);

    bool GetBool(const std::wstring& key, bool def = false) const;
    double GetNumber(const std::wstring& key, double def = 0.0) const;
    int64_t GetInt(const std::wstring& key, int64_t def = 0) const;
    std::wstring GetString(const std::wstring& key, const std::wstring& def = L"") const;

    size_t Size() const;
    const JsonValue& At(size_t index) const;
    const std::vector<JsonValue>& Items() const { return array_; }

    void Push(JsonValue value);
    JsonValue& Set(const std::wstring& key, JsonValue value);

    std::string DumpUtf8(int indent = 0) const;
    std::wstring Dump(int indent = 0) const;

private:
    Type type_ = Type::Null;
    bool bool_ = false;
    double number_ = 0.0;
    std::wstring string_;
    std::vector<JsonValue> array_;
    std::vector<std::pair<std::wstring, JsonValue>> object_;
};

// 解析 UTF-8 JSON 文本；失败时 error 写入中文描述。
bool ParseJson(const std::string& utf8Text, JsonValue* out, std::wstring* error = nullptr);

} // namespace krkr
