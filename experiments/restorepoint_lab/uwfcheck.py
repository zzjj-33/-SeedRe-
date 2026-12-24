"""Exercise Microsoft's disk UWF only in a private disposable Win10 guest."""

import argparse
import json
import re
import shutil

from guest_vm import run_qmp
from store import PROJECT, _type
from vmcheck import QEMU, make_file, new_bench, require
from wincheck import GIB, QEMU_IMG, SOURCE, digest, report, run, script_disk, source_size

PHASES = ("feature", "prepare", "capture", "verify")
GUEST = PROJECT / "experiments" / "restorepoint_lab" / "uwf-guest.cmd"


def phase_accepted(phase, text, transition):
    states = [line.strip() for line in text.splitlines() if line.startswith("RP_UWF_RESULT:")]
    evidence = {
        "capture": {"RP_UWF_CURRENT:WORK", "RP_UWF_POINT_CAPTURED:WORK"},
        "verify": {"RP_UWF_CURRENT:BASE", "RP_UWF_POINT_SURVIVED:WORK", "RP_UWF_REBUILT:WORK"},
    }
    return (transition.get("guest_reset") is True and states == [f"RP_UWF_RESULT:{phase}:OK"]
            and evidence.get(phase, set()).issubset(text.splitlines()))


def instruction_disk(work, phase):
    require(phase in PHASES and re.fullmatch(r"vm-[0-9a-f]{12}", work.name), "invalid dedicated UWF fixture")
    folder = work / (phase + "-input")
    folder.mkdir()
    _type(folder, directory=True)
    template = GUEST.read_text(encoding="ascii")
    head = f'@echo off\nsetlocal EnableExtensions DisableDelayedExpansion\nset "RP_PHASE={phase}"\nset "RP_ID={work.name}"\n'
    body = (head + template).replace("\n", "\r\n").encode("ascii")
    make_file(folder / "rp-vss.dsh", b"set context persistent nowriters\r\nset verbose on\r\nadd volume C: alias SRUWF\r\ncreate\r\nexpose %SRUWF% R:\r\n")
    make_file(folder / "rp-del.dsh", b"delete shadows exposed R:\r\n")
    return script_disk(work, phase, folder, body, tag=(work.name + "\r\n").encode("ascii"))


def boot(work, phase, overlay, accel, timeout):
    target = instruction_disk(work, phase)
    _type(overlay)
    require(overlay.parent == work and target.parent == work, "unexpected writable disk")
    lower = dict(driver="qcow2", file=dict(driver="file", filename=str(SOURCE)), **{"read-only": True})
    guest = dict(driver="qcow2", backing=lower, file=dict(driver="file", filename=str(overlay)),
                 **{"node-name": "uwf-guest"})
    control = dict(driver="raw", file=dict(driver="file", filename=str(target)), **{"node-name": "uwf-action"})
    serial = work / (phase + "-serial.log")
    mode = "tcg,thread=multi,tb-size=192" if accel == "tcg" else "whpx"
    argv = [
        QEMU, "-no-user-config", "-nodefaults", "-nic", "none", "-accel", mode, "-cpu", "qemu64", "-smp", "2", "-m", "3072",
        "-vga", "std", "-display", "none", "-monitor", "none", "-serial", "file:" + str(serial), "-no-reboot",
        "-smbios", f"type=1,manufacturer=SeedReLab,product=SeedReUwf-{work.name}",
        "-blockdev", json.dumps(guest), "-blockdev", json.dumps(control),
        "-device", "ide-hd,drive=uwf-guest,serial=QEMU-GUEST-0001,bootindex=1,bus=ide.0,unit=0",
        "-device", "ide-hd,drive=uwf-action,serial=SR-UWF-INSTRUCTIONS,bus=ide.1,unit=0",
    ]
    print(f"{phase}: starting isolated Win10", flush=True)
    transition = run_qmp(work, phase, argv, timeout)
    console = serial.read_text(encoding="utf-8", errors="replace") if serial.is_file() else ""
    markers = [line.strip() for line in console.splitlines() if line.startswith("RP_UWF_")]
    result = dict(phase=phase, transition=transition, markers=markers, accepted=phase_accepted(phase, console, transition),
                  overlay_bytes=overlay.stat().st_size)
    report(work, phase + ".json", result)
    print(f"{phase}: {'verified' if result['accepted'] else 'not verified'} ({transition['seconds']}s)", flush=True)
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--accel", choices=("tcg", "whpx"), default="tcg")
    parser.add_argument("--timeout", type=int, default=1200, help="per-phase seconds")
    settings = parser.parse_args()
    if not 60 <= settings.timeout <= 1800:
        parser.error("--timeout must be between 60 and 1800 seconds")
    for path in (GUEST, QEMU, QEMU_IMG):
        _type(path)
    source_size()
    require(shutil.disk_usage(PROJECT).free >= 32 * GIB, "this Win10 experiment requires 32 GiB of working headroom")
    work = new_bench()
    print("UWF evidence directory:", work, flush=True)
    before = digest(SOURCE)
    result = {}
    try:
        overlay = work / "uwf-overlay.qcow2"
        run(work, [QEMU_IMG, "create", "-f", "qcow2", "-F", "qcow2", "-b", SOURCE, overlay], "create.log", 40)
        for phase in PHASES:
            result[phase] = boot(work, phase, overlay, settings.accel, settings.timeout)
            if not result[phase]["accepted"]:
                break
    finally:
        after = digest(SOURCE)
        report(work, "source.json", dict(before=before, after=after, unchanged=before == after))
        require(before == after, "read-only source fixture changed")
    passed = len(result) == len(PHASES) and all(r["accepted"] for r in result.values())
    report(work, "result.json", dict(evidence="disposable Win10 UWF + visible same-C sample files, not whole-system backup",
           phases=result, passed=passed, accel=settings.accel, source_sha256=before))
    return 0 if passed else 1


if __name__ == "__main__":
    raise SystemExit(main())
