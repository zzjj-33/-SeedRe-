"""Test whether static fixed-extent routing survives runtime pool layout changes.

The split adapter seals the pool extent before the guest starts. This experiment
moves, truncates, deletes and replaces the visible pool file while the guest is
running, then checks whether ordinary writes reached the persistent pool region
and whether pool updates survived the reset view. It gathers evidence; an unsafe
result is a valid outcome and is reported as such.
"""

import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil

from guest_vm import run_qmp
from splitcheck import (BASE_NAME, POOL, SIZE, TOOLS, WORK_NAME, fixture,
                        save_report, SplitDisk, verified_offset)
from store import _type
from vmcheck import KERNEL, QEMU, RESCUE, make_file, new_bench, require, tiny_initrd

INIT = Path(__file__).with_name("ntfs-guest.sh")
SCENARIOS = ("move", "truncate", "delete", "realloc")
PHASES = tuple("runtime-" + name for name in SCENARIOS)
VERIFY = "runtime-verify"
MARK = 4096
CUT = "RP_NTFS_DATA"


def boot(work, initrd, phase, timeout, *, split=None):
    require(phase == "prepare" or phase in PHASES or phase == VERIFY,
            "unexpected disposable NTFS stage")
    if phase in PHASES:
        require(split is not None, "runtime layout stage needs the split adapter")
    else:
        require(split is None, "unexpected split adapter")
    if split is None:
        backend = {"driver": "raw",
                   "file": {"driver": "file", "filename": str(fixture(work, BASE_NAME))},
                   "read-only": phase == VERIFY}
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
    transition = run_qmp(work, phase, args, timeout)
    output = serial.read_text(encoding="utf-8", errors="replace") if serial.is_file() else ""
    states = [line for line in output.splitlines()
              if line.startswith(("RP_NTFS_RESULT:", "RP_NTFS_FAIL:"))]
    accepted = transition["guest_reset"] and states == [f"RP_NTFS_RESULT:{phase}:OK"]
    save_report(work, phase + ".json", dict(accepted=accepted, transition=transition, states=states))
    require(accepted, f"did not verify {phase}; inspect {serial}")
    return output


def unique_marker(image, marker):
    """Return the only offset of a random marker, or None when absent/ambiguous."""
    first = image.find(marker)
    if first < 0 or image.find(marker, first + 1) >= 0:
        return None
    return first


def classify_pool(content, fixtures):
    for name, value in fixtures.items():
        if content == value:
            return name
    return None


def outside_pool_unchanged(before, after, offset, *, size=SIZE):
    return (len(before) == len(after) == size
            and after[:offset] == before[:offset]
            and after[offset + POOL:] == before[offset + POOL:])


def verify_facts(output):
    matches, former, filler, size = [], None, None, None
    for line in output.splitlines():
        if line.startswith("RP_NTFS_POOL_MATCH:"):
            matches.append(line.split(":", 1)[1])
        elif line.startswith("RP_NTFS_FORMER:"):
            former = line.split(":", 1)[1]
        elif line.startswith("RP_NTFS_FILLER:"):
            filler = line.split(":", 1)[1]
        elif line.startswith("RP_NTFS_POOL_SIZE:"):
            size = int(line.split(":", 1)[1])
    return dict(pool_matches=matches, former=former, filler=filler, pool_size=size)


def inspect(name, before, base, clone, offset, fixtures):
    sealed_before = before[offset:offset + POOL]
    sealed_after = base[offset:offset + POOL]
    record = dict(
        scenario=name,
        sealed_before=classify_pool(sealed_before, fixtures),
        sealed_after=classify_pool(sealed_after, fixtures),
        base_outside_pool_unchanged=outside_pool_unchanged(before, base, offset),
        ordinary_marker_in_base=unique_marker(base, fixtures["ordinarymark"]),
        ordinary_marker_in_clone=unique_marker(clone, fixtures["ordinarymark"]),
        pool_marker_in_base=unique_marker(base, fixtures["poolwork"][:MARK]),
        pool_marker_in_clone=unique_marker(clone, fixtures["poolwork"][:MARK]),
        filler_marker_in_base=unique_marker(base, fixtures["filler"][:MARK]),
        filler_marker_in_clone=unique_marker(clone, fixtures["filler"][:MARK]),
    )
    require(record["base_outside_pool_unchanged"],
            f"{name}: split adapter changed base bytes outside the sealed pool")
    return record


def classify_outcome(record, reset):
    ordinary_in_pool = record["sealed_after"] in ("filler", "poolcorrupt")
    pool_update_lost = (record["pool_marker_in_clone"] is not None
                        and record["pool_marker_in_base"] is None
                        and "poolwork" not in reset["pool_matches"])
    record.update(ordinary_write_entered_pool=ordinary_in_pool,
                  pool_update_lost_on_reset=pool_update_lost,
                  runtime_identity_guard="absent")
    return record


def copy_fixture(source, destination):
    with source.open("rb") as reader, destination.open("xb") as writer:
        shutil.copyfileobj(reader, writer)
        writer.flush()
        os.fsync(writer.fileno())


