// 最小 PE 依赖/版本信息读取。
#include "pe.h"

#include <winver.h>
#include <cstring>
#include <set>
#include <utility>

namespace krkr {
namespace {

uint16_t PeU16(const uint8_t* p) {
    uint16_t v = 0;
    std::memcpy(&v, p, sizeof(v));
    return v;
}

uint32_t PeU32(const uint8_t* p) {
    uint32_t v = 0;
    std::memcpy(&v, p, sizeof(v));
    return v;
}

bool SetErr(std::wstring* error, const std::wstring& message) {
    if (error) *error = message;
    return false;
}

struct PeSection {
    uint32_t virtualAddress = 0;
    uint32_t virtualSize = 0;
    uint32_t rawPointer = 0;
    uint32_t rawSize = 0;
};

// 只读映射的 PE 文件；所有访问都先做边界与节表转换检查。
class PeFile {
public:
    PeFile() = default;
    ~PeFile() { Close(); }
    PeFile(const PeFile&) = delete;
    PeFile& operator=(const PeFile&) = delete;

    bool Open(const std::wstring& path, std::wstring* error) {
        file_ = CreateFileW(path.c_str(), GENERIC_READ,
                            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file_ == INVALID_HANDLE_VALUE) {
            const DWORD e = GetLastError();
            return SetErr(error, Format(L"无法打开文件：%s（Win32 错误 %lu）", path.c_str(),
                                        static_cast<unsigned long>(e)));
        }
        LARGE_INTEGER li{};
        if (!GetFileSizeEx(file_, &li) || li.QuadPart < 0) {
            return SetErr(error, Format(L"无法获取文件大小：%s", path.c_str()));
        }
        size_ = static_cast<uint64_t>(li.QuadPart);
        if (size_ < 64) {
            return SetErr(error, Format(L"文件太小，不是有效的 PE 文件：%s", path.c_str()));
        }
        mapping_ = CreateFileMappingW(file_, nullptr, PAGE_READONLY, 0, 0, nullptr);
        if (!mapping_) {
            const DWORD e = GetLastError();
            return SetErr(error, Format(L"无法映射文件：%s（Win32 错误 %lu）", path.c_str(),
                                        static_cast<unsigned long>(e)));
        }
        data_ = static_cast<const uint8_t*>(MapViewOfFile(mapping_, FILE_MAP_READ, 0, 0, 0));
        if (!data_) {
            const DWORD e = GetLastError();
            return SetErr(error, Format(L"无法读取文件内容：%s（Win32 错误 %lu）", path.c_str(),
                                        static_cast<unsigned long>(e)));
        }
        return Parse(path, error);
    }

    bool is64() const { return is64_; }
    uint32_t machine() const { return machine_; }

    bool RvaToOffset(uint64_t rva, uint64_t need, uint64_t* offset) const {
        if (!offset) return false;
        if (need > size_) return false;
        if (rva >= size_) return false;
        if (rva < sizeOfHeaders_) {
            const uint64_t limit = std::min<uint64_t>(sizeOfHeaders_, size_);
            if (need <= limit && rva <= limit - need) {
                *offset = rva;
                return true;
            }
            return false;
        }
        for (const PeSection& s : sections_) {
            const uint64_t span = std::max<uint64_t>(s.virtualSize, s.rawSize);
            if (span == 0) continue;
            if (rva < s.virtualAddress) continue;
            const uint64_t delta = rva - s.virtualAddress;
            if (delta >= span) continue;
            if (delta > s.rawSize || need > s.rawSize - delta) return false;
            const uint64_t off = static_cast<uint64_t>(s.rawPointer) + delta;
            if (off > size_ || need > size_ - off) return false;
            *offset = off;
            return true;
        }
        return false;
    }

