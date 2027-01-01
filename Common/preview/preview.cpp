// KrkrSuite 文件预览解码实现：文本编码识别、WIC 图片解码、音频头部解析、TLG 回退。
#include "preview.h"
#include "../core/pathutil.h"
#include <objbase.h>
#include <wincodec.h>
#include <algorithm>
#include <climits>
#include <cstring>
#include <initializer_list>
#include <string>
#include <utility>
#include <vector>

#pragma comment(lib, "windowscodecs.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "uuid.lib")

namespace krkr {

// 定义于 tlg.cpp：判断数据是否带 TLG 签名（明文或混淆头）。
bool IsTlgData(const uint8_t* data, size_t size);

namespace {

constexpr size_t kTextPreviewLimit = 2u * 1024u * 1024u;
constexpr size_t kRawHeadLimit = 4096;
constexpr uint64_t kMaxPcmBytes = 64ull * 1024ull * 1024ull;
constexpr uint64_t kMaxImageSide = 16384;
constexpr uint64_t kMaxImagePixels = 64ull * 1024ull * 1024ull;

// Win7 可用的 WIC 工厂 CLSID（{cacaf262-9370-4615-a13b-9f5539da4c0a}）。
const GUID kClsidWicImagingFactory = {0xcacaf262, 0x9370, 0x4615, {0xa1, 0x3b, 0x9f, 0x55, 0x39, 0xda, 0x4c, 0x0a}};

bool InList(const std::wstring& ext, std::initializer_list<const wchar_t*> list) {
    for (const wchar_t* item : list) {
        if (ext == item) return true;
    }
    return false;
}

bool IsTextExtension(const std::wstring& ext) {
    return InList(ext, {L".txt", L".tjs", L".ks", L".csv", L".tsv", L".json", L".xml", L".ini", L".cfg",
                        L".config", L".log", L".md", L".html", L".htm", L".js", L".css", L".lua", L".yaml",
                        L".yml", L".nfo", L".readme", L".me", L".lst", L".bat", L".cmd", L".ps1", L".sh",
                        L".py", L".c", L".h", L".cpp", L".hpp"});
}

bool IsImageExtension(const std::wstring& ext) {
    return InList(ext, {L".png", L".jpg", L".jpeg", L".bmp", L".gif", L".tif", L".tiff", L".ico", L".webp",
                        L".tlg", L".tlg5", L".tlg6", L".tlgb"});
}

bool IsTlgExtension(const std::wstring& ext) {
    return InList(ext, {L".tlg", L".tlg5", L".tlg6", L".tlgb"});
}

bool IsAudioExtension(const std::wstring& ext) {
    return InList(ext, {L".wav", L".ogg", L".oga", L".mp3", L".opus"});
}

bool IsVideoExtension(const std::wstring& ext) {
    return InList(ext, {L".mp4", L".m4v", L".avi", L".mkv", L".webm", L".wmv", L".mov", L".mpg", L".mpeg",
                        L".flv", L".ts", L".3gp"});
}

bool HasPrefix(const std::vector<uint8_t>& data, const char* magic, size_t len) {
    return data.size() >= len && std::memcmp(data.data(), magic, len) == 0;
}

bool IsImageMagic(const std::vector<uint8_t>& data) {
    const uint8_t* p = data.data();
    const size_t n = data.size();
    if (n >= 8 && p[0] == 0x89 && p[1] == 0x50 && p[2] == 0x4E && p[3] == 0x47 && p[4] == 0x0D && p[5] == 0x0A &&
        p[6] == 0x1A && p[7] == 0x0A) {
        return true; // PNG
    }
    if (n >= 3 && p[0] == 0xFF && p[1] == 0xD8 && p[2] == 0xFF) return true; // JPEG
    if (n >= 6 && (std::memcmp(p, "GIF87a", 6) == 0 || std::memcmp(p, "GIF89a", 6) == 0)) return true;
    if (n >= 2 && p[0] == 'B' && p[1] == 'M') return true; // BMP
    if (n >= 4 && ((p[0] == 'I' && p[1] == 'I' && p[2] == 0x2A && p[3] == 0x00) ||
                   (p[0] == 'M' && p[1] == 'M' && p[2] == 0x00 && p[3] == 0x2A))) {
        return true; // TIFF
    }
    if (n >= 4 && p[0] == 0x00 && p[1] == 0x00 && p[2] == 0x01 && p[3] == 0x00) return true; // ICO
    return false; // TLG 由 IsTlgData 单独判断
}

// 粗略判断是否像 XML/HTML/JSON 文本：首非空白为 '<' 或 '{'，且几乎没有控制字符。
bool LooksLikeMarkupText(const std::vector<uint8_t>& data) {
    if (data.empty()) return false;
    const size_t n = (std::min)(data.size(), static_cast<size_t>(4096));
    size_t i = 0;
    auto isWs = [](uint8_t c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; };
    while (i < n && isWs(data[i])) ++i;
    if (i >= n) return false;
    const uint8_t first = data[i];
    if (first != '<' && first != '{') return false;
    size_t controls = 0;
    for (size_t k = 0; k < n; ++k) {
        const uint8_t c = data[k];
        if (c == 0) return false;
        if (c < 0x20 && c != '\t' && c != '\r' && c != '\n') ++controls;
    }
    return controls * 50 <= n; // 控制字符少于 2%
}

// TJS2 编译后的字节码不是文本：它以 "TJS2" 开头，随后是版本与二进制指令/字符串表。
// 若把字节码当 Shift-JIS 文本解码会得到满屏乱码（例如 startup.tjs 实际是字节码）。
bool IsTjsBytecode(const std::vector<uint8_t>& data) {
    if (data.size() < 8 || std::memcmp(data.data(), "TJS2", 4) != 0) return false;
    if (data[4] < 0x20) return true;
    const size_t n = (std::min)(data.size(), static_cast<size_t>(256));
    size_t controls = 0;
    size_t nuls = 0;
    for (size_t i = 4; i < n; ++i) {
        const uint8_t ch = data[i];
        if (ch == 0) {
            ++nuls;
        } else if (ch < 0x20 && ch != '\t' && ch != '\r' && ch != '\n') {
            ++controls;
        }
    }
    return nuls >= 2 || controls >= 4;
}

// 常见文本扩展名也不能保证内容是文本：脚本可能被编译为字节码或任意二进制数据。
bool LooksBinaryData(const std::vector<uint8_t>& data) {
    const size_t n = (std::min)(data.size(), static_cast<size_t>(4096));
    if (n == 0) return false;
    size_t controls = 0;
    for (size_t i = 0; i < n; ++i) {
        const uint8_t ch = data[i];
        if (ch == 0) return true;
        if (ch < 0x09 || (ch > 0x0D && ch < 0x20) || ch == 0x7F) ++controls;
    }
    return controls * 20 > n; // 控制字符超过 5% 视为二进制
}

// ---------------------------------------------------------------------------
// 字节读取小工具
// ---------------------------------------------------------------------------

uint16_t ReadU16LE(const uint8_t* p) {
    return static_cast<uint16_t>(static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8));
}

uint32_t ReadU32LE(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) | (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

uint64_t ReadU64LE(const uint8_t* p) {
    return static_cast<uint64_t>(ReadU32LE(p)) | (static_cast<uint64_t>(ReadU32LE(p + 4)) << 32);
}

// ---------------------------------------------------------------------------
// 文本解码
// ---------------------------------------------------------------------------

bool WideConvert(UINT codePage, DWORD flags, const uint8_t* p, size_t len, std::wstring& out) {
    out.clear();
    if (len == 0) return true;
    if (len > static_cast<size_t>(INT_MAX)) return false;
    const int lenInt = static_cast<int>(len);
    int need = MultiByteToWideChar(codePage, flags, reinterpret_cast<LPCCH>(p), lenInt, nullptr, 0);
    if (need <= 0) return false;
    try {
        out.resize(static_cast<size_t>(need));
    } catch (...) {
        out.clear();
        return false;
    }
    int got = MultiByteToWideChar(codePage, flags, reinterpret_cast<LPCCH>(p), lenInt, out.data(), need);
    if (got <= 0) {
        out.clear();
        return false;
    }
    out.resize(static_cast<size_t>(got));
    return true;
}

// 严格转换（MB_ERR_INVALID_CHARS）。allowTrim 时允许丢弃末尾 1~3 个字节，
// 用于容忍 2MiB 截断处不完整的多字节字符。
bool ConvertStrict(UINT codePage, const uint8_t* p, size_t n, bool allowTrim, std::wstring& out, size_t* usedLen) {
    out.clear();
    if (usedLen) *usedLen = 0;
    const size_t maxTrim = allowTrim ? (std::min)(static_cast<size_t>(3), n) : 0;
    for (size_t trim = 0; trim <= maxTrim; ++trim) {
        if (WideConvert(codePage, MB_ERR_INVALID_CHARS, p, n - trim, out)) {
            if (usedLen) *usedLen = n - trim;
            return true;
        }
    }
    out.clear();
    return false;
}

std::wstring DecodeUtf16Units(const uint8_t* p, size_t bytes, bool bigEndian) {
    const size_t units = bytes / 2;
    std::wstring out(units, L'\0');
    for (size_t i = 0; i < units; ++i) {
        const uint16_t a = p[i * 2];
        const uint16_t b = p[i * 2 + 1];
        const uint16_t v = bigEndian ? static_cast<uint16_t>((a << 8) | b) : static_cast<uint16_t>(a | (b << 8));
        out[i] = static_cast<wchar_t>(v);
    }
    return out;
}

struct TextScore {
    size_t total = 0;
    size_t kana = 0;
    size_t cjk = 0;
    size_t fullPunct = 0;
    size_t halfKana = 0;
    size_t replacement = 0;
};

TextScore ScoreWide(const std::wstring& s) {
    TextScore sc;
    sc.total = s.size();
    for (wchar_t wc : s) {
        const uint32_t c = static_cast<uint32_t>(wc);
        if (c >= 0x3040 && c <= 0x30FF) {
            ++sc.kana;
        } else if (c >= 0x4E00 && c <= 0x9FFF) {
            ++sc.cjk;
        } else if ((c >= 0x3000 && c <= 0x303F) || (c >= 0xFF00 && c <= 0xFF60) ||
                   (c >= 0xFFE0 && c <= 0xFFEF)) {
            ++sc.fullPunct;
        } else if (c >= 0xFF61 && c <= 0xFF9F) {
            ++sc.halfKana;
        } else if (c == 0xFFFD || c == '?') {
            ++sc.replacement;
        }
    }
    return sc;
}

// ---------------------------------------------------------------------------
// WAV 解析
// ---------------------------------------------------------------------------

struct WavFormatInfo {
    uint16_t formatTag = 0;
    uint16_t channels = 0;
    uint32_t sampleRate = 0;
    uint16_t blockAlign = 0;
    uint16_t bitsPerSample = 0;
    uint16_t subFormat = 0;
};

double WavDurationSeconds(uint64_t dataBytes, uint16_t channels, uint32_t sampleRate, uint16_t blockAlign,
                          uint16_t bits) {
    if (sampleRate == 0 || channels == 0) return 0.0;
    uint64_t frameBytes = blockAlign;
    if (frameBytes == 0 && bits > 0) {
        frameBytes = static_cast<uint64_t>(channels) * ((static_cast<uint64_t>(bits) + 7) / 8);
    }
    if (frameBytes == 0) return 0.0;
    return static_cast<double>(dataBytes / frameBytes) / static_cast<double>(sampleRate);
}

bool ParseWavAudio(const std::vector<uint8_t>& data, PreviewAudioInfo& audio, bool& pcmTruncated,
                   std::wstring& error) {
    pcmTruncated = false;
    const size_t n = data.size();
    if (n < 12 || std::memcmp(data.data(), "RIFF", 4) != 0 || std::memcmp(data.data() + 8, "WAVE", 4) != 0) {
        error = L"WAV 文件头不完整或不是 RIFF/WAVE";
        return false;
    }
    const uint8_t* base = data.data();
    WavFormatInfo fmt;
    bool haveFmt = false;
    bool haveData = false;
    size_t dataOffset = 0;
    uint64_t dataBytes = 0;
    size_t offset = 12;
    while (offset + 8 <= n) {
        const uint8_t* hdr = base + offset;
        const uint32_t chunkSize = ReadU32LE(hdr + 4);
        const size_t body = offset + 8;
        const size_t avail = n - body;
        if (std::memcmp(hdr, "fmt ", 4) == 0) {
            if (chunkSize < 16 || avail < 16) {
                error = L"WAV fmt 块不完整";
                return false;
            }
            fmt.formatTag = ReadU16LE(base + body);
            fmt.channels = ReadU16LE(base + body + 2);
            fmt.sampleRate = ReadU32LE(base + body + 4);
            fmt.blockAlign = ReadU16LE(base + body + 12);
            fmt.bitsPerSample = ReadU16LE(base + body + 14);
            fmt.subFormat = fmt.formatTag;
            if (fmt.formatTag == 0xFFFE && chunkSize >= 40 && avail >= 40) {
                fmt.subFormat = ReadU16LE(base + body + 24);
            }
            haveFmt = true;
        } else if (std::memcmp(hdr, "data", 4) == 0) {
            dataOffset = body;
            dataBytes = (std::min)(static_cast<uint64_t>(chunkSize), static_cast<uint64_t>(avail));
            haveData = true;
        }
        const uint64_t next = static_cast<uint64_t>(body) + chunkSize + (chunkSize & 1u);
        if (next <= offset || next > n) break;
        offset = static_cast<size_t>(next);
    }
    if (!haveFmt) {
        error = L"WAV 缺少 fmt 块";
        return false;
    }
    if (!haveData) {
        error = L"WAV 缺少 data 块";
        return false;
    }
    if (fmt.channels == 0 || fmt.channels > 32) {
        error = L"WAV 声道数无效";
        return false;
    }
    if (fmt.sampleRate == 0 || fmt.sampleRate > 768000) {
        error = L"WAV 采样率无效";
        return false;
    }
    audio.channels = static_cast<int>(fmt.channels);
    audio.sampleRate = static_cast<int>(fmt.sampleRate);
    audio.bitsPerSample = static_cast<int>(fmt.bitsPerSample);
    audio.wavPcm = false;
    audio.pcm.clear();

    const uint16_t bits = fmt.bitsPerSample;
    const bool pcmInt = (fmt.subFormat == 1) && (bits == 8 || bits == 16 || bits == 24 || bits == 32);
    const bool pcmFloat = (fmt.subFormat == 3) && (bits == 32);
    if (!pcmInt && !pcmFloat) {
        if (fmt.subFormat == 1) {
            audio.format = L"WAV PCM（不支持的位深）";
        } else if (fmt.subFormat == 3) {
            audio.format = L"WAV 浮点（不支持的位深）";
        } else {
            audio.format = L"WAV（非 PCM）";
        }
        audio.durationSeconds =
            WavDurationSeconds(dataBytes, fmt.channels, fmt.sampleRate, fmt.blockAlign, fmt.bitsPerSample);
        return true;
    }

    audio.format = L"WAV PCM";
    const size_t sampleBytes = static_cast<size_t>(bits / 8);
    const size_t frameBytes = sampleBytes * static_cast<size_t>(fmt.channels);
    if (frameBytes == 0) {
        error = L"WAV 帧大小无效";
        return false;
    }
    const uint64_t totalFrames = dataBytes / static_cast<uint64_t>(frameBytes);
    audio.durationSeconds = static_cast<double>(totalFrames) / static_cast<double>(fmt.sampleRate);

    const uint64_t outputFrameBytes = static_cast<uint64_t>(fmt.channels) * 2;
    const uint64_t maxFrames = kMaxPcmBytes / outputFrameBytes;
    uint64_t framesToConvert = (std::min)(totalFrames, maxFrames);
    pcmTruncated = framesToConvert < totalFrames;
    const size_t outSamples = static_cast<size_t>(framesToConvert) * static_cast<size_t>(fmt.channels);
    try {
        audio.pcm.resize(outSamples * 2);
    } catch (...) {
        audio.pcm.clear();
        error = L"WAV PCM 内存不足";
        return false;
    }
    const uint8_t* src = base + dataOffset;
    uint8_t* dst = audio.pcm.data();
    for (uint64_t f = 0; f < framesToConvert; ++f) {
        const uint8_t* frame = src + f * static_cast<uint64_t>(frameBytes);
        for (uint16_t c = 0; c < fmt.channels; ++c) {
            const uint8_t* s = frame + static_cast<size_t>(c) * sampleBytes;
            int32_t v = 0;
            if (pcmInt) {
                switch (bits) {
                    case 8:
                        v = (static_cast<int32_t>(s[0]) - 128) * 256;
                        break;
                    case 16:
                        v = static_cast<int16_t>(ReadU16LE(s));
                        break;
                    case 24: {
                        int32_t x = static_cast<int32_t>(s[0]) | (static_cast<int32_t>(s[1]) << 8) |
                                    (static_cast<int32_t>(s[2]) << 16);
                        if ((x & 0x800000) != 0) x -= 0x1000000;
                        v = x >> 8;
                        break;
                    }
                    case 32: {
                        const uint32_t u = ReadU32LE(s);
                        v = static_cast<int32_t>(u) >> 16;
                        break;
                    }
                    default:
                        break;
                }
            } else {
                const uint32_t u = ReadU32LE(s);
                float fv = 0.0f;
                std::memcpy(&fv, &u, sizeof(fv));
                if (fv != fv) {
                    v = 0;
                } else {
                    double scaled = static_cast<double>(fv) * 32767.0;
                    if (scaled > 32767.0) scaled = 32767.0;
                    if (scaled < -32768.0) scaled = -32768.0;
                    v = static_cast<int32_t>(scaled);
                }
            }
            if (v > 32767) v = 32767;
            if (v < -32768) v = -32768;
            const uint16_t u16 = static_cast<uint16_t>(static_cast<int16_t>(v));
            dst[0] = static_cast<uint8_t>(u16 & 0xFFu);
            dst[1] = static_cast<uint8_t>((u16 >> 8) & 0xFFu);
            dst += 2;
        }
    }
    audio.wavPcm = true;
    return true;
}

// ---------------------------------------------------------------------------
// Ogg（Vorbis / Opus）头部解析
// ---------------------------------------------------------------------------

uint64_t LastOggGranule(const std::vector<uint8_t>& data) {
    const size_t n = data.size();
    if (n < 14) return UINT64_MAX;
    const size_t window = 65536;
    const size_t start = (n > window) ? (n - window) : 0;
    uint64_t granule = UINT64_MAX;
    const uint8_t* p = data.data();
    for (size_t i = start; i + 14 <= n; ++i) {
        if (p[i] == 'O' && p[i + 1] == 'g' && p[i + 2] == 'g' && p[i + 3] == 'S' && p[i + 4] == 0) {
            const uint64_t g = ReadU64LE(p + i + 6);
            if (g != 0xFFFFFFFFFFFFFFFFull) granule = g;
        }
    }
    return granule;
}

bool ParseOggAudio(const std::vector<uint8_t>& data, PreviewAudioInfo& audio, std::wstring& error) {
    const size_t n = data.size();
    const uint8_t* p = data.data();
    if (n < 27 || std::memcmp(p, "OggS", 4) != 0) {
        error = L"不是有效的 Ogg 数据";
        return false;
    }
    if (p[4] != 0) {
        error = L"Ogg 版本不受支持";
        return false;
    }
    const uint8_t segments = p[26];
    if (27u + segments > n) {
        error = L"Ogg 页头不完整";
        return false;
    }
    size_t bodySize = 0;
    for (size_t i = 0; i < segments; ++i) bodySize += p[27 + i];
    const size_t bodyOffset = 27 + segments;
    if (bodyOffset + bodySize > n) {
        error = L"Ogg 首页数据不完整";
        return false;
    }
    const uint8_t* body = p + bodyOffset;

    if (bodySize >= 30 && body[0] == 1 && std::memcmp(body + 1, "vorbis", 6) == 0) {
        const uint32_t version = ReadU32LE(body + 7);
        const uint8_t channels = body[11];
        const uint32_t rate = ReadU32LE(body + 12);
        if (version != 0) {
            error = L"Vorbis 版本不受支持";
            return false;
        }
        if (channels == 0 || channels > 32) {
            error = L"Vorbis 声道数无效";
            return false;
        }
        if (rate == 0) {
            error = L"Vorbis 采样率无效";
            return false;
        }
        audio.format = L"Ogg Vorbis";
        audio.channels = channels;
        audio.sampleRate = static_cast<int>(rate);
        audio.bitsPerSample = 0;
        audio.wavPcm = false;
        audio.pcm.clear();
        const uint64_t granule = LastOggGranule(data);
        if (granule != UINT64_MAX) {
            audio.durationSeconds = static_cast<double>(granule) / static_cast<double>(rate);
        }
        return true;
    }
    if (bodySize >= 19 && std::memcmp(body, "OpusHead", 8) == 0) {
        const uint8_t channels = body[9];
        const uint16_t preSkip = ReadU16LE(body + 10);
        if (channels == 0) {
            error = L"Opus 声道数无效";
            return false;
        }
        audio.format = L"Opus";
        audio.channels = channels;
        audio.sampleRate = 48000;
        audio.bitsPerSample = 0;
        audio.wavPcm = false;
        audio.pcm.clear();
        const uint64_t granule = LastOggGranule(data);
        if (granule != UINT64_MAX && granule > preSkip) {
            audio.durationSeconds = static_cast<double>(granule - preSkip) / 48000.0;
        }
        return true;
    }
    error = L"Ogg 音频编码不受支持（仅支持 Vorbis / Opus）";
    return false;
}

// ---------------------------------------------------------------------------
// MP3 头部解析
// ---------------------------------------------------------------------------

struct Mp3Header {
    int version = 1; // 1 = MPEG1，2 = MPEG2，25 = MPEG2.5
    int layer = 3;
    int bitrateKbps = 0;
    int sampleRate = 0;
    int channels = 2;
    int samplesPerFrame = 1152;
    int frameBytes = 0;
    bool hasCrc = false;
};

bool ParseMp3Header(const uint8_t* h, Mp3Header& out) {
    if (h[0] != 0xFF || (h[1] & 0xE0) != 0xE0) return false;
    const int verBits = (h[1] >> 3) & 3;
    int version = 1;
    if (verBits == 3) version = 1;
    else if (verBits == 2) version = 2;
    else if (verBits == 0) version = 25;
    else return false;

    const int layerBits = (h[1] >> 1) & 3;
    int layer = 0;
    if (layerBits == 1) layer = 3;
    else if (layerBits == 2) layer = 2;
    else if (layerBits == 3) layer = 1;
    else return false;

    const int brIdx = (h[2] >> 4) & 0xF;
    const int srIdx = (h[2] >> 2) & 3;
    if (brIdx == 0 || brIdx == 15 || srIdx == 3) return false;

    static const int kBrMpeg1L1[15] = {0, 32, 64, 96, 128, 160, 192, 224, 256, 288, 320, 352, 384, 416, 448};
    static const int kBrMpeg1L2[15] = {0, 32, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 384};
    static const int kBrMpeg1L3[15] = {0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320};
    static const int kBrMpeg2L1[15] = {0, 32, 48, 56, 64, 80, 96, 112, 128, 144, 160, 176, 192, 224, 256};
    static const int kBrMpeg2L23[15] = {0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160};
    int bitrate = 0;
    int sampleRate = 0;
    if (version == 1) {
        if (layer == 1) bitrate = kBrMpeg1L1[brIdx];
        else if (layer == 2) bitrate = kBrMpeg1L2[brIdx];
        else bitrate = kBrMpeg1L3[brIdx];
        static const int kSr1[3] = {44100, 48000, 32000};
        sampleRate = kSr1[srIdx];
    } else {
        if (layer == 1) bitrate = kBrMpeg2L1[brIdx];
        else bitrate = kBrMpeg2L23[brIdx];
        static const int kSr2[3] = {22050, 24000, 16000};
        static const int kSr25[3] = {11025, 12000, 8000};
        sampleRate = (version == 2) ? kSr2[srIdx] : kSr25[srIdx];
    }
    const int padding = (h[2] >> 1) & 1;
    int samplesPerFrame = 0;
    int frameBytes = 0;
    if (layer == 1) {
        samplesPerFrame = 384;
        frameBytes = (12 * bitrate * 1000 / sampleRate + padding) * 4;
    } else if (layer == 2) {
        samplesPerFrame = 1152;
        frameBytes = 144 * bitrate * 1000 / sampleRate + padding;
    } else {
        samplesPerFrame = (version == 1) ? 1152 : 576;
        const int factor = (version == 1) ? 144 : 72;
        frameBytes = factor * bitrate * 1000 / sampleRate + padding;
    }
    const int channelMode = (h[3] >> 6) & 3;
    out.version = version;
    out.layer = layer;
    out.bitrateKbps = bitrate;
    out.sampleRate = sampleRate;
    out.channels = (channelMode == 3) ? 1 : 2;
    out.samplesPerFrame = samplesPerFrame;
    out.frameBytes = frameBytes;
    out.hasCrc = ((h[1] & 1) == 0);
    return frameBytes > 4;
}

bool ParseMp3Audio(const std::vector<uint8_t>& data, PreviewAudioInfo& audio, std::wstring& error) {
    const size_t n = data.size();
    if (n < 4) {
        error = L"MP3 数据过短";
        return false;
    }
    const uint8_t* p = data.data();
    size_t pos = 0;
    if (n >= 10 && std::memcmp(p, "ID3", 3) == 0) {
        const size_t tagSize = ((static_cast<size_t>(p[6]) & 0x7F) << 21) |
                               ((static_cast<size_t>(p[7]) & 0x7F) << 14) |
                               ((static_cast<size_t>(p[8]) & 0x7F) << 7) | (static_cast<size_t>(p[9]) & 0x7F);
        size_t total = 10 + tagSize;
        if ((p[5] & 0x10) != 0) total += 10;
        pos = (total < n) ? total : n;
    }
    Mp3Header hdr;
    size_t framePos = SIZE_MAX;
    for (size_t i = pos; i + 4 <= n; ++i) {
        if (p[i] != 0xFF || (p[i + 1] & 0xE0) != 0xE0) continue;
        if (!ParseMp3Header(p + i, hdr)) continue;
        framePos = i;
        break;
    }
    if (framePos == SIZE_MAX) {
        error = L"未找到有效的 MPEG 音频帧";
        return false;
    }
    audio.format = L"MP3";
    audio.channels = hdr.channels;
    audio.sampleRate = hdr.sampleRate;
    audio.bitsPerSample = 0;
    audio.wavPcm = false;
    audio.pcm.clear();
    audio.durationSeconds = 0.0;
    bool durationKnown = false;
    if (hdr.layer == 3) {
        const size_t headerBytes = 4 + (hdr.hasCrc ? 2 : 0);
        size_t sideInfo = 0;
        if (hdr.version == 1) sideInfo = (hdr.channels == 1) ? 17 : 32;
        else sideInfo = (hdr.channels == 1) ? 9 : 17;
        const size_t xingOff = framePos + headerBytes + sideInfo;
        if (xingOff + 12 <= n && (std::memcmp(p + xingOff, "Xing", 4) == 0 || std::memcmp(p + xingOff, "Info", 4) == 0)) {
            const uint32_t flags = ReadU32LE(p + xingOff + 4);
            if ((flags & 1u) != 0) {
                const uint32_t frames = ReadU32LE(p + xingOff + 8);
                if (frames > 0 && hdr.sampleRate > 0) {
                    audio.durationSeconds = static_cast<double>(frames) * static_cast<double>(hdr.samplesPerFrame) /
                                            static_cast<double>(hdr.sampleRate);
                    durationKnown = true;
                }
            }
        }
    }
    if (!durationKnown) {
        const double audioBytes = static_cast<double>(n - framePos);
        if (hdr.bitrateKbps > 0) audio.durationSeconds = audioBytes * 8.0 / (static_cast<double>(hdr.bitrateKbps) * 1000.0);
    }
    return true;
}

// ---------------------------------------------------------------------------
// WIC 图片解码
// ---------------------------------------------------------------------------

template <typename T>
void ReleaseCom(T*& p) {
    if (p != nullptr) {
        p->Release();
        p = nullptr;
    }
}

std::wstring HrHex(HRESULT hr) {
    return Format(L"0x%08X", static_cast<unsigned>(hr));
}

struct WicScope {
    IStream* stream = nullptr;
    IWICImagingFactory* factory = nullptr;
    IWICBitmapDecoder* decoder = nullptr;
    IWICBitmapFrameDecode* frame = nullptr;
    IWICFormatConverter* converter = nullptr;
    bool needUninit = false;

    ~WicScope() {
        ReleaseCom(converter);
        ReleaseCom(frame);
        ReleaseCom(decoder);
        ReleaseCom(factory);
        ReleaseCom(stream);
        if (needUninit) CoUninitialize();
    }
};

} // namespace

// ---------------------------------------------------------------------------
// 对外接口
// ---------------------------------------------------------------------------

std::wstring DecodeTextBytes(const std::vector<uint8_t>& data, std::wstring* encoding, bool* truncated) {
    if (encoding) encoding->clear();
    if (truncated) *truncated = false;
    if (data.empty()) {
        if (encoding) *encoding = L"UTF-8";
        return std::wstring();
    }
    size_t n = data.size();
    bool wasTruncated = false;
    if (n > kTextPreviewLimit) {
        n = kTextPreviewLimit;
        wasTruncated = true;
        if (truncated) *truncated = true;
    }
    const uint8_t* p = data.data();

    if (n >= 3 && p[0] == 0xEF && p[1] == 0xBB && p[2] == 0xBF) {
        std::wstring text;
        size_t used = 0;
        if (!ConvertStrict(CP_UTF8, p + 3, n - 3, wasTruncated, text, &used)) {
            WideConvert(CP_UTF8, 0, p + 3, n - 3, text);
        }
        if (encoding) *encoding = L"UTF-8";
        return text;
    }
    if (n >= 2 && p[0] == 0xFF && p[1] == 0xFE) {
        if (encoding) *encoding = L"UTF-16 LE";
        return DecodeUtf16Units(p + 2, n - 2, false);
    }
    if (n >= 2 && p[0] == 0xFE && p[1] == 0xFF) {
        if (encoding) *encoding = L"UTF-16 BE";
        return DecodeUtf16Units(p + 2, n - 2, true);
    }
    {
        std::wstring text;
        size_t used = 0;
        if (ConvertStrict(CP_UTF8, p, n, wasTruncated, text, &used)) {
            if (encoding) *encoding = L"UTF-8";
            return text;
        }
    }

    std::wstring sjisText;
    std::wstring gbkText;
    size_t used = 0;
    bool sjisValid = ConvertStrict(932, p, n, wasTruncated, sjisText, &used);
    if (!sjisValid) WideConvert(932, 0, p, n, sjisText);
    bool gbkValid = ConvertStrict(936, p, n, wasTruncated, gbkText, &used);
    if (!gbkValid) WideConvert(936, 0, p, n, gbkText);

    const TextScore sjisScore = ScoreWide(sjisText);
    const TextScore gbkScore = ScoreWide(gbkText);
    bool pickSjis = false;
    if (sjisValid != gbkValid) {
        pickSjis = sjisValid;
    } else if (!sjisValid && !gbkValid) {
        if (sjisScore.replacement != gbkScore.replacement) {
            pickSjis = sjisScore.replacement < gbkScore.replacement;
        } else if (sjisScore.kana != gbkScore.kana) {
            pickSjis = sjisScore.kana > gbkScore.kana;
        } else {
            pickSjis = false; // 仍平局用 CP_ACP（GBK）
        }
    } else {
        const double lenS = sjisScore.total ? static_cast<double>(sjisScore.total) : 1.0;
        const double lenG = gbkScore.total ? static_cast<double>(gbkScore.total) : 1.0;
        const double kanaRatioS = static_cast<double>(sjisScore.kana) / lenS;
        const double kanaRatioG = static_cast<double>(gbkScore.kana) / lenG;
        const double halfRatioS = static_cast<double>(sjisScore.halfKana) / lenS;
        const double halfRatioG = static_cast<double>(gbkScore.halfKana) / lenG;
        const double cjkRatioG = static_cast<double>(gbkScore.cjk) / lenG;
        const bool sjisLooksJapanese = sjisScore.kana >= 2 || kanaRatioS > kanaRatioG;
        const bool sjisLooksGarbled = halfRatioS > 0.2 && halfRatioS > halfRatioG;
        const bool gbkLooksChinese = gbkScore.cjk >= 2 || cjkRatioG >= 0.1;
        if (sjisLooksJapanese && !sjisLooksGarbled) {
            pickSjis = true;
        } else if (gbkLooksChinese) {
            pickSjis = false;
        } else if (sjisLooksGarbled) {
            pickSjis = false;
        } else if (kanaRatioS > kanaRatioG) {
            pickSjis = true;
        } else if (kanaRatioS < kanaRatioG) {
            pickSjis = false;
        } else if (sjisScore.kana > gbkScore.kana) {
            pickSjis = true;
        } else {
            pickSjis = false;
        }
    }

    if (pickSjis) {
        if (encoding) *encoding = L"Shift-JIS";
        return sjisText;
    }
    if (!gbkValid && gbkText.empty()) {
        std::wstring acp;
        if (WideConvert(CP_ACP, 0, p, n, acp)) {
            if (encoding) *encoding = L"GBK";
            return acp;
        }
    }
    if (encoding) *encoding = L"GBK";
    return gbkText;
}

bool DecodeImage(const std::vector<uint8_t>& data, PreviewImage* out, std::wstring* error) {
    if (out) {
        out->width = 0;
        out->height = 0;
        out->bgra.clear();
        out->tlgVersion = 0;
    }
    if (error) error->clear();
    if (out == nullptr) {
        if (error) *error = L"内部错误：输出参数为空";
        return false;
    }
    auto fail = [&](const std::wstring& msg) -> bool {
        if (error) *error = msg;
        return false;
    };
    if (data.empty()) return fail(L"图片数据为空");
    if (data.size() > static_cast<size_t>(0xFFFFFFFFu)) return fail(L"图片数据过大");

    WicScope scope;
    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (hr == S_OK || hr == S_FALSE) {
        scope.needUninit = true;
    } else if (FAILED(hr) && hr != RPC_E_CHANGED_MODE) {
        return fail(L"COM 初始化失败（HRESULT " + HrHex(hr) + L"）");
    }

    HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, data.size());
    if (hMem == nullptr) return fail(L"内存分配失败");
    void* locked = GlobalLock(hMem);
    if (locked == nullptr) {
        GlobalFree(hMem);
        return fail(L"内存锁定失败");
    }
    std::memcpy(locked, data.data(), data.size());
    GlobalUnlock(hMem);
    hr = CreateStreamOnHGlobal(hMem, TRUE, &scope.stream);
    if (FAILED(hr)) {
        GlobalFree(hMem);
        return fail(L"创建图片流失败（HRESULT " + HrHex(hr) + L"）");
    }
    hr = CoCreateInstance(kClsidWicImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_IWICImagingFactory,
                          reinterpret_cast<void**>(&scope.factory));
    if (FAILED(hr) || scope.factory == nullptr) {
        return fail(L"创建 WIC 工厂失败（HRESULT " + HrHex(hr) + L"）");
    }
    hr = scope.factory->CreateDecoderFromStream(scope.stream, nullptr, WICDecodeMetadataCacheOnLoad, &scope.decoder);
    if (FAILED(hr) || scope.decoder == nullptr) {
        return fail(L"不支持的图片格式或数据损坏（HRESULT " + HrHex(hr) + L"）");
    }
    UINT frameCount = 0;
    hr = scope.decoder->GetFrameCount(&frameCount);
    if (FAILED(hr) || frameCount == 0) {
        return fail(L"无法读取图片帧信息（HRESULT " + HrHex(hr) + L"）");
    }

