"""Single-disk B-mode switch test: boot entry, points, intent and redo on one disk.

The guest owns the boot entry, point store and task record. The host only cuts
QEMU power at named checkpoints, then boots the same disk again. A cut is not a
host clone and the resume never receives a kernel or initrd from the host.
"""

import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import uuid

from guest_vm import run_qmp
from store import PROJECT, _type
from vmcheck import KERNEL, QEMU, RESCUE, make_file, new_bench, require, tiny_initrd

MB = 1024**2
SIZE = 256 * MB
SEC = 512
BOOT_START = 2048
BOOT_SECTORS = 131072                 # 64 MiB FAT32 boot/rescue partition
C_START = BOOT_START + BOOT_SECTORS   # 133120
C_SECTORS = SIZE // SEC - C_START     # 391168
POINT = 1 * MB
SERIAL = "SR-B-LAB-ONLY"
B_INIT = Path(__file__).with_name("b-guest.sh")
GRUB = PROJECT / "bootfiles" / "grldr"
GRUB_MBR = PROJECT / "bootfiles" / "grldr.mbr"
MTOOLS = Path(r"D:\Prog\ProgIDE\msys64\mingw64\bin")
MFORMAT = MTOOLS / "mformat.exe"
MCOPY = MTOOLS / "mcopy.exe"
QIMG = Path(r"D:\Prog\ProgIDE\Qemu\bin\qemu-img.exe")
TOOLS = ("usr/sbin/mkntfs", "lib/libntfs-3g.so.89", "lib/libntfs-3g.so.89.0.0",
         "lib/libuuid.so.1", "lib/libuuid.so.1.3.0")
MODULES = ("ata_piix", "sd_mod", "ntfs3")
OUTSIDE = b"OUTSIDE-CONTROL\n"
SCENARIOS = ("before-intent", "half", "flushed", "done", "resume-cut",
             "no-refresh", "stale-done", "forge-torn", "control-corrupt",
             "identity")


def sha(data):
    return hashlib.sha256(data).hexdigest()


def save_report(work, name, value):
    make_file(work / name, (json.dumps(value, indent=2, ensure_ascii=False) + "\n").encode("utf-8"))


def tool(*args):
    result = subprocess.run([str(arg) for arg in args], capture_output=True,
                            env=dict(os.environ, MTOOLS_SKIP_CHECK="1"))
    if result.returncode:
        raise RuntimeError("tool failed: %s\n%s" % (
            " ".join(str(arg) for arg in args),
            result.stderr.decode("utf-8", "replace")))


def chs(lba):
    c, h, s = lba // (255 * 63), (lba // 63) % 255, lba % 63 + 1
    if c > 1023:
        c, h, s = 1023, 254, 63
    return bytes([h, (s | ((c >> 8) << 6)) & 0xFF, c & 0xFF])


def write_mbr(disk):
    with disk.open("r+b") as stream:
        stream.seek(0)
        stream.write(GRUB_MBR.read_bytes())
        for index, (start, length, kind) in enumerate(((BOOT_START, BOOT_SECTORS, 0x0C),
                                                       (C_START, C_SECTORS, 0x07))):
            active = 0x80 if index == 0 else 0
            entry = struct.pack("<B3sB3sII", active, chs(start), kind,
                                chs(start + length - 1), start, length)
            stream.seek(446 + 16 * index)
            stream.write(entry)
        stream.seek(0x1B8)
        stream.write(struct.pack("<I", 0x5B1D15C0))
        stream.seek(510)
        stream.write(b"\x55\xaa")


def menu_text(action, target, cut):
    return ("timeout 1\ndefault 0\ntitle SeedRecover B single-disk lab\n"
            "kernel /vmlinuz-zjrestore console=ttyS0,115200 loglevel=4 panic=-1 "
            "rdinit=/init b_action=%s b_target=%d b_cut=%s\n"
            "initrd /b-initrd.cpio.gz\n" % (action, target, cut))


def write_menu(boot, work, action, target, cut):
    menu = work / "menu.lst"
    menu.write_bytes(menu_text(action, target, cut).encode("ascii"))
    tool(MCOPY, "-o", "-i", boot, menu, "::menu.lst")


