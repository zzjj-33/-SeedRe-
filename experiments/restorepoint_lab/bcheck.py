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
HOST_RESERVE = 512 * MB
SEALED_LIMIT = 64 * MB  # measured upper limit per completed NTFS-compressed evidence image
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
SCENARIOS = ("before-intent", "half", "flushed", "done", "torn-gen",
             "unmount-fail", "bad-point", "reinit", "resume-cut",
             "no-refresh", "no-host-double-cut", "stale-done",
              "forge-torn", "control-corrupt", "identity", "missing-slot",
              "damaged-prepare")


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


def blank_sha(size):
    digest = hashlib.sha256()
    chunk = bytes(MB)
    for offset in range(0, size, len(chunk)):
        digest.update(chunk[:min(len(chunk), size - offset)])
    return digest.hexdigest()


def bound_initrd(fixtures, signature, empty_sha):
    payload = {"lab/point%d" % number: value for number, value in fixtures.items()}
    payload.update({"lab/disksig": signature.hex().encode(), "lab/blanksha": empty_sha.encode()})
    return tiny_initrd(B_INIT, tools=TOOLS, modules=MODULES, payload=payload)


def write_mbr(disk, signature):
    require(len(signature) == 4 and signature != bytes(4), "invalid fixture signature")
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
        stream.write(signature)
        stream.seek(510)
        stream.write(b"\x55\xaa")


def menu_text(action, target, cut, hostcut=False):
    extra = " b_hostcut=1" if hostcut else ""
    return ("timeout 1\ndefault 0\ntitle SeedRecover B single-disk lab\n"
            "kernel /vmlinuz-zjrestore earlycon=uart8250,io,0x3f8,115200n8 "
            "console=ttyS0,115200 loglevel=6 panic=-1 "
            "rdinit=/init b_action=%s b_target=%d b_cut=%s%s\n"
            "initrd /b-initrd.cpio.gz\n" % (action, target, cut, extra))


def write_menu(boot, work, action, target, cut, hostcut=False):
    menu = work / "menu.lst"
    menu.write_bytes(menu_text(action, target, cut, hostcut).encode("ascii"))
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


def build_disk(work, boot, signature):
    disk = work / "disk.raw"
    with disk.open("xb") as stream:
        stream.truncate(SIZE)
    write_mbr(disk, signature)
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
    require(shutil.disk_usage(destination.parent).free >= SIZE + HOST_RESERVE,
            "insufficient free space for another lab image; existing evidence retained")
    with source.open("rb") as reader, destination.open("xb") as writer:
        shutil.copyfileobj(reader, writer)
        writer.flush()
        os.fsync(writer.fileno())
    require(destination.stat().st_size == SIZE, "short lab clone")
    return destination


def seal_image(work, name, disk, *, limit=SEALED_LIMIT):
    """Compress only this run's finished, non-prerequisite RAW. Never a live disk."""
    require(os.name == "nt" and name in SCENARIOS and name != "half"
            and disk == work / (name + ".raw"), "not an eligible closed evidence image")
    _type(work, directory=True)
    _type(disk)
    st = disk.stat()
    require(st.st_size == SIZE and shutil.disk_usage(work).free >= SIZE + HOST_RESERVE,
            "insufficient sealing workspace or invalid evidence size")
    with disk.open("rb") as src:
        before = hashlib.file_digest(src, "sha256").hexdigest()
    # The Windows built-in works on the named ordinary file only; no /S, /EXE,
    # directory attribute, backing chain, or guest-visible format conversion.
    tool(Path(os.environ["SystemRoot"]) / "System32" / "compact.exe", "/C", "/F", "/Q", disk)
    _type(disk)
    after = disk.stat()
    require((after.st_dev, after.st_ino, after.st_size) == (st.st_dev, st.st_ino, st.st_size),
            "compressed evidence was replaced or resized")
    with disk.open("rb") as src:
        require(hashlib.file_digest(src, "sha256").hexdigest() == before,
                "compressed RAW differs from the completed disk")
    import ctypes
    from ctypes import wintypes
    size_on_disk = ctypes.WinDLL("kernel32", use_last_error=True).GetCompressedFileSizeW
    size_on_disk.argtypes = (wintypes.LPCWSTR, ctypes.POINTER(wintypes.DWORD))
    size_on_disk.restype = wintypes.DWORD
    high = wintypes.DWORD()
    ctypes.set_last_error(0)
    low = size_on_disk(str(disk), ctypes.byref(high))
    require(low != 0xFFFFFFFF or not ctypes.get_last_error(), "cannot measure sealed evidence")
    stored = (high.value << 32) | low
    require(0 < stored <= limit, "compressed evidence exceeds storage cap; original RAW retained")
    return dict(image=disk.name, logical_bytes=SIZE, stored_bytes=stored, sha256=before)


