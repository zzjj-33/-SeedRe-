# LZMA SDK C subset (26.06)

Source: https://www.7-zip.org/sdk.html (2026-11-06 release).
Archive: https://github.com/ip7z/7zip/releases/download/26.06/lzma2606.7z
Archive SHA256: `1d9da340870b12712e9068be178a4436fbad785486b62aed6e2aa88ea1e3bb65`.

Unmodified C LZMA1 encoder/decoder + single-thread match finder + CPU support.
No 7-Zip UI, archive engine, SFX, DLL or executable is imported.
Build uses `Z7_ST` and `Z7_LZMA_SIZE_OPT`, portable C implementations, no assembly.
SysRecover's bounded wrapper and ZJF4 container are in `src/common/lzma_codec.*`.

License: public domain by Igor Pavlov. Full upstream grant and usage documentation
are preserved in `DOC/lzma-sdk.txt` (LICENSE section) and `DOC/lzma.txt`.
Anyone may copy, modify, publish, use, compile, sell or distribute for any purpose.