def install_boot(disk, boot):
    with disk.open("r+b") as stream:
        stream.seek(BOOT_START * SEC)
        stream.write(boot.read_bytes())


def build_boot(work, initrd):
    boot = work / "boot.img"
    tool(QIMG, "create", "-f", "raw", boot, BOOT_SECTORS * SEC)
    tool(MFORMAT, "-i", boot, "-F", "-v", "ZJBOOT", "::")
    for source, name in ((GRUB, "grldr"), (KERNEL, "vmlinuz-zjrestore"),
                         (initrd, "b-initrd.cpio.gz")):
        tool(MCOPY, "-o", "-i", boot, source, "::" + name)
    write_menu(boot, work, "prepare", 0, "")
    return boot


def build_disk(work, boot):
    disk = work / "disk.raw"
    with disk.open("xb") as stream:
        stream.truncate(SIZE)
    write_mbr(disk)
    install_boot(disk, boot)
    return disk


def partition_hashes(disk):
    image = disk.read_bytes()
    require(len(image) == SIZE, "unexpected lab disk size")
    return dict(
        all=sha(image),
        mbr=sha(image[:BOOT_START * SEC]),
        boot=sha(image[BOOT_START * SEC:(BOOT_START + BOOT_SECTORS) * SEC]),
        c=sha(image[C_START * SEC:]),
    )


def clone(source, destination):
    require(not destination.exists() and source.is_file(), "invalid lab clone")
    with source.open("rb") as reader, destination.open("xb") as writer:
        shutil.copyfileobj(reader, writer)
        writer.flush()
        os.fsync(writer.fileno())
    require(destination.stat().st_size == SIZE, "short lab clone")
    return destination


def boot_disk(work, disk, boot, *, action, target=0, cut="", serial=SERIAL,
              timeout=90, refresh=True, expect_cut=None):
    if refresh:
        write_menu(boot, work, action, target, cut)
        install_boot(disk, boot)
    before = partition_hashes(disk)
    phase = "%s-%s-%s" % (action, cut or "none", uuid.uuid4().hex[:6])
    serial_path = work / (phase + "-serial.log")
    args = [
        QEMU, "-no-user-config", "-nodefaults", "-nic", "none", "-accel", "tcg",
        "-m", "512", "-display", "none", "-monitor", "none",
        "-serial", "file:" + str(serial_path), "-no-reboot",
        "-drive", "file=%s,format=raw,if=none,id=drv0,cache=writeback" % disk,
        "-device", "ide-hd,drive=drv0,serial=%s" % serial,
        "-boot", "c",
    ]
    if expect_cut is None:
        expect_cut = bool(cut)
    print("%s: booting the lab disk" % phase, flush=True)
    transition = run_qmp(work, phase, args, timeout,
                         stop_on=(serial_path, "B_CUT:" + cut) if expect_cut else None)
    output = serial_path.read_text(encoding="utf-8", errors="replace") if serial_path.is_file() else ""
    markers = [line for line in output.splitlines() if line.startswith("B_")]
    after = partition_hashes(disk)
    if expect_cut:
        accepted = (transition["checkpoint_cut"] and not transition["timed_out"]
                    and ("B_CUT:" + cut) in markers)
    else:
        accepted = not transition["timed_out"] and transition["returncode"] == 0
    save_report(work, phase + ".json", dict(
        accepted=accepted, transition=transition, markers=markers,
        before=before, after=after, cut=cut, action=action, target=target,
        serial=serial, refresh=refresh, expect_cut=expect_cut))
    require(accepted, "did not reach the expected point; inspect %s" % serial_path)
    return dict(output=output, markers=markers, transition=transition,
                before=before, after=after, phase=phase, cut=cut)


def has(result, marker):
    return any(line == marker or line.startswith(marker) for line in result["markers"])


def expect(result, marker):
    require(has(result, marker), "missing %s; inspect %s-serial.log" % (marker, result["phase"]))


def forbid(result, marker):
    require(not has(result, marker), "unexpected %s; inspect %s-serial.log" % (marker, result["phase"]))