    // 读取以 NUL 结尾的 ASCII 名称并转为宽字符串。
    bool ReadStringAtRva(uint64_t rva, std::wstring* out, const std::wstring& path,
                         std::wstring* error) const {
        out->clear();
        for (uint32_t i = 0; i < 512; ++i) {
            uint64_t off = 0;
            if (!RvaToOffset(rva + i, 1, &off)) {
                return SetErr(error, Format(L"PE 名称字符串越界或未终止：%s", path.c_str()));
            }
            const uint8_t c = data_[off];
            if (c == 0) return true;
            out->push_back(static_cast<wchar_t>(c));
        }
        return SetErr(error, Format(L"PE 名称字符串过长：%s", path.c_str()));
    }

    bool ReadImports(std::vector<std::wstring>* imports, const std::wstring& path,
                     std::wstring* error) const {
        if (numDirs_ <= 1 || dirRva_[1] == 0) return true;
        const uint64_t base = dirRva_[1];
        std::set<std::wstring> seen;
        for (uint32_t i = 0; i < 4096; ++i) {
            uint64_t off = 0;
            if (!RvaToOffset(base + static_cast<uint64_t>(i) * 20, 20, &off)) {
                return SetErr(error, Format(L"PE 导入表目录无效或未正确结束：%s", path.c_str()));
            }
            const uint8_t* d = data_ + off;
            bool allZero = true;
            for (int k = 0; k < 20; ++k) {
                if (d[k] != 0) {
                    allZero = false;
                    break;
                }
            }
            if (allZero) return true;
            const uint32_t nameRva = PeU32(d + 12);
            if (nameRva == 0) {
                return SetErr(error, Format(L"PE 导入表条目缺少 DLL 名称：%s", path.c_str()));
            }
            std::wstring name;
            if (!ReadStringAtRva(nameRva, &name, path, error)) return false;
            if (name.empty()) {
                return SetErr(error, Format(L"PE 导入表条目 DLL 名称为空：%s", path.c_str()));
            }
            if (seen.insert(ToLower(name)).second) {
                if (imports->size() >= 4096) {
                    return SetErr(error, Format(L"PE 导入 DLL 数量超过上限 4096：%s", path.c_str()));
                }
                imports->push_back(name);
            }
        }
        return SetErr(error, Format(L"PE 导入表目录无效或未正确结束：%s", path.c_str()));
    }

