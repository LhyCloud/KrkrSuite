// KrkrSuite XP3 归档读取、创建与加密方案注册。
#pragma once
#include "../core/core.h"

namespace krkr {

struct Xp3Segment {
    uint32_t flags = 0;       // 0 = 未压缩，非 0 = 压缩流
    bool compressed = false;
    uint64_t offset = 0;      // 相对归档 base 的偏移
    uint64_t packedSize = 0;
    uint64_t unpackedSize = 0;
};

struct Xp3Entry {
    std::wstring path;
    uint64_t offset = 0;
    uint64_t packedSize = 0;
    uint64_t unpackedSize = 0;
    uint32_t protection = 0;
    uint32_t hash = 0;
    bool encrypted = false;
    std::vector<Xp3Segment> segments;
};

struct Xp3Candidate {
    std::wstring profile;
    int score = 0;
    std::wstring evidence;
};

// 可插拔加密方案（索引与数据块）。第一版内置方案均为通用方案，游戏专属密钥由用户提供或用户 profile 提供。
class IXp3Cipher {
public:
    virtual ~IXp3Cipher() = default;
    virtual std::wstring Name() const = 0;
    virtual bool DecryptIndex(std::vector<uint8_t>& data, std::wstring* error) const = 0;
    virtual bool EncryptIndex(std::vector<uint8_t>& data, std::wstring* error) const { return false; }
    virtual bool DecryptBlock(std::vector<uint8_t>& data, uint64_t offset, std::wstring* error) const = 0;
    virtual bool CanEncrypt() const { return false; }
    virtual bool EncryptBlock(std::vector<uint8_t>& data, uint64_t offset, std::wstring* error) const { return false; }
};

struct Xp3Profile {
    std::wstring name;
    std::wstring description;
    std::wstring keyHint;
    bool verified = true;
};

class Xp3ProfileRegistry {
public:
    static Xp3ProfileRegistry& Instance();
    void Reset();
    void RegisterBuiltins();
    void Register(const Xp3Profile& profile, std::shared_ptr<IXp3Cipher> cipher);
    std::shared_ptr<IXp3Cipher> Find(const std::wstring& name) const;
    // 用十六进制密钥创建 XOR 方案并注册，返回该方案。
    std::shared_ptr<IXp3Cipher> CreateXorKey(const std::wstring& hexKey, std::wstring* error);
    const std::vector<Xp3Profile>& Profiles() const;
    // profiles\*.json：{"type":"xor","key":"hex","description":"..."}，方案名取文件名去扩展名。
    void LoadUserProfiles(const std::wstring& profilesDir);

private:
    Xp3ProfileRegistry();
    struct Item { Xp3Profile profile; std::shared_ptr<IXp3Cipher> cipher; };
    std::vector<Item> items_;
};

class Xp3Archive {
public:
    Xp3Archive();
    ~Xp3Archive();
    Xp3Archive(const Xp3Archive&) = delete;
    Xp3Archive& operator=(const Xp3Archive&) = delete;

    // profile 为空表示自动识别；失败时 error 给中文原因。
    bool Open(const std::wstring& path, const std::wstring& profile, std::wstring* error);
    bool Reopen(const std::wstring& profile, std::wstring* error);
    void Close();
    bool IsOpen() const;
    const std::wstring& Path() const;
    const std::vector<Xp3Entry>& Entries() const;
    const Xp3Entry* Find(const std::wstring& path) const;
    const std::wstring& ProfileName() const;
    // 未加密 / 自动识别：<方案名> / 未知（已选择：<方案名>） / 未知（未选择）
    std::wstring DetectionState() const;
    std::wstring EncryptionBadge() const;
    uint64_t ArchiveFileSize() const;
    const std::vector<Xp3Candidate>& Candidates() const;
    const std::vector<std::wstring>& Warnings() const;

    bool ReadEntry(const Xp3Entry& entry, std::vector<uint8_t>& out, uint64_t maxSize, std::wstring* error) const;
    bool ReadEntryToFile(const Xp3Entry& entry, const std::wstring& destFile, uint64_t maxSize, std::wstring* error) const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

enum class Xp3ConflictPolicy { Skip, Overwrite, Rename };

struct Xp3ExtractSummary {
    size_t ok = 0;
    size_t skipped = 0;
    size_t failed = 0;
    size_t renamed = 0;
    size_t illegalNames = 0;
    uint64_t bytes = 0;
    std::vector<std::wstring> errors;
};

bool ExtractEntries(const Xp3Archive& archive, const std::vector<const Xp3Entry*>& entries,
                    const std::wstring& destDir, Xp3ConflictPolicy conflict,
                    Xp3ExtractSummary* summary,
                    const std::function<void(size_t done, size_t total, const std::wstring& name)>& progress,
                    const std::atomic<bool>* cancel, std::wstring* error);

struct Xp3CreateOptions {
    bool compress = true;
    int compressLevel = 6;
    std::wstring profile = L"none";   // 仅支持 CanEncrypt 的方案
    std::wstring keyHex;              // 非空则以 XOR 自定义密钥方案创建
};

struct Xp3CreateResult {
    size_t files = 0;
    uint64_t originalBytes = 0;
    uint64_t archiveBytes = 0;
    std::vector<std::wstring> skipped;
};

bool CreateXp3FromDirectory(const std::wstring& sourceDir, const std::wstring& outputPath,
                            const Xp3CreateOptions& options, Xp3CreateResult* result,
                            const std::function<void(size_t done, size_t total, const std::wstring& name)>& progress,
                            const std::atomic<bool>* cancel, std::wstring* error);

} // namespace krkr
