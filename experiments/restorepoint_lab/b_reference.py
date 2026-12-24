"""Build five NTFS oracle views and one rejected replacement, or audit a closed run read-only."""
import argparse
from dataclasses import asdict
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import sys

from b_reference_ntfs import CLUSTER, SIZE, POOL_NAME, allocation_edge, check, inspect, plan, sha
from guest_vm import observed_reset, run_qmp
from splitcheck import POOL, TOOLS, extent_offset, save_report
from store import PROJECT, _type
from vmcheck import KERNEL, QEMU, RESCUE, make_file, new_bench, tiny_initrd

INIT = Path(__file__).with_name("b-reference-guest.sh")
SEVEN = Path(os.environ.get("ProgramFiles", r"C:\Program Files")) / "7-Zip" / "7z.exe"
PARENTS = {"v1": None, "v2": "v1", "v3": "v2", "v4": "v3", "v5": "v2", "rebind": "v2"}
VIEWS = ("v1", "v2", "v3", "v4", "v5")
RESERVE = 512 * 1024**2
OVERHEAD = 32 * 1024**2
SCHEMA = "b0-ntfs-reference-1"
BLANK = "3b6a07d0d404fab4e23b6d34bc6696a6a312dd92821332385e5af7c01c421351"
SOURCES = (KERNEL, RESCUE, INIT, Path(__file__), Path(__file__).with_name("b_reference_ntfs.py"),
           Path(__file__).with_name("b_volume_health.py"), Path(__file__).with_name("vmcheck.py"),
           Path(__file__).with_name("guest_vm.py"), Path(__file__).with_name("splitcheck.py"))


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def lookup(run):
    check(re.fullmatch(r"vm-[0-9a-f]{12}", run), "expected a lab run ID, not a path")
    path = PROJECT
    for part in ("temp", "bench", "restorepoint-lab", run):
        path = path / part
        _type(path, directory=True)
    return path


def checked(work, name):
    # All names below are derived from the fixed graph, never from a report or user path.
    path = work / name
    _type(path)
    return path


def read_json(work, name):
    return json.loads(checked(work, name).read_text(encoding="utf-8"))


def payload(seed, run):
    check(re.fullmatch(r"[0-9a-f]{64}", seed), "invalid fixture seed")
    def sample(label, size):
        return hashlib.shake_256(bytes.fromhex(seed) + label.encode("ascii")).digest(size)
    p = {key: sample(key, size) for key,size in (("pool", POOL), ("outside", 2*CLUSTER),
         ("start", 16*CLUSTER), ("tail", 48*CLUSTER), ("branch", 16*CLUSTER))}
    p.update(extended=p["start"] + p["tail"], serial=("B0-" + run[3:]).encode(), blank=BLANK.encode())
    return p


def expected(step, p):
    files = {POOL_NAME: p["pool"], "Outside.bin": p["outside"]}
    if step not in ("v1", "v4"):
        files["Lesson.bin"] = p[{"v2":"start", "v3":"extended", "v5":"branch", "rebind":"start"}[step]]
    if step == "rebind":
        files["FormerPool.bin"] = p["pool"]
    return files


def boot(work, step, initrd, parent_sha, serial, timeout):
    disk = checked(work, step + ".raw")
    check(step in PARENTS and disk.stat().st_size == SIZE and digest(disk) == parent_sha,
          "wrong writable fixture or fork input")
    log = work / (step + "-serial.log")
    check(not log.exists(), "stale serial transcript")
    node = {"driver":"raw", "node-name":"fixture", "read-only":False,
            "file":{"driver":"file", "filename":str(disk)}}
    args = [QEMU, "-no-user-config", "-nodefaults", "-nic", "none", "-accel", "tcg", "-m", "256",
            "-display", "none", "-monitor", "none", "-serial", "file:" + str(log), "-no-reboot",
            "-kernel", KERNEL, "-initrd", initrd, "-append",
            f"console=ttyS0,115200 loglevel=3 panic=-1 rdinit=/init b0_step={step} b0_parent={parent_sha}",
            "-blockdev", json.dumps(node), "-device", "virtio-blk-pci,drive=fixture,serial=" + serial]
    return run_qmp(work, step, args, timeout)