def boot_disk(work, disk, boot, *, action, target=0, cut="", serial=SERIAL,
              timeout=90, refresh=True, expect_cut=None, stop_marker=None,
              allow_fail=False, hostcut=False):
    require(disk.parent == work and disk.suffix == ".raw" and "," not in str(disk),
            "only an image in this private run may be booted")
    _type(disk)
    require(disk.stat().st_size == SIZE, "unexpected lab disk size")
    if refresh:
        write_menu(boot, work, action, target, cut, hostcut)
        install_boot(disk, boot)
    before = partition_hashes(disk)
    phase = "%s-%s-%s" % (action, cut or "none", uuid.uuid4().hex[:6])
    serial_path = work / (phase + "-serial.log")
    firmware = work / (phase + "-firmware.log")
    args = [
        QEMU, "-no-user-config", "-nodefaults", "-nic", "none", "-accel", "tcg",
        "-m", "512", "-display", "none", "-monitor", "none",
        "-serial", "file:" + str(serial_path), "-no-reboot",
        "-chardev", "file,id=labfw,path=" + str(firmware),
        "-device", "isa-debugcon,iobase=0x402,chardev=labfw",
        "-drive", "file=%s,format=raw,if=none,id=drv0,cache=writeback" % disk,
        "-device", "ide-hd,drive=drv0,serial=%s" % serial,
        "-boot", "c",
    ]
    if expect_cut is None:
        expect_cut = bool(cut)
    if stop_marker:
        stop_on = (serial_path, stop_marker)
    elif expect_cut:
        stop_on = (serial_path, "B_CUT:" + cut)
    else:
        stop_on = None
    print("%s: booting the lab disk" % phase, flush=True)
    transition = run_qmp(work, phase, args, timeout, stop_on=stop_on)
    output = serial_path.read_text(encoding="utf-8", errors="replace") if serial_path.is_file() else ""
    markers = [line for line in output.splitlines() if line.startswith("B_")]
    after = partition_hashes(disk)
    if stop_marker:
        transition_ok = (transition["checkpoint_cut"] and not transition["timed_out"]
                    and stop_marker in markers)
    elif expect_cut:
        transition_ok = (transition["checkpoint_cut"] and not transition["timed_out"]
                    and ("B_CUT:" + cut) in markers)
    else:
        transition_ok = not transition["timed_out"] and transition["returncode"] == 0
    result = dict(output=output, markers=markers, transition=transition,
                  before=before, after=after, phase=phase, cut=cut)
    failures = guest_failures(result)
    if transition["timed_out"]:
        outcome = "timeout"
    elif failures:
        outcome = "guest-failed"
    elif not transition_ok:
        outcome = "transition-failed"
    elif transition["checkpoint_cut"]:
        outcome = "checkpoint-cut"
    else:
        outcome = next((status for prefix, status in (
            ("B_STOP:", "refused"), ("B_BOOT:WINDOWS", "boot-allowed"),
            ("B_DONE:published", "done-published"), ("B_VERIFY:done", "verified"),
            ("B_PREPARE:OK", "prepared"), ("B_CUT:", "fault-injected"))
                        if has(result, prefix)), "unconfirmed")
    fw_bytes = firmware.stat().st_size if firmware.exists() else 0
    stage = ("guest-init" if "B_INIT" in markers else
             "kernel-output" if "Linux version " in output or "bootconsole [" in output else
             "serial-output" if output else "firmware-output" if fw_bytes else "no-boot-output")
    save_report(work, phase + ".json", dict(
        schema=2, transition_ok=transition_ok, operation_status=outcome, disk=disk.name,
        boot_observation=dict(stage=stage, firmware_bytes=fw_bytes,
                              serial_bytes=serial_path.stat().st_size if serial_path.exists() else 0,
                              last_guest_marker=markers[-1] if markers else None),
        transition=transition, markers=markers,
        before=before, after=after, cut=cut, action=action, target=target,
        serial=serial, refresh=refresh, expect_cut=expect_cut,
        stop_marker=stop_marker, hostcut=hostcut))
    if failures and not allow_fail:
        raise RuntimeError("guest reported %s; inspect %s" % (failures[0], serial_path))
    require(transition_ok and outcome != "unconfirmed",
            "did not reach the expected point (%s, %s); inspect %s" % (outcome, stage, serial_path))
    return result