    bool ReadDelayImports(std::vector<std::wstring>* delayImports, const std::wstring& path,
                          std::wstring* error) const {
        if (numDirs_ <= 13 || dirRva_[13] == 0) return true;
        const uint64_t base = dirRva_[13];
        std::set<std::wstring> seen;
        for (uint32_t i = 0; i < 4096; ++i) {
            uint64_t off = 0;
            if (!RvaToOffset(base + static_cast<uint64_t>(i) * 32, 32, &off)) {
                return SetErr(error, Format(L"PE 延迟导入表目录无效或未正确结束：%s", path.c_str()));
            }
            const uint8_t* d = data_ + off;
            bool allZero = true;
            for (int k = 0; k < 32; ++k) {
                if (d[k] != 0) {
                    allZero = false;
                    break;
                }
            }
            if (allZero) return true;
            const uint32_t attrs = PeU32(d + 0);
            const uint32_t nameField = PeU32(d + 4);
            uint64_t nameRva = 0;
            if ((attrs & 1u) != 0) {
                // 新式（RVA）描述符。
                nameRva = nameField;
            } else {
                // 旧式（VA）描述符：减去 ImageBase 得到 RVA。
                if (static_cast<uint64_t>(nameField) < imageBase_) {
                    return SetErr(error, Format(L"PE 延迟导入表 VA 无效：%s", path.c_str()));
                }
                nameRva = static_cast<uint64_t>(nameField) - imageBase_;
            }
            if (nameRva == 0 || nameRva > 0xFFFFFFFFull) {
                return SetErr(error, Format(L"PE 延迟导入表条目缺少 DLL 名称：%s", path.c_str()));
            }
            std::wstring name;
            if (!ReadStringAtRva(nameRva, &name, path, error)) return false;
            if (name.empty()) {
                return SetErr(error, Format(L"PE 延迟导入表条目 DLL 名称为空：%s", path.c_str()));
            }
            if (seen.insert(ToLower(name)).second) {
                if (delayImports->size() >= 4096) {
                    return SetErr(error, Format(L"PE 延迟导入 DLL 数量超过上限 4096：%s", path.c_str()));
                }
                delayImports->push_back(name);
            }
        }
        return SetErr(error, Format(L"PE 延迟导入表目录无效或未正确结束：%s", path.c_str()));
    }

private:
    bool Parse(const std::wstring& path, std::wstring* error) {
        if (PeU16(data_) != 0x5A4D) {
            return SetErr(error, Format(L"不是有效的 PE 文件（缺少 MZ 头）：%s", path.c_str()));
        }
        const int32_t lfanew = static_cast<int32_t>(PeU32(data_ + 0x3C));
        if (lfanew < 0) {
            return SetErr(error, Format(L"PE 文件头偏移无效：%s", path.c_str()));
        }
        const uint64_t nt = static_cast<uint64_t>(static_cast<uint32_t>(lfanew));
        if (nt + 24 > size_) {
            return SetErr(error, Format(L"PE 头超出文件范围：%s", path.c_str()));
        }
        if (PeU32(data_ + nt) != 0x00004550) {
            return SetErr(error, Format(L"不是有效的 PE 文件（缺少 PE 签名）：%s", path.c_str()));
        }
        const uint8_t* coff = data_ + nt + 4;
        machine_ = PeU16(coff + 0);
        const uint16_t numberOfSections = PeU16(coff + 2);
        const uint16_t sizeOfOptional = PeU16(coff + 16);
        switch (machine_) {
            case 0x014C: // x86
            case 0x8664: // x64
            case 0xAA64: // arm64
            case 0x01C0: // arm
            case 0x01C4: // armnt
            case 0x0200: // ia64
                break;
            default:
                return SetErr(error, Format(L"不支持的 PE 机器类型：0x%04X（%s）",
                                            static_cast<unsigned>(machine_), path.c_str()));
        }
        if (sizeOfOptional < 2) {
            return SetErr(error, Format(L"PE 可选头无效：%s", path.c_str()));
        }
        const uint64_t opt = nt + 24;
        if (opt + sizeOfOptional > size_) {
            return SetErr(error, Format(L"PE 可选头超出文件范围：%s", path.c_str()));
        }
        const uint8_t* optp = data_ + opt;
        const uint16_t magic = PeU16(optp);
        if (magic == 0x010B) {
            is64_ = false;
        } else if (magic == 0x020B) {
            is64_ = true;
        } else {
            return SetErr(error, Format(L"不支持的 PE 可选头魔数：0x%04X（%s）",
                                        static_cast<unsigned>(magic), path.c_str()));
        }
        const bool machine64 = (machine_ == 0x8664 || machine_ == 0xAA64 || machine_ == 0x0200);
        if (machine64 != is64_) {
            return SetErr(error, Format(L"PE 机器类型与可选头位数不一致：%s", path.c_str()));
        }
        const uint32_t fixedOptionalSize = is64_ ? 112u : 96u;
        if (sizeOfOptional < fixedOptionalSize) {
            return SetErr(error, Format(L"PE 可选头过小：%s", path.c_str()));
        }
        sizeOfHeaders_ = PeU32(optp + 60);
        if (is64_) {
            imageBase_ = static_cast<uint64_t>(PeU32(optp + 24)) |
                         (static_cast<uint64_t>(PeU32(optp + 28)) << 32);
        } else {
            imageBase_ = PeU32(optp + 28);
        }
        numDirs_ = PeU32(optp + (is64_ ? 108 : 92));
        if (numDirs_ > 16) {
            return SetErr(error, Format(L"PE 数据目录数量异常：%u（%s）",
                                        static_cast<unsigned>(numDirs_), path.c_str()));
        }
        const uint32_t ddOffset = is64_ ? 112u : 96u;
        if (static_cast<uint64_t>(ddOffset) + static_cast<uint64_t>(numDirs_) * 8 >
            static_cast<uint64_t>(sizeOfOptional)) {
            return SetErr(error, Format(L"PE 数据目录超出可选头范围：%s", path.c_str()));
        }
        for (uint32_t i = 0; i < numDirs_; ++i) {
            dirRva_[i] = PeU32(optp + ddOffset + i * 8);
            dirSize_[i] = PeU32(optp + ddOffset + i * 8 + 4);
        }
        if (numberOfSections == 0) {
            return SetErr(error, Format(L"PE 文件没有节表：%s", path.c_str()));
        }
        if (numberOfSections > 96) {
            return SetErr(error, Format(L"PE 节表数量异常：%u（%s）",
                                        static_cast<unsigned>(numberOfSections), path.c_str()));
        }
        const uint64_t secTable = opt + sizeOfOptional;
        if (secTable + static_cast<uint64_t>(numberOfSections) * 40 > size_) {
            return SetErr(error, Format(L"PE 节表超出文件范围：%s", path.c_str()));
        }
        sections_.reserve(numberOfSections);
        for (uint16_t i = 0; i < numberOfSections; ++i) {
            const uint8_t* s = data_ + secTable + static_cast<uint64_t>(i) * 40;
            PeSection sec;
            sec.virtualSize = PeU32(s + 8);
            sec.virtualAddress = PeU32(s + 12);
            sec.rawSize = PeU32(s + 16);
            sec.rawPointer = PeU32(s + 20);
            if (sec.rawSize > 0) {
                if (static_cast<uint64_t>(sec.rawPointer) > size_ ||
                    static_cast<uint64_t>(sec.rawSize) > size_ - sec.rawPointer) {
                    return SetErr(error, Format(L"PE 节原始数据超出文件范围：%s", path.c_str()));
                }
            }
            sections_.push_back(sec);
        }
        return true;
    }

