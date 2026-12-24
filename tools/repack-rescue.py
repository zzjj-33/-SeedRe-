"""Refresh only the version marker and cleanup executable in a release initramfs.

All other product files must match their source. For any rescue script or base
image change, use the normal (REUSE_RESCUE=0) full Linux rebuild instead.
"""
import gzip
import os
import runpy
import tempfile
from pathlib import Path
from version import ROOT, read_macros

check = runpy.run_path(str(ROOT / "tools/check-shell.py"))
required = check["INITRAMFS_MEMBERS"]
marker = check["VERSION_MEMBER"]
helper = "zj-restore-boot.exe"


def rewrite(blob, updates):
    result = bytearray()
    pos = 0
    seen = set()
    while True:
        start = pos
        h = blob[pos:pos+110]
        if len(h) != 110 or h[:6] != b"070701":
            raise ValueError(f"expected a newc record at {pos}")
        n, size = int(h[94:102], 16), int(h[54:62], 16)
        pos += 110
        if n < 2 or pos+n > len(blob) or blob[pos+n-1] or b"\0" in blob[pos:pos+n-1]:
            raise ValueError("bad member name")
        name = blob[pos:pos+n-1].decode("utf-8")
        if name in seen:
            raise ValueError(f"duplicate record {name}")
        seen.add(name)
        data = (pos+n+3) & ~3
        pos = (data+size+3) & ~3
        if pos > len(blob):
            raise ValueError("truncated record")
        raw = blob[data:data+size]
        if name in required and name not in updates:
            src = (ROOT / required[name]).read_bytes()
            normalize = bytes if name in check["BINARY_MEMBERS"] else check["_normalize"]
            if normalize(raw) != normalize(src):
                raise ValueError(f"{name} changed, full rebuild required")
        if name in updates:
            if int(h[14:22], 16) & 0o170000 != 0o100000:
                raise ValueError(f"{name} must be regular")
            content = updates[name]
            result.extend(h[:54] + f"{len(content):08x}".encode() + blob[start+62:data])
            result.extend(content)
            result.extend(b"\0" * (-len(result) % 4))
        else:
            result.extend(blob[start:pos])
        if name == "TRAILER!!!":
            if size or any(blob[pos:]):
                raise ValueError("invalid trailer or appended archive")
            result.extend(b"\0" * (-len(result) % 512))
            break
    missing = (set(required) | {marker}) - seen
    if missing:
        raise ValueError(f"missing records {missing}")
    return result


def main():
    path = ROOT / check["INITRAMFS_PATH"]
    updates = {marker: (read_macros()["SEEDRECOVER_VERSION"] + "\n").encode(),
               helper: (ROOT / required[helper]).read_bytes()}
    data = rewrite(gzip.decompress(path.read_bytes()), updates)
    with tempfile.NamedTemporaryFile(dir=path.parent, delete=False) as fp:
        tmp = Path(fp.name)
    try:
        tmp.write_bytes(gzip.compress(data, compresslevel=9, mtime=0))
        if gzip.decompress(tmp.read_bytes()) != data:
            raise ValueError("compression round trip failed")
        if rewrite(data, {}) != data or any(check["_cpio_members"](tmp)[k] != v for k,v in updates.items()):
            raise ValueError("archive verification failed")
        os.replace(tmp, path)
    finally:
        tmp.unlink(missing_ok=True)
    print("Verified release initramfs and refreshed version / cleanup helper.")


if __name__ == "__main__":
    main()
