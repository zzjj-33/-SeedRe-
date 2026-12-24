#pragma once
// Legacy portable compression: ZJF3 = LZNT1 (Win7), ZJF2 = XPRESS-Huffman.
// Rtl* are resolved dynamically; the legacy Ex path is not a Win7 requirement.
//
// 用途：单文件容器的载荷压缩；格式码由条目 magic 明确区分。
// 注意：这几个 Rtl* 在 ntifs.h 里声明，但 ntdll 一直导出；动态取地址比链接
// import lib 稳（不同 mingw 版本的导入库不一定带）。
#include <windows.h>

#include <cstddef>
#include <vector>

namespace seedrecover {
namespace xpress {

// Retained for reading ZJF3/LZNT1 and ZJF2/XPRESS-Huffman; new writer uses ZJF4.
const USHORT kFormat = 2;
const USHORT kLegacyFormat = 4;

typedef LONG(WINAPI* FnGetWorkSpace)(USHORT, PULONG, PULONG);
typedef LONG(WINAPI* FnCompress)(USHORT, PUCHAR, ULONG, PUCHAR, ULONG, ULONG,
                                 PULONG, PVOID);
typedef LONG(WINAPI* FnDecompress)(USHORT, PUCHAR, ULONG, PUCHAR, ULONG,
                                   PULONG);
typedef LONG(WINAPI* FnDecompressEx)(USHORT, PUCHAR, ULONG, PUCHAR, ULONG,
                                     PULONG, PVOID);

inline HMODULE Ntdll() {
    static HMODULE h = GetModuleHandleW(L"ntdll.dll");
    return h;
}

// GetProcAddress 返回 FARPROC，直接转成具体函数指针会触发
// -Wcast-function-type（函数类型不兼容）。标准做法是先转 void* 再转目标类型——
// 不改变运行期行为，只是让编译器看清"这是动态取址"的意图。
template <typename Fn>
inline Fn LoadProc(HMODULE h, const char* name) {
    return reinterpret_cast<Fn>(reinterpret_cast<void*>(GetProcAddress(h, name)));
}

// 压缩；结果不比原文小 → 返回 false（调用方存原样）。
inline bool Compress(const std::vector<unsigned char>& src,
                     std::vector<unsigned char>& dst, USHORT format = kFormat) {
    dst.clear();
    if (src.empty()) return false;
    HMODULE h = Ntdll();
    auto fnWs = LoadProc<FnGetWorkSpace>(h, "RtlGetCompressionWorkSpaceSize");
    auto fnCo = LoadProc<FnCompress>(h, "RtlCompressBuffer");
    if (!fnWs || !fnCo) return false;
    ULONG wsC = 0, wsD = 0;
    if (fnWs(format, &wsC, &wsD) != 0) return false;
    // 最坏情况略大于输入；多给 1/8 + 4KB 足够
    dst.resize(src.size() + src.size() / 8 + 4096);
    std::vector<unsigned char> ws(wsC ? wsC : 1);
    ULONG final = 0;
    const LONG st = fnCo(format, (PUCHAR)src.data(), (ULONG)src.size(),
                         dst.data(), (ULONG)dst.size(), 4096, &final, ws.data());
    if (st != 0 || final == 0 || final >= src.size()) {
        dst.clear();
        return false;
    }
    dst.resize(final);
    return true;
}

// 解压到已知原始长度 rawLen。
// ⚠️ XPRESS_HUFF **不能用 RtlDecompressBuffer**（它对 HUFF 返回
// STATUS_INVALID_PARAMETER）——必须走 RtlDecompressBufferEx + workspace。
inline bool Decompress(const unsigned char* src, size_t srcLen, size_t rawLen,
                       std::vector<unsigned char>& dst, LONG* statusOut = nullptr,
                       USHORT format = kFormat) {
    dst.clear();
    if (rawLen == 0) return false;
    HMODULE h = Ntdll();
    auto fnWs = LoadProc<FnGetWorkSpace>(h, "RtlGetCompressionWorkSpaceSize");
    auto fnEx = LoadProc<FnDecompressEx>(h, "RtlDecompressBufferEx");
    auto fnDe = LoadProc<FnDecompress>(h, "RtlDecompressBuffer");
    ULONG wsC = 0, wsD = 0;
    if (fnWs) fnWs(format, &wsC, &wsD);
    dst.resize(rawLen);
    ULONG final = 0;
    LONG st = -1;
    if (fnEx) {
        std::vector<unsigned char> ws(wsD ? wsD : 1);
        st = fnEx(format, dst.data(), (ULONG)rawLen, (PUCHAR)src, (ULONG)srcLen,
                  &final, ws.data());
    }
    if ((st != 0 || final != rawLen) && fnDe) {
        final = 0;
        st = fnDe(format, dst.data(), (ULONG)rawLen, (PUCHAR)src, (ULONG)srcLen,
                  &final);
    }
    if (statusOut) *statusOut = st;
    if (st != 0 || final != rawLen) {
        dst.clear();
        return false;
    }
    return true;
}

}  // namespace xpress
}  // namespace seedrecover
