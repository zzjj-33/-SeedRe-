"""Test static I/O routing on a fresh, non-system NTFS volume in QEMU."""

import argparse
from contextlib import contextmanager
import hashlib
import json
import os
from pathlib import Path
import re

from guest_vm import run_qmp
from localdisk import LocalDisk
from store import _type
from vmcheck import KERNEL, QEMU, RESCUE, make_file, new_bench, require, tiny_initrd

INIT = Path(__file__).with_name("ntfs-guest.sh")
SIZE = 64 * 1024**2
CLUSTER = 4096
POOL = 64 * 1024
BASE_NAME = "ntfs-base.raw"
WORK_NAME = "ntfs-work.raw"
RELOCATED_NAME = "ntfs-relocated.raw"
INTERRUPTED_NAME = "ntfs-interrupted.raw"
CUT_MARK = "RP_NTFS_CUT:ROOT_INTERRUPTED"
TOOLS = ("usr/sbin/mkntfs", "usr/bin/ntfscluster", "lib/libntfs-3g.so.89",
         "lib/libntfs-3g.so.89.0.0", "lib/libuuid.so.1", "lib/libuuid.so.1.3.0")


def extent_offset(console):
    lines = console.splitlines()
    require(lines.count("RP_NTFS_MAP_BEGIN") == lines.count("RP_NTFS_MAP_END") == 1,
            "missing or ambiguous NTFS layout evidence")
    first, last = lines.index("RP_NTFS_MAP_BEGIN"), lines.index("RP_NTFS_MAP_END")
    runs = [tuple(map(int, fields.groups())) for line in lines[first + 1:last]
            if (fields := re.fullmatch(r"[ \t]*(-?\d+)[ \t]+(-?\d+)[ \t]+(-?\d+)[ \t]*", line))]
    # Keep this disposable fixture to one non-sparse, cluster-aligned data extent.
    require(len(runs) == 1, "point-pool file does not have exactly one verified NTFS data extent")
    vcn, lcn, count = runs[0]
    require(vcn == 0 and lcn > 0 and count * CLUSTER == POOL and (lcn + count) * CLUSTER < SIZE,
            "unexpected NTFS data extent coordinates")
    return lcn * CLUSTER


class LayoutChanged(RuntimeError):
    pass


def verified_offset(image, marker, console, *, sealed_offset=None):
    require(len(image) == SIZE and image[3:11] == b"NTFS    "
            and image[11:14] == b"\0\x02\x08" and len(marker) == POOL,
            "wrong NTFS image or cluster geometry")
    offset = extent_offset(console)
    if sealed_offset is not None and offset != sealed_offset:
        raise LayoutChanged("visible pool moved from the sealed NTFS extent")
    require(image.find(marker) == offset and image.rfind(marker) == offset,
            "NTFS data mapping does not match the unique preallocated payload")
    return offset


def _sync(file):
    file.flush()
    os.fsync(file.fileno())


class SplitView:
    """Ordinary I/O goes to the disposable clone, and pool data goes to the base."""

    def __init__(self, base, work, *, size, start, length):
        require(0 < start < start + length < size, "invalid fixed extent")
        self.base, self.work = base, work
        self.size = size
        self.start, self.end = start, start + length

    def size_bytes(self):
        return self.size

    def _regions(self, offset, length):
        end = offset + length
        if offset < 0 or length < 0 or end > self.size:
            raise OSError("I/O beyond the disposable fixture")
        spans = ((self.work, 0, self.start), (self.base, self.start, self.end),
                 (self.work, self.end, self.size))
        for file, first, last in spans:
            first, last = max(offset, first), min(end, last)
            if first < last:
                yield file, first, last - first

    def read(self, offset, length):
        result = bytearray()
        for file, start, count in self._regions(offset, length):
            file.seek(start)
            part = file.read(count)
            if len(part) != count:
                raise OSError("short disposable fixture read")
            result.extend(part)
        return bytes(result)

    def write(self, offset, data):
        dirty = []
        for file, start, count in self._regions(offset, len(data)):
            file.seek(start)
            if file.write(memoryview(data)[start - offset:start - offset + count]) != count:
                raise OSError("short disposable fixture write")
            if file not in dirty:
                dirty.append(file)
        for file in dirty:
            _sync(file)


