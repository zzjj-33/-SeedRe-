"""Import the existing read-only Win10 fixture, then boot it on the lab block store."""

import argparse
import hashlib
import json
import os
import re
import shutil
import struct
import subprocess
from time import monotonic

from guest_vm import run_qmp
from localdisk import LocalDisk
from store import Lab, MAX_QUOTA, PROJECT, _type
from vmcheck import QEMU, make_file, new_bench, require

GIB = 1024**3
QEMU_IMG = QEMU.with_name("qemu-img.exe")
SOURCE = PROJECT / "temp" / "bench" / "esd-e2e" / "fixtures" / "guest-base.qcow2"
MARKER = r"C:\SeedRe-point-lab-state.txt"


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def source_size():
    anchor = PROJECT
    for part in SOURCE.relative_to(PROJECT).parts[:-1]:
        anchor /= part
        _type(anchor, directory=True)
    _type(SOURCE)
    require(SOURCE.stat().st_size <= 7 * GIB, "fixture file exceeds the isolated test budget")
    with SOURCE.open("rb") as stream:
        header = stream.read(104)
    magic, version, backing, backing_len, cluster, size, crypto = struct.unpack("!4sIQIIQI", header[:36])
    require((magic, version, backing, backing_len, cluster, size, crypto) == (b"QFI\xfb", 3, 0, 0, 16, 30 * GIB, 0)
            and header[72:80] == bytes(8), "expected only the standalone, clean 30 GiB qcow2 test fixture")
    return size