def guest_failures(result):
    return [line for line in result["markers"] if line.startswith("B_FAIL")]


def has(result, marker):
    # A marker may name a family ("B_CUT" or "B_MOUNT:") but point=2 is not point=20.
    prefixes = (marker,) if marker.endswith(":") else (marker + " ", marker + ":")
    return any(line == marker or line.startswith(prefixes) for line in result["markers"])


def operation_ok(result):
    return has(result, "B_DONE:published") and not guest_failures(result)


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
    info = dict(format={}, points={}, manifest={}, slots={}, extra={})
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
        elif body.startswith("manifest:"):
            key, value = body[len("manifest:"):].split("=", 1)
            info["manifest"][key] = value
        elif "=" in body:
            key, value = body.split("=", 1)
            info["extra"][key] = value
    require("B_VERIFY:done" in output.splitlines(), "incomplete verify transcript")
    return info


def verify_disk(work, disk, boot, timeout):
    # The verifier needs a different menu. Never install it on the evidence disk,
    # even temporarily. Retain the observer copy if its boot or readback fails.
    original = partition_hashes(disk)["all"]
    observer = clone(disk, work / ("observer-" + uuid.uuid4().hex + ".raw"))
    result = boot_disk(work, observer, boot, action="verify", timeout=timeout)
    info = parse_verify(result["output"])
    require(result["before"] == result["after"], "read-only observer changed its disk")
    require(partition_hashes(disk)["all"] == original, "original changed during inspection")
    info["inspection"] = dict(original=disk.name, sha256=original, observer=observer.name)
    save_report(work, result["phase"] + "-verify.json", info)
    observer.unlink()
    return info


def best_slot(info):
    slots = info["slots"]
    require(set(slots) == {"a", "b"} and all(s.get("valid") == "1" for s in slots.values()),
            "missing or invalid control slot; no authorized state")
    valid = [(int(slot["gen"]), name, slot) for name, slot in slots.items()]
    require(valid[0][0] != valid[1][0], "ambiguous control generations")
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


def assert_manifest(info, shas):
    manifest = info.get("manifest") or {}
    require(manifest.get("valid") == "1", "point manifest is invalid")
    require(manifest.get("points") == "5", "point manifest count changed")
    for number, digest in shas.items():
        require(manifest.get("point:%d" % number) == digest,
                "point %d manifest digest changed" % number)


def assert_points(info, shas):
    for number, digest in shas.items():
        require(info["points"].get(number) == digest,
                "point %d payload changed" % number)
    require(info["extra"].get("outside") == sha(OUTSIDE), "outside control changed")
    assert_manifest(info, shas)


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


