# SeedRecover WOF plugin build record

This directory contains the unmodified source of
`ntfs-3g-system-compression` 1.1 (GPL-2.0), used only to read Windows
Compact OS / WOF compressed files through ntfs-3g.

Upstream: https://github.com/ebiggers/ntfs-3g-system-compression
Release: https://github.com/ebiggers/ntfs-3g-system-compression/releases/tag/v1.1

The shipped binary is `bootfiles/ntfs-plugin-80000017.so` (x86_64 Linux musl,
statically linked C runtime, no DT_NEEDED entries), SHA-256:

    A49E54E4588428AFDFD2C72E8345B09703AFCCF332FBA660D6C4383D4402617B

Build (from this directory, with Zig 0.14.1 and Alpine v3.23 ntfs-3g-dev
headers installed in a private include directory):

    zig cc -target x86_64-linux-musl -shared -static -fPIC -O2 -std=gnu99 \
      -D_FILE_OFFSET_BITS=64 -DHAVE_CONFIG_H=1 \
      -I <ntfs-3g-dev>/usr/include -I src \
      -o ntfs-plugin-80000017.so \
      src/aligned_malloc.c src/decompress_common.c src/lzx_common.c \
      src/lzx_decompress.c src/plugin.c src/system_compression.c \
      src/xpress_decompress.c

`src/config.h` in the build directory is a minimal generated header (HAVE_*).
The binary is loaded from `/usr/lib/ntfs-3g/` by the rescue initramfs.
