// KrkrSuite 内置 zlib 子集：zlib 流解压与压缩（RFC 1950/1951/1952），静态链接，无外部依赖。
#pragma once
#include <cstdint>
#include <cstddef>
#include <string>
#include <vector>

namespace zlite {

// 解压 zlib 流；maxOut 为输出字节上限（含）。成功返回 true。
bool InflateZlib(const uint8_t* src, size_t srcLen, std::vector<uint8_t>& out, size_t maxOut, std::string* error = nullptr);
// 压缩为 zlib 流；level 0（仅存储）~ 9（默认 6）。
bool DeflateZlib(const uint8_t* src, size_t srcLen, std::vector<uint8_t>& out, int level = 6, std::string* error = nullptr);
// 标准 Adler-32 校验（初值 1）。
uint32_t Adler32(const uint8_t* data, size_t len, uint32_t seed = 1);

} // namespace zlite
