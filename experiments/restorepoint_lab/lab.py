"""Standalone command line for the restore-point laboratory."""

import argparse
import hashlib
import json
from statistics import median
import sqlite3
import sys
from time import perf_counter_ns
import uuid

from store import BLOCK_SIZE, Lab, LabError, MODES, QuotaError

MIB = 1024**2


def integer(text):
    try:
        return int(text, 10)
    except ValueError as exc:
        raise argparse.ArgumentTypeError("expected a decimal integer") from exc


def make_parser():
    parser = argparse.ArgumentParser(
        description="Isolated image laboratory. Commands never touch a Windows volume or reboot the computer."
    )
    commands = parser.add_subparsers(dest="command", required=True)

    def with_lab(command, help_text):
        sub = commands.add_parser(command, help=help_text)
        sub.add_argument("lab", help="lowercase lab name, not a path")
        return sub

    sub = with_lab("new", "create an isolated blank virtual image")
    sub.add_argument("--size-mib", type=integer, default=16)
    sub.add_argument("--quota-mib", type=integer, default=64, help="unique payload limit; excludes SQLite metadata and journal")
    sub.add_argument("--keep", type=integer, default=5, help="number of automatic points; manual points are not included")
    sub = with_lab("mode", "select the policy applied on the next simulated restart")
    sub.add_argument("mode", choices=MODES)
    sub.add_argument("--keep", type=integer)
    sub = with_lab("write", "write data to the current virtual image")
    sub.add_argument("offset", type=integer)
    sub.add_argument("data")
    sub.add_argument("--hex", action="store_true", help="interpret data as hexadecimal instead of UTF-8")
    sub = with_lab("read", "read bytes from the current view or an immutable point")
    sub.add_argument("offset", type=integer)
    sub.add_argument("length", type=integer)
    sub.add_argument("--point", type=integer)
    sub = with_lab("save", "save the current view as a manual point")
    sub.add_argument("label")
    sub.add_argument("--activate", action="store_true", help="also change the normal-restart baseline to this point")
    sub = with_lab("reboot", "simulate one restart, without rebooting the machine")
    sub.add_argument("event", help="unique event ID; if retrying, reuse the same ID")
    sub = with_lab("checkout", "select any existing point directly")
    sub.add_argument("point", type=integer)
    sub.add_argument("--discard", action="store_true", help="allow discarding current unsaved virtual-image changes")
    sub = with_lab("diff", "measure which mapped blocks differ between two points")
    sub.add_argument("left", type=integer)
    sub.add_argument("right", type=integer)
    sub = with_lab("export", "export a new ordinary raw image (at most 512 MiB) in the lab directory")
    sub.add_argument("--point", type=integer)
    with_lab("status", "list points, used payload and active mode")
    with_lab("verify", "check database references and payload hashes")
    with_lab("collect", "reclaim only unreferenced payload and abandoned work")
    commands.add_parser("demo", help="run a self-checking synthetic 100 GiB scenario in a new lab")
    return parser


def require(condition, detail):
    if not condition:
        raise LabError(f"demo invariant failed: {detail}")


def timed(call, *args, **kwargs):
    start = perf_counter_ns()
    result = call(*args, **kwargs)
    return result, (perf_counter_ns() - start) / 1_000_000


