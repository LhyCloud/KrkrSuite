// KrkrSuite 文件预览解码（图片、文本、十六进制、音频信息）。
#pragma once
#include "../core/core.h"

namespace krkr {

enum class PreviewKind { Unsupported, Text, Image, Hex, Audio };

struct PreviewImage {
    int width = 0;
    int height = 0;
    std::vector<uint8_t> bgra; // 预乘与否由绘制方决定；统一为非预乘 BGRA，行序自上而下
    int tlgVersion = 0;
};

struct PreviewAudioInfo {
    std::wstring format;          // "WAV PCM" / "Ogg Vorbis" / "MP3" / "Opus" ...
    int channels = 0;
    int sampleRate = 0;
    int bitsPerSample = 0;
    double durationSeconds = 0.0;
    bool wavPcm = false;          // 是否附带可播放的 PCM16 数据（channels, sampleRate, pcm interleaved）
    std::vector<uint8_t> pcm;
};

struct PreviewResult {
    PreviewKind kind = PreviewKind::Unsupported;
    std::wstring error;
    std::wstring info;            // 不支持格式的说明 / 附加信息
    std::wstring text;
    std::wstring encoding;
    bool truncated = false;
    uint64_t fullSize = 0;
    PreviewImage image;
    PreviewAudioInfo audio;
    std::vector<uint8_t> rawHead; // 最多 4KiB，供十六进制查看
};

// 根据扩展名与内容决定预览；maxImageBytes 仅用于限制解码输入。
PreviewResult DecodePreview(const std::vector<uint8_t>& data, const std::wstring& fileName, uint64_t fullSize = 0);
// 文本解码：BOM -> UTF-8 验证 -> Shift-JIS/GBK 评分；truncated 表示超出首屏限制（2MiB）。
std::wstring DecodeTextBytes(const std::vector<uint8_t>& data, std::wstring* encoding, bool* truncated);
// 仅解图片（WIC 支持格式），失败时回退 TLG。
bool DecodeImage(const std::vector<uint8_t>& data, PreviewImage* out, std::wstring* error);
// TLG 解码（TLG5/TLG6，含 TLG4 兼容尽力而为）。
bool DecodeTlg(const std::vector<uint8_t>& data, PreviewImage* out, std::wstring* error);

} // namespace krkr
