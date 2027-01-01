// KrkrSuite TLG 图片解码：TLG5.0 / TLG6.0（含 TLG0.0 封装头）。
// 格式参考公开的 KiriKiri TLG 解码实现（GARbro ArcTLG.cs），以 C++ 重写；
// TLG4.0 第一版不支持。所有读取都做越界检查，失败时返回中文错误。
#include "preview.h"
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <new>
#include <string>
#include <vector>

namespace krkr {

namespace {

const uint32_t kMaxImageSide = 16384;
const uint64_t kMaxImagePixels = 64ull * 1024 * 1024;

// 读取 4 字节小端无符号整数（避免未对齐访问）。
inline uint32_t ReadU32Le(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

inline int32_t ReadI32Le(const uint8_t* p) {
    return static_cast<int32_t>(ReadU32Le(p));
}

// TLG0.0 封装魔数：11 字节 "TLG0.0\0sds\x1a"。
const uint8_t kTlg0Magic[11] = {'T', 'L', 'G', '0', '.', '0', 0x00, 's', 'd', 's', 0x1A};

bool IsTlgHeaderAt(const uint8_t* p, size_t n) {
    if (n < 11) return false;
    // 后 5 字节固定为 0x00 'r' 'a' 'w' 0x1a。
    if (p[6] != 0x00 || p[7] != 'r' || p[8] != 'a' || p[9] != 'w' || p[10] != 0x1A) return false;
    uint8_t b0 = p[0];
    if (b0 == 0xAB) b0 = 'T';
    if (b0 == 'T' && (memcmp(p + 1, "LG5.0", 5) == 0 || memcmp(p + 1, "LG6.0", 5) == 0 ||
                      memcmp(p + 1, "LG4.0", 5) == 0)) {
        return true;
    }
    if (memcmp(p, "XXXYYY", 6) == 0 || memcmp(p, "XXXZZZ", 6) == 0 ||
        memcmp(p, "JKMXE8", 6) == 0) {
        return true;
    }
    return false;
}

struct TlgHeader {
    int version = 0;
    int colors = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    size_t dataOffset = 0;
};

// 简单的顺序读取器，所有操作带越界检查。
class ByteReader {
public:
    ByteReader(const uint8_t* data, size_t size, size_t pos) : data_(data), size_(size), pos_(pos) {}

    bool Has(size_t count) const {
        return pos_ <= size_ && count <= size_ - pos_;
    }

    size_t Remain() const {
        return pos_ <= size_ ? size_ - pos_ : 0;
    }

    const uint8_t* Ptr() const {
        return data_ + (pos_ <= size_ ? pos_ : size_);
    }

    bool Skip(size_t count) {
        if (!Has(count)) return false;
        pos_ += count;
        return true;
    }

    bool U8(uint8_t& v) {
        if (!Has(1)) return false;
        v = data_[pos_++];
        return true;
    }

    bool I32(int32_t& v) {
        if (!Has(4)) return false;
        v = ReadI32Le(data_ + pos_);
        pos_ += 4;
        return true;
    }

private:
    const uint8_t* data_;
    size_t size_;
    size_t pos_;
};

bool ParseTlgHeader(const std::vector<uint8_t>& data, TlgHeader& hdr, std::wstring& error) {
    const uint8_t* p = data.data();
    const size_t n = data.size();
    size_t base = 0;
    if (n >= sizeof(kTlg0Magic) && memcmp(p, kTlg0Magic, sizeof(kTlg0Magic)) == 0) {
        base = 15;
    }
    if (n <= base) {
        error = L"TLG 文件头不完整";
        return false;
    }
    const size_t avail = n - base;
    if (avail < 11) {
        error = L"TLG 文件头不完整";
        return false;
    }
    uint8_t hb[40] = {0};
    const size_t copyLen = avail < sizeof(hb) ? avail : sizeof(hb);
    memcpy(hb, p + base, copyLen);
    if (hb[0] == 0xAB) hb[0] = 'T';
    // TLG4.0：给出明确的不支持说明（在检查 raw 签名之前判断）。
    if (memcmp(hb, "TLG4.0", 6) == 0) {
        error = L"暂不支持 TLG4 解码（第一版）";
        return false;
    }
    if (!(hb[6] == 0x00 && hb[7] == 'r' && hb[8] == 'a' && hb[9] == 'w' && hb[10] == 0x1A)) {
        error = L"不是有效的 TLG 图片（签名不匹配）";
        return false;
    }
    int version = 0;
    if (memcmp(hb, "TLG6.0", 6) == 0) {
        version = 6;
    } else if (memcmp(hb, "TLG5.0", 6) == 0) {
        version = 5;
    } else if (memcmp(hb, "XXXYYY", 6) == 0) {
        version = 5;
        hb[0x0C] ^= 0xAB;
        hb[0x10] ^= 0xAC;
    } else if (memcmp(hb, "XXXZZZ", 6) == 0) {
        version = 6;
        hb[0x0F] ^= 0xAB;
        hb[0x13] ^= 0xAC;
    } else if (memcmp(hb, "JKMXE8", 6) == 0) {
        version = 5;
        hb[0x0C] ^= 0x1A;
        hb[0x10] ^= 0x1C;
    } else {
        error = L"不是有效的 TLG 图片（未知版本签名）";
        return false;
    }

    const size_t needHeader = (version == 6) ? 23 : 20;
    if (avail < needHeader) {
        error = L"TLG 文件头不完整";
        return false;
    }
    hdr.version = version;
    hdr.colors = hb[11];
    if (version == 6) {
        if (!(hdr.colors == 1 || hdr.colors == 3 || hdr.colors == 4)) {
            error = L"TLG6 头信息无效（颜色数）";
            return false;
        }
        if (hb[12] != 0 || hb[13] != 0 || hb[14] != 0) {
            error = L"TLG6 头信息无效（保留字段非零）";
            return false;
        }
        hdr.width = ReadU32Le(hb + 15);
        hdr.height = ReadU32Le(hb + 19);
        hdr.dataOffset = base + 23;
    } else {
        if (hdr.colors != 3 && hdr.colors != 4) {
            error = L"TLG5 头信息无效（颜色数）";
            return false;
        }
        hdr.width = ReadU32Le(hb + 12);
        hdr.height = ReadU32Le(hb + 16);
        hdr.dataOffset = base + 20;
    }
    if (hdr.width == 0 || hdr.height == 0) {
        error = L"TLG 图片尺寸无效";
        return false;
    }
    if (hdr.width > kMaxImageSide || hdr.height > kMaxImageSide ||
        static_cast<uint64_t>(hdr.width) * hdr.height > kMaxImagePixels) {
        error = L"图片尺寸超过预览上限（16384×16384 / 64MP）";
        return false;
    }
    return true;
}

// TLG5 使用的 LZSS 变体：标志字节低位优先，4096 字节滑动窗口（text），r 为写入位置。
bool TlgLzssDecompress(const uint8_t* in, size_t inSize, uint8_t* out, size_t outCap,
                       size_t* outWritten, uint8_t text[4096], int& r) {
    size_t i = 0;
    size_t o = 0;
    uint32_t flags = 0;
    if (outCap == 0) {
        if (outWritten) *outWritten = 0;
        return inSize == 0;
    }
    while (i < inSize) {
        if (((flags >>= 1) & 0x100u) == 0) {
            flags = 0xFF00u | in[i++];
        }
        if (flags & 1u) {
            if (inSize - i < 2) return false;
            int mpos = static_cast<int>(in[i]) | ((static_cast<int>(in[i + 1]) & 0x0F) << 8);
            int mlen = ((static_cast<int>(in[i + 1]) & 0xF0) >> 4) + 3;
            i += 2;
            if (mlen == 18) {
                if (i >= inSize) return false;
                mlen += in[i++];
            }
            if (static_cast<size_t>(mlen) > outCap - o) return false;
            for (int k = 0; k < mlen; ++k) {
                const uint8_t c = text[mpos & 4095];
                out[o++] = c;
                text[r & 4095] = c;
                ++r;
                ++mpos;
            }
        } else {
            if (o >= outCap) return false;
            const uint8_t c = in[i++];
            out[o++] = c;
            text[r & 4095] = c;
            ++r;
        }
    }
    r &= 4095;
    if (outWritten) *outWritten = o;
    return true;
}

// TLG5 每行像素合成：行内 BGR(A) 通道累加，再叠加上一行像素。
void Tlg5ComposeLine(uint8_t* dst, const uint8_t* upper, const uint8_t* c0, const uint8_t* c1,
                     const uint8_t* c2, const uint8_t* c3, int width, int colors) {
    uint32_t p0 = 0, p1 = 0, p2 = 0, p3 = 0;
    for (int x = 0; x < width; ++x) {
        const uint32_t v1 = c1[x];
        const uint32_t v0 = static_cast<uint32_t>(c0[x]) + v1;
        const uint32_t v2 = static_cast<uint32_t>(c2[x]) + v1;
        p0 = (p0 + v0) & 0xFFu;
        p1 = (p1 + v1) & 0xFFu;
        p2 = (p2 + v2) & 0xFFu;
        dst[0] = static_cast<uint8_t>(p0 + (upper ? upper[0] : 0));
        dst[1] = static_cast<uint8_t>(p1 + (upper ? upper[1] : 0));
        dst[2] = static_cast<uint8_t>(p2 + (upper ? upper[2] : 0));
        if (colors == 4) {
            const uint32_t v3 = c3[x];
            p3 = (p3 + v3) & 0xFFu;
            dst[3] = static_cast<uint8_t>(p3 + (upper ? upper[3] : 0));
        } else {
            dst[3] = 0xFF;
        }
        dst += 4;
        if (upper) upper += 4;
    }
}

bool DecodeTlg5(const std::vector<uint8_t>& data, const TlgHeader& hdr, PreviewImage* out,
                std::wstring& error) {
    const int width = static_cast<int>(hdr.width);
    const int height = static_cast<int>(hdr.height);
    const int colors = hdr.colors;
    if (width <= 0 || height <= 0 || (colors != 3 && colors != 4)) {
        error = L"TLG5 头信息无效";
        return false;
    }
    ByteReader r(data.data(), data.size(), hdr.dataOffset);
    int32_t blockheight = 0;
    if (!r.I32(blockheight)) {
        error = L"TLG5 头不完整（缺少块高度）";
        return false;
    }
    if (blockheight <= 0) {
        error = L"TLG5 块高度无效";
        return false;
    }
    const int64_t blockcount = (static_cast<int64_t>(height) - 1) / blockheight + 1;
    if (blockcount <= 0 || !r.Skip(static_cast<size_t>(blockcount) * 4)) {
        error = L"TLG5 块大小表不完整";
        return false;
    }
    const int bh = blockheight > height ? height : blockheight;
    const size_t perBlockCap = static_cast<size_t>(bh) * static_cast<size_t>(width);
    const size_t pixelCount = static_cast<size_t>(width) * static_cast<size_t>(height);
    const size_t stride = static_cast<size_t>(width) * 4;
    out->bgra.assign(pixelCount * 4, 0);

    std::vector<uint8_t> blockBuf[4];
    for (int c = 0; c < colors; ++c) {
        blockBuf[c].assign(perBlockCap, 0);
    }
    uint8_t text[4096];
    memset(text, 0, sizeof(text));
    int rpos = 0;
    int prevLine = -1;

    for (int yb = 0; yb < height; yb += bh) {
        const int rows = (yb + bh > height) ? (height - yb) : bh;
        for (int c = 0; c < colors; ++c) {
            uint8_t mark = 0;
            int32_t blockSize = 0;
            if (!r.U8(mark) || !r.I32(blockSize)) {
                error = L"TLG5 块数据不完整";
                return false;
            }
            if (blockSize < 0 || static_cast<size_t>(blockSize) > r.Remain()) {
                error = L"TLG5 块数据超出文件范围";
                return false;
            }
            std::fill(blockBuf[c].begin(), blockBuf[c].end(), 0);
            if (mark == 0) {
                size_t written = 0;
                if (!TlgLzssDecompress(r.Ptr(), static_cast<size_t>(blockSize), blockBuf[c].data(),
                                       perBlockCap, &written, text, rpos)) {
                    error = L"TLG5 压缩数据损坏";
                    return false;
                }
            } else {
                if (static_cast<size_t>(blockSize) > perBlockCap) {
                    error = L"TLG5 原始块数据过大";
                    return false;
                }
                memcpy(blockBuf[c].data(), r.Ptr(), static_cast<size_t>(blockSize));
            }
            r.Skip(static_cast<size_t>(blockSize));
        }

        for (int row = 0; row < rows; ++row) {
            const int y = yb + row;
            uint8_t* cur = out->bgra.data() + static_cast<size_t>(y) * stride;
            const uint8_t* upper =
                prevLine >= 0 ? out->bgra.data() + static_cast<size_t>(prevLine) * stride : nullptr;
            const size_t off = static_cast<size_t>(row) * static_cast<size_t>(width);
            Tlg5ComposeLine(cur, upper, blockBuf[0].data() + off, blockBuf[1].data() + off,
                            blockBuf[2].data() + off,
                            colors == 4 ? blockBuf[3].data() + off : nullptr, width, colors);
            prevLine = y;
        }
    }
    out->width = width;
    out->height = height;
    return true;
}

// TLG6 查表数据：LeadingZero 表与 Golomb 位长表。
struct Tlg6Tables {
    uint8_t leadingZero[4096];
    uint8_t golombK[4][1024];

    Tlg6Tables() {
        for (int i = 0; i < 4096; ++i) {
            int cnt = 0;
            int j = 1;
            for (; j != 4096 && (i & j) == 0; j <<= 1) ++cnt;
            ++cnt;
            if (j == 4096) cnt = 0;
            leadingZero[i] = static_cast<uint8_t>(cnt);
        }
        static const int kCounts[4][9] = {
            {3, 7, 15, 27, 63, 108, 223, 448, 130},
            {3, 5, 13, 24, 51, 95, 192, 384, 257},
            {2, 5, 12, 21, 39, 86, 155, 320, 384},
            {2, 3, 9, 18, 33, 61, 129, 258, 511},
        };
        for (int n = 0; n < 4; ++n) {
            int a = 0;
            for (int i = 0; i < 9; ++i) {
                for (int j = 0; j < kCounts[n][i] && a < 1024; ++j) {
                    golombK[n][a++] = static_cast<uint8_t>(i);
                }
            }
            while (a < 1024) golombK[n][a++] = 8;
        }
    }
};

const Tlg6Tables& GetTlg6Tables() {
    static const Tlg6Tables tables;
    return tables;
}

// TLG6 位流读取器（带 8 字节零填充，避免对末尾窗口越界读取）。
class Tlg6BitPool {
public:
    Tlg6BitPool(const uint8_t* data, size_t size)
        : data_(size + 8, 0), validSize_(size), byteIndex_(0), bitPos_(0) {
        if (size > 0) memcpy(data_.data(), data, size);
    }

    size_t TotalSize() const { return data_.size(); }
    size_t ValidSize() const { return validSize_; }
    size_t ByteIndex() const { return byteIndex_; }
    bool Ok() const { return byteIndex_ < data_.size(); }

    uint32_t Peek() const {
        const size_t n = data_.size();
        uint32_t v = 0;
        if (byteIndex_ <= n && n - byteIndex_ >= 4) {
            v = static_cast<uint32_t>(data_[byteIndex_]) |
                (static_cast<uint32_t>(data_[byteIndex_ + 1]) << 8) |
                (static_cast<uint32_t>(data_[byteIndex_ + 2]) << 16) |
                (static_cast<uint32_t>(data_[byteIndex_ + 3]) << 24);
        } else {
            for (size_t k = 0; k < 4; ++k) {
                const size_t idx = byteIndex_ + k;
                if (idx < n) v |= static_cast<uint32_t>(data_[idx]) << (8 * k);
            }
        }
        return v >> bitPos_;
    }

    void Advance(int bits) {
        if (bits <= 0) return;
        const size_t total = static_cast<size_t>(bitPos_) + static_cast<size_t>(bits);
        byteIndex_ += total >> 3;
        bitPos_ = static_cast<int>(total & 7u);
    }

    void SetPos(size_t idx, int bit) {
        byteIndex_ = idx;
        bitPos_ = bit;
    }

    uint8_t RawByte(size_t idx) const {
        return idx < data_.size() ? data_[idx] : 0u;
    }

private:
    std::vector<uint8_t> data_;
    size_t validSize_;
    size_t byteIndex_;
    int bitPos_;
};

// TLG6 Golomb 解码：将 bit_pool 中解出的值写入 pixelbuf（首通道清空其他通道）。
bool DecodeTlg6Golomb(Tlg6BitPool& pool, uint32_t* pixelBuf, int pixelCount, int offsetBits,
                      bool forFirst, const Tlg6Tables& tbl, std::wstring& error) {
    const uint32_t clearMask = ~(0xFFu << offsetBits);
    int n = 3;
    int64_t a = 0;
    int pixel = 0;
    bool zero = (pool.RawByte(0) & 1u) == 0;
    pool.SetPos(0, 1);
    if (!pool.Ok()) {
        error = L"TLG6 位流为空";
        return false;
    }
    while (pixel < pixelCount) {
        if (!pool.Ok()) {
            error = L"TLG6 位流解码失败（数据提前结束）";
            return false;
        }
        // 读取游程长度
        uint32_t bitCount = 0;
        {
            uint32_t t = pool.Peek();
            int b = tbl.leadingZero[t & 0xFFFu];
            int guard = 0;
            while (b == 0) {
                bitCount += 12;
                pool.Advance(12);
                if (!pool.Ok()) {
                    error = L"TLG6 位流解码失败（游程越界）";
                    return false;
                }
                t = pool.Peek();
                b = tbl.leadingZero[t & 0xFFFu];
                bitCount += static_cast<uint32_t>(b);
                if (++guard > 2048) {
                    error = L"TLG6 位流解码失败（游程长度异常）";
                    return false;
                }
            }
            pool.Advance(b);
            --bitCount;
        }
        if (bitCount > 30) {
            error = L"TLG6 位流解码失败（游程长度无效）";
            return false;
        }
        uint32_t count = 1u << bitCount;
        count += pool.Peek() & ((1u << bitCount) - 1u);
        pool.Advance(static_cast<int>(bitCount));
        if (count == 0 || count > static_cast<uint32_t>(pixelCount - pixel)) {
            error = L"TLG6 位流解码失败（游程超出像素范围）";
            return false;
        }

        if (zero) {
            if (forFirst) {
                for (uint32_t k = 0; k < count; ++k) pixelBuf[pixel + k] = 0;
            } else {
                for (uint32_t k = 0; k < count; ++k) pixelBuf[pixel + k] &= clearMask;
            }
            pixel += static_cast<int>(count);
            zero = false;
        } else {
            for (uint32_t k = 0; k < count; ++k) {
                if (!pool.Ok()) {
                    error = L"TLG6 位流解码失败（数据提前结束）";
                    return false;
                }
                const int ai = static_cast<int>(a < 0 ? 0 : (a > 1023 ? 1023 : a));
                const int kbit = tbl.golombK[n][ai];
                uint32_t t = pool.Peek();
                int prefix = 0;
                int b = 0;
                if (t != 0) {
                    b = tbl.leadingZero[t & 0xFFFu];
                    prefix = b;
                    int guard = 0;
                    while (b == 0) {
                        prefix += 12;
                        pool.Advance(12);
                        if (!pool.Ok()) {
                            error = L"TLG6 位流解码失败（前缀越界）";
                            return false;
                        }
                        t = pool.Peek();
                        b = tbl.leadingZero[t & 0xFFFu];
                        prefix += b;
                        if (++guard > 2048) {
                            error = L"TLG6 位流解码失败（前缀长度异常）";
                            return false;
                        }
                    }
                    --prefix;
                } else {
                    // 32 位全零：按参考实现跳转 5 字节，用其中一字节表示前缀长度。
                    const size_t idx = pool.ByteIndex();
                    if (idx + 5 >= pool.TotalSize()) {
                        error = L"TLG6 位流解码失败（长前缀越界）";
                        return false;
                    }
                    pool.SetPos(idx + 5, 0);
                    prefix = pool.RawByte(idx + 4);
                    t = pool.Peek();
                    b = 0;
                }
                if (prefix < 0 || prefix > 4096) {
                    error = L"TLG6 位流解码失败（前缀长度无效）";
                    return false;
                }
                const int64_t v64 =
                    (static_cast<int64_t>(prefix) << kbit) +
                    static_cast<int64_t>((t >> b) & ((1u << kbit) - 1u));
                if (v64 < 0 || v64 > 0x7FFFFFFF) {
                    error = L"TLG6 位流解码失败（数值溢出）";
                    return false;
                }
                int v = static_cast<int>(v64);
                const int sign = (v & 1) - 1;
                v >>= 1;
                a += v;
                const uint8_t val = static_cast<uint8_t>((v ^ sign) + sign + 1);
                if (forFirst) {
                    pixelBuf[pixel + k] = static_cast<uint32_t>(val);
                } else {
                    pixelBuf[pixel + k] =
                        (pixelBuf[pixel + k] & clearMask) | (static_cast<uint32_t>(val) << offsetBits);
                }
                pool.Advance(b);
                pool.Advance(kbit);
                if (--n < 0) {
                    a >>= 1;
                    n = 3;
                }
            }
            pixel += static_cast<int>(count);
            zero = true;
        }
    }
    return true;
}

// TLG6 颜色相关变换（t = filtertype >> 1，按字节取模 256，alpha 不变）。
inline uint32_t Tlg6TransformColor(int t, uint32_t v) {
    const uint32_t B = v & 0xFFu;
    const uint32_t G = (v >> 8) & 0xFFu;
    const uint32_t R = (v >> 16) & 0xFFu;
    const uint32_t A = v & 0xFF000000u;
    uint32_t b = B, g = G, r = R;
    switch (t) {
        case 1: b = B + G; g = G; r = R + G; break;
        case 2: b = B; g = G + B; r = R + B + G; break;
        case 3: b = B + R + G; g = G + R; r = R; break;
        case 4: b = B + R; g = G + B + R; r = R + B + R + G; break;
        case 5: b = B + R; g = G + B + R; r = R; break;
        case 6: b = B + G; g = G; r = R; break;
        case 7: b = B; g = G + B; r = R; break;
        case 8: b = B; g = G; r = R + G; break;
        case 9: b = B + G + R + B; g = G + R + B; r = R + B; break;
        case 10: b = B + R; g = G + R; r = R; break;
        case 11: b = B; g = G + B; r = R + B; break;
        case 12: b = B; g = G + R + B; r = R + B; break;
        case 13: b = B + G; g = G + R + B + G; r = R + B + G; break;
        case 14: b = B + G + R; g = G + R + B; r = R + B + G + R; break;
        case 15: b = B; g = G + 2 * B; r = R + 2 * B; break;
        default: break;
    }
    return (b & 0xFFu) | ((g & 0xFFu) << 8) | ((r & 0xFFu) << 16) | A;
}

inline uint32_t Tlg6Med(uint32_t a, uint32_t b, uint32_t c, uint32_t v) {
    uint32_t out = 0;
    for (int i = 0; i < 4; ++i) {
        const int sh = i * 8;
        const int x = static_cast<int>((a >> sh) & 0xFFu);
        const int y = static_cast<int>((b >> sh) & 0xFFu);
        const int z = static_cast<int>((c >> sh) & 0xFFu);
        const int mn = x < y ? x : y;
        const int mx = x > y ? x : y;
        int pred;
        if (z >= mx) {
            pred = mn;
        } else if (z <= mn) {
            pred = mx;
        } else {
            pred = x + y - z;
        }
        const int val = (pred + static_cast<int>((v >> sh) & 0xFFu)) & 0xFF;
        out |= static_cast<uint32_t>(val) << sh;
    }
    return out;
}

inline uint32_t Tlg6Avg(uint32_t a, uint32_t b, uint32_t /*c*/, uint32_t v) {
    uint32_t out = 0;
    for (int i = 0; i < 4; ++i) {
        const int sh = i * 8;
        const int x = static_cast<int>((a >> sh) & 0xFFu);
        const int y = static_cast<int>((b >> sh) & 0xFFu);
        const int pred = (x + y + 1) >> 1;
        const int val = (pred + static_cast<int>((v >> sh) & 0xFFu)) & 0xFF;
        out |= static_cast<uint32_t>(val) << sh;
    }
    return out;
}

inline uint32_t Tlg6Filter(int type, uint32_t a, uint32_t b, uint32_t c, uint32_t v) {
    const uint32_t tv = Tlg6TransformColor(type >> 1, v);
    return (type & 1) ? Tlg6Avg(a, b, c, tv) : Tlg6Med(a, b, c, tv);
}

// TLG6 行解码：按块顺序重排、颜色相关变换与 MED/AVG 预测。
bool DecodeTlg6Line(const uint32_t* prevBase, size_t prevIndex, uint32_t* curBase, size_t curIndex,
                    int width, int startBlock, int blockLimit, const uint8_t* filterTypes,
                    size_t filterIndex, int skipBlockBytes, const uint32_t* inbuf, int inbufIndex,
                    uint32_t initialP, int oddskip, int dir, int pixelCount, std::wstring& error) {
    uint32_t p, up;
    if (startBlock != 0) {
        prevIndex += static_cast<size_t>(startBlock) * 8;
        curIndex += static_cast<size_t>(startBlock) * 8;
        if (prevIndex == 0 || curIndex == 0) {
            error = L"TLG6 行解码索引无效";
            return false;
        }
        p = curBase[curIndex - 1];
        up = prevBase[prevIndex - 1];
    } else {
        p = up = initialP;
    }
    int64_t ib = static_cast<int64_t>(inbufIndex) +
                 static_cast<int64_t>(skipBlockBytes) * startBlock;
    const int step = (dir & 1) ? 1 : -1;

    for (int i = startBlock; i < blockLimit; ++i) {
        int w = width - i * 8;
        if (w > 8) w = 8;
        if (w <= 0) break;
        const int ww = w;
        if (step == -1) ib += ww - 1;
        if (i & 1) ib += static_cast<int64_t>(oddskip) * ww;
        const int type = filterTypes[filterIndex + i];
        if (type < 0 || type > 31) {
            error = L"TLG6 滤镜类型无效";
            return false;
        }
        for (int x = 0; x < w; ++x) {
            if (ib < 0 || ib >= pixelCount) {
                error = L"TLG6 行解码索引越界";
                return false;
            }
            const uint32_t u = prevBase[prevIndex];
            const uint32_t v = inbuf[static_cast<size_t>(ib)];
            p = Tlg6Filter(type, p, u, up, v);
            up = u;
            curBase[curIndex] = p;
            ++curIndex;
            ++prevIndex;
            ib += step;
        }
        if (step == 1) {
            ib += static_cast<int64_t>(skipBlockBytes) - ww;
        } else {
            ib += static_cast<int64_t>(skipBlockBytes) + 1;
        }
        if (i & 1) ib -= static_cast<int64_t>(oddskip) * ww;
    }
    return true;
}

bool DecodeTlg6(const std::vector<uint8_t>& data, const TlgHeader& hdr, PreviewImage* out,
                std::wstring& error) {
    const int width = static_cast<int>(hdr.width);
    const int height = static_cast<int>(hdr.height);
    const int colors = hdr.colors;
    if (width <= 0 || height <= 0 || !(colors == 1 || colors == 3 || colors == 4)) {
        error = L"TLG6 头信息无效";
        return false;
    }
    ByteReader r(data.data(), data.size(), hdr.dataOffset);
    int32_t maxBitLength = 0;
    if (!r.I32(maxBitLength)) {
        error = L"TLG6 头不完整（缺少最大位长）";
        return false;
    }
    const int xBlockCount = (width - 1) / 8 + 1;
    const int yBlockCount = (height - 1) / 8 + 1;
    const int mainCount = width / 8;
    const int fraction = width - mainCount * 8;
    const size_t filterCount = static_cast<size_t>(xBlockCount) * static_cast<size_t>(yBlockCount);

    // 滤镜类型表（TLG5 的 LZSS 压缩）
    int32_t filterInSize = 0;
    if (!r.I32(filterInSize)) {
        error = L"TLG6 滤镜数据头不完整";
        return false;
    }
    if (filterInSize < 0 || static_cast<size_t>(filterInSize) > r.Remain()) {
        error = L"TLG6 滤镜数据长度无效";
        return false;
    }
    std::vector<uint8_t> filterTypes(filterCount, 0);
    {
        uint8_t text[4096];
        size_t p = 0;
        for (uint32_t i = 0; i < 32; ++i) {
            for (uint32_t j = 0; j < 16; ++j) {
                for (int k = 0; k < 4; ++k) text[p++] = static_cast<uint8_t>(i);
                for (int k = 0; k < 4; ++k) text[p++] = static_cast<uint8_t>(j);
            }
        }
        int rpos = 0;
        size_t written = 0;
        if (!TlgLzssDecompress(r.Ptr(), static_cast<size_t>(filterInSize), filterTypes.data(),
                               filterTypes.size(), &written, text, rpos)) {
            error = L"TLG6 滤镜数据损坏";
            return false;
        }
        r.Skip(static_cast<size_t>(filterInSize));
    }

    const Tlg6Tables& tbl = GetTlg6Tables();
    const size_t pixelTotal = static_cast<size_t>(width) * static_cast<size_t>(height);
    std::vector<uint32_t> imageBits(pixelTotal, 0);
    const uint32_t zeroColor = (colors == 3) ? 0xFF000000u : 0x00000000u;
    std::vector<uint32_t> zeroLine(static_cast<size_t>(width), zeroColor);
    std::vector<uint32_t> pixelBuf(static_cast<size_t>(width) * 8 + 1, 0);
    const uint32_t* prevBase = zeroLine.data();
    size_t prevIndex = 0;

    for (int y = 0; y < height; y += 8) {
        int ylim = y + 8;
        if (ylim > height) ylim = height;
        const int rows = ylim - y;
        const int pixelCount = rows * width;
        for (int c = 0; c < colors; ++c) {
            int32_t bitLengthWord = 0;
            if (!r.I32(bitLengthWord)) {
                error = L"TLG6 通道数据头不完整";
                return false;
            }
            const int method = static_cast<int>((static_cast<uint32_t>(bitLengthWord) >> 30) & 3u);
            const uint32_t bitLength = static_cast<uint32_t>(bitLengthWord) & 0x3FFFFFFFu;
            const size_t byteLength = (static_cast<size_t>(bitLength) + 7u) / 8u;
            if (byteLength > r.Remain()) {
                error = L"TLG6 位流数据超出文件范围";
                return false;
            }
            if (method != 0) {
                error = L"TLG6 使用了不支持的熵编码方式";
                return false;
            }
            Tlg6BitPool pool(r.Ptr(), byteLength);
            const bool forFirst = (c == 0 && colors != 1);
            if (!DecodeTlg6Golomb(pool, pixelBuf.data(), pixelCount, c * 8, forFirst, tbl, error)) {
                return false;
            }
            r.Skip(byteLength);
        }

        const size_t ft = static_cast<size_t>(y / 8) * static_cast<size_t>(xBlockCount);
        const int skipBytes = rows * 8;
        for (int yy = y; yy < ylim; ++yy) {
            const int curline = yy * width;
            const int dir = (yy & 1) ^ 1;
            const int oddskip = ((ylim - yy - 1) - (yy - y));
            if (mainCount != 0) {
                const int start = ((width < 8) ? width : 8) * (yy - y);
                if (!DecodeTlg6Line(prevBase, prevIndex, imageBits.data(),
                                    static_cast<size_t>(curline), width, 0, mainCount,
                                    filterTypes.data(), ft, skipBytes, pixelBuf.data(), start,
                                    zeroColor, oddskip, dir, pixelCount, error)) {
                    return false;
                }
            }
            if (mainCount != xBlockCount) {
                int ww = fraction;
                if (ww > 8) ww = 8;
                const int start = ww * (yy - y);
                if (!DecodeTlg6Line(prevBase, prevIndex, imageBits.data(),
                                    static_cast<size_t>(curline), width, mainCount, xBlockCount,
                                    filterTypes.data(), ft, skipBytes, pixelBuf.data(), start,
                                    zeroColor, oddskip, dir, pixelCount, error)) {
                    return false;
                }
            }
            prevBase = imageBits.data();
            prevIndex = static_cast<size_t>(curline);
        }
    }

    const size_t pixelBytes = pixelTotal * 4;
    if (colors == 1) {
        // 灰度：把单通道值复制到 B/G/R，alpha 设为不透明。
        out->bgra.assign(pixelBytes, 0);
        for (size_t i = 0; i < pixelTotal; ++i) {
            const uint8_t g = static_cast<uint8_t>(imageBits[i] & 0xFFu);
            out->bgra[i * 4 + 0] = g;
            out->bgra[i * 4 + 1] = g;
            out->bgra[i * 4 + 2] = g;
            out->bgra[i * 4 + 3] = 0xFF;
        }
    } else {
        out->bgra.resize(pixelBytes);
        memcpy(out->bgra.data(), imageBits.data(), pixelBytes);
    }
    out->width = width;
    out->height = height;
    return true;
}

} // namespace

// 供 preview.cpp 判断数据是否可能是 TLG 图片（不修改公共头文件）。
bool IsTlgData(const uint8_t* data, size_t size) {
    if (!data || size < 11) return false;
    if (size >= sizeof(kTlg0Magic) && memcmp(data, kTlg0Magic, sizeof(kTlg0Magic)) == 0) {
        if (size < 15 + 11) return false;
        return IsTlgHeaderAt(data + 15, size - 15);
    }
    return IsTlgHeaderAt(data, size);
}

bool DecodeTlg(const std::vector<uint8_t>& data, PreviewImage* out, std::wstring* error) {
    std::wstring localError;
    std::wstring& err = error ? *error : localError;
    err.clear();
    PreviewImage localOut;
    PreviewImage* dst = out ? out : &localOut;
    *dst = PreviewImage();
    if (data.empty()) {
        err = L"TLG 数据为空";
        return false;
    }
    try {
        TlgHeader hdr;
        if (!ParseTlgHeader(data, hdr, err)) return false;
        bool ok = false;
        if (hdr.version == 5) {
            ok = DecodeTlg5(data, hdr, dst, err);
        } else if (hdr.version == 6) {
            ok = DecodeTlg6(data, hdr, dst, err);
        } else {
            err = L"不支持的 TLG 版本";
            return false;
        }
        if (!ok) {
            *dst = PreviewImage();
            return false;
        }
        dst->tlgVersion = hdr.version;
        return true;
    } catch (const std::bad_alloc&) {
        *dst = PreviewImage();
        err = L"TLG 解码内存不足";
        return false;
    } catch (...) {
        *dst = PreviewImage();
        err = L"TLG 解码发生内部错误";
        return false;
    }
}

} // namespace krkr
