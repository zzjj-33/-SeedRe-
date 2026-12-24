"""Check the real Linux-guest restart handoff on fresh, disposable images only."""

import gzip
import hashlib
import json
import lzma
import os
from pathlib import Path
import stat
import subprocess
import time
import uuid

from localdisk import LocalDisk
from store import Lab, MODES, PROJECT, _type

QEMU = Path(r"D:\Prog\ProgIDE\Qemu\bin\qemu-system-x86_64.exe")
KERNEL = PROJECT / "bootfiles" / "vmlinuz-zjrestore"
RESCUE = PROJECT / "bootfiles" / "initramfs-zjrestore.cpio.gz"
INIT = Path(__file__).with_name("guest-init.sh")
SIZE = 4 * 1024**2
OFFSET = 4096
EXPECT = {"restore": b"BASE", "save": b"WORK", "plain": b"WORK"}


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def new_bench():
    path = PROJECT
    for name in ("temp", "bench", "restorepoint-lab"):
        path /= name
        path.mkdir(exist_ok=True)
        _type(path, directory=True)
    path /= "vm-" + uuid.uuid4().hex[:12]
    path.mkdir()
    return path


def read_newc(archive):
    pos = 0
    while pos + 110 <= len(archive) and archive[pos:pos + 6] == b"070701":
        fields = [int(archive[pos + i:pos + i + 8], 16) for i in range(6, 110, 8)]
        size, namesize = fields[6], fields[11]
        name = archive[pos + 110:pos + 110 + namesize - 1].decode("utf-8").removeprefix("./")
        start = (pos + 110 + namesize + 3) & ~3
        if name == "TRAILER!!!":
            return
        require(namesize > 0 and start + size <= len(archive), "truncated source archive")
        yield name, fields[1], archive[start:start + size]
        pos = (start + size + 3) & ~3
    raise RuntimeError("invalid source archive")


def tiny_initrd(init=INIT, *, tools=(), modules=("virtio_blk",), payload=None):
    original = dict((name, (mode, data)) for name, mode, data in read_newc(gzip.decompress(RESCUE.read_bytes())))
    files = {
        name: (stat.S_IFDIR | 0o755, b"", 0, 0)
        for name in ("bin", "lib", "dev", "proc", "sys", "lab")
    }
    for name, major, minor in (("dev/console", 5, 1), ("dev/null", 1, 3)):
        files[name] = (stat.S_IFCHR | 0o600, b"", major, minor)
    for name in ("bin/busybox", "bin/sh", "lib/ld-musl-x86_64.so.1", "lib/libc.musl-x86_64.so.1"):
        if name in original:
            mode, data = original[name]
            files[name] = mode, data, 0, 0
    for name in tools:
        require(name in original, f"missing rescue initramfs tool: {name}")
        for parent in reversed(Path(name).parents):
            if parent != Path("."):
                files.setdefault(parent.as_posix(), (stat.S_IFDIR | 0o755, b"", 0, 0))
        mode, data = original[name]
        files[name] = mode, data, 0, 0
    files["init"] = (stat.S_IFREG | 0o755, init.read_bytes().replace(b"\r\n", b"\n"), 0, 0)
    for name, data in (payload or {}).items():
        require(name.startswith("lab/") and name not in files and "/" not in name[4:]
                and name[4:].isalnum(), "unsafe tiny initramfs payload name")
        files[name] = stat.S_IFREG | 0o644, data, 0, 0
    deps_file, = [name for name in original if name.startswith("lib/modules/") and name.endswith("/modules.dep")]
    deps = {}
    for line in original[deps_file][1].decode("ascii").splitlines():
        name, _, paths = line.partition(":")
        if name:
            deps[name] = paths.split()
    order = []

    def include(name):
        if name not in order:
            for required in deps[name]:
                include(required)
            order.append(name)

    for module in modules:
        found, = [name for name in deps if Path(name).name.removesuffix(".xz") == module + ".ko"]
        include(found)
    for idx, name in enumerate(order):
        data = original[deps_file.removesuffix("modules.dep") + name][1]
        files[f"lab/{idx:02d}.ko"] = stat.S_IFREG | 0o644, lzma.decompress(data) if name.endswith(".xz") else data, 0, 0
    files["TRAILER!!!"] = 0, b"", 0, 0
    archive = bytearray()
    for idx, (name, (mode, data, major, minor)) in enumerate(files.items(), 1):
        coded = name.encode("ascii") + b"\0"
        args = (idx, mode, 0, 0, 1, 0, len(data), 0, 0, major, minor, len(coded), 0)
        archive.extend(b"070701" + b"".join(f"{a:08x}".encode("ascii") for a in args) + coded)
        archive.extend(b"\0" * (-len(archive) % 4))
        archive.extend(data)
        archive.extend(b"\0" * (-len(archive) % 4))
    return gzip.compress(archive)


def make_file(path, data):
    with path.open("xb") as stream:
        stream.write(data)
        stream.flush()
        os.fsync(stream.fileno())
    return path