    const bool isIco = data.size() >= 4 && data[0] == 0x00 && data[1] == 0x00 && data[2] == 0x01 && data[3] == 0x00;
    if (isIco) {
        UINT bestIndex = 0;
        uint64_t bestArea = 0;
        for (UINT i = 0; i < frameCount; ++i) {
            IWICBitmapFrameDecode* fr = nullptr;
            if (FAILED(scope.decoder->GetFrame(i, &fr)) || fr == nullptr) {
                ReleaseCom(fr);
                continue;
            }
            UINT w = 0;
            UINT h = 0;
            if (SUCCEEDED(fr->GetSize(&w, &h))) {
                const uint64_t area = static_cast<uint64_t>(w) * static_cast<uint64_t>(h);
                if (area > bestArea) {
                    bestArea = area;
                    bestIndex = i;
                }
            }
            ReleaseCom(fr);
        }
        hr = scope.decoder->GetFrame(bestIndex, &scope.frame);
    } else {
        hr = scope.decoder->GetFrame(0, &scope.frame);
    }
    if (FAILED(hr) || scope.frame == nullptr) {
        return fail(L"读取图片帧失败（HRESULT " + HrHex(hr) + L"）");
    }

    UINT width = 0;
    UINT height = 0;
    hr = scope.frame->GetSize(&width, &height);
    if (FAILED(hr)) return fail(L"读取图片尺寸失败（HRESULT " + HrHex(hr) + L"）");
    if (width == 0 || height == 0) return fail(L"图片尺寸无效");
    if (width > kMaxImageSide || height > kMaxImageSide ||
        static_cast<uint64_t>(width) * static_cast<uint64_t>(height) > kMaxImagePixels) {
        return fail(L"图片尺寸超过预览上限（16384×16384 / 64MP）");
    }

