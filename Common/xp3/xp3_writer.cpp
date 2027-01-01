// KrkrSuite XP3 归档创建：目录打包为 XP3（可选压缩与 XOR 加密）。
#include "xp3.h"

#include "../core/pathutil.h"
#include "../../XP3Tool/zlib/zlite.h"

#include <limits>

namespace krkr {
namespace {

constexpr uint32_t kSigFile = 0x656C6946u;  // "File"
constexpr uint32_t kSigInfo = 0x6F666E69u;  // "info"
constexpr uint32_t kSigSegm = 0x6D676573u;  // "segm"
constexpr uint32_t kSigAdlr = 0x726C6461u;  // "adlr"
constexpr size_t kMaxPathChars = 32000;
constexpr uint64_t kMaxSingleFile = 2ull * 1024ull * 1024ull * 1024ull;

void AppendU16(std::vector<uint8_t>& buf, uint16_t v) {
    buf.push_back(static_cast<uint8_t>(v & 0xFFu));
    buf.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
}

void AppendU32(std::vector<uint8_t>& buf, uint32_t v) {
    buf.push_back(static_cast<uint8_t>(v & 0xFFu));
    buf.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
    buf.push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
    buf.push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
}

void AppendU64(std::vector<uint8_t>& buf, uint64_t v) {
    AppendU32(buf, static_cast<uint32_t>(v & 0xFFFFFFFFu));
    AppendU32(buf, static_cast<uint32_t>((v >> 32) & 0xFFFFFFFFu));
}

void AppendChunk(std::vector<uint8_t>& buf, uint32_t sig, const std::vector<uint8_t>& payload) {
    AppendU32(buf, sig);
    AppendU64(buf, static_cast<uint64_t>(payload.size()));
    buf.insert(buf.end(), payload.begin(), payload.end());
}

bool WriteAll(HANDLE handle, const void* data, size_t size) {
    const uint8_t* p = static_cast<const uint8_t*>(data);
    size_t remaining = size;
    while (remaining > 0) {
        const DWORD chunk = static_cast<DWORD>(remaining > 0x40000000u ? 0x40000000u : remaining);
        DWORD written = 0;
        if (!WriteFile(handle, p, chunk, &written, nullptr)) return false;
        if (written == 0) return false;
        p += written;
        remaining -= written;
    }
    return true;
}

bool SeekTo(HANDLE handle, uint64_t offset) {
    if (offset > static_cast<uint64_t>(std::numeric_limits<int64_t>::max())) return false;
    LARGE_INTEGER position;
    position.QuadPart = static_cast<LONGLONG>(offset);
    return SetFilePointerEx(handle, position, nullptr, FILE_BEGIN) != FALSE;
}

struct SourceFile {
    std::wstring archivePath;
    std::wstring fullPath;
};

struct PackedFile {
    std::wstring archivePath;
    uint64_t offset = 0;
    uint64_t originalSize = 0;
    uint64_t storedSize = 0;
    bool compressed = false;
    uint32_t adler = 1;
};

} // namespace

bool CreateXp3FromDirectory(const std::wstring& sourceDir, const std::wstring& outputPath,
                            const Xp3CreateOptions& options, Xp3CreateResult* result,
                            const std::function<void(size_t done, size_t total, const std::wstring& name)>& progress,
                            const std::atomic<bool>* cancel, std::wstring* error) {
    Xp3CreateResult localResult;
    Xp3CreateResult* res = result ? result : &localResult;
    if (error) error->clear();

    if (sourceDir.empty() || !DirectoryExists(sourceDir)) {
        if (error) *error = L"源目录不存在：" + sourceDir;
        return false;
    }
    if (outputPath.empty()) {
        if (error) *error = L"输出路径为空";
        return false;
    }
    if (cancel && cancel->load()) {
        if (error) *error = L"已取消";
        return false;
    }

    const std::wstring outputFull = NormalizePath(outputPath);
    const std::wstring outputDir = PathDirName(outputFull);
    if (outputDir.empty() || !EnsureDirectory(outputDir)) {
        if (error) *error = L"无法创建输出目录：" + outputDir;
        return false;
    }
    const std::wstring tempPath =
        outputFull + L".tmp-" + std::to_wstring(static_cast<unsigned long>(GetCurrentProcessId()));
    const std::wstring outputLower = ToLower(outputFull);
    const std::wstring tempLower = ToLower(tempPath);

    // 收集源目录文件，排除输出文件与输出临时文件。
    std::vector<SourceFile> sources;
    const std::vector<std::wstring> listed = ListDirectory(sourceDir, true, 64);
    for (const std::wstring& full : listed) {
        if (DirectoryExists(full)) continue;
        if (!FileExists(full)) continue;
        std::wstring relative = RelativePath(sourceDir, full);
        if (relative.empty()) continue;
        const std::wstring normalizedFull = ToLower(NormalizePath(full));
        if (normalizedFull == outputLower) continue;
        if (normalizedFull == tempLower) continue;
        if (normalizedFull.size() > outputLower.size() + 5 &&
            normalizedFull.compare(0, outputLower.size(), outputLower) == 0 &&
            normalizedFull.compare(outputLower.size(), 5, L".tmp-") == 0) {
            continue;
        }
        for (wchar_t& c : relative) {
            if (c == L'\\') c = L'/';
        }
        std::wstring archivePath;
        std::wstring pathError;
        if (!NormalizeArchivePath(relative, &archivePath, &pathError)) {
            res->skipped.push_back(relative + L"：" + (pathError.empty() ? L"归档路径无效" : pathError));
            continue;
        }
        if (archivePath.empty()) {
            res->skipped.push_back(relative + L"：空路径");
            continue;
        }
        if (archivePath.size() > kMaxPathChars) {
            res->skipped.push_back(archivePath + L"：路径过长（超过 32000 字符）");
            continue;
        }
        SourceFile sf;
        sf.archivePath = archivePath;
        sf.fullPath = full;
        sources.push_back(std::move(sf));
    }
    std::sort(sources.begin(), sources.end(), [](const SourceFile& a, const SourceFile& b) {
        const std::wstring la = ToLower(a.archivePath);
        const std::wstring lb = ToLower(b.archivePath);
        if (la != lb) return la < lb;
        return a.archivePath < b.archivePath;
    });

    // 选择加密方案。
    Xp3ProfileRegistry& registry = Xp3ProfileRegistry::Instance();
    std::shared_ptr<IXp3Cipher> cipher;
    bool encrypt = false;
    const std::wstring requestedProfile = options.profile.empty() ? std::wstring(L"none") : options.profile;
    if (!options.keyHex.empty()) {
        std::wstring keyError;
        cipher = registry.CreateXorKey(options.keyHex, &keyError);
        if (!cipher) {
            if (error) *error = L"无效的加密密钥：" + keyError;
            return false;
        }
        encrypt = true;
    } else {
        cipher = registry.Find(requestedProfile);
        if (!cipher || !cipher->CanEncrypt()) {
            if (error) *error = L"加密方案 " + requestedProfile + L" 不支持创建归档";
            return false;
        }
        encrypt = ToLower(requestedProfile) != L"none";
    }
    if (encrypt && !cipher->CanEncrypt()) {
        if (error) *error = L"加密方案 " + cipher->Name() + L" 不支持创建归档";
        return false;
    }

    const std::wstring tempDisplay = tempPath;
    auto removeTemp = [&tempPath]() { DeleteFileW(tempPath.c_str()); };

    HANDLE handle = CreateFileW(tempPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        if (error) *error = L"无法创建临时输出文件：" + tempDisplay;
        return false;
    }
    auto fail = [&](const std::wstring& message) {
        CloseHandle(handle);
        removeTemp();
        if (error) *error = message;
        return false;
    };

    // 文件头占位：11 字节签名 + 8 字节索引偏移（最后回填）。
    const uint8_t zeroHeader[19] = {};
    if (!WriteAll(handle, zeroHeader, sizeof(zeroHeader))) {
        return fail(L"写入归档文件头失败");
    }

    std::vector<PackedFile> packedFiles;
    packedFiles.reserve(sources.size());
    uint64_t position = 19;
    const size_t total = sources.size();
    for (size_t i = 0; i < total; ++i) {
        if (cancel && cancel->load()) {
            return fail(L"已取消");
        }
        const SourceFile& sf = sources[i];
        const uint64_t fileSize = FileSize(sf.fullPath);
        if (fileSize == std::numeric_limits<uint64_t>::max()) {
            return fail(L"无法读取源文件信息：" + sf.archivePath);
        }
        if (fileSize > kMaxSingleFile) {
            return fail(L"源文件超过单文件上限 2GiB：" + sf.archivePath);
        }
        std::vector<uint8_t> data;
        std::wstring readError;
        if (!ReadFileAll(sf.fullPath, data, kMaxSingleFile, &readError)) {
            std::wstring message = L"读取源文件失败：" + sf.archivePath;
            if (!readError.empty()) message += L"：" + readError;
            return fail(message);
        }
        if (data.size() > kMaxSingleFile) {
            return fail(L"源文件超过单文件上限 2GiB：" + sf.archivePath);
        }
        const uint32_t adler = zlite::Adler32(data.empty() ? nullptr : data.data(), data.size(), 1);

        std::vector<uint8_t> stored;
        bool compressed = false;
        if (options.compress && options.compressLevel != 0 && data.size() > 0) {
            std::vector<uint8_t> deflated;
            std::string zerr;
            if (zlite::DeflateZlib(data.data(), data.size(), deflated, options.compressLevel, &zerr) &&
                deflated.size() < data.size()) {
                stored = std::move(deflated);
                compressed = true;
            }
        }
        if (!compressed) {
            stored = std::move(data);
        }

        const uint64_t offset = position;
        if (encrypt) {
            std::wstring encryptError;
            if (!cipher->EncryptBlock(stored, offset, &encryptError)) {
                std::wstring message = L"数据加密失败：" + sf.archivePath;
                if (!encryptError.empty()) message += L"：" + encryptError;
                return fail(message);
            }
        }
        if (!stored.empty() && !WriteAll(handle, stored.data(), stored.size())) {
            return fail(L"写入归档数据失败：" + sf.archivePath);
        }
        position += static_cast<uint64_t>(stored.size());
        PackedFile packed;
        packed.archivePath = sf.archivePath;
        packed.offset = offset;
        packed.originalSize = static_cast<uint64_t>(fileSize);
        packed.storedSize = static_cast<uint64_t>(stored.size());
        packed.compressed = compressed;
        packed.adler = adler;
        packedFiles.push_back(std::move(packed));
        if (progress) progress(i + 1, total, sf.archivePath);
    }

    // 构建索引（不压缩；必要时按加密方案加密索引字节）。
    const uint64_t indexOffset = position;
    std::vector<uint8_t> index;
    for (const PackedFile& pf : packedFiles) {
        std::vector<uint8_t> info;
        AppendU32(info, encrypt ? 0x80000000u : 0u);
        AppendU64(info, pf.originalSize);
        AppendU64(info, pf.storedSize);
        AppendU16(info, static_cast<uint16_t>(pf.archivePath.size()));
        for (wchar_t c : pf.archivePath) {
            const uint16_t unit = static_cast<uint16_t>(c);
            info.push_back(static_cast<uint8_t>(unit & 0xFFu));
            info.push_back(static_cast<uint8_t>((unit >> 8) & 0xFFu));
        }
        std::vector<uint8_t> segm;
        AppendU32(segm, pf.compressed ? 1u : 0u);
        AppendU64(segm, pf.offset);
        AppendU64(segm, pf.originalSize);
        AppendU64(segm, pf.storedSize);
        std::vector<uint8_t> adlr;
        AppendU32(adlr, pf.adler);

        std::vector<uint8_t> inner;
        AppendChunk(inner, kSigInfo, info);
        AppendChunk(inner, kSigSegm, segm);
        AppendChunk(inner, kSigAdlr, adlr);
        AppendChunk(index, kSigFile, inner);
    }

    if (encrypt) {
        std::wstring indexEncryptError;
        if (!cipher->EncryptIndex(index, &indexEncryptError)) {
            std::wstring message = L"索引加密失败：加密方案 " + cipher->Name() + L" 不支持索引加密";
            if (!indexEncryptError.empty()) message += L"（" + indexEncryptError + L"）";
            return fail(message);
        }
    }

    {
        std::vector<uint8_t> indexBlock;
        indexBlock.push_back(0);  // header_type = 0：未压缩
        AppendU64(indexBlock, static_cast<uint64_t>(index.size()));
        indexBlock.insert(indexBlock.end(), index.begin(), index.end());
        if (!WriteAll(handle, indexBlock.data(), indexBlock.size())) {
            return fail(L"写入索引失败");
        }
    }

    {
        static const uint8_t kSignature[11] = {'X', 'P', '3', 0x0D, 0x0A, 0x20, 0x0A, 0x1A, 0x8B, 0x67, 0x01};
        std::vector<uint8_t> header(kSignature, kSignature + 11);
        AppendU64(header, indexOffset);
        if (!SeekTo(handle, 0) || !WriteAll(handle, header.data(), header.size())) {
            return fail(L"写入归档文件头失败");
        }
    }

    if (!FlushFileBuffers(handle)) {
        return fail(L"刷新归档文件失败");
    }
    CloseHandle(handle);
    handle = INVALID_HANDLE_VALUE;

    if (!MoveFileExW(tempPath.c_str(), outputFull.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        removeTemp();
        if (error) *error = L"无法替换输出文件：" + outputFull;
        return false;
    }

    res->files = packedFiles.size();
    res->originalBytes = 0;
    for (const PackedFile& pf : packedFiles) res->originalBytes += pf.originalSize;
    const uint64_t archiveSize = FileSize(outputFull);
    res->archiveBytes = (archiveSize == std::numeric_limits<uint64_t>::max()) ? 0 : archiveSize;
    if (error) error->clear();
    return true;
}

} // namespace krkr
