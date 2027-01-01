// KrkrSuite WIC 图片读写辅助实现。
#include "image.h"
#include "../core/pathutil.h"
#include <wincodec.h>
#include <objbase.h>
#include <shellapi.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>
#include <vector>

#pragma comment(lib, "windowscodecs.lib")
#pragma comment(lib, "uuid.lib")

namespace krkr {
namespace {

class ComScope {
public:
    ComScope() {
        const HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        owned_ = SUCCEEDED(hr);
    }
    ~ComScope() {
        if (owned_) CoUninitialize();
    }
    ComScope(const ComScope&) = delete;
    ComScope& operator=(const ComScope&) = delete;

private:
    bool owned_ = false;
};

IWICImagingFactory* CreateWicFactory() {
    IWICImagingFactory* factory = nullptr;
    const HRESULT hr =
        CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory));
    if (FAILED(hr) || !factory) return nullptr;
    return factory;
}

void WriteLE32(uint8_t* p, uint32_t v) {
    p[0] = static_cast<uint8_t>(v & 0xFFu);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    p[2] = static_cast<uint8_t>((v >> 16) & 0xFFu);
    p[3] = static_cast<uint8_t>((v >> 24) & 0xFFu);
}

// 双线性缩放（输入/输出均为非预乘 BGRA）。内部按预乘插值，避免透明边缘发黑。
std::vector<uint8_t> ResizeBgra(const std::vector<uint8_t>& src, int sw, int sh, int dw, int dh) {
    if (sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0) return std::vector<uint8_t>();
    if (sw == dw && sh == dh) return src;

    // 预乘源。
    std::vector<uint8_t> pre(static_cast<size_t>(sw) * static_cast<size_t>(sh) * 4);
    for (size_t i = 0; i < static_cast<size_t>(sw) * static_cast<size_t>(sh); ++i) {
        const uint8_t a = src[i * 4 + 3];
        pre[i * 4 + 0] = static_cast<uint8_t>((src[i * 4 + 0] * a + 127) / 255);
        pre[i * 4 + 1] = static_cast<uint8_t>((src[i * 4 + 1] * a + 127) / 255);
        pre[i * 4 + 2] = static_cast<uint8_t>((src[i * 4 + 2] * a + 127) / 255);
        pre[i * 4 + 3] = a;
    }

    std::vector<uint8_t> dst(static_cast<size_t>(dw) * static_cast<size_t>(dh) * 4, 0);
    const float scaleX = static_cast<float>(sw) / static_cast<float>(dw);
    const float scaleY = static_cast<float>(sh) / static_cast<float>(dh);
    for (int y = 0; y < dh; ++y) {
        float fy = (static_cast<float>(y) + 0.5f) * scaleY - 0.5f;
        if (fy < 0.0f) fy = 0.0f;
        int y0 = static_cast<int>(floorf(fy));
        if (y0 > sh - 1) y0 = sh - 1;
        const int y1 = std::min(y0 + 1, sh - 1);
        const float ty = std::max(0.0f, std::min(1.0f, fy - static_cast<float>(y0)));
        for (int x = 0; x < dw; ++x) {
            float fx = (static_cast<float>(x) + 0.5f) * scaleX - 0.5f;
            if (fx < 0.0f) fx = 0.0f;
            int x0 = static_cast<int>(floorf(fx));
            if (x0 > sw - 1) x0 = sw - 1;
            const int x1 = std::min(x0 + 1, sw - 1);
            const float tx = std::max(0.0f, std::min(1.0f, fx - static_cast<float>(x0)));
            const uint8_t* p00 = &pre[(static_cast<size_t>(y0) * sw + x0) * 4];
            const uint8_t* p10 = &pre[(static_cast<size_t>(y0) * sw + x1) * 4];
            const uint8_t* p01 = &pre[(static_cast<size_t>(y1) * sw + x0) * 4];
            const uint8_t* p11 = &pre[(static_cast<size_t>(y1) * sw + x1) * 4];
            uint8_t out[4];
            for (int c = 0; c < 4; ++c) {
                const float top = p00[c] * (1.0f - tx) + p10[c] * tx;
                const float bottom = p01[c] * (1.0f - tx) + p11[c] * tx;
                const float v = top * (1.0f - ty) + bottom * ty;
                out[c] = static_cast<uint8_t>(std::max(0.0f, std::min(255.0f, v + 0.5f)));
            }
            const uint8_t a = out[3];
            uint8_t* o = &dst[(static_cast<size_t>(y) * dw + x) * 4];
            if (a == 255) {
                o[0] = out[0];
                o[1] = out[1];
                o[2] = out[2];
            } else if (a == 0) {
                o[0] = o[1] = o[2] = 0;
            } else {
                o[0] = static_cast<uint8_t>(std::min(255, (out[0] * 255 + a / 2) / a));
                o[1] = static_cast<uint8_t>(std::min(255, (out[1] * 255 + a / 2) / a));
                o[2] = static_cast<uint8_t>(std::min(255, (out[2] * 255 + a / 2) / a));
            }
            o[3] = a;
        }
    }
    return dst;
}