def progress(result):
    values = [line for line in result["markers"] if line.startswith("B_SWITCH:PROGRESS")]
    require(values, "missing switch progress")
    last = values[-1]
    fields = dict(part.split("=", 1) for part in last.split()[1:] if "=" in part)
    return {key: int(value) for key, value in fields.items()}


def parse_verify(output):
    info = dict(format={}, points={}, slots={}, extra={})
    for line in output.splitlines():
        if not line.startswith("B_VERIFY:"):
            continue
        body = line[len("B_VERIFY:"):]
        if body == "done":
            continue
        if body.startswith("point:"):
            number, value = body[len("point:"):].split(":", 1)
            info["points"][int(number)] = value
        elif body.startswith("slot:"):
            fields = body[len("slot:"):].split(":")
            name = fields[0]
            values = dict(part.split("=", 1) for part in fields[1:] if "=" in part)
            info["slots"][name] = values
        elif body.startswith("format:"):
            key, value = body[len("format:"):].split("=", 1)
            info["format"][key] = value
        elif "=" in body:
            key, value = body.split("=", 1)
            info["extra"][key] = value
    require("B_VERIFY:done" in output.splitlines(), "incomplete verify transcript")
    return info


def verify_disk(work, disk, boot, timeout):
    result = boot_disk(work, disk, boot, action="verify", timeout=timeout)
    info = parse_verify(result["output"])
    save_report(work, result["phase"] + "-verify.json", info)
    return info


def best_slot(info):
    valid = [(int(slot.get("gen", "-1")), name, slot)
             for name, slot in info["slots"].items() if slot.get("valid") == "1"]
    require(valid, "verify found no valid control record")
    return max(valid, key=lambda item: item[0])


def assert_state(info, state, active, target):
    _, name, slot = best_slot(info)
    require(slot.get("state") == state,
            "expected state %s, got %s" % (state, slot.get("state")))
    require(int(slot.get("active", "-1")) == active,
            "expected active %d, got %s" % (active, slot.get("active")))
    require(int(slot.get("target", "-1")) == target,
            "expected target %d, got %s" % (target, slot.get("target")))
    return name, slot


def assert_points(info, shas):
    for number, digest in shas.items():
        require(info["points"].get(number) == digest,
                "point %d payload changed" % number)
    require(info["extra"].get("outside") == sha(OUTSIDE), "outside control changed")


def assert_system(info, shas, number):
    require(info["extra"].get("system") == shas[number], "system content is not point %d" % number)
    require(info["extra"].get("release") == "POINT%d" % number,
            "release marker is not POINT%d" % number)


def scenario_before_intent(work, base, boot, shas, timeout):
    disk = clone(base, work / "before-intent.raw")
    result = boot_disk(work, disk, boot, action="switch", target=2,
                       cut="before-intent", timeout=timeout)
    expect(result, "B_CUT:before-intent")
    forbid(result, "B_BOOT:WINDOWS")
    require(result["after"]["c"] == result["before"]["c"]
            and result["after"]["boot"] == result["before"]["boot"],
            "a pre-intent cut wrote the disk")
    info = verify_disk(work, disk, boot, timeout)
    assert_state(info, "idle", 5, 0)
    assert_system(info, shas, 5)
    assert_points(info, shas)
    result = boot_disk(work, disk, boot, action="switch", target=2, timeout=timeout)
    expect(result, "B_DONE:published")
    forbid(result, "B_BOOT:WINDOWS")
    info = verify_disk(work, disk, boot, timeout)
    assert_state(info, "done", 2, 2)
    assert_system(info, shas, 2)
    result = boot_disk(work, disk, boot, action="auto", timeout=timeout)
    expect(result, "B_BOOT:WINDOWS point=2")
    info = verify_disk(work, disk, boot, timeout)
    assert_state(info, "idle", 2, 0)
    assert_system(info, shas, 2)
    assert_points(info, shas)
    return disk


