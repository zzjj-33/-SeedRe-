"""QEMU directly uses the point store as a virtual disk; no complete image handoff."""

import hashlib
import json
from pathlib import Path

from localdisk import LocalDisk
from store import Lab, MODES, _type
from vmcheck import EXPECT, INIT, KERNEL, OFFSET, QEMU, RESCUE, SIZE, boot, make_file, new_bench, require, tiny_initrd


def main():
    for path in (QEMU, KERNEL, RESCUE, INIT):
        _type(path)
    work = new_bench()
    print("Live VM evidence directory:", work, flush=True)
    originals = {str(p): hashlib.sha256(p.read_bytes()).hexdigest() for p in (KERNEL, RESCUE)}
    initrd = make_file(work / "lab-initramfs.cpio.gz", tiny_initrd())
    with Lab.create(work.name, SIZE, 8 * 1024**2) as lab:
        lab.write(OFFSET, b"BASE")
        lab.write(SIZE - 7, b"control")
        base = lab.save("Guest baseline", activate=True)
        results = {}
        for mode in (*MODES, "abrupt-stop"):
            cut = mode == "abrupt-stop"
            lab.checkout(base, discard=True)
            lab.set_mode("restore" if cut else mode)
            with LocalDisk(lab.name) as writer:
                first = boot(work, initrd, None, mode + "-first", write=True, live=writer, cut=cut)
            require("RP_LAB:READ=BASE" in first, "guest did not start on the sealed baseline")
            require(("RP_LAB:READY_CUT" if cut else "RP_LAB:REBOOT_REQUESTED") in first, "guest missed write checkpoint")
            require(writer.stats["writes"] > 0 and writer.stats["errors"] == 0, "guest write did not reach the point store")
            require(writer.stats["flushes"] > 0 or writer.stats["fua_writes"] > 0,
                    f"guest sync did not reach the adapter: {writer.stats}")
            if cut:
                require(writer.stats["end"] in ("eof", "peer-cut"), "guest did not lose its connection abruptly")
            require(lab.read(OFFSET, 4) == b"WORK", "live write not visible after guest exit")
            require(lab.read(OFFSET, 4, point=base) == b"BASE", "sealed baseline was changed")
            receipt = lab.reboot("guest-" + mode)
            expected = EXPECT["restore" if cut else mode].decode("ascii")
            require((receipt["created"] is not None) == (mode == "save"), "incorrect automatic point decision")
            if mode == "save":
                require(lab.read(OFFSET, 4, point=receipt["created"]) == b"WORK", "automatic point did not retain the write")
            with LocalDisk(lab.name, read_only=True) as reader:
                second = boot(work, initrd, None, mode + "-second", write=False, live=reader)
            require(f"RP_LAB:READ={expected}" in second and "RP_LAB:OBSERVED" in second,
                    "second boot did not read the expected data")
            require(reader.stats["reads"] > 0 and reader.stats["writes"] == reader.stats["errors"] == 0,
                    "read-only guest did not use the point store as expected")
            require(lab.read(SIZE - 7, 7) == b"control", "unrelated block was changed")
            results[mode] = dict(second_boot=expected, created=receipt["created"], writer=writer.stats, reader=reader.stats)
            action = "was terminated after sync" if cut else "requested reboot"
            print(f"{mode}: guest wrote WORK and {action}; next guest read {expected}", flush=True)
        verified = lab.verify()
    require(all(hashlib.sha256(Path(p).read_bytes()).hexdigest() == digest for p, digest in originals.items()),
            "input assets changed")
    report = dict(evidence="direct block I/O in Linux QEMU guests; no Windows filter or physical power cut",
                  mode_results=results, lab=work.name, source_sha256=originals, verified=verified)
    make_file(work / "result.json", (json.dumps(report, indent=2) + "\n").encode("utf-8"))
    print(json.dumps(report, indent=2))


if __name__ == "__main__":
    main()