HICON CreateHIconFromBgra(const std::vector<uint8_t>& bgra, int w, int h) {
    if (w <= 0 || h <= 0) return nullptr;
    if (bgra.size() < static_cast<size_t>(w) * static_cast<size_t>(h) * 4) return nullptr;

    HDC dc = GetDC(nullptr);
    if (!dc) return nullptr;

    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h; // 自上而下
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void* colorBits = nullptr;
    HBITMAP colorBmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &colorBits, nullptr, 0);
    if (colorBmp && colorBits) {
        std::memcpy(colorBits, bgra.data(), static_cast<size_t>(w) * static_cast<size_t>(h) * 4);
    }

    BITMAPINFO mi{};
    mi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    mi.bmiHeader.biWidth = w;
    mi.bmiHeader.biHeight = -h;
    mi.bmiHeader.biPlanes = 1;
    mi.bmiHeader.biBitCount = 1;
    mi.bmiHeader.biCompression = BI_RGB;
    void* maskBits = nullptr;
    HBITMAP maskBmp = CreateDIBSection(dc, &mi, DIB_RGB_COLORS, &maskBits, nullptr, 0);
    if (maskBmp && maskBits) {
        const size_t maskStride = ((static_cast<size_t>(w) + 31) / 32) * 4;
        std::memset(maskBits, 0, maskStride * static_cast<size_t>(h));
    }
    ReleaseDC(nullptr, dc);

    if (!colorBmp || !colorBits || !maskBmp || !maskBits) {
        if (colorBmp) DeleteObject(colorBmp);
        if (maskBmp) DeleteObject(maskBmp);
        return nullptr;
    }

    ICONINFO iconInfo{};
    iconInfo.fIcon = TRUE;
    iconInfo.hbmMask = maskBmp;
    iconInfo.hbmColor = colorBmp;
    HICON icon = CreateIconIndirect(&iconInfo);
    DeleteObject(colorBmp);
    DeleteObject(maskBmp);
    return icon;
}

