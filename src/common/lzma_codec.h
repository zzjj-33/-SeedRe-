#pragma once
#include <cstddef>
#include <vector>

namespace seedrecover { namespace lzma {
// ZJF4: 5 property bytes + LZMA1 stream WITH end marker. Size lives in entry header.
// Bounded to the existing portable entry limit; no OS compression API required.
constexpr size_t kMaxRaw = 268435456;
bool Compress(const std::vector<unsigned char>& src, std::vector<unsigned char>& dst);
bool Decompress(const unsigned char* src, size_t stored, size_t raw,
                std::vector<unsigned char>& dst);
} }