def scenario_torn_gen(work, base, boot, shas, timeout):
    """An old done record must not release boot when the newer record is torn."""
    disk = clone(base, work / "torn-gen.raw")
    result = boot_disk(work, disk, boot, action="switch", target=2,
                       cut="done", timeout=timeout)
    expect(result, "B_DONE:published")
    forbid(result, "B_BOOT:WINDOWS")
    result = boot_disk(work, disk, boot, action="torn-gen", target=4,
                       cut="torn-gen", timeout=timeout)
    expect(result, "B_TORN_GEN")
    expect(result, "B_CUT:torn-gen")
    forbid(result, "B_BOOT:WINDOWS")
    require(result["after"]["boot"] == result["before"]["boot"],
            "torn-generation fixture wrote the boot partition")
    info = verify_disk(work, disk, boot, timeout)
    valid = [slot for slot in info["slots"].values() if slot.get("valid") == "1"]
    invalid = [slot for slot in info["slots"].values() if slot.get("valid") == "0"]
    require(len(valid) == 1 and len(invalid) == 1,
            "torn-generation fixture did not leave one valid and one invalid slot")
    require(valid[0].get("state") == "done" and valid[0].get("active") == "2"
            and valid[0].get("target") == "2",
            "the old done record is not active at point 2")
    require(invalid[0].get("gen") == "-1",
             "the new record's generation is still readable")
    torn_slots = info["slots"]
    assert_system(info, shas, 2)
    assert_points(info, shas)
    result = boot_disk(work, disk, boot, action="auto", timeout=timeout)
    expect(result, "B_STOP:record-torn")
    forbid(result, "B_BOOT:WINDOWS")
    require(result["after"]["c"] == result["before"]["c"]
            and result["after"]["boot"] == result["before"]["boot"],
            "stop-on-torn-generation wrote the disk")
    info = verify_disk(work, disk, boot, timeout)
    require(info["slots"] == torn_slots, "stopped inspection changed the torn slots")
    assert_system(info, shas, 2)
    assert_points(info, shas)
    return disk


def scenario_unmount_fail(work, base, boot, shas, timeout):
    """A failure after B_DONE must not be accepted as a successful operation."""
    disk = clone(base, work / "unmount-fail.raw")
    result = boot_disk(work, disk, boot, action="switch", target=2,
                       cut="unmount-fail", timeout=timeout,
                       expect_cut=False, allow_fail=True)
    expect(result, "B_DONE:published")
    failures = guest_failures(result)
    require(failures, "the forced unmount failure was not reported")
    require(any("umount" in line for line in failures),
            "the forced failure is not an unmount failure")
    forbid(result, "B_BOOT:WINDOWS")
    require(not operation_ok(result),
            "the operation was accepted after a late unmount failure")
    info = verify_disk(work, disk, boot, timeout)
    assert_state(info, "done", 2, 2)
    assert_system(info, shas, 2)
    assert_points(info, shas)
    return disk


def scenario_bad_point(work, base, boot, shas, timeout):
    """A corrupted point must be refused before the switch writes system data."""
    disk = clone(base, work / "bad-point.raw")
    result = boot_disk(work, disk, boot, action="corrupt-point", target=2,
                       cut="corrupt-point", timeout=timeout)
    expect(result, "B_CORRUPT:point=2")
    expect(result, "B_CUT:corrupt-point")
    forbid(result, "B_BOOT:WINDOWS")
    info = verify_disk(work, disk, boot, timeout)
    require(info["points"].get(2) != shas[2], "point 2 was not corrupted")
    for number in (1, 3, 4, 5):
        require(info["points"].get(number) == shas[number],
                "point %d changed during corruption" % number)
    assert_manifest(info, shas)
    assert_system(info, shas, 5)
    result = boot_disk(work, disk, boot, action="switch", target=2,
                       timeout=timeout)
    expect(result, "B_STOP:point-corrupt")
    forbid(result, "B_MOUNT:")
    forbid(result, "B_BOOT:WINDOWS")
    require(result["after"]["c"] == result["before"]["c"],
            "a corrupted point wrote system data")
    require(result["after"]["boot"] == result["before"]["boot"],
            "a corrupted point wrote the boot partition")
    info = verify_disk(work, disk, boot, timeout)
    assert_state(info, "idle", 5, 0)
    assert_system(info, shas, 5)
    require(info["points"].get(2) != shas[2], "point 2 was not corrupted")
    for number in (1, 3, 4, 5):
        require(info["points"].get(number) == shas[number],
                "point %d changed after the refused switch" % number)
    assert_manifest(info, shas)
    return disk


