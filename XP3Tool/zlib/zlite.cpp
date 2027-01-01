// KrkrSuite 内置 zlite 实现：原创的 zlib 流解压与压缩（RFC 1950/1951/1952）。
// 解压支持 stored、固定 Huffman、动态 Huffman；压缩使用 LZ77 + 固定 Huffman（level 0 为 stored 块）。
#include "zlite.h"

#include <algorithm>
#include <cstring>
#include <new>

namespace zlite {
namespace {

constexpr uint32_t kAdlerMod = 65521;
constexpr uint32_t kAdlerChunk = 5552;

constexpr size_t kMinMatch = 3;
constexpr size_t kMaxMatch = 258;
constexpr uint32_t kWindowSize = 32768;
constexpr uint32_t kWindowMask = kWindowSize - 1;
constexpr int kHashBits = 15;
constexpr uint32_t kHashSize = uint32_t(1) << kHashBits;

const uint16_t kLenBase[29] = {
    3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
    35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
const uint8_t kLenExtra[29] = {
    0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
    3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
const uint16_t kDistBase[30] = {
    1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
    257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
const uint8_t kDistExtra[30] = {
    0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
    7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

bool setError(std::string* error, const char* message) {
    if (error) *error = message;
    return false;
}

// ---------------------------------------------------------------- 位读取
struct BitReader {
    const uint8_t* data = nullptr;
    size_t size = 0;
    size_t pos = 0;
    uint64_t bits = 0;
    int count = 0;

    void refill() {
        while (count <= 56 && pos < size) {
            bits |= uint64_t(data[pos++]) << count;
            count += 8;
        }
    }

    bool get(int n, uint32_t& value) {
        refill();
        if (count < n) return false;
        value = uint32_t(bits & ((uint64_t(1) << n) - 1));
        bits >>= n;
        count -= n;
        return true;
    }

    void align() {
        int drop = count & 7;
        bits >>= drop;
        count -= drop;
    }

    // 当前位缓冲按字节对齐时，直接读取 n 个字节。
    bool readAligned(uint8_t* dst, size_t n) {
        while (n > 0 && count >= 8) {
            *dst++ = uint8_t(bits & 0xFF);
            bits >>= 8;
            count -= 8;
            --n;
        }
        if (n > size - pos) return false;
        if (n > 0) {
            std::memcpy(dst, data + pos, n);
            pos += n;
        }
        return true;
    }
};

// ---------------------------------------------------------------- Huffman 码表
constexpr int kFastBits = 9;
constexpr uint32_t kFastSize = uint32_t(1) << kFastBits;

struct HuffTable {
    uint16_t count[16];
    uint16_t symbols[288];
    struct FastEntry {
        uint16_t symbol;
        uint8_t bits;
    };
    FastEntry fast[kFastSize];
};

uint32_t reverseBits(uint32_t value, int length) {
    uint32_t result = 0;
    for (int i = 0; i < length; ++i) {
        result = (result << 1) | (value & 1);
        value >>= 1;
    }
    return result;
}

// kind: 0 = 码长码，1 = 字面量/长度码，2 = 距离码。
bool buildTable(HuffTable& table, const uint8_t* lengths, int n, int kind) {
    std::memset(table.count, 0, sizeof(table.count));
    for (int i = 0; i < n; ++i) {
        if (lengths[i] > 15) return false;
        ++table.count[lengths[i]];
    }
    table.count[0] = 0;

    int left = 1;
    for (int len = 1; len <= 15; ++len) {
        left <<= 1;
        left -= table.count[len];
        if (left < 0) return false;  // 过度订阅的码表
    }

    int maxLen = 0;
    for (int len = 15; len >= 1; --len) {
        if (table.count[len] != 0) {
            maxLen = len;
            break;
        }
    }
    if (maxLen == 0) {
        std::memset(table.fast, 0, sizeof(table.fast));
        return kind == 2;  // 距离码表允许为空；其余码表必须至少有一个符号
    }
    // 码长码与字面量码必须是完整码；距离码表仅允许只含一个 1 位符号的不完整码表。
    if (left > 0 && (kind != 2 || maxLen != 1)) return false;

    uint16_t offsets[16];
    offsets[1] = 0;
    for (int len = 1; len < 15; ++len) {
        offsets[len + 1] = uint16_t(offsets[len] + table.count[len]);
    }
    for (int sym = 0; sym < n; ++sym) {
        if (lengths[sym] != 0) {
            table.symbols[offsets[lengths[sym]]++] = uint16_t(sym);
        }
    }

    std::memset(table.fast, 0, sizeof(table.fast));
    uint32_t code = 0;
    int index = 0;
    for (int len = 1; len <= 15; ++len) {
        for (int k = 0; k < table.count[len]; ++k) {
            int sym = table.symbols[index++];
            if (len <= kFastBits) {
                uint32_t reversed = reverseBits(code, len);
                const uint32_t step = uint32_t(1) << len;
                for (uint32_t j = reversed; j < kFastSize; j += step) {
                    table.fast[j].symbol = uint16_t(sym);
                    table.fast[j].bits = uint8_t(len);
                }
            }
            ++code;
        }
        code <<= 1;
    }
    return true;
}

int decodeSymbol(const HuffTable& table, BitReader& br) {
    br.refill();
    if (br.count == 0) return -1;
    uint32_t peek = uint32_t(br.bits) & (kFastSize - 1);
    const HuffTable::FastEntry& entry = table.fast[peek];
    if (entry.bits != 0) {
        if (entry.bits > br.count) return -1;  // 数据截断
        br.bits >>= entry.bits;
        br.count -= entry.bits;
        return entry.symbol;
    }

    // 9 位以上或无效的码，逐位按规范码解码。
    int code = 0;
    int first = 0;
    int index = 0;
    for (int len = 1; len <= 15; ++len) {
        if (br.count == 0) {
            br.refill();
            if (br.count == 0) return -1;
        }
        code |= int(br.bits & 1);
        br.bits >>= 1;
        --br.count;
        int count = table.count[len];
        if (code - count < first) return table.symbols[index + (code - first)];
        index += count;
        first += count;
        first <<= 1;
        code <<= 1;
    }
    return -1;
}

struct FixedTables {
    HuffTable lit;
    HuffTable dist;

    FixedTables() {
        uint8_t litLens[288];
        for (int i = 0; i <= 143; ++i) litLens[i] = 8;
        for (int i = 144; i <= 255; ++i) litLens[i] = 9;
        for (int i = 256; i <= 279; ++i) litLens[i] = 7;
        for (int i = 280; i <= 287; ++i) litLens[i] = 8;
        buildTable(lit, litLens, 288, 1);
        uint8_t distLens[32];
        for (int i = 0; i < 32; ++i) distLens[i] = 5;
        buildTable(dist, distLens, 32, 2);
    }
};

const FixedTables& fixedTables() {
    static const FixedTables tables;  // C++11 起函数内静态初始化线程安全
    return tables;
}

// ---------------------------------------------------------------- 解压
bool inflateHuffmanBlock(const HuffTable& lit, const HuffTable& dist, BitReader& br,
                         std::vector<uint8_t>& out, size_t maxOut, std::string* error) {
    for (;;) {
        int sym = decodeSymbol(lit, br);
        if (sym < 0) return setError(error, "Huffman 数据损坏或截断");
        if (sym < 256) {
            if (out.size() >= maxOut) return setError(error, "解压输出超过上限");
            out.push_back(uint8_t(sym));
            continue;
        }
        if (sym == 256) return true;
        if (sym > 285) return setError(error, "无效的长度码");

        int lengthIndex = sym - 257;
        uint32_t length = kLenBase[lengthIndex];
        int extra = kLenExtra[lengthIndex];
        if (extra != 0) {
            uint32_t add = 0;
            if (!br.get(extra, add)) return setError(error, "压缩数据截断");
            length += add;
        }

        int distSym = decodeSymbol(dist, br);
        if (distSym < 0) return setError(error, "距离码损坏或数据截断");
        if (distSym >= 30) return setError(error, "无效的距离码");
        uint32_t distance = kDistBase[distSym];
        extra = kDistExtra[distSym];
        if (extra != 0) {
            uint32_t add = 0;
            if (!br.get(extra, add)) return setError(error, "压缩数据截断");
            distance += add;
        }

        if (distance == 0 || distance > out.size()) {
            return setError(error, "LZ77 距离超出已输出数据");
        }
        if (length > maxOut - out.size()) return setError(error, "解压输出超过上限");

        size_t base = out.size();
        out.resize(base + length);
        uint8_t* dst = out.data() + base;
        const uint8_t* source = dst - distance;
        if (distance >= length) {
            std::memcpy(dst, source, length);
        } else {
            // 长度大于距离：逐字节复制，已写出的字节可继续作为匹配源。
            for (uint32_t i = 0; i < length; ++i) dst[i] = source[i];
        }
    }
}

bool readDynamicTables(BitReader& br, HuffTable& lit, HuffTable& dist, std::string* error) {
    uint32_t hlit = 0, hdist = 0, hclen = 0;
    if (!br.get(5, hlit) || !br.get(5, hdist) || !br.get(4, hclen)) {
        return setError(error, "压缩数据截断");
    }
    hlit += 257;
    hdist += 1;
    hclen += 4;
    if (hlit > 286 || hdist > 30) return setError(error, "动态 Huffman 参数无效");

    static const uint8_t kOrder[19] = {
        16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
    uint8_t codeLengthLengths[19] = {};
    for (uint32_t i = 0; i < hclen; ++i) {
        uint32_t value = 0;
        if (!br.get(3, value)) return setError(error, "压缩数据截断");
        codeLengthLengths[kOrder[i]] = uint8_t(value);
    }

    HuffTable codeLengthTable;
    if (!buildTable(codeLengthTable, codeLengthLengths, 19, 0)) {
        return setError(error, "码长码表无效");
    }

    uint8_t lengths[286 + 30] = {};
    const int total = int(hlit + hdist);
    int index = 0;
    while (index < total) {
        int sym = decodeSymbol(codeLengthTable, br);
        if (sym < 0) return setError(error, "码长数据损坏或截断");
        if (sym < 16) {
            lengths[index++] = uint8_t(sym);
        } else if (sym == 16) {
            if (index == 0) return setError(error, "重复码长无效");
            uint32_t repeat = 0;
            if (!br.get(2, repeat)) return setError(error, "压缩数据截断");
            repeat += 3;
            if (int(repeat) > total - index) return setError(error, "重复码长越界");
            uint8_t prev = lengths[index - 1];
            while (repeat-- > 0) lengths[index++] = prev;
        } else if (sym == 17) {
            uint32_t repeat = 0;
            if (!br.get(3, repeat)) return setError(error, "压缩数据截断");
            repeat += 3;
            if (int(repeat) > total - index) return setError(error, "重复码长越界");
            while (repeat-- > 0) lengths[index++] = 0;
        } else if (sym == 18) {
            uint32_t repeat = 0;
            if (!br.get(7, repeat)) return setError(error, "压缩数据截断");
            repeat += 11;
            if (int(repeat) > total - index) return setError(error, "重复码长越界");
            while (repeat-- > 0) lengths[index++] = 0;
        } else {
            return setError(error, "码长符号无效");
        }
    }

    if (lengths[256] == 0) return setError(error, "缺少块结束码");
    if (!buildTable(lit, lengths, int(hlit), 1)) return setError(error, "字面量码表无效");
    if (!buildTable(dist, lengths + hlit, int(hdist), 2)) return setError(error, "距离码表无效");
    return true;
}

// ---------------------------------------------------------------- 压缩
struct BitWriter {
    std::vector<uint8_t>& out;
    uint64_t bits = 0;
    int count = 0;

    explicit BitWriter(std::vector<uint8_t>& target) : out(target) {}

    void write(uint32_t value, int n) {
        bits |= (uint64_t(value) & ((uint64_t(1) << n) - 1)) << count;
        count += n;
        while (count >= 8) {
            out.push_back(uint8_t(bits & 0xFF));
            bits >>= 8;
            count -= 8;
        }
    }

    void flush() {
        if (count > 0) {
            out.push_back(uint8_t(bits & 0xFF));
            bits = 0;
            count = 0;
        }
    }
};

void writeHuffmanCode(BitWriter& bw, uint32_t code, int length) {
    uint32_t reversed = 0;
    for (int i = 0; i < length; ++i) {
        reversed = (reversed << 1) | (code & 1);
        code >>= 1;
    }
    bw.write(reversed, length);
}

void emitFixedLiteral(BitWriter& bw, int sym) {
    if (sym <= 143) {
        writeHuffmanCode(bw, 0x30u + uint32_t(sym), 8);
    } else if (sym <= 255) {
        writeHuffmanCode(bw, 0x190u + uint32_t(sym - 144), 9);
    } else if (sym <= 279) {
        writeHuffmanCode(bw, uint32_t(sym - 256), 7);
    } else {
        writeHuffmanCode(bw, 0xC0u + uint32_t(sym - 280), 8);
    }
}

void emitLength(BitWriter& bw, uint32_t length) {
    int index = 28;
    while (kLenBase[index] > length) --index;
    emitFixedLiteral(bw, 257 + index);
    if (kLenExtra[index] != 0) bw.write(length - kLenBase[index], kLenExtra[index]);
}

void emitDistance(BitWriter& bw, uint32_t distance) {
    int index = 29;
    while (kDistBase[index] > distance) --index;
    writeHuffmanCode(bw, uint32_t(index), 5);
    if (kDistExtra[index] != 0) bw.write(distance - kDistBase[index], kDistExtra[index]);
}

uint32_t hash3(const uint8_t* p) {
    uint32_t value = (uint32_t(p[0]) << 16) | (uint32_t(p[1]) << 8) | uint32_t(p[2]);
    return (value * 2654435761u) >> (32 - kHashBits);
}

void writeStoredBlocks(const uint8_t* src, size_t n, std::vector<uint8_t>& out) {
    size_t pos = 0;
    do {
        size_t chunk = std::min<size_t>(65535, n - pos);
        bool final = (pos + chunk == n);
        out.push_back(final ? 0x01 : 0x00);  // BFINAL + BTYPE=00（已按字节对齐）
        uint16_t len = uint16_t(chunk);
        uint16_t nlen = uint16_t(0xFFFFu ^ len);
        out.push_back(uint8_t(len & 0xFF));
        out.push_back(uint8_t(len >> 8));
        out.push_back(uint8_t(nlen & 0xFF));
        out.push_back(uint8_t(nlen >> 8));
        if (chunk != 0) out.insert(out.end(), src + pos, src + pos + chunk);
        pos += chunk;
    } while (pos < n);
}

void deflateFixedBlocks(const uint8_t* src, size_t n, int level, std::vector<uint8_t>& out) {
    static const int kChainDepth[10] = {0, 4, 8, 16, 32, 64, 128, 256, 1024, 4096};
    static const int kNiceLength[10] = {0, 8, 16, 32, 64, 128, 128, 258, 258, 258};

    BitWriter bw(out);
    bw.write(1, 1);  // BFINAL
    bw.write(1, 2);  // BTYPE = 01（固定 Huffman）
    if (n == 0) {
        emitFixedLiteral(bw, 256);
        bw.flush();
        return;
    }

    // 哈希链：表项存放 pos + 1，0 表示空；prev 按窗口大小循环复用。
    std::vector<uint32_t> head(kHashSize, 0);
    std::vector<uint32_t> prev(kWindowSize, 0);
    const int maxChain = kChainDepth[level];
    const int niceLength = kNiceLength[level];

    size_t pos = 0;
    while (pos < n) {
        size_t bestLength = 0;
        uint32_t bestDistance = 0;
        if (pos + kMinMatch <= n) {
            uint32_t h = hash3(src + pos);
            uint32_t candidateEntry = head[h];
            size_t maxLength = std::min<size_t>(kMaxMatch, n - pos);
            int chain = maxChain;
            while (candidateEntry != 0 && chain-- > 0) {
                size_t candidate = size_t(candidateEntry) - 1;
                if (pos - candidate > kWindowSize) break;  // 更早的候选只会更远
                if (src[candidate + bestLength] == src[pos + bestLength]) {
                    size_t length = 0;
                    while (length < maxLength && src[candidate + length] == src[pos + length]) {
                        ++length;
                    }
                    if (length > bestLength) {
                        bestLength = length;
                        bestDistance = uint32_t(pos - candidate);
                        if (bestLength >= size_t(niceLength) || bestLength == maxLength) break;
                    }
                }
                candidateEntry = prev[candidate & kWindowMask];
            }
            prev[pos & kWindowMask] = head[h];
            head[h] = uint32_t(pos + 1);
        }

        if (bestLength >= kMinMatch) {
            emitLength(bw, uint32_t(bestLength));
            emitDistance(bw, bestDistance);
            // 被匹配覆盖的位置也加入哈希链，供后续位置引用。
            for (size_t k = pos + 1; k < pos + bestLength; ++k) {
                if (k + kMinMatch <= n) {
                    uint32_t h = hash3(src + k);
                    prev[k & kWindowMask] = head[h];
                    head[h] = uint32_t(k + 1);
                }
            }
            pos += bestLength;
        } else {
            emitFixedLiteral(bw, src[pos]);
            ++pos;
        }
    }
    emitFixedLiteral(bw, 256);
    bw.flush();
}

}  // namespace

uint32_t Adler32(const uint8_t* data, size_t len, uint32_t seed) {
    uint32_t a = (seed & 0xFFFFu) % kAdlerMod;
    uint32_t b = ((seed >> 16) & 0xFFFFu) % kAdlerMod;
    if (data == nullptr || len == 0) return (b << 16) | a;
    while (len > 0) {
        size_t chunk = len < kAdlerChunk ? len : kAdlerChunk;
        len -= chunk;
        while (chunk-- > 0) {
            a += *data++;
            b += a;
        }
        a %= kAdlerMod;
        b %= kAdlerMod;
    }
    return (b << 16) | a;
}

bool InflateZlib(const uint8_t* src, size_t srcLen, std::vector<uint8_t>& out, size_t maxOut,
                 std::string* error) {
    if (error) error->clear();
    out.clear();
    auto fail = [&](const char* message) -> bool {
        if (error) *error = message;
        out.clear();
        return false;
    };
    if (src == nullptr) return fail("输入数据为空");
    if (srcLen < 2) return fail("压缩数据截断");

    try {
        uint32_t cmf = src[0];
        uint32_t flg = src[1];
        if ((cmf & 0x0F) != 8) return fail("zlib 压缩方法无效");
        if ((cmf >> 4) > 7) return fail("zlib 窗口参数无效");
        if ((cmf * 256 + flg) % 31 != 0) return fail("zlib 头校验失败");
        size_t offset = 2;
        if (flg & 0x20) {
            if (srcLen < 6) return fail("压缩数据截断");
            // 跳过 4 字节 DICTID；zlite 不支持带预设字典的流。
            offset += 4;
            return fail("不支持预设字典");
        }

        BitReader br;
        br.data = src + offset;
        br.size = srcLen - offset;
        if (br.size < 4) return fail("压缩数据截断");

        out.reserve(std::min<size_t>(maxOut, 64 * 1024));
        const FixedTables& fixed = fixedTables();
        bool final = false;
        while (!final) {
            uint32_t bfinal = 0, btype = 0;
            if (!br.get(1, bfinal) || !br.get(2, btype)) return fail("压缩数据截断");
            final = bfinal != 0;

            if (btype == 0) {
                br.align();
                uint32_t len = 0, nlen = 0;
                if (!br.get(16, len) || !br.get(16, nlen)) return fail("压缩数据截断");
                if ((len ^ 0xFFFFu) != nlen) return fail("存储块长度校验失败");
                if (len > maxOut - out.size()) return fail("解压输出超过上限");
                size_t base = out.size();
                out.resize(base + len);
                if (!br.readAligned(out.data() + base, len)) return fail("压缩数据截断");
            } else if (btype == 1) {
                if (!inflateHuffmanBlock(fixed.lit, fixed.dist, br, out, maxOut, error)) {
                    out.clear();
                    return false;
                }
            } else if (btype == 2) {
                HuffTable lit;
                HuffTable dist;
                if (!readDynamicTables(br, lit, dist, error)) {
                    out.clear();
                    return false;
                }
                if (!inflateHuffmanBlock(lit, dist, br, out, maxOut, error)) {
                    out.clear();
                    return false;
                }
            } else {
                return fail("无效的块类型");
            }
        }

        br.align();
        uint32_t expected = 0;
        for (int i = 0; i < 4; ++i) {
            uint32_t byte = 0;
            if (!br.get(8, byte)) return fail("压缩数据截断");
            expected = (expected << 8) | byte;
        }
        uint32_t actual = Adler32(out.data(), out.size());
        if (actual != expected) return fail("Adler-32 校验失败");
        return true;
    } catch (const std::bad_alloc&) {
        return fail("内存不足");
    }
}

bool DeflateZlib(const uint8_t* src, size_t srcLen, std::vector<uint8_t>& out, int level,
                 std::string* error) {
    if (error) error->clear();
    out.clear();
    if (src == nullptr && srcLen != 0) return setError(error, "输入数据无效");
    if (level < 0) level = 6;  // 与 zlib 一致：负数取默认级别
    if (level > 9) level = 9;

    try {
        if (level == 0 || srcLen > 0xFFFFFF00u) {
            // level 0：仅存储块；超大的输入也退回存储块，避免 32 位位置溢出。
            out.push_back(0x78);
            out.push_back(0x01);
            writeStoredBlocks(src, srcLen, out);
        } else {
            out.push_back(0x78);
            out.push_back(0x9C);
            deflateFixedBlocks(src, srcLen, level, out);
        }
        uint32_t adler = Adler32(src, srcLen);
        out.push_back(uint8_t(adler >> 24));
        out.push_back(uint8_t(adler >> 16));
        out.push_back(uint8_t(adler >> 8));
        out.push_back(uint8_t(adler));
        return true;
    } catch (const std::bad_alloc&) {
        out.clear();
        return setError(error, "内存不足");
    }
}

}  // namespace zlite