    void Close() {
        if (data_) {
            UnmapViewOfFile(data_);
            data_ = nullptr;
        }
        if (mapping_) {
            CloseHandle(mapping_);
            mapping_ = nullptr;
        }
        if (file_ != INVALID_HANDLE_VALUE) {
            CloseHandle(file_);
            file_ = INVALID_HANDLE_VALUE;
        }
    }

    HANDLE file_ = INVALID_HANDLE_VALUE;
    HANDLE mapping_ = nullptr;
    const uint8_t* data_ = nullptr;
    uint64_t size_ = 0;

    uint32_t machine_ = 0;
    bool is64_ = false;
    uint32_t sizeOfHeaders_ = 0;
    uint64_t imageBase_ = 0;
    uint32_t numDirs_ = 0;
    uint32_t dirRva_[16] = {};
    uint32_t dirSize_[16] = {};
    std::vector<PeSection> sections_;
};

class VersionFile {
public:
    bool Load(const std::wstring& path) {
        buffer_.clear();
        pairs_.clear();
        DWORD handle = 0;
        const DWORD size = GetFileVersionInfoSizeW(path.c_str(), &handle);
        if (size == 0) return false;
        buffer_.resize(size);
        if (!GetFileVersionInfoW(path.c_str(), 0, size, buffer_.data())) {
            buffer_.clear();
            return false;
        }
        void* p = nullptr;
        UINT len = 0;
        if (VerQueryValueW(buffer_.data(), L"\\VarFileInfo\\Translation", &p, &len) && p &&
            len >= 4) {
            const WORD* w = static_cast<const WORD*>(p);
            const size_t n = std::min<size_t>(len / 4, 32);
            for (size_t i = 0; i < n; ++i) {
                pairs_.emplace_back(w[i * 2], w[i * 2 + 1]);
            }
        }
        if (pairs_.empty()) {
            pairs_.emplace_back(static_cast<WORD>(0x0409), static_cast<WORD>(0x04B0));
            pairs_.emplace_back(static_cast<WORD>(0x04B0), static_cast<WORD>(0x0409));
            pairs_.emplace_back(static_cast<WORD>(0x0409), static_cast<WORD>(0x04E4));
        }
        return true;
    }