def scenario_reinit(work, base, boot, shas, timeout):
    """A second prepare request must not format an already initialized disk."""
    disk = clone(base, work / "reinit.raw")
    result = boot_disk(work, disk, boot, action="prepare", timeout=timeout)
    expect(result, "B_STOP:already-prepared")
    forbid(result, "B_PREPARE:FORMAT")
    forbid(result, "B_BOOT:WINDOWS")
    require(result["after"]["c"] == result["before"]["c"]
            and result["after"]["boot"] == result["before"]["boot"],
            "re-init wrote the disk")
    info = verify_disk(work, disk, boot, timeout)
    assert_state(info, "idle", 5, 0)
    assert_system(info, shas, 5)
    assert_points(info, shas)
    return disk


def scenario_damaged_prepare(work, base, boot, shas, timeout):
    disk = clone(base, work / "damaged-prepare.raw")
    with disk.open("r+b") as stream:
        pos = C_START * SEC + 3
        stream.seek(pos)
        require(stream.read(8) == b"NTFS    ", "expected NTFS fixture")
        stream.seek(pos)
        stream.write(b"DAMAGED!")
        stream.flush()
        os.fsync(stream.fileno())
    result = boot_disk(work, disk, boot, action="prepare", timeout=timeout)
    expect(result, "B_STOP:prepare-not-blank")
    for marker in ("B_MOUNT:", "B_PREPARE:FORMAT", "B_BOOT:"):
        forbid(result, marker)
    require(result["before"] == result["after"], "damaged partition was modified")
    return disk


def scenario_missing_slot(work, base, boot, shas, timeout):
    disk = clone(base, work / "missing-slot.raw")
    previous = boot_disk(work, disk, boot, action="switch", target=2, cut="done", timeout=timeout)
    expect(previous, "B_DONE:published")
    injected = boot_disk(work, disk, boot, action="drop-intent", target=4,
                         cut="missing-slot", timeout=timeout)
    expect(injected, "B_INTENT:")
    info = verify_disk(work, disk, boot, timeout)
    slots = list(info["slots"].values())
    require(len(slots) == 2 and sum(s.get("present") == "0" for s in slots) == 1
            and any(s.get("valid") == "1" and s.get("state") == "done"
                    and s.get("active") == "2" for s in slots), "wrong missing-slot fixture")
    assert_system(info, shas, 2)
    assert_points(info, shas)
    result = boot_disk(work, disk, boot, action="auto", timeout=timeout)
    expect(result, "B_STOP:record-missing")
    forbid(result, "B_MOUNT:")
    forbid(result, "B_BOOT:")
    require(result["before"] == result["after"], "lone old done changed disk")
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


