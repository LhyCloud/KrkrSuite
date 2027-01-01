// KrkrSuite XP3 加密方案注册表与内置方案（none / 通用 XOR / 用户 profiles）。
#include "xp3.h"

#include "../core/json.h"
#include "../core/pathutil.h"

namespace krkr {
namespace {

bool HexValue(wchar_t c, uint8_t* value) {
    if (c >= L'0' && c <= L'9') {
        if (value) *value = static_cast<uint8_t>(c - L'0');
        return true;
    }
    if (c >= L'a' && c <= L'f') {
        if (value) *value = static_cast<uint8_t>(c - L'a' + 10);
        return true;
    }
    if (c >= L'A' && c <= L'F') {
        if (value) *value = static_cast<uint8_t>(c - L'A' + 10);
        return true;
    }
    return false;
}

// 解析十六进制密钥：忽略空白与 ':' '-' 分隔符，大小写均可；1..256 字节。
bool ParseHexKey(const std::wstring& text, std::vector<uint8_t>* key, std::wstring* normalized, std::wstring* error) {
    std::wstring cleaned;
    cleaned.reserve(text.size());
    for (wchar_t c : text) {
        if (c == L' ' || c == L'\t' || c == L'\r' || c == L'\n' || c == L':' || c == L'-') continue;
        if (!HexValue(c, nullptr)) {
            if (error) *error = Format(L"密钥包含非十六进制字符：%s", std::wstring(1, c).c_str());
            return false;
        }
        cleaned.push_back(c);
    }
    if (cleaned.size() < 2 || cleaned.size() > 512 || (cleaned.size() % 2) != 0) {
        if (error) *error = L"密钥长度无效：需要 1..256 字节的偶数位十六进制字符串";
        return false;
    }
    std::vector<uint8_t> bytes;
    bytes.reserve(cleaned.size() / 2);
    for (size_t i = 0; i + 1 < cleaned.size(); i += 2) {
        uint8_t hi = 0;
        uint8_t lo = 0;
        HexValue(cleaned[i], &hi);
        HexValue(cleaned[i + 1], &lo);
        bytes.push_back(static_cast<uint8_t>((hi << 4) | lo));
    }
    const std::wstring lower = ToLower(cleaned);
    if (key) *key = std::move(bytes);
    if (normalized) *normalized = lower;
    return true;
}

// "none"：不加密，索引与数据原样通过；允许用于创建（未加密归档）。
class NoneCipher final : public IXp3Cipher {
public:
    std::wstring Name() const override { return L"none"; }
    bool DecryptIndex(std::vector<uint8_t>& /*data*/, std::wstring* error) const override {
        if (error) error->clear();
        return true;
    }
    bool EncryptIndex(std::vector<uint8_t>& /*data*/, std::wstring* error) const override {
        if (error) error->clear();
        return true;
    }
    bool DecryptBlock(std::vector<uint8_t>& /*data*/, uint64_t /*offset*/, std::wstring* error) const override {
        if (error) error->clear();
        return true;
    }
    bool CanEncrypt() const override { return true; }
    bool EncryptBlock(std::vector<uint8_t>& /*data*/, uint64_t /*offset*/, std::wstring* error) const override {
        if (error) error->clear();
        return true;
    }
};

// 通用 XOR：data[i] ^= key[(offset + i) % keyLen]。索引解密从偏移 0 开始。
class XorCipher final : public IXp3Cipher {
public:
    XorCipher(std::wstring name, std::vector<uint8_t> key) : name_(std::move(name)), key_(std::move(key)) {}

    std::wstring Name() const override { return name_; }

    bool DecryptIndex(std::vector<uint8_t>& data, std::wstring* error) const override {
        if (key_.empty()) {
            if (error) *error = L"XOR 密钥为空";
            return false;
        }
        if (error) error->clear();
        Apply(data, 0);
        return true;
    }

    bool DecryptBlock(std::vector<uint8_t>& data, uint64_t offset, std::wstring* error) const override {
        if (key_.empty()) {
            if (error) *error = L"XOR 密钥为空";
            return false;
        }
        if (error) error->clear();
        Apply(data, offset);
        return true;
    }

    bool EncryptIndex(std::vector<uint8_t>& data, std::wstring* error) const override {
        if (key_.empty()) {
            if (error) *error = L"XOR 密钥为空";
            return false;
        }
        if (error) error->clear();
        Apply(data, 0);
        return true;
    }

    bool CanEncrypt() const override { return true; }

    bool EncryptBlock(std::vector<uint8_t>& data, uint64_t offset, std::wstring* error) const override {
        if (key_.empty()) {
            if (error) *error = L"XOR 密钥为空";
            return false;
        }
        if (error) error->clear();
        Apply(data, offset);
        return true;
    }

private:
    void Apply(std::vector<uint8_t>& data, uint64_t offset) const {
        const size_t keyLen = key_.size();
        if (keyLen == 0 || data.empty()) return;
        size_t keyIndex = static_cast<size_t>(offset % keyLen);
        for (size_t i = 0; i < data.size(); ++i) {
            data[i] ^= key_[keyIndex];
            ++keyIndex;
            if (keyIndex == keyLen) keyIndex = 0;
        }
    }

