#!/usr/bin/env python3
"""Exercise the actual portable writer/reader/CLI chain in project scratch.

Only version/help are executed; no GUI, elevation, disk enumeration or restore.
The package must contain the expected four-part version. Fresh extraction,
cache reuse and the packaged rescue helper are checked before publication.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import shutil
import struct
from pathlib import Path
import subprocess
import tempfile
import time

ROOT = Path(__file__).resolve().parents[1]


def digest(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def verify(package: Path, expected: str, legacy: Path | None = None) -> None:
    scratch = ROOT / "temp" / "scratch"
    scratch.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="portable-smoke-", dir=scratch) as work:
        env = os.environ.copy()
        env.update(LOCALAPPDATA=work, TEMP=work, TMP=work, SEEDRECOVER_LANG="en")
        app = Path(work) / "SeedRecover" / "app"

        def run(command: str, *extra: str, executable: Path = package) -> bytes:
            p = subprocess.run([str(executable), command, *extra], env=env, cwd=work,
                               stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                               creationflags=subprocess.CREATE_NO_WINDOW, timeout=120)
            if p.returncode:
                raise RuntimeError("%s failed rc=%d: %r" % (command, p.returncode, p.stderr))
            return p.stdout

        if legacy:
            # Re-envelope the EXACT old payload with the current production reader.
            # Fresh cache ensures old-format decompression really runs (not reuse).
            old = legacy.read_bytes()
            if old[-12:-8] != b"ZJFT":
                raise RuntimeError("legacy package footer invalid")
            start = struct.unpack("<Q", old[-8:])[0]
            worker = (ROOT / "build/portable_worker.exe").read_bytes()
            reader = Path(work) / "current-reader-old-payload.exe"
            reader.write_bytes(worker + old[start:-12] + b"ZJFT" + struct.pack("<Q", len(worker)))
            for dll in (ROOT / "third_party/ucrt/x86").glob("*.dll"):
                shutil.copyfile(dll, Path(work) / dll.name)
            run("version", executable=reader)
            legacy_version = json.loads((app / "version.json").read_text(encoding="utf-8"))["version"]
            old_digests = {line.rsplit("|", 2)[0]: line.rsplit("|", 2)[2]
                           for line in (app / ".zj-ready").read_text(encoding="utf-8").splitlines()[1:]}
            if legacy_version.encode("ascii") not in run("version", executable=legacy):
                raise RuntimeError("old reader disagrees with current old-format reader")
            for rel, sha in old_digests.items():
                if digest(app / rel.replace("\\", "/")) != sha:
                    raise RuntimeError("new reader changed old-format bytes: " + rel)
            (app / "logs").mkdir(exist_ok=True)
            (app / "logs/compression-history.txt").write_bytes(b"keep-history")
            (app / "pending-restore.txt").write_bytes(b"compression-test-no-real-task")

        if expected.encode("ascii") not in run("version"):
            raise RuntimeError("first launch did not report expected version")
        # Win7 x86 / GUI-subsystem stub: a batch `cmd /c "... version > file"`
        # must not pass INVALID_HANDLE_VALUE as stdin to the CLI child.
        # Before 2026-12-08 the GUI stub produced an empty file (and on Win7
        # returned ERROR_INVALID_HANDLE, "句柄无效").  This is the behavioral
        # regression for that fix; the Win7 VM rerun is in results.md.
        redir = Path(work) / "redirect-version.txt"
        subprocess.run('"%s" version > "%s" 2>&1' % (package, redir),
                       shell=True, env=env, cwd=work, timeout=180)
        deadline = time.time() + 30
        while time.time() < deadline:
            if redir.exists() and expected.encode("ascii") in redir.read_bytes():
                break
            time.sleep(0.5)
        else:
            raise RuntimeError("cmd redirection version failed (empty/wrong file)")
        ready = app / ".zj-ready"
        stamp = (ready.stat().st_mtime_ns, digest(ready))
        if json.loads((app / "version.json").read_text(encoding="utf-8"))["version"] != expected:
            raise RuntimeError("extracted version.json mismatch")
        # First launch extracts the shared core plus the native architecture only.
        # Compare EVERY ready entry; rescue assets stay deferred for later use.
        for line in ready.read_text(encoding="utf-8").splitlines()[1:]:
            rel, size, sha = line.rsplit("|", 2)
            source = ROOT / "dist" / rel.replace("\\", "/")
            if not source.is_file() or source.stat().st_size != int(size) or digest(source) != sha:
                raise RuntimeError("payload entry differs from dist: " + rel)
            if digest(app / rel.replace("\\", "/")) != sha:
                raise RuntimeError("extracted entry digest mismatch: " + rel)
        if (ROOT / "dist/bootfiles").is_dir() and (app / "bootfiles").exists():
            raise RuntimeError("rescue assets should be deferred on first launch")
        if legacy:
            if (app / "logs/compression-history.txt").read_bytes() != b"keep-history" or \
                    (app / "pending-restore.txt").read_bytes() != b"compression-test-no-real-task":
                raise RuntimeError("upgrade lost runtime data")
            if json.loads((app.parent / "app.previous/version.json").read_text(encoding="utf-8"))["version"] != legacy_version:
                raise RuntimeError("upgrade lost previous payload")
        if expected.encode("ascii") not in run("version"):
            raise RuntimeError("second launch version mismatch")
        if stamp != (ready.stat().st_mtime_ns, digest(ready)):
            raise RuntimeError("second launch unnecessarily replaced cache")
        # unpack-self materializes every deferred group, so the destination must
        # match the whole dist tree (rescue kernel/initramfs, both architectures).
        unpacked = Path(work) / "unpacked"
        run("unpack-self", "--dest", str(unpacked))
        skip_names = {"restore-task.conf", "restore-task.json", "pending-restore.txt",
                      ".pending-restore-notice", ".last-rescue-status",
                      "zjrestore-status.txt", "zjrestore-last.log", "zjrestore-probe.txt",
                      "zjrestore-apply.out", "zjrestore-mkntfs.out", "zjrestore-esp.out",
                      "sha256sums.txt", "latest.json"}
        for source in (ROOT / "dist").rglob("*"):
            if not source.is_file():
                continue
            rel = source.relative_to(ROOT / "dist")
            low = [part.lower() for part in rel.parts]
            if any(part == "logs" or part.startswith(".zj-") for part in low):
                continue
            name = rel.name.lower()
            if name in skip_names or name.startswith("_seedre") or name.startswith("seedrecover-portable"):
                continue
            target = unpacked / rel
            if not target.is_file() or digest(target) != digest(source):
                raise RuntimeError("unpack-self missing/different: " + str(rel))
        for rel in ("bootfiles/zjtarget.sh", "bootfiles/zjrestore-lite.sh",
                    "bootfiles/initramfs-zjrestore.cpio.gz"):
            if digest(app / rel) != digest(ROOT / "dist" / rel):
                raise RuntimeError("extracted rescue payload mismatch: " + rel)
        if b"restore" not in run("help"):
            raise RuntimeError("help output missing")
        if legacy:
            repacked = Path(work) / "selfpacked.exe"
            run("pack-self", "--out", str(repacked))
            env["LOCALAPPDATA"] = str(Path(work) / "repacked-cache")
            if expected.encode("ascii") not in run("version", executable=repacked):
                raise RuntimeError("selfpacked first launch mismatch")
            repacked_app = Path(env["LOCALAPPDATA"]) / "SeedRecover/app"
            for line in ready.read_text(encoding="utf-8").splitlines()[1:]:
                rel, _, sha = line.rsplit("|", 2)
                if digest(repacked_app / rel.replace("\\", "/")) != sha:
                    raise RuntimeError("selfpack changed payload: " + rel)
        # The CRT-free bootstrap cleans only its own extracted worker/runtime.
        bootstrap = Path(work) / "SeedRecover" / "bootstrap"
        if bootstrap.exists() and list(bootstrap.iterdir()):
            raise RuntimeError("bootstrap worker/runtime left after normal exit")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("package", type=Path)
    parser.add_argument("--version", required=True)
    parser.add_argument("--legacy-package", type=Path)
    args = parser.parse_args()
    try:
        verify(args.package.resolve(), args.version, args.legacy_package)
    except (OSError, RuntimeError, ValueError, KeyError, subprocess.TimeoutExpired) as e:
        print("smoke-portable: FAIL " + str(e))
        return 1
    print("smoke-portable: PASS (fresh/reuse/all-entry-digests/rescue/help%s, version=%s)" %
          ("/legacy-upgrade/selfpack" if args.legacy_package else "", args.version))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
