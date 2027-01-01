// KrkrSuite XP3 归档读取、自动/手动加密探测与解压。
#include "xp3.h"

#include "../core/pathutil.h"
#include "../../XP3Tool/zlib/zlite.h"

#include <cstring>
#include <limits>

namespace krkr {
namespace {

constexpr uint32_t kSigFile = 0x656C6946u;  // "File"
constexpr uint32_t kSigInfo = 0x6F666E69u;  // "info"
constexpr uint32_t kSigSegm = 0x6D676573u;  // "segm"
constexpr uint32_t kSigAdlr = 0x726C6461u;  // "adlr"

constexpr size_t kMaxEntries = 5000000;
constexpr size_t kMaxTotalNameChars = 16u * 1024u * 1024u;
constexpr size_t kMaxTotalSegments = 8000000;
constexpr size_t kMaxWarnings = 200;
constexpr uint64_t kMaxIndexRaw = 256ull * 1024ull * 1024ull;
constexpr uint64_t kMaxIndexPacked = 512ull * 1024ull * 1024ull;
constexpr uint64_t kMaxSegmentPacked = 2ull * 1024ull * 1024ull * 1024ull;
constexpr uint64_t kMaxSampleSize = 1024ull * 1024ull;

uint16_t ReadU16(const uint8_t* p) {
    return static_cast<uint16_t>(static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8));
}

uint32_t ReadU32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

uint64_t ReadU64(const uint8_t* p) {
    return static_cast<uint64_t>(ReadU32(p)) | (static_cast<uint64_t>(ReadU32(p + 4)) << 32);
}

int64_t ReadI64(const uint8_t* p) {
    return static_cast<int64_t>(ReadU64(p));
}

void AddWarning(std::vector<std::wstring>* warnings, const std::wstring& text) {
    if (!warnings) return;
    if (warnings->size() >= kMaxWarnings) return;
    warnings->push_back(text);
}

// 从文件句柄的指定绝对偏移读取 len 字节。
bool ReadAt(HANDLE handle, uint64_t offset, void* buffer, uint64_t len) {
    if (len == 0) return true;
    if (offset > static_cast<uint64_t>(std::numeric_limits<int64_t>::max())) return false;
    LARGE_INTEGER position;
    position.QuadPart = static_cast<LONGLONG>(offset);
    if (!SetFilePointerEx(handle, position, nullptr, FILE_BEGIN)) return false;
    uint8_t* p = static_cast<uint8_t*>(buffer);
    uint64_t remaining = len;
    while (remaining > 0) {
        const DWORD chunk = static_cast<DWORD>(remaining > 0x40000000ull ? 0x40000000ull : remaining);
        DWORD got = 0;
        if (!ReadFile(handle, p, chunk, &got, nullptr)) return false;
        if (got == 0) return false;
        p += got;
        remaining -= got;
    }
    return true;
}

// 在索引位置读取一个索引块：1 字节类型 + 长度 + 数据；返回解压后的索引字节。
bool TryReadIndexPayload(HANDLE handle, uint64_t fileSize, uint64_t pos, std::vector<uint8_t>& raw,
                         std::vector<std::wstring>* warnings, std::wstring* error) {
    if (pos >= fileSize) {
        if (error) *error = L"索引偏移超出文件范围";
        return false;
    }
    uint8_t type = 0;
    if (!ReadAt(handle, pos, &type, 1)) {
        if (error) *error = L"读取索引头失败";
        return false;
    }
    if (type == 0) {
        if (fileSize - pos < 9) {
            if (error) *error = L"索引头不完整";
            return false;
        }
        uint8_t sizeBytes[8] = {};
        if (!ReadAt(handle, pos + 1, sizeBytes, 8)) {
            if (error) *error = L"读取索引长度失败";
            return false;
        }
        const int64_t signedSize = ReadI64(sizeBytes);
        if (signedSize < 0) {
            if (error) *error = L"索引长度为负";
            return false;
        }
        const uint64_t size = static_cast<uint64_t>(signedSize);
        if (size > fileSize - (pos + 9)) {
            if (error) *error = L"索引长度超出文件范围";
            return false;
        }
        if (size > kMaxIndexRaw) {
            if (error) *error = L"索引大小超过上限（256MiB）";
            return false;
        }
        raw.assign(static_cast<size_t>(size), 0);
        if (size > 0 && !ReadAt(handle, pos + 9, raw.data(), size)) {
            if (error) *error = L"读取索引数据失败";
            return false;
        }
        return true;
    }
    if (type == 1) {
        if (fileSize - pos < 17) {
            if (error) *error = L"压缩索引头不完整";
            return false;
        }
        uint8_t sizeBytes[16] = {};
        if (!ReadAt(handle, pos + 1, sizeBytes, 16)) {
            if (error) *error = L"读取压缩索引长度失败";
            return false;
        }
        const int64_t signedPacked = ReadI64(sizeBytes);
        const int64_t signedUnpacked = ReadI64(sizeBytes + 8);
        if (signedPacked < 0 || signedUnpacked < 0) {
            if (error) *error = L"压缩索引长度为负";
            return false;
        }
        const uint64_t packed = static_cast<uint64_t>(signedPacked);
        const uint64_t unpacked = static_cast<uint64_t>(signedUnpacked);
        if (packed > kMaxIndexPacked) {
            if (error) *error = L"压缩索引大小超过上限（512MiB）";
            return false;
        }
        if (unpacked > kMaxIndexRaw) {
            if (error) *error = L"索引解压大小超过上限（256MiB）";
            return false;
        }
        if (packed > fileSize - (pos + 17)) {
            if (error) *error = L"压缩索引超出文件范围";
            return false;
        }
        std::vector<uint8_t> packedData(static_cast<size_t>(packed), 0);
        if (packed > 0 && !ReadAt(handle, pos + 17, packedData.data(), packed)) {
            if (error) *error = L"读取压缩索引数据失败";
            return false;
        }
        std::string zerr;
        std::vector<uint8_t> out;
        // 以全局上限解压，解压后再与声明的 unpackedSize 比较（不一致宽容处理并记录警告）。
        if (!zlite::InflateZlib(packedData.empty() ? nullptr : packedData.data(), packedData.size(), out,
                                static_cast<size_t>(kMaxIndexRaw), &zerr)) {
            if (error) *error = L"索引解压失败：" + Utf8ToWide(zerr);
            return false;
        }
        if (static_cast<uint64_t>(out.size()) != unpacked) {
            AddWarning(warnings,
                       Format(L"索引声明解压长度 %llu 与实际 %llu 不一致",
                              static_cast<unsigned long long>(unpacked),
                              static_cast<unsigned long long>(out.size())));
        }
        raw = std::move(out);
        return true;
    }
    if (error) *error = L"未知的索引类型";
    return false;
}

// 读取归档索引原始字节（解压索引但不做加密方案处理）。
bool ReadIndexBytes(HANDLE handle, uint64_t fileSize, uint64_t indexOffset, std::vector<uint8_t>& raw,
                    std::vector<std::wstring>* warnings, std::wstring* error) {
    if (indexOffset >= fileSize) {
        if (error) *error = L"索引偏移超出文件范围";
        return false;
    }
    bool haveFirst = false;
    uint32_t first = 0;
    if (fileSize - indexOffset >= 4) {
        uint8_t firstBytes[4] = {};
        if (ReadAt(handle, indexOffset, firstBytes, 4)) {
            first = ReadU32(firstBytes);
            haveFirst = true;
        }
    }
    if (haveFirst && first == 0x80u) {
        // 旧版索引指针变体：0x80 之后的 int64 可能指向真正的索引位置。
        std::vector<uint64_t> candidates;
        auto addPointerAt = [&](uint64_t at) {
            if (at + 8 > fileSize) return;
            uint8_t b[8] = {};
            if (!ReadAt(handle, at, b, 8)) return;
            const uint64_t value = ReadU64(b);
            if (value < fileSize) candidates.push_back(value);
        };
        // 首选按 "int64(该处 + 9)" 读取的绝对索引偏移，再尝试其它可能的指针位置。
        addPointerAt(indexOffset + 9);
        addPointerAt(indexOffset + 1);
        addPointerAt(indexOffset + 4);
        addPointerAt(indexOffset + 8);
        addPointerAt(indexOffset + 5);
        if (indexOffset < std::numeric_limits<uint64_t>::max() - 9) candidates.push_back(indexOffset + 9);

        std::wstring lastError = L"旧版索引指针无法解析";
        for (size_t i = 0; i < candidates.size(); ++i) {
            std::vector<uint8_t> tmp;
            std::vector<std::wstring> tmpWarnings;
            std::wstring tmpError;
            if (TryReadIndexPayload(handle, fileSize, candidates[i], tmp, &tmpWarnings, &tmpError)) {
                raw = std::move(tmp);
                if (warnings) {
                    AddWarning(warnings, L"检测到旧版索引指针变体，已通过候选偏移读取索引");
                    for (const std::wstring& w : tmpWarnings) AddWarning(warnings, w);
                }
                return true;
            }
            if (i == 0) lastError = tmpError;
        }
        if (error) *error = L"旧版索引指针无法解析：" + lastError;
        return false;
    }
    return TryReadIndexPayload(handle, fileSize, indexOffset, raw, warnings, error);
}

// 解析一个 File 块的内部子块并组装条目。
bool ParseFileChunk(const std::vector<uint8_t>& raw, size_t begin, size_t end, Xp3Entry& entry,
                    std::vector<std::wstring>* warnings, size_t* totalNameChars, size_t* totalSegments,
                    std::wstring* error) {
    bool hasInfo = false;
    uint32_t flags = 0;
    uint64_t infoFileSize = 0;
    uint64_t infoPackedSize = 0;
    std::wstring name;
    std::vector<Xp3Segment> segments;
    uint32_t hash = 0;

    size_t q = begin;
    while (q < end) {
        if (end - q < 12) {
            AddWarning(warnings, L"File 块尾部含不完整子块，已忽略");
            break;
        }
        const uint32_t sig = ReadU32(raw.data() + q);
        const int64_t signedSize = ReadI64(raw.data() + q + 4);
        q += 12;
        if (signedSize < 0 || static_cast<uint64_t>(signedSize) > static_cast<uint64_t>(end - q)) {
            if (error) *error = L"File 块内子块长度无效";
            return false;
        }
        const size_t size = static_cast<size_t>(signedSize);
        const size_t chunkEnd = q + size;
        const uint8_t* data = raw.data() + q;

        if (sig == kSigInfo) {
            hasInfo = true;
            uint32_t infoFlags = 0;
            uint64_t fileSize = 0;
            uint64_t packedSize = 0;
            uint16_t nameLen = 0;
            if (size >= 4) infoFlags = ReadU32(data);
            if (size >= 12) fileSize = ReadU64(data + 4);
            if (size >= 20) packedSize = ReadU64(data + 12);
            bool haveNameLen = false;
            if (size >= 22) {
                nameLen = ReadU16(data + 20);
                haveNameLen = true;
                const size_t availableChars = (size - 22) / 2;
                if (static_cast<size_t>(nameLen) > availableChars) {
                    AddWarning(warnings, L"条目名称长度越界，已截断");
                    nameLen = static_cast<uint16_t>(availableChars);
                }
            } else if (size > 0) {
                AddWarning(warnings, L"info 块长度不足，已宽容处理");
            }
            flags = infoFlags;
            infoFileSize = fileSize;
            infoPackedSize = packedSize;
            if (haveNameLen) {
                name.clear();
                name.reserve(nameLen);
                for (size_t i = 0; i < nameLen; ++i) {
                    wchar_t c = static_cast<wchar_t>(
                        static_cast<uint16_t>(data[22 + i * 2]) |
                        (static_cast<uint16_t>(data[22 + i * 2 + 1]) << 8));
                    if (c == L'\\') c = L'/';
                    name.push_back(c);
                }
            }
        } else if (sig == kSigSegm) {
            size_t count = size / 0x1C;
            if (size % 0x1C != 0) AddWarning(warnings, L"segm 块长度不是 0x1c 的倍数，已截断");
            if (*totalSegments + count > kMaxTotalSegments) {
                if (error) *error = L"数据段数量超过上限";
                return false;
            }
            *totalSegments += count;
            segments.reserve(segments.size() + count);
            for (size_t i = 0; i < count; ++i) {
                const uint8_t* s = data + i * 0x1C;
                const int32_t compressed = static_cast<int32_t>(ReadU32(s));
                int64_t offset = ReadI64(s + 4);
                int64_t unpackedSize = ReadI64(s + 12);
                int64_t packedSize = ReadI64(s + 20);
                if (offset < 0 || unpackedSize < 0 || packedSize < 0) {
                    AddWarning(warnings, L"段偏移或长度无效，已按 0 处理");
                    if (offset < 0) offset = 0;
                    if (unpackedSize < 0) unpackedSize = 0;
                    if (packedSize < 0) packedSize = 0;
                }
                Xp3Segment seg;
                seg.compressed = compressed != 0;
                seg.flags = compressed != 0 ? static_cast<uint32_t>(compressed) : 0u;
                seg.offset = static_cast<uint64_t>(offset);
                seg.unpackedSize = static_cast<uint64_t>(unpackedSize);
                seg.packedSize = static_cast<uint64_t>(packedSize);
                segments.push_back(seg);
            }
        } else if (sig == kSigAdlr) {
            if (size >= 4) {
                hash = ReadU32(data);
            } else {
                AddWarning(warnings, L"adlr 块长度不足，已忽略");
            }
        }
        // 未知子块：跳过。
        q = chunkEnd;
    }

    if (!hasInfo && warnings) AddWarning(warnings, L"File 块缺少 info 子块，已按段信息组装条目");

    uint64_t sumUnpacked = 0;
    uint64_t sumPacked = 0;
    for (const Xp3Segment& seg : segments) {
        if (sumUnpacked > std::numeric_limits<uint64_t>::max() - seg.unpackedSize) {
            sumUnpacked = std::numeric_limits<uint64_t>::max();
        } else {
            sumUnpacked += seg.unpackedSize;
        }
        if (sumPacked > std::numeric_limits<uint64_t>::max() - seg.packedSize) {
            sumPacked = std::numeric_limits<uint64_t>::max();
        } else {
            sumPacked += seg.packedSize;
        }
    }

    if (totalNameChars) {
        if (*totalNameChars + name.size() > kMaxTotalNameChars) {
            if (error) *error = L"条目名称总长度超过上限";
            return false;
        }
        *totalNameChars += name.size();
    }

    entry.path = std::move(name);
    entry.protection = flags;
    entry.encrypted = (flags & 0x80000000u) != 0u;
    entry.segments = std::move(segments);
    entry.unpackedSize = infoFileSize != 0 ? infoFileSize : sumUnpacked;
    entry.packedSize = infoPackedSize != 0 ? infoPackedSize : sumPacked;
    entry.offset = entry.segments.empty() ? 0 : entry.segments[0].offset;
    entry.hash = hash;
    return true;
}

// 解析索引数据（已解密/解压后的索引字节）。
bool ParseIndexData(const std::vector<uint8_t>& raw, std::vector<Xp3Entry>* entries,
                    std::vector<std::wstring>* warnings, std::wstring* error) {
    const size_t len = raw.size();
    size_t pos = 0;
    size_t totalNameChars = 0;
    size_t totalSegments = 0;
    while (pos < len) {
        if (len - pos < 12) {
            AddWarning(warnings, L"索引末尾有多余字节，已忽略");
            break;
        }
        const uint32_t sig = ReadU32(raw.data() + pos);
        const int64_t signedSize = ReadI64(raw.data() + pos + 4);
        pos += 12;
        if (signedSize < 0 || static_cast<uint64_t>(signedSize) > static_cast<uint64_t>(len - pos)) {
            if (error) *error = L"索引块长度无效";
            return false;
        }
        const size_t chunkSize = static_cast<size_t>(signedSize);
        const size_t chunkEnd = pos + chunkSize;
        if (sig == kSigFile) {
            if (entries->size() >= kMaxEntries) {
                if (error) *error = L"条目数量超过上限（5000000）";
                return false;
            }
            Xp3Entry entry;
            if (!ParseFileChunk(raw, pos, chunkEnd, entry, warnings, &totalNameChars, &totalSegments, error)) {
                return false;
            }
            entries->push_back(std::move(entry));
        }
        // 顶层未知块（如 hnfn）跳过。
        pos = chunkEnd;
    }
    return true;
}

// 读取条目数据（按段解密/解压）。cipher 可为 nullptr（此时加密条目的解密视为失败）。
bool ReadEntryData(HANDLE handle, uint64_t fileSize, const Xp3Entry& entry, const IXp3Cipher* cipher,
                   std::vector<uint8_t>& out, uint64_t maxSize, std::wstring* error) {
    out.clear();
    if (entry.unpackedSize > maxSize) {
        if (error) *error = L"条目超过预览/读取大小上限";
        return false;
    }
    // 不按声明的 unpackedSize 巨量预分配，仅少量预留后按实际解压结果累积。
    if (entry.unpackedSize > 0) {
        const uint64_t reserveSize = (std::min)(entry.unpackedSize, static_cast<uint64_t>(1024u * 1024u));
        out.reserve(static_cast<size_t>(reserveSize));
    }
    for (const Xp3Segment& seg : entry.segments) {
        if (seg.packedSize > kMaxSegmentPacked) {
            if (error) *error = L"数据段大小超过上限（2GiB）";
            return false;
        }
        if (seg.offset > fileSize || seg.packedSize > fileSize - seg.offset) {
            if (error) *error = L"数据段超出归档文件范围";
            return false;
        }
        std::vector<uint8_t> data(static_cast<size_t>(seg.packedSize), 0);
        if (seg.packedSize > 0 && !ReadAt(handle, seg.offset, data.data(), seg.packedSize)) {
            if (error) *error = L"读取数据段失败";
            return false;
        }
        if (entry.encrypted) {
            std::wstring decryptError;
            if (!cipher || !cipher->DecryptBlock(data, seg.offset, &decryptError)) {
                if (error) *error = L"数据块解密失败：" + decryptError;
                return false;
            }
        }
        const uint64_t remaining = maxSize - static_cast<uint64_t>(out.size());
        if (!seg.compressed) {
            if (static_cast<uint64_t>(seg.packedSize) > remaining) {
                if (error) *error = L"条目超过预览/读取大小上限";
                return false;
            }
            out.insert(out.end(), data.begin(), data.end());
        } else {
            const size_t cap = remaining >= static_cast<uint64_t>(static_cast<size_t>(-1))
                                   ? static_cast<size_t>(-1)
                                   : static_cast<size_t>(remaining + 1);
            std::vector<uint8_t> segmentOut;
            std::string zerError;
            const bool ok = zlite::InflateZlib(data.empty() ? nullptr : data.data(), data.size(), segmentOut,
                                               cap, &zerError);
            if (!ok) {
                const std::wstring ze = Utf8ToWide(zerError);
                if (ze.find(L"超过上限") != std::wstring::npos ||
                    static_cast<uint64_t>(segmentOut.size()) >= static_cast<uint64_t>(cap)) {
                    if (error) *error = L"条目超过预览/读取大小上限";
                } else {
                    if (error) *error = L"数据块解压失败：" + ze;
                }
                return false;
            }
            if (static_cast<uint64_t>(segmentOut.size()) > remaining) {
                if (error) *error = L"条目超过预览/读取大小上限";
                return false;
            }
            out.insert(out.end(), segmentOut.begin(), segmentOut.end());
        }
    }
    if (entry.unpackedSize != 0 && static_cast<uint64_t>(out.size()) != entry.unpackedSize) {
        if (error) {
            *error = Format(L"条目长度不一致：声明 %llu 字节，实际 %llu 字节",
                            static_cast<unsigned long long>(entry.unpackedSize),
                            static_cast<unsigned long long>(out.size()));
        }
        return false;
    }
    return true;
}

// 挑选最多 maxCount 个用于数据校验的小条目：优先单段，尽量混合压缩与未压缩。
std::vector<size_t> PickSamples(const std::vector<Xp3Entry>& entries, size_t maxCount) {
    std::vector<size_t> singleCompressed;
    std::vector<size_t> singleRaw;
    std::vector<size_t> multiCompressed;
    std::vector<size_t> multiRaw;
    for (size_t i = 0; i < entries.size(); ++i) {
        const Xp3Entry& e = entries[i];
        if (e.unpackedSize == 0 || e.unpackedSize > kMaxSampleSize) continue;
        if (e.segments.empty()) continue;
        bool hasCompressed = false;
        bool hasRaw = false;
        for (const Xp3Segment& seg : e.segments) {
            if (seg.compressed) {
                hasCompressed = true;
            } else {
                hasRaw = true;
            }
        }
        const bool single = e.segments.size() == 1;
        if (single) {
            if (hasCompressed) {
                singleCompressed.push_back(i);
            } else {
                singleRaw.push_back(i);
            }
        } else {
            if (hasCompressed) {
                multiCompressed.push_back(i);
            } else {
                multiRaw.push_back(i);
            }
        }
    }
    std::vector<size_t> compressed = singleCompressed;
    compressed.insert(compressed.end(), multiCompressed.begin(), multiCompressed.end());
    std::vector<size_t> raw = singleRaw;
    raw.insert(raw.end(), multiRaw.begin(), multiRaw.end());

    std::vector<size_t> result;
    size_t ci = 0;
    size_t ri = 0;
    while (result.size() < maxCount && (ci < compressed.size() || ri < raw.size())) {
        if (ci < compressed.size()) result.push_back(compressed[ci++]);
        if (result.size() < maxCount && ri < raw.size()) result.push_back(raw[ri++]);
    }
    return result;
}

struct Attempt {
    std::wstring name;
    std::shared_ptr<IXp3Cipher> cipher;
    bool parseOk = false;
    bool usedRawIndex = false;
    int score = 0;
    bool verified = false;
    int dataOk = 0;
    int dataFail = 0;
    std::vector<Xp3Entry> entries;
    std::vector<std::wstring> warnings;
    std::wstring evidence;
    std::wstring parseError;
};

// 评估一个加密方案：解密或原样处理索引 → 解析 → 数据校验打分。
Attempt EvaluateAttempt(HANDLE handle, uint64_t fileSize, const std::vector<uint8_t>& rawIndex,
                        const std::wstring& name, const std::shared_ptr<IXp3Cipher>& cipher,
                        bool decryptIndex) {
    Attempt attempt;
    attempt.name = name;
    attempt.cipher = cipher;
    if (!cipher) {
        attempt.parseError = L"加密方案实现为空";
        return attempt;
    }
    std::vector<uint8_t> index = rawIndex;
    if (decryptIndex) {
        std::wstring decryptError;
        if (!cipher->DecryptIndex(index, &decryptError)) {
            attempt.parseError = L"索引解密失败：" + decryptError;
            return attempt;
        }
    }
    std::vector<Xp3Entry> entries;
    std::vector<std::wstring> warnings;
    std::wstring parseError;
    if (!ParseIndexData(index, &entries, &warnings, &parseError)) {
        attempt.parseError = L"索引结构无效：" + parseError;
        return attempt;
    }
    attempt.parseOk = true;
    attempt.entries = std::move(entries);
    attempt.warnings = std::move(warnings);
    attempt.usedRawIndex = !decryptIndex;

    const std::vector<size_t> samples = PickSamples(attempt.entries, 3);
    int okCount = 0;
    int failCount = 0;
    for (size_t sampleIndex : samples) {
        const Xp3Entry& entry = attempt.entries[sampleIndex];
        std::vector<uint8_t> out;
        std::wstring readError;
        bool ok = ReadEntryData(handle, fileSize, entry, cipher.get(), out, entry.unpackedSize, &readError);
        // 数据校验：额外比较 adlr 校验和（若存在），避免错误密钥在未压缩数据上蒙混过关。
        if (ok && entry.hash != 0 && entry.unpackedSize > 0) {
            const uint32_t calculated =
                zlite::Adler32(out.empty() ? nullptr : out.data(), out.size(), 1);
            if (calculated != entry.hash) ok = false;
        }
        if (ok) {
            ++okCount;
        } else {
            ++failCount;
        }
    }
    attempt.dataOk = okCount;
    attempt.dataFail = failCount;
    attempt.score = 20 + 30 * okCount - 30 * failCount;
    attempt.verified = attempt.score >= 50 && okCount >= 1;

    const wchar_t* prefix = decryptIndex ? L"索引解析成功" : L"索引未加密（按原始索引解析）";
    const int total = okCount + failCount;
    if (total == 0) {
        attempt.evidence = Format(L"%s，条目 %llu，无数据校验样本，得分 %d", prefix,
                                  static_cast<unsigned long long>(attempt.entries.size()), attempt.score);
    } else {
        attempt.evidence = Format(L"%s，条目 %llu，数据校验 %d/%d 成功，得分 %d", prefix,
                                  static_cast<unsigned long long>(attempt.entries.size()), okCount, total,
                                  attempt.score);
    }
    if (!attempt.verified) attempt.evidence += L"，未验证";
    return attempt;
}

} // namespace

