"""Read the two NTFS $Volume flags on a *closed B-lab image*. Never a mount or write gate."""
import argparse
import json
import os
from pathlib import Path
import re
import stat
import struct


ROOT = Path(__file__).resolve().parents[2]
SECTOR, CLUSTER, RECORD = 512, 4096, 1024
C_START, C_SECTORS = 133120, 391168
IMAGE_SIZE = (C_START + C_SECTORS) * SECTOR
IMAGES = ("prepared.raw", "final-point2.raw", "no-host-double-cut.raw",
          "current-on-old-ntfs.raw", "post-dirty.raw")


def require(condition, message):
    if not condition:
        raise ValueError(message)


def volume_flags(raw):
    """Decode one in-use, base $Volume record, applying USA fixups to a private copy."""
    require(len(raw) == RECORD and raw[:4] == b"FILE", "invalid FILE record")
    usa, count = struct.unpack_from("<HH", raw, 4)
    pos, flags, used, allocated = struct.unpack_from("<HHII", raw, 20)
    require(raw[32:40] == bytes(8) and struct.unpack_from("<I", raw, 44)[0] == 3
            and flags == 1, "not the in-use base record #3")
    require(allocated == RECORD and pos % 8 == used % 8 == 0
            and pos + 8 <= used <= RECORD, "invalid FILE bounds")
    require(count == 3 and usa >= 48 and usa % 2 == 0
            and usa + 2 * count <= min(pos, SECTOR - 2), "invalid update sequence array")
    stamp = raw[usa:usa + 2]
    require(stamp not in (b"\x00\x00", b"\xff\xff"), "invalid update sequence number")
    rec = bytearray(raw)
    for i in range(1, count):
        end = i * SECTOR
        require(rec[end - 2:end] == stamp, f"torn FILE sector {i}")
        rec[end - 2:end] = raw[usa + 2*i:usa + 2*i + 2]

    result = None
    while pos + 8 <= used:
        kind, size = struct.unpack_from("<II", rec, pos)
        if kind == 0xffffffff:
            require(pos + 8 == used and result is not None, "missing information or premature end")
            return result
        require(size >= 24 and size % 8 == 0 and pos + size <= used, "invalid attribute size")
        # This tiny fixture has no named/nonresident attributes or external attribute list
        # in record #3. Do not claim uniqueness if following extensions would be necessary.
        require(kind in (0x10, 0x30, 0x50, 0x60, 0x70, 0x80)
                and rec[pos + 8:pos + 10] == bytes(2)
                and rec[pos + 12:pos + 14] == bytes(2), "unsupported $Volume attribute")
        length, offset = struct.unpack_from("<IH", rec, pos + 16)
        require(24 <= offset and offset % 8 == 0 and offset + length <= size,
                "invalid resident value bounds")
        if kind == 0x70:
            require(result is None and length == 12, "duplicate or invalid VOLUME_INFORMATION")
            major, minor, result = struct.unpack_from("<BBH", rec, pos + offset + 8)
            require((major, minor) == (3, 1), "unsupported NTFS version")
        pos += size
    raise ValueError("missing attribute end")


def classify(primary, mirror):
    if primary != mirror:
        return "copies-disagree"
    return {0: "dirty-bit-clear", 1: "dirty-bit-set"}.get(primary, "other-volume-flags")


def record_offsets(boot):
    """Both #3 records fit in the first cluster of their respective MFT streams."""
    require(len(boot) == SECTOR and boot[3:11] == b"NTFS    " and boot[-2:] == b"\x55\xaa",
            "not an NTFS boot sector")
    sectors, mft, mirror, encoding = struct.unpack_from("<QQQb", boot, 40)
    require(struct.unpack_from("<HB", boot, 11) == (SECTOR, CLUSTER // SECTOR)
            and struct.unpack_from("<I", boot, 28)[0] == C_START
            and sectors == C_SECTORS - 1 and encoding == -10, "unsupported fixture geometry")
    require(mft != mirror and all(0 < n and (n + 1)*CLUSTER <= sectors*SECTOR
                                  for n in (mft, mirror)), "aliased or out-of-volume MFT")
    return tuple(C_START * SECTOR + n * CLUSTER + 3 * RECORD for n in (mft, mirror))


def check_mbr(mbr, signature):
    require(len(mbr) == SECTOR and mbr[-2:] == b"\x55\xaa"
            and len(signature) == 4 and signature != bytes(4) and mbr[440:444] == signature,
            "wrong MBR identity")
    for pos, active, kind, start, length in ((446, 0x80, 0x0c, 2048, 131072),
                                              (462, 0, 0x07, C_START, C_SECTORS)):
        require((mbr[pos], mbr[pos + 4]) == (active, kind)
                and struct.unpack_from("<II", mbr, pos + 8) == (start, length),
                "wrong B fixture partition layout")
    require(mbr[478:510] == bytes(32), "unexpected extra partition")


def inspect_stream(src, signature):
    src.seek(0)
    check_mbr(src.read(SECTOR), signature)
    src.seek(C_START * SECTOR)
    offsets = record_offsets(src.read(SECTOR))
    flags, errors = {}, {}
    for label, offset in zip(("primary", "mirror"), offsets):
        try:
            src.seek(offset)
            flags[label] = volume_flags(src.read(RECORD))
        except (ValueError, OSError) as exc:
            flags[label] = None
            errors[label] = str(exc)
    return dict(state="indeterminate" if errors else classify(flags["primary"], flags["mirror"]),
                primary_flags=flags["primary"], mirror_flags=flags["mirror"], errors=errors)


def probe(run, image, mbr_bytes):
    require(re.fullmatch(r"vm-[0-9a-f]{12}", run) and image in IMAGES, "not a lab image ID/name")
    require(re.fullmatch(r"[0-9a-fA-F]{8}", mbr_bytes) and mbr_bytes != "00000000",
            "supply the expected four MBR bytes from the original fixture")
    path = ROOT
    for part in ("temp", "bench", "restorepoint-lab", run, image):
        path = path / part
        entry = path.lstat()
        require(not stat.S_ISLNK(entry.st_mode)
                and not (getattr(entry, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT),
                "redirected fixture path")
    require(stat.S_ISREG(entry.st_mode) and entry.st_size == IMAGE_SIZE, "not a 256 MiB RAW file")
    with path.open("rb") as src:
        opened = os.fstat(src.fileno())
        require(stat.S_ISREG(opened.st_mode) and opened.st_size == IMAGE_SIZE
                and os.path.samestat(entry, opened), "fixture changed before open")
        result = inspect_stream(src, bytes.fromhex(mbr_bytes))
    return dict(run=run, image=image, mbr_signature_bytes=mbr_bytes.lower(), **result)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("run")
    parser.add_argument("image", choices=IMAGES)
    parser.add_argument("--mbr-bytes", required=True, help="on-disk byte order, from pre-fault evidence")
    args = parser.parse_args(argv)
    try:
        result = probe(args.run, args.image, args.mbr_bytes)
    except (OSError, ValueError) as exc:
        result = dict(state="indeterminate", error=str(exc))
    print(json.dumps(result))
    # Success means the narrow observation was determinate, never 'safe to write'.
    return 0 if result["state"] in ("dirty-bit-clear", "dirty-bit-set") else 1


if __name__ == "__main__":
    raise SystemExit(main())