def fixture(work, name):
    require(re.fullmatch(r"vm-[0-9a-f]{12}", work.name)
            and name in (BASE_NAME, WORK_NAME, RELOCATED_NAME, INTERRUPTED_NAME), "invalid disposable NTFS fixture")
    path = work / name
    _type(work, directory=True)
    _type(path)
    require(path.stat().st_size == SIZE, "unexpected disposable NTFS fixture size")
    return path


class SplitDisk(LocalDisk):
    def __init__(self, work, offset, canary, *, clone_name=WORK_NAME):
        require(clone_name in (WORK_NAME, INTERRUPTED_NAME), "unexpected working clone")
        super().__init__(work.name)
        self.work = work
        self.offset, self.canary = offset, canary
        self.clone_name = clone_name

    @contextmanager
    def _open_backing(self):
        base = fixture(self.work, BASE_NAME)
        clone = fixture(self.work, self.clone_name)
        require(not base.samefile(clone) and self.offset % CLUSTER == 0
                and len(self.canary) == POOL, "unsafe split-backend layout")
        with base.open("r+b", buffering=0) as lower, clone.open("r+b", buffering=0) as upper:
            a, b = os.fstat(lower.fileno()), os.fstat(upper.fileno())
            require(a.st_size == b.st_size == SIZE and not os.path.samestat(a, b), "unexpected open fixture")
            for opened in (lower, upper):
                opened.seek(self.offset)
                require(opened.read(POOL) == self.canary, "pool identity changed before attachment")
            yield SplitView(lower, upper, size=SIZE, start=self.offset, length=POOL)


def save_report(work, name, value):
    make_file(work / name, (json.dumps(value, indent=2, ensure_ascii=False) + "\n").encode("utf-8"))


