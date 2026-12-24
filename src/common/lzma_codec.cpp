#include "lzma_codec.h"
#include "../../third_party/lzma-sdk/C/LzmaEnc.h"
#include "../../third_party/lzma-sdk/C/LzmaDec.h"
#include <cstdlib>
#include <new>

namespace seedrecover { namespace lzma {
namespace {
constexpr UInt32 kDictionary = 1u << 23; // 8MiB, ~100MiB encoder workspace on x86
void* Allocate(ISzAllocPtr, size_t size) { return std::malloc(size); }
void Free(ISzAllocPtr, void* p) { std::free(p); }
const ISzAlloc kAllocator = {Allocate, Free};
}
bool Compress(const std::vector<unsigned char>& src, std::vector<unsigned char>& dst) {
    dst.clear();
    if (src.size() <= LZMA_PROPS_SIZE + 1 || src.size() > kMaxRaw) return false;
    try {
        // A result that is not smaller is stored raw; never allocate an unbounded bound.
        dst.resize(src.size()-1);
        SizeT size = dst.size()-LZMA_PROPS_SIZE, propsSize = LZMA_PROPS_SIZE;
        CLzmaEncProps props; LzmaEncProps_Init(&props);
        props.level = 6; props.dictSize = kDictionary; props.reduceSize = src.size();
        props.lc = 3; props.lp = 0; props.pb = 2; props.numThreads = 1;
        const auto result = LzmaEncode(dst.data()+LZMA_PROPS_SIZE, &size,
            src.data(), src.size(), &props, dst.data(), &propsSize, 1,
            nullptr, &kAllocator, &kAllocator);
        if (result == SZ_OK && propsSize == LZMA_PROPS_SIZE) {
            dst.resize(size+LZMA_PROPS_SIZE); return true;
        }
    } catch (const std::bad_alloc&) { }
    dst.clear(); return false;
}
bool Decompress(const unsigned char* src, size_t stored, size_t raw,
                std::vector<unsigned char>& dst) {
    dst.clear();
    if (!src || stored <= LZMA_PROPS_SIZE || stored > kMaxRaw || !raw || raw > kMaxRaw)
        return false;
    CLzmaProps props{};
    // Enforce the producer's property budget before allocating probability tables.
    if (LzmaProps_Decode(&props, src, LZMA_PROPS_SIZE) != SZ_OK ||
        props.dicSize > kDictionary || props.lc + props.lp > 4) return false;
    try {
        dst.resize(raw);
        SizeT output = raw, input = stored-LZMA_PROPS_SIZE;
        ELzmaStatus status = LZMA_STATUS_NOT_SPECIFIED;
        const auto result = LzmaDecode(dst.data(), &output, src+LZMA_PROPS_SIZE,
            &input, src, LZMA_PROPS_SIZE, LZMA_FINISH_END, &status, &kAllocator);
        if (result == SZ_OK && output == raw && input == stored-LZMA_PROPS_SIZE &&
            status == LZMA_STATUS_FINISHED_WITH_MARK) return true;
    } catch (const std::bad_alloc&) { }
    dst.clear(); return false;
}
} }