    std::wstring QueryString(const std::wstring& key) const {
        if (buffer_.empty()) return std::wstring();
        for (const auto& lc : pairs_) {
            const std::wstring sub = Format(L"\\StringFileInfo\\%04x%04x\\%s",
                                            static_cast<unsigned>(lc.first),
                                            static_cast<unsigned>(lc.second), key.c_str());
            void* p = nullptr;
            UINT len = 0;
            if (VerQueryValueW(buffer_.data(), sub.c_str(), &p, &len) && p && len > 0) {
                const wchar_t* s = static_cast<const wchar_t*>(p);
                const std::wstring value = Trim(std::wstring(s));
                if (!value.empty()) return value;
            }
        }
        return std::wstring();
    }

    std::wstring FixedFileVersion() const {
        if (buffer_.empty()) return std::wstring();
        void* p = nullptr;
        UINT len = 0;
        if (VerQueryValueW(buffer_.data(), L"\\", &p, &len) && p &&
            len >= sizeof(VS_FIXEDFILEINFO)) {
            VS_FIXEDFILEINFO info{};
            std::memcpy(&info, p, sizeof(info));
            if (info.dwSignature == 0xFEEF04BD) {
                return Format(L"%u.%u.%u.%u", static_cast<unsigned>(HIWORD(info.dwFileVersionMS)),
                              static_cast<unsigned>(LOWORD(info.dwFileVersionMS)),
                              static_cast<unsigned>(HIWORD(info.dwFileVersionLS)),
                              static_cast<unsigned>(LOWORD(info.dwFileVersionLS)));
            }
        }
        return std::wstring();
    }

private:
    std::vector<uint8_t> buffer_;
    std::vector<std::pair<WORD, WORD>> pairs_;
};

} // namespace

bool ReadPeInfo(const std::wstring& path, PeInfo* out, std::wstring* error) {
    if (error) error->clear();
    if (out) *out = PeInfo();
    PeFile pe;
    std::wstring err;
    if (!pe.Open(path, &err)) {
        if (error) *error = err;
        return false;
    }
    PeInfo info;
    info.valid = true;
    info.is64 = pe.is64();
    info.machine = pe.machine();
    if (!pe.ReadImports(&info.imports, path, &err)) {
        if (error) *error = err;
        return false;
    }
    if (!pe.ReadDelayImports(&info.delayImports, path, &err)) {
        if (error) *error = err;
        return false;
    }
    VersionFile vf;
    if (vf.Load(path)) {
        info.fileDescription = vf.QueryString(L"FileDescription");
        info.productName = vf.QueryString(L"ProductName");
        info.fileVersion = vf.QueryString(L"FileVersion");
        info.originalFilename = vf.QueryString(L"OriginalFilename");
        if (info.fileVersion.empty()) info.fileVersion = vf.FixedFileVersion();
    }
    if (out) *out = info;
    return true;
}

std::vector<std::wstring> ReadPeImports(const std::wstring& path) {
    std::vector<std::wstring> result;
    PeInfo info;
    if (!ReadPeInfo(path, &info, nullptr)) return result;
    std::set<std::wstring> seen;
    for (const auto& name : info.imports) {
        if (seen.insert(ToLower(name)).second) result.push_back(name);
    }
    for (const auto& name : info.delayImports) {
        if (seen.insert(ToLower(name)).second) result.push_back(name);
    }
    return result;
}

bool ReadPeVersionString(const std::wstring& path, const std::wstring& key,
                         std::wstring* out) {
    if (out) out->clear();
    VersionFile vf;
    if (!vf.Load(path)) return false;
    const std::wstring value = vf.QueryString(key);
    if (out) *out = value;
    return !value.empty();
}

} // namespace krkr