def run(work, argv, log_name, timeout):
    log = work / log_name
    with log.open("xb") as output:
        result = subprocess.run([str(x) for x in argv], cwd=work, env=dict(os.environ, TEMP=str(work), TMP=str(work)),
                                stdin=subprocess.DEVNULL, stdout=output, stderr=subprocess.STDOUT,
                                timeout=timeout, creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
    require(result.returncode == 0, f"{argv[0].name} exited with {result.returncode}; see {log}")


def report(work, name, value):
    make_file(work / name, (json.dumps(value, indent=2) + "\n").encode("utf-8"))


def import_fixture(work, lab):
    require(lab.status()["payload_bytes"] == 0, "the import target must start zeroed")
    t0 = monotonic()
    with LocalDisk(lab.name) as writer:
        # No mount or physical drive: QEMU expands only the read-only source file.
        run(work, [QEMU_IMG, "convert", "-n", "--target-is-zero", "-m", "1", "-S", "64k", "-f", "qcow2", "-O", "raw",
                   "-t", "writeback", "-p", SOURCE, writer.image_argument()], "import.log", 900)
    require(writer.stats["write_bytes"] >= GIB and writer.stats["errors"] == 0, "fixture bytes did not reach the point store")
    duration = round(monotonic() - t0, 3)
    t0 = monotonic()
    initial = lab.save("Imported Win10 baseline", activate=True)
    verified = lab.verify()
    return dict(point=initial, import_seconds=duration, seal_and_verify_seconds=round(monotonic() - t0, 3),
                virtual_bytes=lab.size_bytes(), payload_bytes=lab.status()["payload_bytes"],
                container=lab.container_usage(), writer=writer.stats, verified=verified)


def action_image(work, phase, old, new):
    folder = work / (phase + "-input")
    folder.mkdir()
    # Reuse the fixture's existing autorun hook. Both variants of the hook may
    # write to this expendable instruction disk; it holds no point data.
    script = ["@echo off", "setlocal", "mode COM1: BAUD=115200 PARITY=N DATA=8 STOP=1 >nul 2>&1"]
    if old is None:
        script.append(f'if exist "{MARKER}" goto :fail')
    else:
        script.extend([f'findstr /l /x /c:"{old}" "{MARKER}" >nul', "if errorlevel 1 goto :fail"])
    if new is not None:
        script.extend([f'>"{MARKER}" echo {new}', f'findstr /l /x /c:"{new}" "{MARKER}" >nul',
                       "if errorlevel 1 goto :fail"])
    marker = f"RP_WIN_OK:{phase}:before={old or 'ABSENT'}:after={new or old}"
    script.extend([f">COM1 echo {marker}", "shutdown.exe /r /t 0 /f", "exit /b 0", ":fail",
                   f">COM1 echo RP_WIN_FAIL:{phase}", "shutdown.exe /r /t 0 /f", "exit /b 1", ""])
    return script_disk(work, phase, folder, "\r\n".join(script).encode("ascii")), marker


def script_disk(work, phase, folder, body, *, tag=b"seedre-lab\r\n"):
    make_file(folder / "zj-data.tag", tag)
    make_file(folder / "runner.cmd", body)
    make_file(folder / "scenario.cmd", body)
    target = work / (phase + "-action.raw")
    fat_source = "json:" + json.dumps(dict(driver="raw", file=dict(driver="vvfat", dir=str(folder), rw=False)))
    run(work, [QEMU_IMG, "convert", "-f", "raw", "-O", "raw", "-S", "4k", fat_source, target], phase + "-action.log", 45)
    _type(target)
    require(target.parent == work and 0 < target.stat().st_size <= GIB, "unexpected instruction disk")
    return target


def boot_phase(work, phase, target, marker, accel, boot_node, *, timeout=600):
    serial = work / (phase + "-serial.log")
    t0 = monotonic()
    data_node = json.dumps({"driver": "raw", "file": {"driver": "file", "filename": str(target)}, "node-name": "lab-input"})
    argv = [QEMU, "-no-user-config", "-nodefaults", "-nic", "none", "-accel", accel, "-cpu", "qemu64",
            "-smp", "2", "-m", "2048", "-vga", "std", "-display", "none", "-monitor", "none",
            "-serial", "file:" + str(serial), "-no-reboot", "-blockdev", json.dumps(boot_node), "-blockdev", data_node,
            "-device", "ide-hd,drive=lab-win10,serial=QEMU-GUEST-0001,bootindex=1,bus=ide.0,unit=0",
            "-device", "ide-hd,drive=lab-input,serial=RP-LAB-INPUT,bus=ide.1,unit=0"]

    def outcome(exit_kind, transition=None):
        transition = transition or {}
        try:
            _type(serial)
        except FileNotFoundError:
            seen = False
        else:
            evidence = serial.read_text(encoding="ascii", errors="replace")
            seen = marker in evidence.splitlines() and "RP_WIN_FAIL:" not in evidence
        result = dict(marker=marker, guest_checkpoint=seen, vm_exit=exit_kind,
                      guest_reset=transition.get("guest_reset") is True, qmp_events=transition.get("events", []),
                      vm_cycle_seconds=round(monotonic() - t0, 3))
        report(work, phase + "-outcome.json", result)
        return result

    try:
        transition = run_qmp(work, phase, argv, timeout)
    except (RuntimeError, OSError):
        outcome("error")
        raise
    if transition["timed_out"]:
        outcome("timeout", transition)
        raise subprocess.TimeoutExpired([str(QEMU), phase], timeout)
    if transition["returncode"] != 0:
        outcome("error", transition)
        raise RuntimeError(f"QEMU exited with {transition['returncode']}; see {work / (phase + '-qemu.log')}")
    result = outcome("qemu-exit-0", transition)
    require(result["guest_checkpoint"], f"missing Windows checkpoint; see {serial}")
    require(result["guest_reset"], f"no confirmed guest reset; see {work / (phase + '-qmp.jsonl')}")
    return result


def boot_windows(work, lab, phase, *, old, new, accel, timeout):
    target, marker = action_image(work, phase, old, new)
    disk = LocalDisk(lab.name)
    try:
        with disk:
            node = dict(disk.blockdev(), **{"node-name": "lab-win10"})
            result = boot_phase(work, phase, target, marker, accel, node, timeout=timeout)
    finally:
        report(work, phase + "-io.json", disk.stats)
    require(disk.stats["writes"] > 0 and disk.stats["errors"] == 0, "Windows I/O did not reach the point store cleanly")
    return dict(result, io=disk.stats)


def boot_control(work, accel, timeout):
    """Identical guest checkpoint with QEMU's own disposable ordinary-file disk."""
    target, marker = action_image(work, "control", None, "LESSON_A")
    overlay = work / "control-overlay.qcow2"
    run(work, [QEMU_IMG, "create", "-f", "qcow2", "-F", "qcow2", "-b", SOURCE, overlay], "control-overlay.log", 40)
    _type(overlay)
    lower = {"driver": "qcow2", "read-only": True, "file": {"driver": "file", "filename": str(SOURCE)}}
    node = {"driver": "qcow2", "node-name": "lab-win10", "backing": lower,
            "file": {"driver": "file", "filename": str(overlay)}}
    return boot_phase(work, "control", target, marker, accel, node, timeout=timeout)


def use_verified_import(name, lab, before, size):
    root = PROJECT / "temp" / "bench" / "restorepoint-lab"
    _type(root / name, directory=True)
    info_path = root / name / "import.json"
    source_path = root / name / "source.json"
    for path in (info_path, source_path):
        _type(path)
    initial = json.loads(info_path.read_text(encoding="utf-8"))
    source = json.loads(source_path.read_text(encoding="utf-8"))
    state = lab.status()
    require(initial["source_sha256_before"] == source["before"] == source["after"] == before and source["unchanged"] is True,
            "the previously verified source no longer matches")
    require(initial["verified"]["ok"] is True and initial["virtual_bytes"] == state["size_bytes"] == size
            and state["payload_bytes"] == initial["payload_bytes"] and state["active"] == initial["point"]
            and state["dirty_blocks"] == state["boot_count"] == 0 and [p["kind"] for p in state["points"]] == ["initial", "manual"],
            "only a complete import with no started restart tests may be reused")
    return initial


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--accel", choices=("tcg", "whpx"), default="tcg")
    parser.add_argument("--boot-timeout", type=int, default=600, help="per-VM phase deadline, 60..1800 seconds")
    kind = parser.add_mutually_exclusive_group()
    kind.add_argument("--import-only", action="store_true")
    kind.add_argument("--resume-import", metavar="VM_ID", help="reuse a verified import that did not start the restart matrix")
    kind.add_argument("--control", action="store_true", help="boot the fixture with a disposable ordinary QEMU overlay, without the point store")
    args = parser.parse_args()
    if not 60 <= args.boot_timeout <= 1800:
        parser.error("--boot-timeout must be 60..1800 seconds")
    for path in (QEMU, QEMU_IMG):
        _type(path)
    size = source_size()
    if args.resume_import and not re.fullmatch(r"vm-[0-9a-f]{12}", args.resume_import):
        parser.error("--resume-import expects the previous vm-<12 hexadecimal digits> ID, not a path")
    require(shutil.disk_usage(PROJECT).free >= 24 * GIB, "keep 24 GiB free before running this isolated fixture")
    work = new_bench()
    print("Windows VM evidence directory:", work, flush=True)
    before = digest(SOURCE)
    if args.control:
        try:
            result = boot_control(work, args.accel, args.boot_timeout)
        finally:
            after = digest(SOURCE)
            report(work, "source.json", dict(before=before, after=after, unchanged=before == after))
            require(before == after, "source fixture changed")
        report(work, "result.json", dict(control=result, accel=args.accel, source_sha256=before))
        print(result["marker"], flush=True)
        return
    try:
        db = Lab.open(args.resume_import) if args.resume_import else Lab.create(work.name, size, MAX_QUOTA)
        with db as lab:
            initial = use_verified_import(args.resume_import, lab, before, size) if args.resume_import else import_fixture(work, lab)
            report(work, "import.json", dict(initial, source_sha256_before=before, original_import=args.resume_import))
            print("Using verified Win10 fixture:", json.dumps(initial), flush=True)
            outcomes = {}
            if not args.import_only:
                lab.set_mode("save")
                replay = [("create-a", None, "LESSON_A"), ("create-b", "LESSON_A", "LESSON_B"),
                          ("switch-a", "LESSON_A", "TEMPORARY"), ("reset-a", "LESSON_A", None),
                          ("switch-b", "LESSON_B", None)]
                for phase, old, new in replay:
                    if phase == "switch-a":
                        lab.set_mode("restore")
                        lab.checkout(outcomes["create-a"]["restart"]["created"])
                    elif phase == "switch-b":
                        lab.checkout(outcomes["create-b"]["restart"]["created"])
                    result = boot_windows(work, lab, phase, old=old, new=new, accel=args.accel, timeout=args.boot_timeout)
                    started = monotonic()
                    result["restart"] = lab.reboot("win10-" + phase)
                    result["point_transaction_ms"] = round((monotonic() - started) * 1000, 3)
                    require((result["restart"]["created"] is not None) == phase.startswith("create-"),
                            "unexpected Windows restart point decision")
                    result["payload_bytes"] = lab.status()["payload_bytes"]
                    report(work, phase + ".json", result)
                    outcomes[phase] = result
                    print(result["marker"], flush=True)
                lab.collect()
            checked = lab.verify()
            final = dict(verified=checked, payload_bytes=lab.status()["payload_bytes"], container=lab.container_usage())
    finally:
        after = digest(SOURCE)
        report(work, "source.json", dict(before=before, after=after, unchanged=before == after))
        require(before == after, "source fixture changed")
    report(work, "result.json", dict(evidence="existing Win10 VM fixture, not a Windows host filter or hardware cutoff",
           imported=initial, windows_boots=outcomes, final=final, source_sha256=before, accel=args.accel, lab=db.name))


if __name__ == "__main__":
    main()
