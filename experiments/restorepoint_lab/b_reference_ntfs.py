"""B0 oracle for closed 64 MiB reference volumes. No mount, image writer or recovery authority."""
from dataclasses import dataclass
import hashlib
import struct
import subprocess

from b_volume_health import volume_flags

SECTOR, CLUSTER, RECORD = 512, 4096, 1024
SIZE = 64 * 1024**2
POOL_NAME = "VisiblePoints.bin"


def check(condition, message):
    if not condition:
        raise ValueError(message)


def sha(data):
    return hashlib.sha256(data).hexdigest()


@dataclass(frozen=True)
class FileMap:
    number: int
    sequence: int
    size: int
    runs: tuple  # (LCN, cluster count) in *logical file* order

    def clusters(self):
        return {n for start, count in self.runs for n in range(start, start + count)}


@dataclass(frozen=True)
class Pool:
    serial: str  # NTFS volume serial in on-disk byte order; not physical-disk identity
    file: FileMap


def allocated(bitmap, cluster):
    check(0 <= cluster < len(bitmap) * 8, "cluster outside allocation bitmap")
    return bool(bitmap[cluster // 8] & (1 << (cluster % 8)))


def decode_runs(data, total, capacity):
    """One ordinary, fully allocated unnamed stream. No sparse or continuation runs."""
    pos = lcn = used = 0
    runs = []
    while pos < len(data) and data[pos]:
        n, d = data[pos] & 15, data[pos] >> 4
        pos += 1
        check(1 <= n <= 8 and 1 <= d <= 8 and pos + n + d <= len(data), "bad or sparse run")
        count = int.from_bytes(data[pos:pos+n], "little")
        lcn += int.from_bytes(data[pos+n:pos+n+d], "little", signed=True)
        pos += n + d
        used += count
        check(count > 0 and 0 < lcn and lcn + count <= capacity and used <= total,
              "run outside stream or volume")
        runs.append((lcn, count))
    check(pos < len(data) and used == total and runs, "incomplete runlist")
    physical = sorted(runs)
    check(all(a + n <= b for (a, n), (b, _) in zip(physical, physical[1:])), "overlapping data runs")
    return tuple(runs)


def file_map(raw, inode, size, capacity):
    check(len(raw) == RECORD and raw[:4] == b"FILE", "missing FILE record")
    usa, count = struct.unpack_from("<HH", raw, 4)
    seq, links, pos, flags, used, reserved = struct.unpack_from("<HHHHII", raw, 16)
    check(flags == links == 1 and seq and raw[32:40] == bytes(8), "not a single-link live base file")
    check(used % 8 == pos % 8 == 0 and pos+8 <= used <= reserved == RECORD, "bad FILE bounds")
    # ntfs3 can create the shorter header (USA at 42). There the slot in the
    # independently resolved $MFT stream identifies the record, not bytes 44..47.
    check(usa == 42 or (usa >= 48 and struct.unpack_from("<I", raw, 44)[0] == inode),
          "FILE number mismatch")
    check(usa % 2 == 0 and count == 3 and usa+6 <= min(pos, SECTOR-2), "bad FILE fixups")
    record = bytearray(raw)
    for i in (1, 2):
        end = i * SECTOR
        check(raw[end-2:end] == raw[usa:usa+2] and raw[usa:usa+2] not in (bytes(2), b"\xff\xff"),
              "torn FILE record")
        record[end-2:end] = raw[usa+2*i:usa+2*i+2]
    found = None
    while pos+8 <= used:
        kind, length = struct.unpack_from("<II", record, pos)
        if kind == 0xffffffff:
            check(pos+8 == used and found is not None, "missing $DATA or premature attribute end")
            return FileMap(inode, seq, size, found)
        check(length >= 24 and length % 8 == 0 and pos+length <= used, "invalid attribute bounds")
        check(kind not in (0x20, 0xc0), "external attribute list or reparse point unsupported")
        if kind == 0x80:
            a = record[pos:pos+length]
            check(found is None and length >= 65 and a[8:10] == b"\x01\x00"
                  and a[12:14] == bytes(2), "not one plain nonresident unnamed $DATA")
            low, high, off, compression = struct.unpack_from("<QQHH", a, 16)
            space, logical, initialized = struct.unpack_from("<QQQ", a, 40)
            check(low == 0 and compression == 0 and 64 <= off < length
                  and space == (high+1)*CLUSTER and 0 < size == logical == initialized <= space,
                  "uninitialized, partial or inconsistent $DATA")
            found = decode_runs(a[off:], high+1, capacity)
        pos += length
    raise ValueError("missing FILE attribute terminator")


def inspect(image, wanted, seven):
    """Use 7-Zip to resolve names/metadata, then verify mappings against RAW bytes and $Bitmap."""
    def archive(*args):
        return subprocess.run([str(seven), *args[:1], "-tNTFS", "-bd", "-sccUTF-8", *args[1:]],
                              capture_output=True, check=True, timeout=60,
                              stdin=subprocess.DEVNULL).stdout

    disk = image.read_bytes()
    check(len(disk) == SIZE and disk[3:11] == b"NTFS    " and disk[510:512] == b"\x55\xaa"
          and struct.unpack_from("<HB", disk, 11) == (SECTOR, 8) and disk[64] == 246,
          "not the B0 data volume geometry")
    sectors = struct.unpack_from("<Q", disk, 40)[0]
    check(sectors == SIZE // SECTOR - 1 and any(disk[72:80]), "unsupported B0 volume bounds/serial")
    serial = disk[72:80].hex()
    listing = archive("l", "-slt", str(image)).decode("utf-8").replace("\r\n", "\n")
    entries = {}
    for block in listing.split("\n\n"):
        entry = dict(line.split(" = ", 1) for line in block.splitlines() if " = " in line)
        if "Folder" not in entry or entry.get("Deleted") == "+":
            continue
        name = entry["Path"]
        check(name not in entries, "ambiguous archive name: " + name)
        entries[name] = entry
    live_names = {n for n in entries if n != "[SYSTEM]" and not n.startswith("[SYSTEM]\\")}
    check(live_names == set(wanted), f"unexpected live directory: {sorted(live_names)}")

    def member(name, limit):
        e = entries.get(name, {})
        check(e.get("Folder") == "-" and 0 <= int(e.get("Size", "-1")) <= limit,
              "missing or oversized stream: " + name)
        data = archive("x", "-so", "-spd", str(image), name)
        check(len(data) == int(e["Size"]), "short stream: " + name)
        return data

    bitmap = member("[SYSTEM]\\$Bitmap", SIZE // CLUSTER // 8)
    mft = member("[SYSTEM]\\$MFT", 4*1024**2)
    mirror = member("[SYSTEM]\\$MFTMirr", 64*1024)
    check(len(bitmap) == SIZE // CLUSTER // 8, "wrong bitmap size")
    flags = tuple(volume_flags(records[3*RECORD:4*RECORD]) for records in (mft, mirror))
    check(flags == (0, 0), f"not a clean reference: volume flags {flags}")
    files, used = {}, set()
    for name, expected in wanted.items():
        e = entries[name]
        check(e.get("Deleted") == "-" and e.get("Alternate Stream") == "-"
              and not set(e.get("Attributes", "")) & set("HSL"), "not a visible ordinary file: " + name)
        check(member(name, len(expected)) == expected, "named content mismatch: " + name)
        inode = int(e["iNode"])
        check(16 <= inode < len(mft)//RECORD, "invalid user MFT slot")
        f = file_map(mft[inode*RECORD:(inode+1)*RECORD], inode, len(expected), sectors//8)
        clusters = f.clusters()
        check(not used & clusters and all(allocated(bitmap, n) for n in clusters),
              "overlapping or free ordinary file data")
        used.update(clusters)
        actual = b"".join(disk[a*CLUSTER:(a+n)*CLUSTER] for a,n in f.runs)
        check(actual[:f.size] == expected, "raw data mapping mismatch: " + name)
        files[name] = f
    return Pool(serial, files[POOL_NAME]), files, bitmap


def allocation_edge(before, after, old_bits, new_bits, action):
    """Prove actual free->allocated and allocated->free transitions, not name changes."""
    old = before.clusters() if before else set()
    new = after.clusters() if after else set()
    check(len(old_bits) == len(new_bits) and all(allocated(old_bits,n) for n in old)
          and all(allocated(new_bits,n) for n in new), "invalid live allocation")
    if action == "create":
        check(not old and new, "no new data allocation")
    elif action == "extend":
        check(before and after and (before.number,before.sequence) == (after.number,after.sequence)
              and after.size > before.size and old < new, "extension did not grow the original file")
    elif action == "delete":
        check(old and not new, "file still present")
    else:
        raise ValueError("unknown allocation operation")
    check(all(not allocated(old_bits,n) for n in new-old), "new data did not consume free clusters")
    check(all(not allocated(new_bits,n) for n in old-new), "deleted data was not freed")
    return {"allocated": sorted(new-old), "freed": sorted(old-new)}


def plan(source, target, current_pool, target_pool):
    """Exact read-only reference diff. Return nothing on any error, including a late pool change."""
    check(current_pool == target_pool, "visible pool binding changed")
    check(len(source) == len(target) > 0 and len(source) % SECTOR == 0, "incompatible image sizes")
    f = current_pool.file
    check(f.runs and sum(n for _, n in f.runs)*CLUSTER == f.size, "pool not fully preallocated")
    end = 0
    for a, n in sorted(f.runs):
        check(a > 0 and a >= end and n > 0 and (a+n)*CLUSTER <= len(source), "bad protected extent")
        end = a+n
        check(source[a*CLUSTER:end*CLUSTER] == target[a*CLUSTER:end*CLUSTER],
              "reference pool bytes differ")
    spans = []
    # Cheap identical-chunk fast path; never exclude all filesystem metadata or round
    # an unequal sector up across a protected boundary.
    for base in range(0, len(source), 65536):
        if source[base:base+65536] == target[base:base+65536]:
            continue
        for pos in range(base, min(base+65536, len(source)), SECTOR):
            if source[pos:pos+SECTOR] != target[pos:pos+SECTOR]:
                if spans and spans[-1][1] == pos:
                    spans[-1][1] += SECTOR
                else:
                    spans.append([pos, pos+SECTOR])
    return [dict(offset=a, length=b-a, target_sha256=sha(target[a:b])) for a,b in spans]
