"""Actual CRT-free bootstrap: concurrent fresh launch and no reparse traversal."""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('package', type=Path)
parser.add_argument('--version', required=True)
args = parser.parse_args()
package = args.package.resolve()
scratch = ROOT/'temp/scratch'; scratch.mkdir(parents=True, exist_ok=True)


def environment(base):
    env = os.environ.copy(); env.update(LOCALAPPDATA=str(base), TEMP=str(base), TMP=str(base))
    return env


def rejected(base):
    p = subprocess.run([str(package), 'version'], env=environment(base), stdout=subprocess.PIPE,
                       stderr=subprocess.PIPE, creationflags=subprocess.CREATE_NO_WINDOW, timeout=30)
    if p.returncode == 0 or args.version.encode() in p.stdout:
        raise RuntimeError('unsafe bootstrap root was accepted')


try:
    with tempfile.TemporaryDirectory(prefix='bootstrap-safety-', dir=scratch) as tmp:
        root = Path(tmp)
        concurrent = root/'concurrent'; concurrent.mkdir()
        procs = [subprocess.Popen([str(package), 'version'], env=environment(concurrent),
                                 stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                 creationflags=subprocess.CREATE_NO_WINDOW) for _ in range(2)]
        for p in procs:
            try: out, err = p.communicate(timeout=45)
            except subprocess.TimeoutExpired:
                p.kill(); p.wait(); raise
            if p.returncode or args.version.encode() not in out:
                raise RuntimeError('concurrent launch failed: %r' % err)
        if list((concurrent/'SeedRecover/bootstrap').iterdir()): raise RuntimeError('owned bootstrap run not cleaned')
        protected = root/'protected'; protected.mkdir()
        marker = protected/'sentinel'; marker.write_bytes(b'unchanged')
        base = root/'junction-root'; (base/'SeedRecover').mkdir(parents=True)
        junction = base/'SeedRecover/bootstrap'
        subprocess.run(['cmd.exe','/d','/c','mklink','/J',str(junction),str(protected)], check=True,
                       capture_output=True, creationflags=subprocess.CREATE_NO_WINDOW)
        try: rejected(base)
        finally: junction.rmdir()  # remove the junction itself, never the target
        if marker.read_bytes() != b'unchanged' or len(list(protected.iterdir())) != 1:
            raise RuntimeError('bootstrap escaped through junction')
        rejected(root/'dot-parent'/'..'/'protected')
        if marker.read_bytes() != b'unchanged' or len(list(protected.iterdir())) != 1:
            raise RuntimeError('bootstrap accepted dot-dot traversal')
    print('smoke-bootstrap-safety: PASS (fresh concurrency/reparse/dot-dot/owned cleanup)')
except (OSError, RuntimeError, subprocess.SubprocessError) as e:
    print('smoke-bootstrap-safety: FAIL '+str(e)); raise SystemExit(1)