def verify_phase(work, step, parent_sha, disk_sha):
    phase = read_json(work, step + ".json")
    check((phase["step"], phase["parent"], phase["input_sha256"], phase["output_sha256"]) ==
          (step, PARENTS[step], parent_sha, disk_sha), "fork evidence mismatch: " + step)
    t = phase["transition"]
    qmp = [json.loads(line) for line in checked(work, step + "-qmp.jsonl").read_bytes().splitlines()]
    check(not t["checkpoint_cut"] and t["guest_reset"] and observed_reset(t["returncode"], t["timed_out"], qmp),
          "no observed guest reset: " + step)
    console = checked(work, step + "-serial.log").read_text(encoding="utf-8", errors="replace")
    marks = [x for x in console.splitlines() if x.startswith("B0_")]
    check(marks == ["B0_PARENT:" + parent_sha, "B0_OK:" + step], "guest evidence mismatch: " + step)
    return extent_offset(console)


def verify(work):
    inputs = read_json(work, "inputs.json")
    check(inputs["schema"] == SCHEMA and inputs["run"] == work.name and inputs["parents"] == PARENTS,
          "not the expected B0 fixture")
    p = payload(inputs["seed"], work.name)
    pool, files, bitmaps, seals, observed = {}, {}, {}, {}, {}
    for step, parent in PARENTS.items():
        disk = checked(work, step + ".raw")
        check(disk.stat().st_size == SIZE, "wrong view size")
        seals[step] = digest(disk)
        offset = verify_phase(work, step, seals[parent] if parent else BLANK, seals[step])
        wanted = expected(step, p)
        pool[step], files[step], bitmaps[step] = inspect(disk, wanted, SEVEN)
        check(pool[step].file.runs == ((offset//CLUSTER, POOL//CLUSTER),),
              "guest and independent host disagree on visible pool location: " + step)
        observed[step] = dict(parent=parent, disk_sha256=seals[step], volume=pool[step].serial,
                              pool_offset=offset, bitmap_sha256=sha(bitmaps[step]), volume_flags=[0, 0],
                              files={n:dict(**asdict(f), sha256=sha(wanted[n])) for n,f in files[step].items()})
    check(all(pool[v] == pool["v1"] for v in VIEWS), "pool binding changed in retained views")
    check(all(files[v]["Outside.bin"] == files["v1"]["Outside.bin"] for v in PARENTS),
          "outside control file identity or allocation changed")
    allocations = {}
    for a,b,action in (("v1","v2","create"), ("v2","v3","extend"), ("v3","v4","delete")):
        allocations[action] = allocation_edge(files[a].get("Lesson.bin"), files[b].get("Lesson.bin"),
                                               bitmaps[a], bitmaps[b], action)
    check(files["v2"]["Lesson.bin"] == files["v5"]["Lesson.bin"] and p["start"] != p["branch"],
          "branch did not change the original file in place")

    def image(step):
        data = checked(work, step + ".raw").read_bytes()
        check(sha(data) == seals[step], "sealed view changed: " + step)
        return data

    # The old range is still allocated and still contains the correct bytes. The
    # *same planner* used on the positive pairs must reject the replacement.
    old, new = pool["v2"], pool["rebind"]
    check(old.serial == new.serial and files["rebind"]["FormerPool.bin"] == old.file and
          new.file.number != old.file.number and not (new.file.clusters() & old.file.clusters()),
          "replacement counterexample not established")
    try:
        plan(image("v2"), image("rebind"), old, new)
    except ValueError as exc:
        if str(exc) != "visible pool binding changed":
            raise
    else:
        raise ValueError("planner accepted a replacement pool")

    plans = {}
    for a,b in (("v5","v2"), ("v2","v4")):
        src, dst = image(a), image(b)
        spans = plan(src, dst, pool[a], pool[b])
        check(spans, "empty reference difference")
        rebuilt = bytearray(src)
        end = 0
        for s in spans:
            lo, n = s["offset"], s["length"]
            check(n > 0 and lo % 512 == n % 512 == 0 and end <= lo < lo+n <= SIZE, "bad plan bounds")
            end = lo+n
            check(all(end <= x*CLUSTER or (x+k)*CLUSTER <= lo for x,k in pool[b].file.runs),
                  "candidate touches the visible pool")
            check(sha(dst[lo:end]) == s["target_sha256"], "bad target range digest")
            rebuilt[lo:end] = dst[lo:end]
        check(rebuilt == dst, "RAM reconstruction differs from entire target")
        plans[a+"-to-"+b] = dict(source_sha256=seals[a], target_sha256=seals[b], ranges=spans,
                                  changed_bytes=sum(s["length"] for s in spans), exact_ram_rebuild=True)
    check(all(digest(checked(work, s+".raw")) == seals[s] for s in PARENTS), "input changed during audit")
    return dict(schema=SCHEMA, run=work.name, views={v:observed[v] for v in VIEWS}, allocations=allocations,
                replacement=dict(**observed["rebind"], refused=True), plans=plans, verdict="REFERENCE-PASS",
                scope="Fresh clean reference volumes only. No actual switch, dirty recovery or Windows boot.")


def create(timeout):
    for path in (QEMU, SEVEN, *SOURCES):
        _type(path)
    work = new_bench()
    print("B0 reference evidence:", work, flush=True)
    done = []
    try:
        check(shutil.disk_usage(work).free >= len(PARENTS)*SIZE + OVERHEAD + RESERVE,
              "not enough room for all six RAWs and host reserve; no old evidence removed")
        seed = os.urandom(32).hex()
        p = payload(seed, work.name)
        sources = {f.name:digest(f) for f in SOURCES}
        save_report(work, "inputs.json", dict(schema=SCHEMA, run=work.name, seed=seed,
                    parents=PARENTS, source_sha256=sources, timeout=timeout))
        initrd = make_file(work/"reference.cpio.gz", tiny_initrd(INIT, tools=TOOLS,
                           modules=("virtio_blk","ntfs3"), payload={"lab/"+k:v for k,v in p.items()}))
        seals = {}
        for step, parent in PARENTS.items():
            check(shutil.disk_usage(work).free >= SIZE + RESERVE + OVERHEAD, "low host space")
            source = checked(work, parent+".raw").read_bytes() if parent else bytes(SIZE)
            pre = seals[parent] if parent else BLANK
            check(sha(source) == pre, "source no longer equals the sealed parent")
            disk = make_file(work/(step+".raw"), source)
            del source
            print(f"{step} from {parent or 'all-zero new image'}", flush=True)
            t = boot(work, step, initrd, pre, p["serial"].decode("ascii"), timeout)
            seals[step] = digest(disk)
            save_report(work, step+".json", dict(step=step, parent=parent, input_sha256=pre,
                        output_sha256=seals[step], transition=t))
            verify_phase(work, step, pre, seals[step])
            done.append(step)
        result = verify(work)
        check(all(digest(f) == sources[f.name] for f in SOURCES), "source assets changed during run")
    except Exception as exc:
        save_report(work, "result.json", dict(schema=SCHEMA, run=work.name, verdict="NOT-PASSED",
                    guest_steps_completed=done, error=str(exc)))
        raise
    save_report(work, "result.json", result)
    print("REFERENCE-PASS", work/"result.json")


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    modes = cli.add_subparsers(dest="mode", required=True)
    modes.add_parser("create", help="new isolated fixture; never reuses old disks")
    modes.add_parser("verify", help="read-only audit of an already completed run").add_argument("run")
    args = cli.parse_args()
    if args.mode == "create":
        create(120)
    else:
        work = lookup(args.run)
        prior = read_json(work, "result.json")
        check(prior.get("verdict") == "REFERENCE-PASS", "no completed reference result; preserve the scene")
        # dataclass tuples serialize as JSON arrays.
        check(json.loads(json.dumps(verify(work))) == prior, "readback does not match the sealed result")
        print("REFERENCE-VERIFIED", work.name)


if __name__ == "__main__":
    try:
        main()
    except Exception as exc:
        print(f"B0 stopped: {exc}", file=sys.stderr)
        raise SystemExit(1)