// HICON → BGRA（转换后按 size 等比放大/缩小到正方形 size×size，size<=0 用原尺寸）。
bool HIconToImage(HICON icon, int size, SimpleImage* out) {
    if (!icon || !out) return false;
    out->width = 0;
    out->height = 0;
    out->bgra.clear();

    ICONINFO iconInfo{};
    if (!GetIconInfo(icon, &iconInfo)) return false;
    HBITMAP colorBmp = iconInfo.hbmColor;
    HBITMAP maskBmp = iconInfo.hbmMask;

    bool ok = false;
    int w = 0;
    int h = 0;
    std::vector<uint8_t> pixels;
    do {
        if (!colorBmp) break;
        BITMAP bm{};
        if (!GetObjectW(colorBmp, sizeof(bm), &bm) || bm.bmWidth <= 0 || bm.bmHeight <= 0) break;
        w = bm.bmWidth;
        h = bm.bmHeight;
        if (w > 4096 || h > 4096) break;

        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth = w;
        bi.bmiHeader.biHeight = -h;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        pixels.assign(static_cast<size_t>(w) * static_cast<size_t>(h) * 4, 0);
        HDC dc = GetDC(nullptr);
        if (!dc) break;
        const int lines = GetDIBits(dc, colorBmp, 0, static_cast<UINT>(h), pixels.data(), &bi, DIB_RGB_COLORS);
        ReleaseDC(nullptr, dc);
        if (lines == 0) {
            pixels.clear();
            break;
        }

        bool hasAlpha = false;
        for (size_t i = 3; i < pixels.size(); i += 4) {
            if (pixels[i] != 0) {
                hasAlpha = true;
                break;
            }
        }
        if (!hasAlpha && maskBmp) {
            BITMAPINFO mi{};
            mi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
            mi.bmiHeader.biWidth = w;
            mi.bmiHeader.biHeight = -h;
            mi.bmiHeader.biPlanes = 1;
            mi.bmiHeader.biBitCount = 1;
            mi.bmiHeader.biCompression = BI_RGB;
            const int stride = ((w + 31) / 32) * 4;
            std::vector<uint8_t> mask(static_cast<size_t>(stride) * static_cast<size_t>(h), 0);
            HDC dc2 = GetDC(nullptr);
            if (dc2) {
                GetDIBits(dc2, maskBmp, 0, static_cast<UINT>(h), mask.data(), &mi, DIB_RGB_COLORS);
                ReleaseDC(nullptr, dc2);
            }
            for (int y = 0; y < h; ++y) {
                for (int x = 0; x < w; ++x) {
                    const uint8_t byte = mask[static_cast<size_t>(y) * stride + x / 8];
                    const bool transparent = ((byte >> (7 - (x & 7))) & 1) != 0;
                    pixels[(static_cast<size_t>(y) * w + x) * 4 + 3] = transparent ? 0 : 255;
                }
            }
        }
        ok = true;
    } while (false);

    if (colorBmp) DeleteObject(colorBmp);
    if (maskBmp) DeleteObject(maskBmp);
    if (!ok) return false;

    SimpleImage image;
    image.width = w;
    image.height = h;
    image.bgra = std::move(pixels);
    if (size > 0 && (size != w || size != h)) {
        image.bgra = ResizeBgra(image.bgra, image.width, image.height, size, size);
        image.width = size;
        image.height = size;
    }
    *out = std::move(image);
    return out->width > 0 && out->height > 0;
}

} // namespace