struct Xp3Archive::Impl {
    HANDLE handle = INVALID_HANDLE_VALUE;
    bool open = false;
    std::wstring path;
    std::wstring profileName;
    std::wstring detectionState = L"未知（未选择）";
    uint64_t fileSize = 0;
    std::shared_ptr<IXp3Cipher> cipher;
    std::vector<Xp3Entry> entries;
    std::vector<Xp3Candidate> candidates;
    std::vector<std::wstring> warnings;
};

Xp3Archive::Xp3Archive() : impl_(new Impl()) {}

Xp3Archive::~Xp3Archive() {
    Close();
}

void Xp3Archive::Close() {
    if (!impl_) return;
    if (impl_->handle != INVALID_HANDLE_VALUE) {
        CloseHandle(impl_->handle);
        impl_->handle = INVALID_HANDLE_VALUE;
    }
    impl_->open = false;
    impl_->path.clear();
    impl_->profileName.clear();
    impl_->detectionState = L"未知（未选择）";
    impl_->fileSize = 0;
    impl_->cipher.reset();
    impl_->entries.clear();
    impl_->candidates.clear();
    impl_->warnings.clear();
}

bool Xp3Archive::IsOpen() const {
    return impl_ && impl_->open && impl_->handle != INVALID_HANDLE_VALUE;
}