    hr = scope.factory->CreateFormatConverter(&scope.converter);
    if (FAILED(hr) || scope.converter == nullptr) {
        return fail(L"创建像素格式转换器失败（HRESULT " + HrHex(hr) + L"）");
    }
    hr = scope.converter->Initialize(scope.frame, GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0.0,
                                     WICBitmapPaletteTypeCustom);
    if (FAILED(hr)) {
        hr = scope.converter->Initialize(scope.frame, GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr,
                                         0.0, WICBitmapPaletteTypeMedianCut);
    }
    if (FAILED(hr)) return fail(L"像素格式转换失败（HRESULT " + HrHex(hr) + L"）");

    const UINT stride = width * 4;
    const size_t bytes = static_cast<size_t>(stride) * static_cast<size_t>(height);
    std::vector<uint8_t> bgra;
    try {
        bgra.resize(bytes);
    } catch (...) {
        return fail(L"图片像素内存不足");
    }
    hr = scope.converter->CopyPixels(nullptr, stride, static_cast<UINT>(bytes), bgra.data());
    if (FAILED(hr)) return fail(L"读取图片像素失败（HRESULT " + HrHex(hr) + L"）");
    out->width = static_cast<int>(width);
    out->height = static_cast<int>(height);
    out->bgra.swap(bgra);
    out->tlgVersion = 0;
    return true;
}