bool DecodeImageBytesToBgra(const uint8_t* data, size_t size, SimpleImage* out) {
    if (!out) return false;
    out->width = 0;
    out->height = 0;
    out->bgra.clear();
    if (!data || size == 0) return false;
    if (size > 0xFFFFFFFFu) return false;

    ComScope com;
    IWICImagingFactory* factory = CreateWicFactory();
    if (!factory) return false;

    IStream* stream = nullptr;
    IWICBitmapDecoder* decoder = nullptr;
    IWICBitmapFrameDecode* frame = nullptr;
    IWICFormatConverter* converter = nullptr;
    bool ok = false;
    do {
        if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &stream)) || !stream) break;
        ULONG written = 0;
        if (FAILED(stream->Write(data, static_cast<ULONG>(size), &written)) || written != size) break;
        LARGE_INTEGER zero{};
        if (FAILED(stream->Seek(zero, STREAM_SEEK_SET, nullptr))) break;
        if (FAILED(factory->CreateDecoderFromStream(stream, nullptr, WICDecodeMetadataCacheOnLoad, &decoder)) ||
            !decoder) {
            break;
        }

        GUID container{};
        bool isIco = false;
        if (SUCCEEDED(decoder->GetContainerFormat(&container))) {
            isIco = IsEqualGUID(container, GUID_ContainerFormatIco) != 0;
        }
        UINT frameCount = 1;
        if (FAILED(decoder->GetFrameCount(&frameCount)) || frameCount == 0) frameCount = 1;
        UINT chosen = 0;
        if (isIco) {
            // ICO：选面积最大的一帧。
            UINT64 bestArea = 0;
            for (UINT i = 0; i < frameCount; ++i) {
                IWICBitmapFrameDecode* f = nullptr;
                if (FAILED(decoder->GetFrame(i, &f)) || !f) continue;
                UINT fw = 0, fh = 0;
                if (SUCCEEDED(f->GetSize(&fw, &fh))) {
                    const UINT64 area = static_cast<UINT64>(fw) * static_cast<UINT64>(fh);
                    if (area > bestArea) {
                        bestArea = area;
                        chosen = i;
                    }
                }
                f->Release();
            }
        }

        if (FAILED(decoder->GetFrame(chosen, &frame)) || !frame) break;
        UINT w = 0, h = 0;
        if (FAILED(frame->GetSize(&w, &h)) || w == 0 || h == 0) break;
        const UINT64 area = static_cast<UINT64>(w) * static_cast<UINT64>(h);
        if (w > 16384 || h > 16384 || area > 64ULL * 1024ULL * 1024ULL) break;

        if (FAILED(factory->CreateFormatConverter(&converter)) || !converter) break;
        if (FAILED(converter->Initialize(frame, GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0.0,
                                         WICBitmapPaletteTypeCustom))) {
            break;
        }
        const UINT stride = w * 4;
        const size_t total = static_cast<size_t>(stride) * static_cast<size_t>(h);
        std::vector<uint8_t> pixels(total);
        if (FAILED(converter->CopyPixels(nullptr, stride, static_cast<UINT>(total), pixels.data()))) break;
        out->width = static_cast<int>(w);
        out->height = static_cast<int>(h);
        out->bgra = std::move(pixels);
        ok = true;
    } while (false);

    if (converter) converter->Release();
    if (frame) frame->Release();
    if (decoder) decoder->Release();
    if (stream) stream->Release();
    factory->Release();
    return ok;
}

bool DecodeImageFileToBgra(const std::wstring& path, SimpleImage* out) {
    if (!out) return false;
    out->width = 0;
    out->height = 0;
    out->bgra.clear();
    std::vector<uint8_t> data;
    if (!ReadFileAll(path, data, 64ULL * 1024ULL * 1024ULL, nullptr)) return false;
    if (data.empty()) return false;
    return DecodeImageBytesToBgra(data.data(), data.size(), out);
}

bool ResizeImageToMaxSide(const SimpleImage& src, int maxSide, SimpleImage* out) {
    if (!out) return false;
    out->width = 0;
    out->height = 0;
    out->bgra.clear();
    if (src.width <= 0 || src.height <= 0 || maxSide <= 0) return false;
    const size_t need = static_cast<size_t>(src.width) * static_cast<size_t>(src.height) * 4;
    if (src.bgra.size() < need) return false;

    const int longest = std::max(src.width, src.height);
    if (longest <= maxSide) {
        *out = src;
        return true;
    }
    const double scale = static_cast<double>(maxSide) / static_cast<double>(longest);
    const int dw = std::max(1, static_cast<int>(std::lround(src.width * scale)));
    const int dh = std::max(1, static_cast<int>(std::lround(src.height * scale)));
    if (dw > maxSide) return false;
    if (dh > maxSide) return false;
    out->width = dw;
    out->height = dh;
    out->bgra = ResizeBgra(src.bgra, src.width, src.height, dw, dh);
    return out->bgra.size() >= static_cast<size_t>(dw) * static_cast<size_t>(dh) * 4;
}

