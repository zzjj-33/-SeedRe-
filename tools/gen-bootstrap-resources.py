"""Embed the fixed x86 runtime + worker in the CRT-free portable outer entry."""
from pathlib import Path
import argparse
import re

ROOT = Path(__file__).resolve().parents[1]
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('worker', type=Path)
parser.add_argument('out', type=Path)
args = parser.parse_args()
files = re.findall(r'BOOT_FILE\((\d+), L"([^"]+)"\)',
                   (ROOT/'src/tools/portable_runtime_files.inc').read_text(encoding='utf-8'))
paths = [(100, args.worker.resolve())] + [(int(i), ROOT/'third_party/ucrt/x86'/n) for i, n in files]
if len(files) != 16 or any(not p.is_file() for _, p in paths):
    raise SystemExit('bootstrap: fixed runtime/worker incomplete')
args.out.parent.mkdir(parents=True, exist_ok=True)
args.out.write_text('\n'.join('%d RCDATA "%s"' % (i, p.as_posix()) for i, p in paths)+'\n', encoding='utf-8')