    std::wstring name_;
    std::vector<uint8_t> key_;
};

} // namespace

Xp3ProfileRegistry& Xp3ProfileRegistry::Instance() {
    static Xp3ProfileRegistry instance;
    return instance;
}

Xp3ProfileRegistry::Xp3ProfileRegistry() {
    RegisterBuiltins();
}

void Xp3ProfileRegistry::Reset() {
    items_.clear();
    RegisterBuiltins();
}

void Xp3ProfileRegistry::RegisterBuiltins() {
    Register(Xp3Profile{L"none", L"未加密", L"", true}, std::make_shared<NoneCipher>());
}

void Xp3ProfileRegistry::Register(const Xp3Profile& profile, std::shared_ptr<IXp3Cipher> cipher) {
    if (!cipher || profile.name.empty()) return;
    const std::wstring key = ToLower(profile.name);
    for (Item& item : items_) {
        if (ToLower(item.profile.name) == key) {
            item.profile = profile;
            item.cipher = std::move(cipher);
            return;
        }
    }
    Item item;
    item.profile = profile;
    item.cipher = std::move(cipher);
    items_.push_back(std::move(item));
}

std::shared_ptr<IXp3Cipher> Xp3ProfileRegistry::Find(const std::wstring& name) const {
    if (name.empty()) return nullptr;
    const std::wstring key = ToLower(name);
    for (const Item& item : items_) {
        if (ToLower(item.profile.name) == key) return item.cipher;
    }
    return nullptr;
}

std::shared_ptr<IXp3Cipher> Xp3ProfileRegistry::CreateXorKey(const std::wstring& hexKey, std::wstring* error) {
    std::vector<uint8_t> key;
    std::wstring normalized;
    if (!ParseHexKey(hexKey, &key, &normalized, error)) return nullptr;

    const std::wstring name = L"xor-" + normalized;
    if (std::shared_ptr<IXp3Cipher> existing = Find(name)) {
        if (error) error->clear();
        return existing;
    }

    Xp3Profile profile;
    profile.name = name;
    profile.description = L"XOR 自定义密钥";
    profile.keyHint = L"十六进制密钥";
    profile.verified = true;
    std::shared_ptr<IXp3Cipher> cipher = std::make_shared<XorCipher>(name, std::move(key));
    Register(profile, cipher);
    if (error) error->clear();
    return cipher;
}

const std::vector<Xp3Profile>& Xp3ProfileRegistry::Profiles() const {
    // 头文件未提供缓存成员；以函数内静态缓存返回引用（线程安全不要求）。
    static std::vector<Xp3Profile> cache;
    cache.clear();
    cache.reserve(items_.size());
    for (const Item& item : items_) cache.push_back(item.profile);
    return cache;
}

void Xp3ProfileRegistry::LoadUserProfiles(const std::wstring& profilesDir) {
    if (profilesDir.empty()) return;
    if (!DirectoryExists(profilesDir)) return;

    const std::vector<std::wstring> files = ListDirectory(profilesDir, false, 1);
    for (const std::wstring& file : files) {
        if (PathExtension(file) != L".json") continue;
        std::vector<uint8_t> bytes;
        if (!ReadFileAll(file, bytes, 4u * 1024u * 1024u, nullptr)) continue;

        std::string text(bytes.begin(), bytes.end());
        // 去掉 UTF-8 BOM。
        if (text.size() >= 3 && static_cast<uint8_t>(text[0]) == 0xEF &&
            static_cast<uint8_t>(text[1]) == 0xBB && static_cast<uint8_t>(text[2]) == 0xBF) {
            text.erase(0, 3);
        }

        JsonValue root;
        if (!ParseJson(text, &root, nullptr)) continue;
        if (!root.IsObject()) continue;
        if (ToLower(root.GetString(L"type")) != L"xor") continue;

        std::vector<uint8_t> key;
        std::wstring normalized;
        if (!ParseHexKey(root.GetString(L"key"), &key, &normalized, nullptr)) continue;

        const std::wstring name = PathStem(file);
        if (name.empty()) continue;

        std::wstring description = root.GetString(L"description");
        if (description.empty()) description = L"XOR 自定义密钥";

        Xp3Profile profile;
        profile.name = name;
        profile.description = description;
        profile.keyHint = L"十六进制密钥";
        profile.verified = true;
        std::shared_ptr<IXp3Cipher> cipher = std::make_shared<XorCipher>(name, std::move(key));
        // 只按文件名为方案名注册，不自动注册 xor-<hex>。
        Register(profile, std::move(cipher));
    }
}

} // namespace krkr