def prepare(initrd, fixtures, timeout):
    work = new_bench()
    make_file(work / BASE_NAME, bytes(SIZE))
    output = boot(work, initrd, "prepare", timeout)
    offset = verified_offset((work / BASE_NAME).read_bytes(), fixtures["poolbase"], output)
    save_report(work, "layout.json", dict(
        image_bytes=SIZE, pool_offset=offset, pool_bytes=POOL,
        base_sha256=hashlib.sha256((work / BASE_NAME).read_bytes()).hexdigest()))
    print(f"prepared disposable NTFS base: {work} (pool offset {offset})", flush=True)
    return work, offset


def run_scenario(name, prepared, offset, initrd, fixtures, timeout):
    work = new_bench()
    source = fixture(prepared, BASE_NAME)
    copy_fixture(source, work / BASE_NAME)
    copy_fixture(source, work / WORK_NAME)
    before = source.read_bytes()
    save_report(work, "layout.json", dict(
        image_bytes=SIZE, pool_offset=offset,
        base_sha256=hashlib.sha256(before).hexdigest()))
    split = SplitDisk(work, offset, fixtures["poolbase"])
    try:
        with split:
            output = boot(work, initrd, "runtime-" + name, timeout, split=split)
    finally:
        save_report(work, "io.json", split.stats)
    require(split.stats["errors"] == 0, f"{name}: split adapter reported I/O errors")
    require(CUT in output, f"{name}: guest did not report the layout-change checkpoint")
    base_after = (work / BASE_NAME).read_bytes()
    clone_after = (work / WORK_NAME).read_bytes()
    record = inspect(name, before, base_after, clone_after, offset, fixtures)
    verify = boot(work, initrd, VERIFY, timeout)
    reset = verify_facts(verify)
    record["reset"] = reset
    classify_outcome(record, reset)
    if record["sealed_after"]:
        require(record["sealed_after"] in reset["pool_matches"],
                f"{name}: reset view does not match the persistent pool bytes")
    require(reset["former"] == "no" and reset["filler"] == "no",
            f"{name}: the reset view kept a post-reset file created only in the working layer")
    if name == "move":
        require(record["sealed_after"] == "poolcorrupt"
                and record["ordinary_marker_in_base"] == offset,
                "move: ordinary write did not hit the sealed pool extent")
    save_report(work, "scenario.json", dict(
        evidence="runtime layout change on a disposable Linux NTFS volume, not a Windows driver",
        record=record, original_sha256=hashlib.sha256(before).hexdigest(),
        persisted_sha256=hashlib.sha256(base_after).hexdigest(),
        working_sha256=hashlib.sha256(clone_after).hexdigest(), io=split.stats))
    return work, record


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--timeout", type=int, default=90, help="timeout per Linux guest boot in seconds")
    parser.add_argument("--scenario", choices=SCENARIOS, action="append",
                        help="run only the named scenario (repeatable)")
    options = parser.parse_args()
    if not 20 <= options.timeout <= 120:
        parser.error("--timeout must be between 20 and 120 seconds")
    for path in (QEMU, KERNEL, RESCUE, INIT):
        _type(path)
    scenarios = tuple(options.scenario or SCENARIOS)
    poolbase, poolwork, filler = os.urandom(POOL), os.urandom(POOL), os.urandom(POOL)
    ordinarymark = os.urandom(MARK)
    fixtures = dict(poolbase=poolbase, poolwork=poolwork, filler=filler,
                    ordinarymark=ordinarymark, poolcorrupt=ordinarymark + poolbase[MARK:])
    run = new_bench()
    print("Runtime layout evidence root:", run, flush=True)
    initrd = make_file(run / "runtime-initramfs.cpio.gz", tiny_initrd(
        INIT, tools=TOOLS, modules=("virtio_blk", "ntfs3"),
        payload={"lab/" + name: value for name, value in fixtures.items()}))
    prepared, offset = prepare(initrd, fixtures, options.timeout)
    results = {}
    for name in scenarios:
        print(f"--- runtime {name} ---", flush=True)
        work, record = run_scenario(name, prepared, offset, initrd, fixtures, options.timeout)
        results[name] = dict(directory=str(work), **record)
    entered = [name for name, item in results.items() if item["ordinary_write_entered_pool"]]
    lost = [name for name, item in results.items() if item["pool_update_lost_on_reset"]]
    summary = dict(
        evidence="static fixed-extent routing under runtime pool layout changes, disposable Linux NTFS",
        pool_offset=offset, pool_bytes=POOL,
        scenarios={name: results[name] for name in scenarios},
        ordinary_write_entered_pool=entered,
        pool_update_lost_on_reset=lost,
        runtime_identity_guard="absent",
        verdict=("UNSAFE: the sealed extent is not revalidated at runtime"
                 if entered or lost else "NOT PROVEN SAFE: no runtime identity guard exists"),
        not_covered=["Windows driver", "Windows boot volume", "physical power loss",
                     "TRIM", "real 100 GB C: volume"],
    )
    save_report(prepared, "runtime-summary.json", summary)
    print(json.dumps({key: summary[key] for key in
                      ("ordinary_write_entered_pool", "pool_update_lost_on_reset", "verdict")},
                     ensure_ascii=False, indent=2))
    print("Summary:", prepared / "runtime-summary.json")
    print("Each scenario keeps its serial, QMP transcript, IO statistics and scenario.json.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