def scenario_half(work, base, boot, shas, timeout):
    disk = clone(base, work / "half.raw")
    result = boot_disk(work, disk, boot, action="switch", target=2,
                       cut="half", timeout=timeout)
    expect(result, "B_CUT:half")
    forbid(result, "B_BOOT:WINDOWS")
    info = verify_disk(work, disk, boot, timeout)
    assert_state(info, "switching", 5, 2)
    require(info["extra"].get("system") not in (shas[2], shas[5]),
            "half cut did not leave a torn system file")
    assert_points(info, shas)
    result = boot_disk(work, disk, boot, action="auto", timeout=timeout)
    expect(result, "B_DONE:published")
    forbid(result, "B_BOOT:WINDOWS")
    counts = progress(result)
    require(counts["wrote"] > 0 and counts["skipped"] > 0,
            "resume did not both skip and rewrite blocks")
    info = verify_disk(work, disk, boot, timeout)
    assert_state(info, "done", 2, 2)
    assert_system(info, shas, 2)
    assert_points(info, shas)
    result = boot_disk(work, disk, boot, action="auto", timeout=timeout)
    expect(result, "B_CLEAN:done")
    expect(result, "B_BOOT:WINDOWS point=2")
    info = verify_disk(work, disk, boot, timeout)
    assert_state(info, "idle", 2, 0)
    assert_system(info, shas, 2)
    assert_points(info, shas)
    return disk


def scenario_flushed(work, base, boot, shas, timeout):
    disk = clone(base, work / "flushed.raw")
    result = boot_disk(work, disk, boot, action="switch", target=2,
                       cut="flushed", timeout=timeout)
    expect(result, "B_CUT:flushed")
    expect(result, "B_SWITCH:VERIFIED")
    forbid(result, "B_DONE:published")
    forbid(result, "B_BOOT:WINDOWS")
    info = verify_disk(work, disk, boot, timeout)
    assert_state(info, "switching", 5, 2)
    assert_system(info, shas, 2)
    assert_points(info, shas)
    result = boot_disk(work, disk, boot, action="auto", timeout=timeout)
    expect(result, "B_DONE:published")
    forbid(result, "B_BOOT:WINDOWS")
    counts = progress(result)
    require(counts["wrote"] == 0 and counts["skipped"] == counts["blocks"],
            "flushed resume rewrote already-correct blocks")
    info = verify_disk(work, disk, boot, timeout)
    assert_state(info, "done", 2, 2)
    assert_system(info, shas, 2)
    result = boot_disk(work, disk, boot, action="auto", timeout=timeout)
    expect(result, "B_BOOT:WINDOWS point=2")
    return disk


def scenario_done(work, base, boot, shas, timeout):
    disk = clone(base, work / "done.raw")
    result = boot_disk(work, disk, boot, action="switch", target=2,
                       cut="done", timeout=timeout)
    expect(result, "B_CUT:done")
    expect(result, "B_DONE:published")
    forbid(result, "B_BOOT:WINDOWS")
    info = verify_disk(work, disk, boot, timeout)
    assert_state(info, "done", 2, 2)
    assert_system(info, shas, 2)
    assert_points(info, shas)
    result = boot_disk(work, disk, boot, action="auto", timeout=timeout)
    expect(result, "B_CLEAN:done")
    expect(result, "B_BOOT:WINDOWS point=2")
    info = verify_disk(work, disk, boot, timeout)
    assert_state(info, "idle", 2, 0)
    return disk


def scenario_no_refresh(work, base, boot, shas, timeout):
    """After the cut, boot the disk twice without touching its boot partition."""
    disk = clone(base, work / "no-refresh.raw")
    result = boot_disk(work, disk, boot, action="switch", target=2,
                       cut="half", timeout=timeout)
    expect(result, "B_CUT:half")
    forbid(result, "B_BOOT:WINDOWS")
    cut_boot = result["after"]["boot"]
    result = boot_disk(work, disk, boot, action="switch", target=2,
                       cut="half", timeout=timeout, refresh=False,
                       expect_cut=False)
    expect(result, "B_DONE:published")
    forbid(result, "B_BOOT:WINDOWS")
    forbid(result, "B_CUT")
    require(result["before"]["boot"] == cut_boot == result["after"]["boot"],
            "the resume changed the boot partition")
    counts = progress(result)
    require(counts["wrote"] > 0 and counts["skipped"] > 0,
            "the no-refresh resume did not both skip and rewrite blocks")
    result = boot_disk(work, disk, boot, action="switch", target=2,
                       cut="half", timeout=timeout, refresh=False,
                       expect_cut=False)
    expect(result, "B_CLEAN:done")
    expect(result, "B_BOOT:WINDOWS point=2")
    forbid(result, "B_CUT")
    require(result["before"]["boot"] == result["after"]["boot"],
            "the cleanup changed the boot partition")
    info = verify_disk(work, disk, boot, timeout)
    assert_state(info, "idle", 2, 0)
    assert_system(info, shas, 2)
    assert_points(info, shas)
    return disk


