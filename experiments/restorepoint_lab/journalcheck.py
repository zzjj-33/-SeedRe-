"""Write/reopen five actual sample points in one visible disposable NTFS file."""

import hashlib

from pooljournal import POOL_SIZE, Write, empty_pool, plan_save, read_points
from splitcheck import (
    BASE_NAME, CUT_MARK, INIT, INTERRUPTED_NAME, POOL, SIZE, TOOLS, WORK_NAME,
    SplitDisk, boot, extent_offset, save_report, verified_offset,
)
from store import _type
from vmcheck import KERNEL, QEMU, RESCUE, make_file, new_bench, require, tiny_initrd

READ_ORDER = (7, 3, 6, 4, 5)
TIMEOUT = 110


def sample(number):
    return (f"lesson-{number}:".encode("ascii") + bytes([number]) * (4096 + number * 13))


def prepare_job(initial):
    payload = {"lab/poolbase": initial}
    expected = bytearray(initial)

    def job(name, writes):
        entries = []
        for write in writes:
            item = f"{name}{len(entries):02}"
            payload["lab/" + item] = write.data
            expected[write.offset:write.offset + len(write.data)] = write.data
            entries.append(f"{item} {write.offset}\n")
        payload["lab/" + name] = "".join(entries).encode("ascii")

    manifest = []
    preview = expected[:]
    for number in range(1, 8):
        for write in plan_save(preview, sample(number), parent=3 if number == 7 else None):
            manifest.append(write)
            preview[write.offset:write.offset + len(write.data)] = write.data
    job("journalwrites", manifest)
    payload["lab/poolcommit"] = bytes(expected)
    report_current(expected)
    data, root = plan_save(expected, sample(8), parent=4)
    # Controlled partial header write, not a claim that a sector tore on its own.
    job("journalfault", (data, Write(root.offset, root.data[:16])))
    payload["lab/poolcut"] = bytes(expected)
    return payload, dict(body_offset=data.offset, header_offset=root.offset, header_bytes_written=16)


def report_current(pool):
    points = {record.ident: record for record in read_points(pool)}
    require(sorted(points) == sorted(READ_ORDER), "wrong retained point set")
    require(points[7].parent == 3, "missing old-point branch")
    require(all(points[number].payload == sample(number) for number in READ_ORDER),
            "incorrect restored point data")
    return [dict(point=i, parent=points[i].parent, bytes=len(points[i].payload),
                 sha256=hashlib.sha256(points[i].payload).hexdigest()) for i in READ_ORDER]


def matched_base(base, pristine, offset, pool):
    after = base.read_bytes()
    end = offset + len(pool)
    require(after[:offset] == pristine[:offset] and after[end:] == pristine[end:]
            and after[offset:end] == pool, "a write crossed the persistent NTFS file extent")
    return after


def guest_writes(work, initrd, stage, current, offset, canary, clone_name):
    clone = make_file(work / clone_name, current)
    routed = SplitDisk(work, offset, canary, clone_name=clone_name)
    try:
        with routed:
            words = boot(work, initrd, stage, TIMEOUT, split=routed)
    finally:
        save_report(work, stage + "-io.json", routed.stats)
    after = clone.read_bytes()
    require(after[offset:offset + POOL] == canary and after != current
            and routed.stats["errors"] == 0 and routed.stats["writes"] > 0
            and (routed.stats["flushes"] > 0 or routed.stats["fua_writes"] > 0),
            "guest data or flush was not independently routed")
    return words, routed.stats


def main():
    require(POOL == POOL_SIZE, "point journal does not fit the reserved file")
    for original in (QEMU, KERNEL, RESCUE, INIT):
        _type(original)
    work = new_bench()
    print("Journal VM evidence directory:", work, flush=True)
    assets = {path: hashlib.sha256(path.read_bytes()).hexdigest() for path in (KERNEL, RESCUE)}
    initial = empty_pool()
    payload, fault = prepare_job(initial)
    initrd = make_file(work / "ntfs-journal-initramfs.cpio.gz", tiny_initrd(
        INIT, tools=TOOLS, modules=("virtio_blk", "ntfs3"), payload=payload))
    base = make_file(work / BASE_NAME, bytes(SIZE))
    prepare = boot(work, initrd, "prepare", TIMEOUT)
    pristine = base.read_bytes()
    offset = verified_offset(pristine, initial, prepare)

    normal, normal_io = guest_writes(work, initrd, "journal-write", pristine, offset, initial, WORK_NAME)
    require("RP_NTFS_DATA:JOURNAL_COMMITTED" in normal.splitlines() and extent_offset(normal) == offset,
            "guest did not write and verify the seven saves")
    committed = payload["lab/poolcommit"]
    visible_now = matched_base(base, pristine, offset, committed)
    before_points = report_current(visible_now[offset:offset + POOL])
    print("Guest stored points 3–7; point 7 branches from point 3.", flush=True)

    cut, cut_io = guest_writes(work, initrd, "journal-cut", visible_now, offset, committed, INTERRUPTED_NAME)
    require(CUT_MARK in cut.splitlines() and cut_io["end"] in ("eof", "peer-cut"), "no abrupt guest disconnection")
    after_cut = matched_base(base, pristine, offset, payload["lab/poolcut"])
    require(after_cut != visible_now, "the interrupted write did not reach the real NTFS pool")

    recovered = boot(work, initrd, "journal-read", TIMEOUT)
    require("RP_NTFS_DATA:JOURNAL_REOPENED" in recovered.splitlines() and extent_offset(recovered) == offset,
            "read-only guest did not reopen the same visible file")
    require(base.read_bytes() == after_cut, "read-only reopen changed the image")
    after_points = report_current(after_cut[offset:offset + POOL])
    require(after_points == before_points, "interrupted save changed a committed point")
    require(all(hashlib.sha256(p.read_bytes()).hexdigest() == v for p, v in assets.items()), "source assets changed")
    result = dict(evidence="Linux QEMU NTFS visible fixed-size sample journal; not Windows or a hardware power cut",
                  volume_bytes=SIZE, pool_offset=offset, pool_bytes=POOL, fully_committed_saves=7,
                  point_read_order=READ_ORDER, retained_after_interruption=after_points,
                  interrupted_point=8, published_interrupted_point=False, underlying_outside_pool_unchanged=True,
                  read_only_reopen=True, fault=fault, flushed_normal_io=normal_io, interrupted_io=cut_io,
                  source_sha256={str(p): v for p, v in assets.items()})
    save_report(work, "result.json", result)
    print("After forced interruption: ordinary files reverted; all five committed point payloads match.", flush=True)


if __name__ == "__main__":
    main()
