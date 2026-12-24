"""Run production WIM path-extraction regression only in project scratch."""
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
    with tempfile.TemporaryDirectory(prefix="wim-extract-", dir=scratch) as home:
        subprocess.run([str(exe), home], cwd=ROOT, env=env, check=True,
                       timeout=90)
        home = Path(home)
        want = {
            home / "out-exact" / "a.txt": b"root file\n",
            home / "out-glob" / "a.txt": b"root file\n",
            home / "out-glob" / "sub" / "b.txt": b"nested file\n",
        }
        for path, data in want.items():
            if not path.is_file() or path.read_bytes() != data:
                raise RuntimeError("extract output mismatch: %s" % path)
        if (home / "out-missing").exists() and any(
                (home / "out-missing").iterdir()):
            raise RuntimeError("missing literal path extracted something")
    print("test-wim-extract: PASS (production exact path, \\* root glob, "
          "missing literal stays PATH_DOES_NOT_EXIST)")


if __name__ == "__main__":
    main()