def boot(work, initrd, disk, phase, *, write, live=None, cut=False):
    require((disk is None) != (live is None), "attach exactly one lab fixture")
    if live is None:
        require(disk.parent == work and disk.suffix == ".raw" and "," not in str(disk), "unsafe test disk")
        _type(disk)
        require(disk.stat().st_size == SIZE, "unexpected test disk size")
        backend = ["-drive", f"file={disk},if=none,id=fixture,format=raw,readonly={'off' if write else 'on'}"]
    else:
        require(isinstance(live, LocalDisk) and live.read_only != write, "incorrect lab block adapter access")
        backend = ["-blockdev", json.dumps(dict(live.blockdev(), **{"node-name": "fixture"}))]
    log = work / (phase + ".log")
    mode = "cut" if cut else "write" if write else "observe"
    args = [QEMU, "-no-user-config", "-nodefaults", "-accel", "tcg", "-m", "512",
            "-display", "none", "-monitor", "none", "-serial", "stdio", "-nic", "none",
            "-kernel", KERNEL, "-initrd", initrd,
            "-append", "console=ttyS0,115200 loglevel=3 panic=-1 rdinit=/init rp_lab=" + mode,
            "-no-reboot", *backend,
            "-device", "virtio-blk-pci,drive=fixture,serial=SR-LAB-ONLY"]
    env = dict(os.environ, TMP=str(work), TEMP=str(work))
    with log.open("xb") as output:
        kwargs = dict(cwd=work, env=env, stdout=output, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL,
                      creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
        child_args = [str(a) for a in args]
        if cut:
            with subprocess.Popen(child_args, **kwargs) as guest:
                try:
                    deadline = time.monotonic() + 35
                    while guest.poll() is None and time.monotonic() < deadline:
                        if b"RP_LAB:READY_CUT" in log.read_bytes():
                            break
                        time.sleep(0.1)
                    else:
                        raise RuntimeError(f"guest did not reach abrupt-stop checkpoint; inspect {log}")
                    require(guest.poll() is None, "guest already exited at abrupt-stop checkpoint")
                finally:
                    if guest.poll() is None:
                        guest.kill()
                        guest.wait(timeout=10)
        else:
            subprocess.run(child_args, timeout=38, check=True, **kwargs)
    evidence = log.read_text(encoding="utf-8", errors="replace")
    require("RP_LAB:FAIL" not in evidence, f"guest refused fixture; inspect {log}")
    return evidence


def main():
    for path in (QEMU, KERNEL, RESCUE, INIT):
        _type(path)
    work = new_bench()
    print("VM evidence directory:", work, flush=True)
    originals = {str(p): hashlib.sha256(p.read_bytes()).hexdigest() for p in (KERNEL, RESCUE)}
    initrd = make_file(work / "lab-initramfs.cpio.gz", tiny_initrd())
    name = work.name
    results = {}
    with Lab.create(name, SIZE, 8 * 1024**2) as lab:
        lab.write(OFFSET, b"BASE")
        lab.write(SIZE - 7, b"control")
        base = lab.save("Guest input", activate=True)
        for mode in MODES:
            lab.checkout(base, discard=True)
            lab.set_mode(mode)
            before = lab.read(0, SIZE)
            disk = make_file(work / (mode + "-first.raw"), before)
            words = boot(work, initrd, disk, mode + "-first", write=True)
            require("RP_LAB:READ=BASE" in words and "RP_LAB:REBOOT_REQUESTED" in words, "guest did not request reboot")
            _type(disk)
            captured = disk.read_bytes()
            expected = before[:OFFSET] + b"WORK" + before[OFFSET + 4:]
            require(captured == expected, "backing image after guest exit differs from the independent expected image")
            lab.write(0, captured)
            result = lab.reboot("guest-" + mode)
            require(lab.read(OFFSET, 4, point=base) == b"BASE", "base data was overwritten")
            require((result["created"] is not None) == (mode == "save"), "wrong auto-point decision")
            read_only = make_file(work / (mode + "-second.raw"), lab.read(0, SIZE))
            words = boot(work, initrd, read_only, mode + "-second", write=False)
            seen = EXPECT[mode].decode("ascii")
            require(f"RP_LAB:READ={seen}" in words and "RP_LAB:OBSERVED" in words, f"guest did not observe {seen}")
            if mode == "save":
                require(lab.read(OFFSET, 4, point=result["created"]) == b"WORK", "new point is not readable")
            results[mode] = dict(second_boot=seen, created=result["created"])
            print(f"{mode}: guest wrote WORK, rebooted, next guest read {seen}", flush=True)
        verified = lab.verify()
    require(all(hashlib.sha256(Path(p).read_bytes()).hexdigest() == digest for p, digest in originals.items()),
            "input assets changed")
    report = dict(evidence="Linux guest raw-image handoff, not a Windows filter or boot benchmark",
                  mode_results=results, lab=name, source_sha256=originals, verified=verified)
    make_file(work / "result.json", (json.dumps(report, indent=2) + "\n").encode("utf-8"))
    print(json.dumps(report, indent=2))


if __name__ == "__main__":
    main()