const std::wstring& Xp3Archive::Path() const {
    return impl_->path;
}

const std::vector<Xp3Entry>& Xp3Archive::Entries() const {
    return impl_->entries;
}

const std::vector<Xp3Candidate>& Xp3Archive::Candidates() const {
    return impl_->candidates;
}

const std::vector<std::wstring>& Xp3Archive::Warnings() const {
    return impl_->warnings;
}

const std::wstring& Xp3Archive::ProfileName() const {
    return impl_->profileName;
}

std::wstring Xp3Archive::DetectionState() const {
    return impl_ ? impl_->detectionState : std::wstring(L"未知（未选择）");
}

std::wstring Xp3Archive::EncryptionBadge() const {
    return DetectionState();
}

uint64_t Xp3Archive::ArchiveFileSize() const {
    return impl_->fileSize;
}

bool Xp3Archive::Open(const std::wstring& path, const std::wstring& profile, std::wstring* error) {
    Close();
    std::wstring failure;

    Xp3ProfileRegistry& registry = Xp3ProfileRegistry::Instance();
    std::shared_ptr<IXp3Cipher> explicitCipher;
    if (!profile.empty()) {
        explicitCipher = registry.Find(profile);
        if (!explicitCipher) {
            if (error) *error = L"未找到加密方案：" + profile;
            return false;
        }
    }

    HANDLE handle = CreateFileW(path.c_str(), GENERIC_READ,
                                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        if (error) *error = L"无法打开归档文件：" + path;
        return false;
    }
    auto closeAndReport = [&](const std::wstring& message) {
        CloseHandle(handle);
        if (error) *error = message;
        return false;
    };

    LARGE_INTEGER sizeValue;
    if (!GetFileSizeEx(handle, &sizeValue) || sizeValue.QuadPart < 0) {
        return closeAndReport(L"无法读取归档文件大小");
    }
    const uint64_t fileSize = static_cast<uint64_t>(sizeValue.QuadPart);

    static const uint8_t kSignature[11] = {'X', 'P', '3', 0x0D, 0x0A, 0x20, 0x0A, 0x1A, 0x8B, 0x67, 0x01};
    if (fileSize < 19) {
        return closeAndReport(L"不是有效的 XP3 归档");
    }
    uint8_t header[19] = {};
    if (!ReadAt(handle, 0, header, 19)) {
        return closeAndReport(L"读取归档文件头失败");
    }
    if (std::memcmp(header, kSignature, 11) != 0) {
        return closeAndReport(L"不是有效的 XP3 归档");
    }
    const int64_t signedIndexOffset = ReadI64(header + 11);
    if (signedIndexOffset < 0) {
        return closeAndReport(L"不是有效的 XP3 归档");
    }
    const uint64_t indexOffset = static_cast<uint64_t>(signedIndexOffset);

    std::vector<uint8_t> rawIndex;
    std::vector<std::wstring> indexWarnings;
    std::wstring indexError;
    if (!ReadIndexBytes(handle, fileSize, indexOffset, rawIndex, &indexWarnings, &indexError)) {
        if (!profile.empty()) {
            return closeAndReport(L"无法解析归档索引：" + indexError);
        }
        return closeAndReport(L"无法识别的 XP3 归档或未知加密方案");
    }

    std::vector<Attempt> kept;
    Attempt chosen;
    bool haveChosen = false;
    std::vector<Xp3Candidate> candidates;

    if (!profile.empty()) {
        Attempt first = EvaluateAttempt(handle, fileSize, rawIndex, profile, explicitCipher, true);
        if (first.parseOk) {
            chosen = std::move(first);
            haveChosen = true;
        } else if (ToLower(profile) != L"none") {
            // 工具创建的加密归档索引保持未加密；方案解密索引失败时，允许按原始索引解析，
            // 但必须通过数据校验（否则视为密钥不正确）。
            Attempt raw = EvaluateAttempt(handle, fileSize, rawIndex, profile, explicitCipher, false);
            if (raw.parseOk && raw.verified) {
                chosen = std::move(raw);
                haveChosen = true;
            } else if (raw.parseOk) {
                return closeAndReport(L"无法使用加密方案 " + profile +
                                      L" 打开归档：索引未加密，但数据校验失败（密钥可能不正确）");
            }
        }
        if (!haveChosen) {
            return closeAndReport(L"无法使用加密方案 " + profile + L" 解析索引：" + first.parseError);
        }
        candidates.push_back(Xp3Candidate{profile, chosen.score, chosen.evidence});
    } else {
        // 未加密方案优先（并列时先出现者优先、none 优先）。
        if (std::shared_ptr<IXp3Cipher> noneCipher = registry.Find(L"none")) {
            Attempt attempt = EvaluateAttempt(handle, fileSize, rawIndex, L"none", noneCipher, true);
            if (attempt.parseOk) kept.push_back(std::move(attempt));
        }
        for (const Xp3Profile& p : registry.Profiles()) {
            if (ToLower(p.name) == L"none") continue;
            std::shared_ptr<IXp3Cipher> cipher = registry.Find(p.name);
            if (!cipher) continue;
            Attempt attempt = EvaluateAttempt(handle, fileSize, rawIndex, p.name, cipher, true);
            if (!attempt.parseOk) {
                // 索引未加密但数据加密的情况：按原始索引解析，且必须验证通过才作为候选。
                Attempt raw = EvaluateAttempt(handle, fileSize, rawIndex, p.name, cipher, false);
                if (raw.parseOk && raw.verified) {
                    attempt = std::move(raw);
                } else {
                    continue;
                }
            }
            kept.push_back(std::move(attempt));
        }

        const Attempt* best = nullptr;
        for (const Attempt& attempt : kept) {
            if (!attempt.parseOk) continue;
            if (!best || attempt.score > best->score) best = &attempt;
        }
        if (!best) {
            return closeAndReport(L"无法识别的 XP3 归档或未知加密方案");
        }
        // 复制选中的尝试（kept 仍在生命周期内，先拷贝关键字段）。
        chosen.name = best->name;
        chosen.cipher = best->cipher;
        chosen.parseOk = best->parseOk;
        chosen.usedRawIndex = best->usedRawIndex;
        chosen.score = best->score;
        chosen.verified = best->verified;
        chosen.dataOk = best->dataOk;
        chosen.dataFail = best->dataFail;
        chosen.warnings = best->warnings;
        chosen.evidence = best->evidence;
        chosen.entries = best->entries;
        haveChosen = true;

        for (const Attempt& attempt : kept) {
            candidates.push_back(Xp3Candidate{attempt.name, attempt.score, attempt.evidence});
        }
        std::stable_sort(candidates.begin(), candidates.end(),
                         [](const Xp3Candidate& a, const Xp3Candidate& b) { return a.score > b.score; });
    }

    if (!haveChosen) {
        return closeAndReport(L"无法识别的 XP3 归档或未知加密方案");
    }

    const bool isNone = ToLower(chosen.name) == L"none";
    std::wstring detection;
    if (!profile.empty()) {
        if (isNone) {
            detection = L"未加密";
        } else if (chosen.verified) {
            detection = L"自动识别：" + chosen.name;
        } else {
            detection = L"未知（已选择：" + chosen.name + L"）";
        }
    } else {
        if (chosen.verified) {
            detection = isNone ? std::wstring(L"未加密") : (L"自动识别：" + chosen.name);
        } else {
            detection = L"未知（已选择：" + chosen.name + L"）";
        }
    }

    impl_->handle = handle;
    impl_->open = true;
    impl_->path = path;
    impl_->profileName = chosen.name;
    impl_->detectionState = detection;
    impl_->fileSize = fileSize;
    impl_->cipher = chosen.cipher;
    impl_->entries = std::move(chosen.entries);
    impl_->candidates = std::move(candidates);
    impl_->warnings = std::move(indexWarnings);
    for (const std::wstring& w : chosen.warnings) {
        if (impl_->warnings.size() >= kMaxWarnings) break;
        impl_->warnings.push_back(w);
    }
    if (error) error->clear();
    return true;
}