def scenario_no_host_double_cut(work, base, boot, shas, timeout):
    """Cut during resume again, then finish from the original boot entry."""
    disk = clone(base, work / "no-host-double-cut.raw")
    first = boot_disk(work, disk, boot, action="switch", target=2,
                      cut="half", timeout=timeout, hostcut=True)
    expect(first, "B_CUT:half")
    forbid(first, "B_BOOT:WINDOWS")
    boot_hash = first["after"]["boot"]
    second = boot_disk(work, disk, boot, action="switch", target=2,
                       cut="half", timeout=timeout, refresh=False,
                       expect_cut=False, stop_marker="B_SWITCH:RESUME")
    forbid(second, "B_BOOT:WINDOWS")
    require(first["after"] == second["before"], "disk changed before the second cut")
    require(second["before"]["boot"] == boot_hash == second["after"]["boot"],
            "the host-only cut changed the boot partition")
    counts = progress(second)
    require(counts["wrote"] > 0,
            "the host-only cut happened before any resumed writes")
    third = boot_disk(work, disk, boot, action="switch", target=2,
                      cut="half", timeout=timeout, refresh=False,
                      expect_cut=False)
    expect(third, "B_DONE:published")
    require(second["after"] == third["before"], "disk changed before the third boot")
    intent, = [m for m in first["markers"] if m.startswith("B_INTENT:")]
    published, = [m for m in third["markers"] if m.startswith("B_DONE:published")]
    task, = [word for word in intent.split() if word.startswith("task=")]
    require(len(task) > len("task=") and task in published.split(),
            "double-cut resume published a different operation")
    forbid(third, "B_BOOT:WINDOWS")
    forbid(third, "B_CUT")
    forbid(third, "B_SWITCH:RESUME")
    require(third["before"]["boot"] == boot_hash == third["after"]["boot"],
            "the resumed boot changed the boot partition")
    fourth = boot_disk(work, disk, boot, action="switch", target=2,
                       cut="half", timeout=timeout, refresh=False,
                       expect_cut=False)
    expect(fourth, "B_CLEAN:done")
    require(third["after"] == fourth["before"], "disk changed before cleanup")
    expect(fourth, "B_BOOT:WINDOWS point=2")
    forbid(fourth, "B_CUT")
    forbid(fourth, "B_SWITCH:RESUME")
    require(fourth["before"]["boot"] == boot_hash == fourth["after"]["boot"],
            "the final boot changed the boot partition")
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
        signature, = struct.unpack("<I", stream.read(4))
        stream.seek(0x1B8)
        stream.write(struct.pack("<I", signature ^ 0xFFFFFFFF))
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
    parser.add_argument("--compact-evidence", action="store_true",
                        help="NTFS host only: losslessly compress finished non-prerequisite RAWs")
    parser.add_argument("--timeout", type=int, default=90,
                        help="timeout per guest boot in seconds")
    parser.add_argument("--scenario", choices=SCENARIOS, action="append",
                        help="run only the named scenario (repeatable)")
    options = parser.parse_args()
    if options.compact_evidence and os.name != "nt":
        parser.error("--compact-evidence needs a Windows NTFS test workspace")
    if not 30 <= options.timeout <= 180:
        parser.error("--timeout must be between 30 and 180 seconds")
    requested = options.scenario or list(SCENARIOS)
    if len(set(requested)) != len(requested):
        parser.error("duplicate scenario; use a new run for an independent trial")
    for path in (QEMU, KERNEL, RESCUE, B_INIT, GRUB, GRUB_MBR, MFORMAT, MCOPY, QIMG):
        _type(path)

    work = new_bench()
    print("Single-disk B evidence root:", work, flush=True)
    return run_recorded(work, requested, lambda state: run_lab(work, options, requested, state))


def run_recorded(work, requested, run):
    state = dict(phase="prepare", completed=[])
    try:
        result = run(state)
    except (Exception, KeyboardInterrupt) as exc:
        decisions = {name: ("passed" if name in state["completed"] else
                            "failed" if name == state["phase"] else "not-run") for name in requested}
        save_report(work, "result.json", dict(schema=2, verdict="FAIL", requested=requested,
                    failed_phase=state["phase"], scenarios=decisions, error=str(exc) or type(exc).__name__))
        raise
    save_report(work, "result.json", result)
    print(json.dumps(dict(verdict=result["verdict"], evidence=str(work / "result.json")),
                     ensure_ascii=False, indent=2))
    return 0