def boot(work, initrd, phase, timeout, split=None):
    routed = ("protect", "journal-write", "journal-cut")
    readonly = ("verify", "journal-read")
    require(phase in (*routed, *readonly, "prepare", "relocate") and (phase in routed) == (split is not None),
            "unexpected disposable NTFS stage")
    if split is None:
        name = RELOCATED_NAME if phase == "relocate" else BASE_NAME
        backend = {"driver": "raw", "file": {"driver": "file", "filename": str(fixture(work, name))},
                   "read-only": phase in readonly}
    else:
        backend = split.blockdev()
    serial = work / (phase + "-serial.log")
    args = [
        QEMU, "-no-user-config", "-nodefaults", "-nic", "none", "-accel", "tcg", "-m", "256",
        "-display", "none", "-monitor", "none", "-serial", "file:" + str(serial), "-no-reboot",
        "-kernel", KERNEL, "-initrd", initrd,
        "-append", f"console=ttyS0,115200 loglevel=5 panic=-1 rdinit=/init rp_ntfs={phase}",
        "-blockdev", json.dumps(dict(backend, **{"node-name": "fixture"})),
        "-device", "virtio-blk-pci,drive=fixture,serial=SR-NTFS-LAB-ONLY",
    ]
    print(f"{phase}: starting disposable NTFS guest", flush=True)
    cut = phase == "journal-cut"
    if cut:
        require(not serial.exists(), "stale abrupt-stop checkpoint")
    transition = run_qmp(work, phase, args, timeout, stop_on=(serial, CUT_MARK) if cut else None)
    output = serial.read_text(encoding="utf-8", errors="replace") if serial.is_file() else ""
    states = [line for line in output.splitlines() if line.startswith(("RP_NTFS_RESULT:", "RP_NTFS_FAIL:"))]
    if cut:
        shutdown = {"SHUTDOWN", "GUEST_PANICKED", "WATCHDOG"}
        accepted = (transition["checkpoint_cut"] and not transition["timed_out"] and not states
                    and output.splitlines().count(CUT_MARK) == 1
                    and not any(event["event"] in shutdown for event in transition["events"]))
    else:
        accepted = transition["guest_reset"] and states == [f"RP_NTFS_RESULT:{phase}:OK"]
    save_report(work, phase + ".json", dict(accepted=accepted, transition=transition, states=states))
    require(accepted, f"did not verify {phase}; inspect {serial}")
    return output


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--timeout", type=int, default=110, help="timeout per Linux guest boot in seconds")
    options = parser.parse_args()
    if not 20 <= options.timeout <= 120:
        parser.error("--timeout must be between 20 and 120 seconds")
    for path in (QEMU, KERNEL, RESCUE, INIT):
        _type(path)
    work = new_bench()
    print("NTFS evidence directory:", work, flush=True)
    assets = {p: hashlib.sha256(p.read_bytes()).hexdigest() for p in (KERNEL, RESCUE)}
    start, saved = os.urandom(POOL), os.urandom(POOL)
    initrd = make_file(work / "ntfs-initramfs.cpio.gz", tiny_initrd(
        INIT, tools=TOOLS, modules=("virtio_blk", "ntfs3"),
        payload={"lab/poolbase": start, "lab/poolwork": saved}))
    base = make_file(work / BASE_NAME, bytes(SIZE))
    prepare = boot(work, initrd, "prepare", options.timeout)
    before = base.read_bytes()
    offset = verified_offset(before, start, prepare)
    end = offset + POOL
    clone = make_file(work / WORK_NAME, before)
    # Save the pre-attach identity independently of the split adapter.
    save_report(work, "layout.json", dict(image_bytes=SIZE, pool_offset=offset, pool_bytes=POOL,
                before_sha256=hashlib.sha256(before).hexdigest()))
    split = SplitDisk(work, offset, start)
    try:
        with split:
            protect = boot(work, initrd, "protect", options.timeout, split=split)
    finally:
        save_report(work, "protect-io.json", split.stats)
    require("RP_NTFS_DATA:WORK_FILES_WORK_POOL" in protect.splitlines()
            and extent_offset(protect) == offset and split.stats["errors"] == 0
            and split.stats["writes"] > 0, "working view not proven")
    lower, upper = base.read_bytes(), clone.read_bytes()
    require(lower[:offset] == before[:offset] and lower[end:] == before[end:] and lower[offset:end] == saved,
            "base must change only inside the preallocated pool")
    require(upper[offset:end] == start and upper != before, "working clone must change only outside the pool")
    verify = boot(work, initrd, "verify", options.timeout)
    require("RP_NTFS_DATA:BASE_FILES_WORK_POOL" in verify.splitlines()
            and extent_offset(verify) == offset and base.read_bytes() == lower, "cold, read-only view not proven")

    relocated = make_file(work / RELOCATED_NAME, before)
    relocate = boot(work, initrd, "relocate", options.timeout)
    moved_image = relocated.read_bytes()
    other = extent_offset(relocate)
    require("RP_NTFS_DATA:REPLACED_POOL_SAME_BYTES" in relocate.splitlines() and other != offset
            and moved_image[offset:end] == moved_image[other:other + POOL] == start,
            "relocation did not leave the old sector guard stale")
    try:
        verified_offset(moved_image, start, relocate, sealed_offset=offset)
    except LayoutChanged:
        pass
    else:
        raise RuntimeError("relocated pool passed preflight")
    require(relocated.read_bytes() == moved_image and base.read_bytes() == lower,
            "layout refusal changed a fixture")
    require(all(hashlib.sha256(p.read_bytes()).hexdigest() == value for p, value in assets.items()),
            "source kernel or rescue payload changed")
    save_report(work, "result.json", dict(
        evidence="static fixed-extent routing, disposable Linux NTFS data volume, not a Windows driver",
        volume_bytes=SIZE, pool_offset=offset, pool_bytes=POOL, unique_extent=True,
        protected_view="WORK files / WORK visible pool", restarted_view="BASE files / WORK visible pool",
        base_outside_pool_unchanged=True, clone_pool_unchanged=True, read_only_verification=True,
        relocation=dict(new_offset=other, old_extent_still_has_canary=True, rejected_before_split=True),
        original_sha256=hashlib.sha256(before).hexdigest(), persisted_sha256=hashlib.sha256(lower).hexdigest(),
        source_sha256={str(p): v for p, v in assets.items()}, writes=split.stats))
    print("Verified: BASE files / WORK visible pool, all bytes outside the pool unchanged on base.", flush=True)
    print("Verified: identical replacement at a different extent was rejected before attachment.", flush=True)


if __name__ == "__main__":
    main()