def scenario_resume_cut(work, base, boot, shas, timeout):
    disk = clone(base, work / "resume-cut.raw")
    result = boot_disk(work, disk, boot, action="switch", target=2,
                       cut="half", timeout=timeout)
    expect(result, "B_CUT:half")
    result = boot_disk(work, disk, boot, action="auto",
                       cut="resume-half", timeout=timeout)
    expect(result, "B_CUT:resume-half")
    forbid(result, "B_DONE:published")
    forbid(result, "B_BOOT:WINDOWS")
    require(progress(result)["wrote"] > 0,
            "the second cut did not happen after resumed writes")
    info = verify_disk(work, disk, boot, timeout)
    assert_state(info, "switching", 5, 2)
    assert_points(info, shas)
    result = boot_disk(work, disk, boot, action="auto", timeout=timeout)
    expect(result, "B_DONE:published")
    forbid(result, "B_BOOT:WINDOWS")
    info = verify_disk(work, disk, boot, timeout)
    assert_state(info, "done", 2, 2)
    assert_system(info, shas, 2)
    result = boot_disk(work, disk, boot, action="auto", timeout=timeout)
    expect(result, "B_BOOT:WINDOWS point=2")
    return disk


def scenario_stale_done(work, base, boot, shas, timeout):
    disk = clone(base, work / "stale-done.raw")
    result = boot_disk(work, disk, boot, action="switch", target=2,
                       cut="done", timeout=timeout)
    expect(result, "B_DONE:published")
    info = verify_disk(work, disk, boot, timeout)
    assert_state(info, "done", 2, 2)
    result = boot_disk(work, disk, boot, action="switch", target=4,
                       cut="stale-half", timeout=timeout)
    expect(result, "B_INTENT")
    expect(result, "B_CUT:stale-half")
    forbid(result, "B_CLEAN:done")
    forbid(result, "B_BOOT:WINDOWS")
    info = verify_disk(work, disk, boot, timeout)
    assert_state(info, "switching", 2, 4)
    states = sorted(slot.get("state") for slot in info["slots"].values() if slot.get("valid") == "1")
    require(states == ["done", "switching"], "old done record was not preserved beside the new intent")
    assert_points(info, shas)
    result = boot_disk(work, disk, boot, action="auto", timeout=timeout)
    expect(result, "B_DONE:published")
    forbid(result, "B_BOOT:WINDOWS")
    info = verify_disk(work, disk, boot, timeout)
    assert_state(info, "done", 4, 4)
    assert_system(info, shas, 4)
    result = boot_disk(work, disk, boot, action="auto", timeout=timeout)
    expect(result, "B_BOOT:WINDOWS point=4")
    info = verify_disk(work, disk, boot, timeout)
    assert_state(info, "idle", 4, 0)
    result = boot_disk(work, disk, boot, action="switch", target=2, timeout=timeout)
    expect(result, "B_DONE:published")
    result = boot_disk(work, disk, boot, action="auto", timeout=timeout)
    expect(result, "B_BOOT:WINDOWS point=2")
    info = verify_disk(work, disk, boot, timeout)
    assert_state(info, "idle", 2, 0)
    assert_system(info, shas, 2)
    assert_points(info, shas)
    return disk