def space_required(requested, *, compact=False):
    cases = set(requested)
    if cases.intersection(("forge-torn", "control-corrupt", "identity")):
        cases.add("half")  # their known-good prerequisite may also be requested explicitly
    # Original + prepared + each retained scenario + one observer/final clone.
    images = (3 + len(cases)) * SIZE
    if compact:
        held = int("half" in cases)  # reused later as an intact writeable RAW
        eligible = len(cases) - held
        # One dense active case; the extra full-size slot is for its observer,
        # compression workspace, or final copy (never used concurrently).
        images = min(images, (3 + held + min(1, eligible)) * SIZE + eligible * SEALED_LIMIT)
    return images + BOOT_SECTORS * SEC + 64 * MB + HOST_RESERVE


def run_lab(work, options, requested, state):
    state["phase"] = "space-preflight"
    compact = getattr(options, "compact_evidence", False)
    free, needed = shutil.disk_usage(work).free, space_required(requested, compact=compact)
    require(free >= needed, "insufficient lab space: need %d MiB, available %d MiB; "
            "use a smaller scenario set or provide space without deleting evidence"
            % (needed // MB, free // MB))
    state["phase"] = "prepare"
    sources = (KERNEL, RESCUE, GRUB, GRUB_MBR, B_INIT, Path(__file__),
               B_INIT.with_name("guest_vm.py"), B_INIT.with_name("vmcheck.py"))
    source_sha = {str(path): sha(path.read_bytes()) for path in sources}
    fixtures = {number: os.urandom(POINT) for number in range(1, 6)}
    shas = {number: sha(value) for number, value in fixtures.items()}
    signature = os.urandom(4)
    while signature == bytes(4):
        signature = os.urandom(4)
    empty_sha = blank_sha(C_SECTORS * SEC)
    save_report(work, "fixtures.json", dict(
        point_bytes=POINT, point_sha256=shas, outside_sha256=sha(OUTSIDE),
        mbr_signature_bytes=signature.hex(), blank_partition_sha256=empty_sha))
    initrd_data = bound_initrd(fixtures, signature, empty_sha)
    initrd = make_file(work / "b-initramfs.cpio.gz", initrd_data)
    storage = dict(compact_finished=compact, required_bytes=needed, initial_free=free,
                   reserve_bytes=HOST_RESERVE, sealed_cap=SEALED_LIMIT if compact else None)
    save_report(work, "run-inputs.json", dict(requested=requested, source_sha256=source_sha,
                                              initramfs_sha256=sha(initrd_data), host_storage=storage))
    boot = build_boot(work, initrd)
    disk = build_disk(work, boot, signature)

    prepared = boot_disk(work, disk, boot, action="prepare", timeout=options.timeout)
    expect(prepared, "B_PREPARE:OK")
    info = verify_disk(work, disk, boot, options.timeout)
    assert_state(info, "idle", 5, 0)
    assert_system(info, shas, 5)
    assert_points(info, shas)
    base = work / "prepared.raw"
    clone(disk, base)
    print("Prepared: five points, active 5, all point payloads intact.", flush=True)

    results = {}
    disks = {}
    negatives = {}
    sealed = {}

    def ensure_half():
        if "half" not in disks:
            disks["half"] = scenario_half(work, base, boot, shas, options.timeout)
        return disks["half"]

    for name in requested:
        state["phase"] = name
        print("--- %s ---" % name, flush=True)
        if name == "before-intent":
            disks[name] = scenario_before_intent(work, base, boot, shas, options.timeout)
        elif name == "half":
            ensure_half()
        elif name == "flushed":
            disks[name] = scenario_flushed(work, base, boot, shas, options.timeout)
        elif name == "done":
            disks[name] = scenario_done(work, base, boot, shas, options.timeout)
        elif name == "torn-gen":
            disks[name] = scenario_torn_gen(work, base, boot, shas, options.timeout)
        elif name == "unmount-fail":
            disks[name] = scenario_unmount_fail(work, base, boot, shas, options.timeout)
            negatives[name] = True
        elif name == "bad-point":
            disks[name] = scenario_bad_point(work, base, boot, shas, options.timeout)
        elif name == "reinit":
            disks[name] = scenario_reinit(work, base, boot, shas, options.timeout)
        elif name == "resume-cut":
            disks[name] = scenario_resume_cut(work, base, boot, shas, options.timeout)
        elif name == "no-refresh":
            disks[name] = scenario_no_refresh(work, base, boot, shas, options.timeout)
        elif name == "no-host-double-cut":
            disks[name] = scenario_no_host_double_cut(work, base, boot, shas,
                                                      options.timeout)
        elif name == "stale-done":
            disks[name] = scenario_stale_done(work, base, boot, shas, options.timeout)
        elif name == "forge-torn":
            disks[name] = scenario_forge_torn(work, ensure_half(), boot, shas, options.timeout)
        elif name == "control-corrupt":
            disks[name] = scenario_control_corrupt(work, ensure_half(), boot, shas, options.timeout)
        elif name == "identity":
            disks[name] = scenario_identity(work, ensure_half(), boot, shas, options.timeout)
        elif name == "missing-slot":
            disks[name] = scenario_missing_slot(work, base, boot, shas, options.timeout)
        elif name == "damaged-prepare":
            disks[name] = scenario_damaged_prepare(work, base, boot, shas, options.timeout)
        if compact and name != "half":
            sealed[name] = seal_image(work, name, disks[name])
            save_report(work, name + "-storage.json", sealed[name])
        results[name] = str(disks[name])
        state["completed"].append(name)
        print("%s: complete" % name, flush=True)

    state["phase"] = "final-inspection"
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

    require(all(sha(path.read_bytes()) == source_sha[str(path)] for path in sources),
            "run inputs changed; do not attribute this matrix to the new revision")
    no_refresh_note = ("including two cold boots with no host boot-file write, "
                       if "no-refresh" in disks else "")
    no_host_note = ("including a second host-only cut during resume with the original "
                    "boot entry, " if "no-host-double-cut" in disks else "")
    fail_note = ("the forced late-unmount failure was detected without boot, "
                 if negatives else "")
    result = dict(
        evidence=("one writable raw disk in QEMU; boot entry, visible point store, "
                  "intent record, redo data and boot gate are on that disk; "
                  "Linux guest and host power cuts, not a Windows driver or physical power loss"),
        disk_bytes=SIZE, boot_partition_bytes=BOOT_SECTORS * SEC,
        c_partition_bytes=C_SECTORS * SEC, point_bytes=POINT,
        schema=2, requested=requested, disks=results, scenarios={name: "passed" for name in requested},
        primary_final=("final-point2.raw is idle at point 2 with all five point payloads intact"
                       if primary is not None else "not run"),
        source_sha256=source_sha, host_storage=storage, sealed_images=sealed,
        fixtures=dict(point_sha256=shas, outside_sha256=sha(OUTSIDE)),
        negative_checks=negatives,
        not_covered=["Windows driver", "real Windows boot handoff", "physical power loss",
                     "working layer for unsaved lesson changes", "100 GB system volume",
                     "five-point capacity and timing", "point deletion, branching and full store",
                     "TRIM", "Secure Boot"],
        verdict=("PASS: a single disk resumed the same 5->2 switch from its own record after "
                 "QEMU cuts, " + no_refresh_note + no_host_note + fail_note
                 + "never handed a half target to the boot "
                 "path, and kept all five point payloads. This is not a Windows result."
                 if set(requested) == set(SCENARIOS)
                 else "PARTIAL: requested scenarios passed; the full matrix was not run."),
    )
    return result


if __name__ == "__main__":
    raise SystemExit(main())
