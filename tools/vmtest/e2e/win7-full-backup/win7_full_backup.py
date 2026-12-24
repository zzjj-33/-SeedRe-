# -*- coding: utf-8 -*-
"""win7_full_backup.py - full-system hot backup inside the Win7 x86 guest.

Inheritable copy of the 2026-12-09 bench driver.  It boots the Win7 x86
fixture with the product payload at C:\\zj, attaches a 20 GB ZJBACKUP VHD,
runs the product's normal full-system backup (no --source), verifies the
resulting .zjb and shuts down.

The QEMU/VHD helpers live in the existing esd-e2e bench.  Override
ZJ_BENCH / ZJ_BENCH_WIN7 / ZJ_RUNS when the bench is elsewhere.
"""
import json
import os
import shutil
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, '..', '..', '..', '..'))
BENCH = os.environ.get('ZJ_BENCH', os.path.join(ROOT, 'temp', 'bench', 'esd-e2e'))
BENCH_WIN7 = os.environ.get('ZJ_BENCH_WIN7',
                            os.path.join(ROOT, 'temp', 'bench', 'win7-e2e'))
sys.path.insert(0, BENCH)
os.environ.setdefault('ZJ_RUNS', os.path.join(BENCH_WIN7, 'runs'))
import esd_run as H  # noqa: E402

GUEST = os.path.join(BENCH_WIN7, 'fixtures', 'win7-x86.qcow2')
BACKUP_TEMPLATE = os.path.join(BENCH_WIN7, 'fixtures', 'backup-template.vhd')
NAME = 'win7-full-backup-x86'

RAW = r'''@echo off
setlocal
set DATA=
for %%d in (D E F G H I J) do if exist %%d:\zj-data.tag set DATA=%%d:
if not defined DATA exit /b 9
set BK=
for %%d in (D E F G H I J) do vol %%d: 2>nul | findstr /i ZJBACKUP >nul && set BK=%%d:
echo backup-disk=%BK% >> %DATA%\full-steps.txt
if not defined BK ( echo no backup disk & shutdown /s /t 5 & exit /b 9 )
C:\zj\SeedRecover.exe version > %DATA%\full-version.txt 2>&1
echo BACKUP_START >> %DATA%\full-steps.txt
C:\zj\SeedRecover.exe backup --dest %BK%\win7-full.zjb --compress fast --yes > %DATA%\full-backup.txt 2>&1
echo BACKUP_RC=%ERRORLEVEL% >> %DATA%\full-steps.txt
if exist %BK%\win7-full.zjb C:\zj\SeedRecover.exe verify --image %BK%\win7-full.zjb > %DATA%\full-verify.txt 2>&1
echo VERIFY_RC=%ERRORLEVEL% >> %DATA%\full-steps.txt
dir %BK%\win7-full.zjb >> %DATA%\full-steps.txt 2>&1
shutdown /s /t 10
exit /b 0
'''


def main():
    run = os.path.join(H.RUNS, NAME)
    if os.path.exists(run):
        shutil.rmtree(run)
    os.makedirs(os.path.join(run, 'shots'), exist_ok=True)
    os.makedirs(os.path.join(run, 'logs'), exist_ok=True)
    if not os.path.exists(GUEST):
        raise SystemExit('missing guest: ' + GUEST)
    overlay = os.path.join(run, 'guest.qcow2')
    subprocess.run([H.QIMG, 'create', '-f', 'qcow2', '-b', GUEST,
                    '-F', 'qcow2', overlay], check=True,
                   stdout=subprocess.DEVNULL)
    backup = os.path.join(run, 'backup.vhd')
    shutil.copyfile(BACKUP_TEMPLATE, backup)

    letter = H.mount_vhd(H.DATA_VHD)
    try:
        for f in ('full-steps.txt', 'full-version.txt', 'full-backup.txt',
                  'full-verify.txt', 'scenario.cmd', 'scenario.done',
                  'scenario.running', 'run-log.txt'):
            p = os.path.join(letter, f)
            if os.path.exists(p):
                os.remove(p)
        with open(os.path.join(letter, 'scenario.cmd'), 'w', newline='\r\n',
                  encoding='ascii') as f:
            f.write(RAW)
        with open(os.path.join(letter, 'zj-data.tag'), 'w',
                  encoding='ascii') as f:
            f.write('win7-full\n')
    finally:
        H.dismount_vhd(H.DATA_VHD)

    spec = dict(name=NAME, target='none', raw=RAW, max_min=60,
                post_reset2_min=1, shot_sec=20, vga='cirrus', mem=2048,
                _run=run, _guest=overlay, _target=None,
                _data=H.DATA_VHD, _backup=backup)
    t0 = time.time()
    H.log('=== %s ===' % NAME)
    spec['timeline'] = H.run_scenario(spec)
    res = H.collect(spec)
    res['minutes'] = round((time.time() - t0) / 60.0, 1)
    res['accel'] = H.ACCEL
    res['status'] = 'done'
    p = os.path.join(BENCH_WIN7, 'win7-full-backup-results.json')
    allres = []
    if os.path.exists(p):
        try:
            allres = json.load(open(p, encoding='utf-8'))
        except Exception:
            allres = []
    allres = [r for r in allres if r.get('name') != NAME] + [res]
    with open(p, 'w', encoding='utf-8') as f:
        json.dump(allres, f, indent=2, ensure_ascii=False)
    H.log('=== %s done in %.1f min' % (NAME, res['minutes']))
    return res


if __name__ == '__main__':
    main()
