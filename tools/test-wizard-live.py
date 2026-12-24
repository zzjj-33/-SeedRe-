"""Run actual GUI tests with the production XML and disposable WIM data."""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

ROOT=Path(__file__).resolve().parents[1]
scratch=ROOT/'temp/scratch'
scratch.mkdir(exist_ok=True,parents=True)
dpi=int(sys.argv[3]) if len(sys.argv)>3 else 96
lang=sys.argv[4] if len(sys.argv)>4 else 'zh'
env=os.environ.copy()
if lang not in ('zh','en') or dpi<72 or dpi>384:
    raise SystemExit('Expected zh or en, DPI 72..384')
env['SEEDRECOVER_TEST_DIALOG_SCALE']=str(dpi/96)
env.pop('SEED_UI_LANG',None)
if lang=='en':
    env['SEED_UI_LANG']='en'
with tempfile.TemporaryDirectory(dir=scratch,prefix='gui-') as folder:
    path=Path(folder)
    env.update(LOCALAPPDATA=folder, TEMP=folder, TMP=folder, TMPDIR=folder)
    binary=path/'ui_test.exe'
    shutil.copy2(ROOT/sys.argv[1],binary)
    shutil.copy2(ROOT/sys.argv[2]/'libwim-15.dll',path)
    shutil.copytree(ROOT/'skin',path/'skin')
    shutil.copytree(ROOT/'lang',path/'lang')
    result=subprocess.run([str(binary),folder,str(dpi)],cwd=folder,env=env,timeout=45)
    if result.returncode:
        raise SystemExit(f"production GUI test failed with {result.returncode:#x}")
    out=ROOT/'temp/evidence'/f'live-{lang}-{dpi}'
    out.mkdir(exist_ok=True,parents=True)
    for f in path.glob("*.bmp"):
        shutil.copyfile(f,out/f.name)