def scenario_forge_torn(work, source, boot, shas, timeout):
    disk = clone(source, work / "forge-torn.raw")
    result = boot_disk(work, disk, boot, action="forge-torn", target=4,
                       cut="forge-torn", timeout=timeout)
    expect(result, "B_FORGE")
    expect(result, "B_CUT:forge-torn")
    forbid(result, "B_BOOT:WINDOWS")
    info = verify_disk(work, disk, boot, timeout)
    valid = [slot for slot in info["slots"].values() if slot.get("valid") == "1"]
    invalid = [slot for slot in info["slots"].values() if slot.get("valid") == "0"]
    require(len(valid) == 1 and len(invalid) == 1, "torn fixture did not leave one old and one torn slot")
    require(int(invalid[0].get("gen", "-1")) > int(valid[0].get("gen", "-1")),
            "torn slot generation did not exceed the old record")
    require(info["extra"].get("system") != shas[2], "torn fixture did not change the system")
    assert_points(info, shas)
    result = boot_disk(work, disk, boot, action="auto", timeout=timeout)
    expect(result, "B_STOP:record-torn")
    forbid(result, "B_BOOT:WINDOWS")
    require(result["after"]["c"] == result["before"]["c"]
            and result["after"]["boot"] == result["before"]["boot"],
            "stop-on-torn-record wrote the disk")
    info = verify_disk(work, disk, boot, timeout)
    assert_points(info, shas)
    return disk


def scenario_control_corrupt(work, source, boot, shas, timeout):
    disk = clone(source, work / "control-corrupt.raw")
    result = boot_disk(work, disk, boot, action="corrupt-control", timeout=timeout)
    expect(result, "B_CUT:control-corrupted")
    info = verify_disk(work, disk, boot, timeout)
    require(all(slot.get("valid") == "0" for slot in info["slots"].values()),
            "corrupted control slots are still valid")
    assert_points(info, shas)
    result = boot_disk(work, disk, boot, action="auto", timeout=timeout)
    expect(result, "B_STOP:record-unreadable")
    forbid(result, "B_BOOT:WINDOWS")
    require(result["after"]["c"] == result["before"]["c"]
            and result["after"]["boot"] == result["before"]["boot"],
            "stop-on-unreadable-record wrote the disk")
    return disk