bool SaveBgraToPngFile(const std::wstring& path, int width, int height, const std::vector<uint8_t>& bgra) {
    if (path.empty() || width <= 0 || height <= 0) return false;
    const size_t need = static_cast<size_t>(width) * static_cast<size_t>(height) * 4;
    if (bgra.size() < need) return false;

    ComScope com;
    IWICImagingFactory* factory = CreateWicFactory();
    if (!factory) return false;

    IWICStream* stream = nullptr;
    IWICBitmapEncoder* encoder = nullptr;
    IWICBitmapFrameEncode* frame = nullptr;
    bool ok = false;
    do {
        if (FAILED(factory->CreateStream(&stream)) || !stream) break;
        if (FAILED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE))) break;
        if (FAILED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) || !encoder) break;
        if (FAILED(encoder->Initialize(stream, WICBitmapEncoderNoCache))) break;
        if (FAILED(encoder->CreateNewFrame(&frame, nullptr)) || !frame) break;
        if (FAILED(frame->Initialize(nullptr))) break;
        if (FAILED(frame->SetSize(static_cast<UINT>(width), static_cast<UINT>(height)))) break;
        WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
        if (FAILED(frame->SetPixelFormat(&format))) break;
        if (!IsEqualGUID(format, GUID_WICPixelFormat32bppBGRA)) break;
        const UINT stride = static_cast<UINT>(width) * 4;
        if (FAILED(frame->WritePixels(static_cast<UINT>(height), stride, static_cast<UINT>(need),
                                      const_cast<BYTE*>(bgra.data())))) {
            break;
        }
        if (FAILED(frame->Commit())) break;
        if (FAILED(encoder->Commit())) break;
        ok = true;
    } while (false);
    if (frame) frame->Release();
    if (encoder) encoder->Release();
    if (stream) stream->Release();
    factory->Release();
    if (!ok) DeleteFileW(path.c_str());
    return ok;
}

bool SaveBgraToIcoFile(const std::wstring& path, int width, int height, const std::vector<uint8_t>& bgra) {
    if (path.empty() || width <= 0 || height <= 0 || width > 256 || height > 256) return false;
    const size_t need = static_cast<size_t>(width) * static_cast<size_t>(height) * 4;
    if (bgra.size() < need) return false;

    ComScope com;
    IWICImagingFactory* factory = CreateWicFactory();
    if (!factory) return false;

    // 先把 BGRA 编码为 PNG 到内存流。
    std::vector<uint8_t> pngBytes;
    bool pngOk = false;
    {
        IStream* memStream = nullptr;
        IWICBitmapEncoder* encoder = nullptr;
        IWICBitmapFrameEncode* frame = nullptr;
        do {
            if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &memStream)) || !memStream) break;
            if (FAILED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) || !encoder) break;
            if (FAILED(encoder->Initialize(memStream, WICBitmapEncoderNoCache))) break;
            if (FAILED(encoder->CreateNewFrame(&frame, nullptr)) || !frame) break;
            if (FAILED(frame->Initialize(nullptr))) break;
            if (FAILED(frame->SetSize(static_cast<UINT>(width), static_cast<UINT>(height)))) break;
            WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
            if (FAILED(frame->SetPixelFormat(&format))) break;
            if (!IsEqualGUID(format, GUID_WICPixelFormat32bppBGRA)) break;
            const UINT stride = static_cast<UINT>(width) * 4;
            if (FAILED(frame->WritePixels(static_cast<UINT>(height), stride, static_cast<UINT>(need),
                                          const_cast<BYTE*>(bgra.data())))) {
                break;
            }
            if (FAILED(frame->Commit())) break;
            if (FAILED(encoder->Commit())) break;
            STATSTG stat{};
            if (FAILED(memStream->Stat(&stat, STATFLAG_NONAME))) break;
            const ULONGLONG sz = stat.cbSize.QuadPart;
            if (sz == 0 || sz > 64ULL * 1024ULL * 1024ULL) break;
            HGLOBAL hGlobal = nullptr;
            if (FAILED(GetHGlobalFromStream(memStream, &hGlobal)) || !hGlobal) break;
            void* ptr = GlobalLock(hGlobal);
            if (!ptr) break;
            pngBytes.assign(static_cast<const uint8_t*>(ptr),
                            static_cast<const uint8_t*>(ptr) + static_cast<size_t>(sz));
            GlobalUnlock(hGlobal);
            pngOk = !pngBytes.empty();
        } while (false);
        if (frame) frame->Release();
        if (encoder) encoder->Release();
        if (memStream) memStream->Release();
    }
    factory->Release();
    if (!pngOk) return false;

    // ICO 结构：ICONDIR(6 字节) + ICONDIRENTRY(16 字节) + PNG 数据（偏移 22）。
    uint8_t header[22]{};
    header[0] = 0;
    header[1] = 0; // reserved
    header[2] = 1;
    header[3] = 0; // type = 1 (icon)
    header[4] = 1;
    header[5] = 0; // count = 1
    header[6] = static_cast<uint8_t>(width == 256 ? 0 : width);
    header[7] = static_cast<uint8_t>(height == 256 ? 0 : height);
    header[8] = 0;  // colorCount
    header[9] = 0;  // reserved
    header[10] = 1;
    header[11] = 0; // planes
    header[12] = 32;
    header[13] = 0; // bitCount
    const uint32_t pngSize = static_cast<uint32_t>(pngBytes.size());
    WriteLE32(header + 14, pngSize);
    WriteLE32(header + 18, 22);

    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    bool ok = WriteFile(file, header, sizeof(header), &written, nullptr) && written == sizeof(header);
    if (ok) {
        written = 0;
        ok = WriteFile(file, pngBytes.data(), pngSize, &written, nullptr) && written == pngSize;
    }
    CloseHandle(file);
    if (!ok) DeleteFileW(path.c_str());
    return ok;
}