PreviewResult DecodePreview(const std::vector<uint8_t>& data, const std::wstring& fileName, uint64_t fullSize) {
    PreviewResult res;
    res.fullSize = (fullSize != 0) ? fullSize : static_cast<uint64_t>(data.size());
    const size_t headLen = (std::min)(data.size(), kRawHeadLimit);
    res.rawHead.assign(data.begin(), data.begin() + static_cast<std::ptrdiff_t>(headLen));
    const std::wstring ext = PathExtension(fileName);

    if (IsTextExtension(ext)) {
        if (IsTjsBytecode(data)) {
            res.kind = PreviewKind::Unsupported;
            res.info = L"TJS2 编译字节码（非文本脚本），以十六进制查看";
            return res;
        }
        if (LooksBinaryData(data)) {
            res.kind = PreviewKind::Unsupported;
            res.info = L"二进制数据，以十六进制查看";
            return res;
        }
        res.kind = PreviewKind::Text;
        bool truncated = false;
        res.text = DecodeTextBytes(data, &res.encoding, &truncated);
        res.truncated = truncated;
        if (truncated) res.info = L"文本超出首屏限制，仅显示前 2MiB";
        return res;
    }

    if (IsImageExtension(ext)) {
        std::wstring imageError;
        PreviewImage image;
        if (DecodeImage(data, &image, &imageError)) {
            res.kind = PreviewKind::Image;
            res.image = std::move(image);
            return res;
        }
        const bool tlgLike = IsTlgExtension(ext) || IsTlgData(data.data(), data.size());
        std::wstring tlgError;
        PreviewImage tlgImage;
        if (tlgLike && DecodeTlg(data, &tlgImage, &tlgError)) {
            res.kind = PreviewKind::Image;
            res.image = std::move(tlgImage);
            res.info = Format(L"TLG %d 图片", res.image.tlgVersion);
            return res;
        }
        res.kind = PreviewKind::Unsupported;
        const std::wstring detail = (tlgLike && !tlgError.empty()) ? tlgError : imageError;
        res.error = L"图片解码失败：" + detail;
        res.info = res.error;
        return res;
    }

    if (IsAudioExtension(ext)) {
        PreviewAudioInfo audio;
        std::wstring parseError;
        bool pcmTruncated = false;
        bool ok = false;
        if (ext == L".wav") {
            ok = ParseWavAudio(data, audio, pcmTruncated, parseError);
        } else if (ext == L".mp3") {
            ok = ParseMp3Audio(data, audio, parseError);
        } else {
            ok = ParseOggAudio(data, audio, parseError);
        }
        if (!ok) {
            res.kind = PreviewKind::Unsupported;
            res.error = L"音频解析失败：" + parseError;
            res.info = res.error;
            return res;
        }
        const bool wavPcm = audio.wavPcm;
        res.kind = PreviewKind::Audio;
        res.audio = std::move(audio);
        if (wavPcm) {
            res.info = L"WAV PCM，可播放";
            if (pcmTruncated) res.info += L"（PCM 数据超过 64MiB，仅载入前部）";
        } else {
            res.info = L"第一版仅支持 WAV PCM 播放";
        }
        return res;
    }

    if (IsVideoExtension(ext)) {
        res.kind = PreviewKind::Unsupported;
        res.info = L"视频文件，第一版仅显示基本信息；可用系统关联应用打开。";
        return res;
    }

    if (IsImageMagic(data) || IsTlgData(data.data(), data.size())) {
        std::wstring imageError;
        PreviewImage image;
        if (DecodeImage(data, &image, &imageError)) {
            res.kind = PreviewKind::Image;
            res.image = std::move(image);
            return res;
        }
        if (IsTlgData(data.data(), data.size())) {
            std::wstring tlgError;
            PreviewImage tlgImage;
            if (DecodeTlg(data, &tlgImage, &tlgError)) {
                res.kind = PreviewKind::Image;
                res.image = std::move(tlgImage);
                res.info = Format(L"TLG %d 图片", res.image.tlgVersion);
                return res;
            }
            res.kind = PreviewKind::Unsupported;
            res.error = L"图片解码失败：" + (tlgError.empty() ? imageError : tlgError);
            res.info = res.error;
            return res;
        }
        res.kind = PreviewKind::Unsupported;
        res.error = L"图片解码失败：" + imageError;
        res.info = res.error;
        return res;
    }

    if (LooksLikeMarkupText(data)) {
        res.kind = PreviewKind::Text;
        bool truncated = false;
        res.text = DecodeTextBytes(data, &res.encoding, &truncated);
        res.truncated = truncated;
        res.info = L"按内容识别为文本";
        return res;
    }

    res.kind = PreviewKind::Unsupported;
    res.info = L"未知格式，以十六进制显示前 4KiB。";
    return res;
}

} // namespace krkr