def scenario_identity(work, source, boot, shas, timeout):
    disk = clone(source, work / "identity.raw")
    with disk.open("r+b") as stream:
        stream.seek(0x1B8)
        stream.write(struct.pack("<I", 0xDEADBEEF))
    result = boot_disk(work, disk, boot, action="auto", timeout=timeout)
    expect(result, "B_STOP:identity-mismatch")
    forbid(result, "B_BOOT:WINDOWS")
    require(result["after"]["c"] == result["before"]["c"]
            and result["after"]["boot"] == result["before"]["boot"],
            "identity mismatch wrote the disk")
    info = verify_disk(work, disk, boot, timeout)
    assert_points(info, shas)
    return disk


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--timeout", type=int, default=90,
                        help="timeout per guest boot in seconds")
    parser.add_argument("--scenario", choices=SCENARIOS, action="append",
                        help="run only the named scenario (repeatable)")
    options = parser.parse_args()
    if not 30 <= options.timeout <= 180:
        parser.error("--timeout must be between 30 and 180 seconds")
    for path in (QEMU, KERNEL, RESCUE, B_INIT, GRUB, GRUB_MBR, MFORMAT, MCOPY, QIMG):
        _type(path)

    work = new_bench()
    print("Single-disk B evidence root:", work, flush=True)
    fixtures = {number: os.urandom(POINT) for number in range(1, 6)}
    shas = {number: sha(value) for number, value in fixtures.items()}
    save_report(work, "fixtures.json", dict(
        point_bytes=POINT, point_sha256=shas, outside_sha256=sha(OUTSIDE)))
    initrd_data = tiny_initrd(
        B_INIT, tools=TOOLS, modules=MODULES,
        payload={"lab/point%d" % number: value for number, value in fixtures.items()})
    initrd = make_file(work / "b-initramfs.cpio.gz", initrd_data)
    boot = build_boot(work, initrd)
    disk = build_disk(work, boot)

    prepared = boot_disk(work, disk, boot, action="prepare", timeout=options.timeout)
    expect(prepared, "B_PREPARE:OK")
    info = verify_disk(work, disk, boot, options.timeout)
    assert_state(info, "idle", 5, 0)
    assert_system(info, shas, 5)
    assert_points(info, shas)
    base = work / "prepared.raw"
    clone(disk, base)
    print("Prepared: five points, active 5, all point payloads intact.", flush=True)

    requested = options.scenario or list(SCENARIOS)
    results = {}
    disks = {}

    def ensure_half():
        if "half" not in disks:
            disks["half"] = scenario_half(work, base, boot, shas, options.timeout)
        return disks["half"]

    for name in requested:
        print("--- %s ---" % name, flush=True)
        if name == "before-intent":
            disks[name] = scenario_before_intent(work, base, boot, shas, options.timeout)
        elif name == "half":
            disks[name] = scenario_half(work, base, boot, shas, options.timeout)
        elif name == "flushed":
            disks[name] = scenario_flushed(work, base, boot, shas, options.timeout)
        elif name == "done":
            disks[name] = scenario_done(work, base, boot, shas, options.timeout)
        elif name == "resume-cut":
            disks[name] = scenario_resume_cut(work, base, boot, shas, options.timeout)
        elif name == "no-refresh":
            disks[name] = scenario_no_refresh(work, base, boot, shas, options.timeout)
        elif name == "stale-done":
            disks[name] = scenario_stale_done(work, base, boot, shas, options.timeout)
        elif name == "forge-torn":
            disks[name] = scenario_forge_torn(work, ensure_half(), boot, shas, options.timeout)
        elif name == "control-corrupt":
            disks[name] = scenario_control_corrupt(work, ensure_half(), boot, shas, options.timeout)
        elif name == "identity":
            disks[name] = scenario_identity(work, ensure_half(), boot, shas, options.timeout)
        results[name] = str(disks[name])
        print("%s: complete" % name, flush=True)

    primary = disks.get("half")
    if primary is not None:
        final = verify_disk(work, primary, boot, options.timeout)
        assert_state(final, "idle", 2, 0)
        assert_system(final, shas, 2)
        assert_points(final, shas)
        final_copy = work / "final-point2.raw"
        if not final_copy.exists():
            clone(primary, final_copy)
        print("Primary final: point 2, five point payloads intact.", flush=True)

    source_sha = {str(path): sha(path.read_bytes()) for path in
                  (KERNEL, RESCUE, GRUB, GRUB_MBR, B_INIT)}
    no_refresh_note = ("including two cold boots with no host boot-file write, "
                       if "no-refresh" in disks else "")
    result = dict(
        evidence=("one writable raw disk in QEMU; boot entry, visible point store, "
                  "intent record, redo data and boot gate are on that disk; "
                  "Linux guest and host power cuts, not a Windows driver or physical power loss"),
        disk_bytes=SIZE, boot_partition_bytes=BOOT_SECTORS * SEC,
        c_partition_bytes=C_SECTORS * SEC, point_bytes=POINT,
        requested=requested, disks=results,
        primary_final=("final-point2.raw is idle at point 2 with all five point payloads intact"
                       if primary is not None else "not run"),
        source_sha256=source_sha,
        fixtures=dict(point_sha256=shas, outside_sha256=sha(OUTSIDE)),
        not_covered=["Windows driver", "real Windows boot handoff", "physical power loss",
                     "working layer for unsaved lesson changes", "100 GB system volume",
                     "five-point capacity and timing", "point deletion, branching and full store",
                     "TRIM", "Secure Boot"],
        verdict=("PASS: a single disk resumed the same 5->2 switch from its own record after "
                 "QEMU cuts, " + no_refresh_note + "never handed a half target to the boot "
                 "path, and kept all five point payloads. This is not a Windows result."
                 if primary is not None
                 else "PARTIAL: requested scenarios completed; primary 5->2 final disk not run."),
    )
    save_report(work, "result.json", result)
    print(json.dumps(dict(verdict=result["verdict"], evidence=str(work / "result.json")),
                     ensure_ascii=False, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