def demo():
    name = "demo-" + uuid.uuid4().hex[:12]
    restore_ms, autosave_ms, checkout_ms = [], [], []
    size = 100 * 1024 * MIB
    with Lab.create(name, size, 64 * MIB) as lab:
        lab.write(0, hashlib.shake_256(b"seed-restore-lab-initial").digest(16 * MIB))
        lab.write(size - 4, b"tail")
        start = lab.save("初始教学环境", activate=True)
        offset = 4 * BLOCK_SIZE
        lesson = lab.read(offset, 4)
        for i in range(3):
            lab.write(offset, b"temp")
            _, elapsed = timed(lab.reboot, f"restore-{i}")
            restore_ms.append(elapsed)
            require(lab.read(offset, 4) == lesson, "repeat restart must restore lesson")
        lab.set_mode("save", keep=5)
        points = []
        for i in range(1, 9):
            tag = f"P{i:03d}".encode("ascii")
            lab.write(offset, tag + hashlib.shake_256(tag).digest(MIB - len(tag)))
            result, elapsed = timed(lab.reboot, f"auto-{i}")
            autosave_ms.append(elapsed)
            points.append(result["created"])
        ring = [p["id"] for p in lab.status()["points"] if p["kind"] == "auto"]
        require(ring == points[-5:], "exactly the last five automatic points")
        for i in (8, 4, 7, 5, 8):
            _, elapsed = timed(lab.checkout, points[i - 1])
            checkout_ms.append(elapsed)
            require(lab.read(offset, 4) == f"P{i:03d}".encode("ascii"), f"point {i} content")
        lab.checkout(ring[0])
        lab.write(offset, b"fork")
        branch = lab.save("旧点分支", activate=True)
        require(lab.read(offset, 4, point=ring[0]) == b"P004", "source of branch unchanged")
        require(lab.read(offset, 4, point=ring[-1]) == b"P008", "other branch unchanged")
        lab.set_mode("plain")
        lab.write(offset, b"keep")
        previous = len(lab.status()["points"])
        lab.reboot("plain-1")
        require(lab.read(offset, 4) == b"keep" and len(lab.status()["points"]) == previous, "plain mode")
        lab.set_mode("restore")
        lab.reboot("restore-again")
        require(lab.read(offset, 4) == b"fork", "selected branch must survive plain-mode changes")
        require(lab.read(size - 4, 4, point=branch) == b"tail", "high-offset block")
        reclaimed = lab.collect()["reclaimed_payload_bytes"]
        status = lab.status()
        return dict(
            lab=name, directory=str(lab.path), evidence="synthetic image; not Windows boot time",
            verified=lab.verify(), logical_image_bytes=size, initial_payload_written_bytes=16 * MIB + BLOCK_SIZE,
            payload_bytes_retained=status["payload_bytes"], reclaimed_payload_bytes=reclaimed,
            initial_point=start, automatic_points=ring, branch_point=branch,
            median_transaction_ms=dict(restore=round(median(restore_ms), 2), auto_save=round(median(autosave_ms), 2),
                                       switch=round(median(checkout_ms), 2)),
        )


def dispatch(args):
    command = args.command
    if command == "demo":
        return demo()
    if command == "new":
        with Lab.create(args.lab, args.size_mib * MIB, args.quota_mib * MIB, keep=args.keep) as lab:
            return dict(status=lab.status(), directory=str(lab.path))
    with Lab.open(args.lab) as lab:
        if command == "mode":
            lab.set_mode(args.mode, keep=args.keep)
            return lab.status()
        if command == "write":
            return dict(written=lab.write(args.offset, bytes.fromhex(args.data) if args.hex else args.data.encode("utf-8")))
        if command == "read":
            data = lab.read(args.offset, args.length, point=args.point)
            return dict(hex=data.hex(), text=data.decode("utf-8", errors="replace"))
        if command == "save":
            return dict(created=lab.save(args.label, activate=args.activate), activated=args.activate)
        if command == "reboot":
            return lab.reboot(args.event)
        if command == "checkout":
            return dict(active=lab.checkout(args.point, discard=args.discard))
        if command == "diff":
            return lab.diff(args.left, args.right)
        if command == "export":
            return dict(path=str(lab.export_raw(args.point)))
        if command == "status":
            return dict(lab.status(), container=lab.container_usage())
        if command == "collect":
            return lab.collect()
        if command == "verify":
            return lab.verify()
    raise LabError("unknown command")


def main():
    sys.stdout.reconfigure(encoding="utf-8")
    sys.stderr.reconfigure(encoding="utf-8")
    args = make_parser().parse_args()
    try:
        print(json.dumps(dispatch(args), ensure_ascii=False, indent=2))
        return 0
    except QuotaError as exc:
        print(json.dumps(dict(error="quota", detail=str(exc)), ensure_ascii=False), file=sys.stderr)
        return 3
    except (LabError, OSError, sqlite3.Error, ValueError) as exc:
        print(json.dumps(dict(error=type(exc).__name__, detail=str(exc)), ensure_ascii=False), file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
