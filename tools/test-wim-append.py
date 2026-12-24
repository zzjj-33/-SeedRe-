"""Run production WIM append/cancel regression only in project scratch."""
import hashlib
import os
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def main():
    exe = (ROOT / sys.argv[1]).resolve()
    dlls = (ROOT / sys.argv[2]).resolve()
    scratch = ROOT / "temp" / "scratch"
    scratch.mkdir(parents=True, exist_ok=True)
    env = os.environ.copy()
    env["PATH"] = str(dlls) + os.pathsep + env.get("PATH", "")
    with tempfile.TemporaryDirectory(prefix="wim-append-", dir=scratch) as home:
        subprocess.run([str(exe), home], cwd=ROOT, env=env, check=True, timeout=90)
        home = Path(home)
        files = [home / "baseline-reference.bin", home / "baseline" / "data.bin",
                 home / "after-cancel" / "data.bin"]
        hashes = [hashlib.sha256(path.read_bytes()).hexdigest() for path in files]
        if len(set(hashes)) != 1 or files[0].stat().st_size != 3 << 20:
            raise RuntimeError("baseline changed after append/cancel")
        print("test-wim-append: PASS (production append/cancel/verify/extract; independent baseline SHA256 " + hashes[0] + ")")


if __name__ == "__main__":
    main()