HICON LoadHIconFromFile(const std::wstring& path, int size) {
    if (path.empty()) return nullptr;
    if (size <= 0) size = 32;
    if (size > 256) size = 256;

    const std::wstring ext = PathExtension(path);
    if (ext == L".ico") {
        HICON icon = reinterpret_cast<HICON>(LoadImageW(nullptr, path.c_str(), IMAGE_ICON, size, size, LR_LOADFROMFILE));
        if (icon) return icon;
        // 失败则回退到 WIC 解码（有些 ICO 或图片格式 LoadImage 不支持）。
    }

    SimpleImage image;
    if (!DecodeImageFileToBgra(path, &image)) return nullptr;
    std::vector<uint8_t> pixels;
    if (image.width != size || image.height != size) {
        pixels = ResizeBgra(image.bgra, image.width, image.height, size, size);
    } else {
        pixels = std::move(image.bgra);
    }
    return CreateHIconFromBgra(pixels, size, size);
}

bool ExtractExeIconToPng(const std::wstring& exePath, const std::wstring& pngPath, int size) {
    if (exePath.empty() || pngPath.empty()) return false;
    if (size <= 0) size = 32;
    if (size > 256) size = 256;

    HICON icon = nullptr;

    // 优先按目标尺寸提取最高质量图标（PrivateExtractIconsW 从 Win7 起存在于 user32 但未公开）。
    using PrivateExtractIconsFn = UINT(WINAPI*)(LPCWSTR, int, int, int, HICON*, UINT*, UINT, UINT);
    static PrivateExtractIconsFn privateExtract = []() -> PrivateExtractIconsFn {
        HMODULE user32 = GetModuleHandleW(L"user32.dll");
        if (!user32) return nullptr;
        return reinterpret_cast<PrivateExtractIconsFn>(
            reinterpret_cast<void*>(GetProcAddress(user32, "PrivateExtractIconsW")));
    }();
    if (privateExtract) {
        HICON h = nullptr;
        UINT id = 0;
        if (privateExtract(exePath.c_str(), 0, size, size, &h, &id, 1, 0) != 0 && h) icon = h;
    }
    if (!icon) {
        HICON large = nullptr;
        if (ExtractIconExW(exePath.c_str(), 0, &large, nullptr, 1) > 0 && large) icon = large;
    }
    if (!icon) {
        SHFILEINFOW sfi{};
        if (SHGetFileInfoW(exePath.c_str(), 0, &sfi, sizeof(sfi), SHGFI_ICON | SHGFI_LARGEICON) && sfi.hIcon) {
            icon = sfi.hIcon;
        }
    }
    if (!icon) return false;

    SimpleImage image;
    const bool ok = HIconToImage(icon, size, &image);
    DestroyIcon(icon);
    if (!ok) return false;
    return SaveBgraToPngFile(pngPath, image.width, image.height, image.bgra);
}

} // namespace krkr