bool Xp3Archive::Reopen(const std::wstring& profile, std::wstring* error) {
    if (!IsOpen() || impl_->path.empty()) {
        if (error) *error = L"归档尚未打开，无法重新打开";
        return false;
    }
    const std::wstring path = impl_->path;
    return Open(path, profile, error);
}

const Xp3Entry* Xp3Archive::Find(const std::wstring& path) const {
    if (!impl_->open) return nullptr;
    std::wstring normalized = path;
    for (wchar_t& c : normalized) {
        if (c == L'\\') c = L'/';
    }
    for (const Xp3Entry& entry : impl_->entries) {
        if (entry.path == normalized) return &entry;
    }
    const std::wstring lower = ToLower(normalized);
    for (const Xp3Entry& entry : impl_->entries) {
        if (ToLower(entry.path) == lower) return &entry;
    }
    return nullptr;
}

bool Xp3Archive::ReadEntry(const Xp3Entry& entry, std::vector<uint8_t>& out, uint64_t maxSize,
                           std::wstring* error) const {
    out.clear();
    if (!IsOpen()) {
        if (error) *error = L"归档未打开";
        return false;
    }
    return ReadEntryData(impl_->handle, impl_->fileSize, entry, impl_->cipher.get(), out, maxSize, error);
}

bool Xp3Archive::ReadEntryToFile(const Xp3Entry& entry, const std::wstring& destFile, uint64_t maxSize,
                                 std::wstring* error) const {
    if (!IsOpen()) {
        if (error) *error = L"归档未打开";
        return false;
    }
    std::vector<uint8_t> data;
    std::wstring readError;
    if (!ReadEntry(entry, data, maxSize, &readError)) {
        if (error) *error = readError;
        return false;
    }
    const std::string bytes(data.begin(), data.end());
    std::wstring writeError;
    if (!WriteTextFile(destFile, bytes, &writeError)) {
        if (error) {
            *error = L"写入文件失败：" + destFile;
            if (!writeError.empty()) *error += L"：" + writeError;
        }
        return false;
    }
    if (error) error->clear();
    return true;
}

