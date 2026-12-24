"""Portable first process must start before any private UCRT has been unpacked."""
import argparse
from pathlib import Path
import re
import subprocess

ROOT = Path(__file__).resolve().parents[1]
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('files', nargs='+', type=Path)
parser.add_argument('--objdump', default='objdump.exe')
args = parser.parse_args()
allowed = {'kernel32.dll', 'shell32.dll', 'user32.dll'}
for path in args.files:
    p = subprocess.run([args.objdump, '-p', str(path)], capture_output=True, check=True)
    text = p.stdout.decode('ascii', errors='replace')
    imports = {x.lower() for x in re.findall(r'DLL Name:\s*(\S+)', text)}
    if not imports or not imports <= allowed:
        raise SystemExit('check-portable-imports: FAIL %s: %s' % (path, sorted(imports)))
    if 'pei-i386' not in text:
        raise SystemExit('check-portable-imports: FAIL outer entry must be x86: ' + str(path))
    print('check-portable-imports: PASS %s (%s)' % (path, ', '.join(sorted(imports))))