bool ExtractEntries(const Xp3Archive& archive, const std::vector<const Xp3Entry*>& entries,
                    const std::wstring& destDir, Xp3ConflictPolicy conflict, Xp3ExtractSummary* summary,
                    const std::function<void(size_t done, size_t total, const std::wstring& name)>& progress,
                    const std::atomic<bool>* cancel, std::wstring* error) {
    Xp3ExtractSummary localSummary;
    Xp3ExtractSummary* sum = summary ? summary : &localSummary;
    auto addError = [sum](const std::wstring& message) {
        if (sum->errors.size() < 100) sum->errors.push_back(message);
    };
    if (error) error->clear();

    if (!archive.IsOpen()) {
        if (error) *error = L"归档未打开";
        return false;
    }
    if (!EnsureDirectory(destDir)) {
        if (error) *error = L"无法创建目标目录：" + destDir;
        return false;
    }

    const size_t total = entries.size();
    for (size_t i = 0; i < total; ++i) {
        if (cancel && cancel->load()) {
            if (error) *error = L"已取消";
            return false;
        }
        const Xp3Entry* entry = entries[i];
        if (!entry) {
            ++sum->failed;
            addError(L"条目指针为空，已跳过");
            if (progress) progress(i + 1, total, std::wstring());
            continue;
        }
        if (entry->path.empty()) {
            ++sum->failed;
            addError(L"条目名称为空，已跳过");
            if (progress) progress(i + 1, total, entry->path);
            continue;
        }

        std::wstring target;
        std::wstring pathWarning;
        if (!SafeExtractTarget(destDir, entry->path, &target, &pathWarning)) {
            ++sum->failed;
            std::wstring message = L"条目路径不安全：" + entry->path;
            if (!pathWarning.empty()) message += L"（" + pathWarning + L"）";
            addError(message);
            if (progress) progress(i + 1, total, entry->path);
            continue;
        }
        if (!pathWarning.empty()) ++sum->illegalNames;

        if (DirectoryExists(target)) {
            ++sum->failed;
            addError(L"目标路径是目录：" + entry->path);
            if (progress) progress(i + 1, total, entry->path);
            continue;
        }

        const std::wstring parentDir = PathDirName(target);
        if (!parentDir.empty() && !EnsureDirectory(parentDir)) {
            ++sum->failed;
            addError(L"无法创建目录：" + parentDir);
            if (progress) progress(i + 1, total, entry->path);
            continue;
        }

        bool skip = false;
        if (FileExists(target)) {
            if (conflict == Xp3ConflictPolicy::Skip) {
                ++sum->skipped;
                skip = true;
            } else if (conflict == Xp3ConflictPolicy::Rename) {
                const std::wstring dir = PathDirName(target);
                const std::wstring fileName = PathFileName(target);
                std::wstring stem = fileName;
                std::wstring extension;
                const size_t dot = fileName.rfind(L'.');
                if (dot != std::wstring::npos && dot > 0) {
                    stem = fileName.substr(0, dot);
                    extension = fileName.substr(dot);
                }
                bool renamed = false;
                for (int n = 2; n < 100000; ++n) {
                    const std::wstring candidate =
                        JoinPath(dir, Format(L"%s (%d)%s", stem.c_str(), n, extension.c_str()));
                    if (!FileExists(candidate) && !DirectoryExists(candidate)) {
                        target = candidate;
                        renamed = true;
                        break;
                    }
                }
                if (!renamed) {
                    ++sum->failed;
                    addError(L"无法为重名文件生成新名称：" + entry->path);
                    skip = true;
                } else {
                    ++sum->renamed;
                }
            }
            // Overwrite：直接按原路径覆盖。
        }
        if (skip) {
            if (progress) progress(i + 1, total, entry->path);
            continue;
        }

        std::wstring readError;
        const uint64_t maxEntrySize = 4ull * 1024ull * 1024ull * 1024ull;
        if (!archive.ReadEntryToFile(*entry, target, maxEntrySize, &readError)) {
            ++sum->failed;
            std::wstring message = L"解压失败：" + entry->path;
            if (!readError.empty()) message += L"：" + readError;
            addError(message);
            if (progress) progress(i + 1, total, entry->path);
            continue;
        }
        ++sum->ok;
        const uint64_t written = FileSize(target);
        sum->bytes += (written != std::numeric_limits<uint64_t>::max()) ? written : entry->unpackedSize;
        if (progress) progress(i + 1, total, entry->path);
    }
    return true;
}

} // namespace krkr
